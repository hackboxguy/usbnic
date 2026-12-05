/* SPDX-License-Identifier: Apache-2.0 */
/* Actions, the one running job, and the upload data source (usbnic/app.h).
 *
 *   GET  /api/actions        registered actions + the job
 *   POST /api/action/<id>    start (parameters form-encoded; body = source if NEEDS_SOURCE)
 *   GET  /api/job            job state, cheap to poll
 *   POST /api/job/cancel     cancel the running job
 *
 * Upload source: the POST body is copied into a ring (allocated per job).
 * When the ring is full, data() consumes less and the server keeps the TCP
 * window closed; action_task() resumes the request once the action has read
 * enough. So an upload runs at the speed the action reads, with no buffering
 * beyond the ring.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_api.h"
#include "http_parse.h"
#include "logring.h"
#include "usbnic/app.h"

#define USBNIC_MAX_ACTIONS  16
#define SRC_RING_SIZE       4096        /* power of two */
#define SRC_RESUME_FREE     1536        /* resume a paused upload when this much is free */
#define PARAMS_MAX          256
#define SOURCE_MAX_BODY     (64u * 1024 * 1024)

static const usbnic_action_t *actions[USBNIC_MAX_ACTIONS];
static unsigned n_actions;

/* ---- the upload source ---- */

struct usbnic_source {
    uint8_t      *ring;
    uint32_t      size;             /* Content-Length */
    uint32_t      in, out;          /* bytes written to / read from the ring, total */
    usbnic_req_t *req;              /* the POST, while its body is still arriving */
    bool          paused;           /* data() could not take everything */
    bool          failed;
};

static usbnic_source_t upload;

size_t usbnic_source_read(usbnic_source_t *s, void *buf, size_t max) {
    uint32_t avail = s->in - s->out;
    size_t n = avail < max ? avail : max;
    for (size_t i = 0; i < n;) {                 /* at most two copies (wrap) */
        uint32_t pos = s->out & (SRC_RING_SIZE - 1);
        size_t run = SRC_RING_SIZE - pos < n - i ? SRC_RING_SIZE - pos : n - i;
        memcpy((uint8_t *)buf + i, s->ring + pos, run);
        i += run;
        s->out += (uint32_t)run;
    }
    return n;
}

uint32_t usbnic_source_size(const usbnic_source_t *s) { return s->size; }

usbnic_source_state_t usbnic_source_state(const usbnic_source_t *s) {
    if (s->failed) return USBNIC_SRC_FAILED;
    if (s->out == s->size) return USBNIC_SRC_END;
    return USBNIC_SRC_MORE;
}

static void source_release(void) {
    free(upload.ring);
    upload.ring = NULL;
    upload.req = NULL;
    upload.paused = false;
}

/* ---- the job ---- */

typedef enum { JOB_IDLE, JOB_RUNNING, JOB_DONE } job_state_t;
static const char *const job_state_name[] = {"idle", "running", "done"};

/* what GET /api/job shows: kept until the next job STARTS (a refused start
 * leaves it alone), so a page reload still shows the last outcome */
typedef struct {
    job_state_t            state;
    const usbnic_action_t *act;
    uint32_t               id;
    uint8_t                percent;
    char                   step[48];
    bool                   pass;
    char                   message[80];
} job_result_t;

static struct {
    job_result_t res;
    usbnic_job_t job;               /* handed to the action */
    char         params[PARAMS_MAX + 1];
} J;
static uint32_t next_job_id = 1;

static void copy_str(char *dst, size_t max, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i < max - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}

void usbnic_action_register(const usbnic_action_t *a) {
    if (n_actions >= USBNIC_MAX_ACTIONS) {
        LOG("action: table full, %s not registered", a->id);
        return;
    }
    actions[n_actions++] = a;
}

void usbnic_action_progress(uint8_t percent, const char *step) {
    if (J.res.state != JOB_RUNNING) return;
    J.res.percent = percent > 100 ? 100 : percent;
    copy_str(J.res.step, sizeof J.res.step, step);
}

void usbnic_action_done(bool pass, const char *message) {
    if (J.res.state != JOB_RUNNING) return;
    J.res.state = JOB_DONE;
    J.res.pass = pass;
    if (pass) J.res.percent = 100;
    copy_str(J.res.message, sizeof J.res.message, message);
    LOG("action: job %lu %s %s: %s", (unsigned long)J.res.id, J.res.act->id, pass ? "PASS" : "FAIL",
        J.res.message);
    /* an upload still arriving is read to the end and discarded (data());
     * the ring itself is no longer needed */
    if (J.job.src && !upload.req) source_release();
}

/* stop the running job from the core side (cancel, upload aborted, link down) */
static void job_abort(const char *why) {
    if (J.res.state != JOB_RUNNING) return;
    if (J.res.act->cancel) J.res.act->cancel();
    usbnic_action_done(false, why);               /* no-op if cancel() already did */
}

int usbnic_job_param(const usbnic_job_t *job, const char *name, char *out, size_t outmax) {
    return http_query_param(job->params, name, out, outmax);
}

/* ---- JSON ---- */

static void job_json(json_t *j) {
    json_u32(j, "job", J.res.id);
    json_str(j, "action", J.res.act ? J.res.act->id : NULL);
    json_str(j, "state", job_state_name[J.res.state]);
    json_u32(j, "percent", J.res.percent);
    json_str(j, "step", J.res.step);
    if (J.res.state == JOB_DONE) json_bool(j, "pass", J.res.pass); else json_str(j, "pass", NULL);
    json_str(j, "message", J.res.message);
    json_u32(j, "bytes", J.job.src ? upload.out : 0);
    json_u32(j, "size", J.job.src ? upload.size : 0);
}

static void get_job(usbnic_req_t *r) {
    char b[384];
    json_t j;
    json_init(&j, b, sizeof b);
    json_obj(&j, NULL);
    job_json(&j);
    json_obj_end(&j);
    if (json_ok(&j)) usbnic_resp_printf(r, 200, "application/json", "%s", b);
    else usbnic_resp_printf(r, 500, "application/json", "{\"ok\":false,\"why\":\"job json\"}");
}

static void get_actions(usbnic_req_t *r) {
    size_t max = 256 + n_actions * 160;
    char *b = malloc(max);
    if (!b) { usbnic_resp_printf(r, 503, "application/json", "{\"ok\":false,\"why\":\"memory\"}"); return; }
    json_t j;
    json_init(&j, b, max);
    json_obj(&j, NULL);
    json_u32(&j, "api", USBNIC_API_VERSION);
    json_arr(&j, "actions");
    for (unsigned i = 0; i < n_actions; i++) {
        json_obj(&j, NULL);
        json_str(&j, "id", actions[i]->id);
        json_str(&j, "title", actions[i]->title);
        json_arr(&j, "flags");
        if (actions[i]->flags & USBNIC_ACT_NEEDS_SOURCE) json_str(&j, NULL, "needs_source");
        if (actions[i]->flags & USBNIC_ACT_WRITES_TARGET) json_str(&j, NULL, "writes_target");
        json_arr_end(&j);
        json_obj_end(&j);
    }
    json_arr_end(&j);
    json_obj(&j, "job");
    job_json(&j);
    json_obj_end(&j);
    json_obj_end(&j);
    if (!json_ok(&j)) {
        free(b);
        usbnic_resp_printf(r, 500, "application/json", "{\"ok\":false,\"why\":\"actions json\"}");
        return;
    }
    usbnic_resp_owned(r, 200, "application/json", b, (uint32_t)j.len);
}

static void started_resp(usbnic_req_t *r) {
    usbnic_resp_printf(r, 200, "application/json",
                       "{\"ok\":true,\"job\":%lu,\"state\":\"%s\",\"pass\":%s}",
                       (unsigned long)J.res.id, job_state_name[J.res.state],
                       J.res.state == JOB_DONE ? (J.res.pass ? "true" : "false") : "null");
}

/* Start: the result shown so far is replaced, and restored if start()
 * refuses. start() may already report progress or done. */
static char refuse_why[64];

void usbnic_action_why(const char *why) {
    copy_str(refuse_why, sizeof refuse_why, why ? why : "");
    for (char *c = refuse_why; *c; c++)            /* goes into JSON as is */
        if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = '\'';
}

static int job_start(const usbnic_action_t *a) {
    job_result_t prev = J.res;
    refuse_why[0] = 0;
    memset(&J.res, 0, sizeof J.res);
    J.res.state = JOB_RUNNING;
    J.res.act = a;
    J.res.id = J.job.id = next_job_id;
    if (J.job.src) LOG("action: job %lu %s starting, source %lu bytes", (unsigned long)J.res.id,
                       a->id, (unsigned long)upload.size);
    else LOG("action: job %lu %s starting (%s)", (unsigned long)J.res.id, a->id, J.params);
    int rc = a->start(&J.job);
    if (rc) {
        LOG("action: job %lu %s refused (%d%s%s)", (unsigned long)J.res.id, a->id, rc,
            refuse_why[0] ? ", " : "", refuse_why);
        J.res = prev;
        return rc;
    }
    next_job_id++;
    return 0;
}

/* ---- POST /api/action/<id> ---- */

/* per request: the action being started (one start in flight at a time is
 * enough; a second concurrent start gets 409 from begin) */
static struct {
    usbnic_req_t          *req;
    const usbnic_action_t *act;
    uint32_t               body_fill;     /* params body (no source) */
} S;

static int action_begin(usbnic_req_t *r, uint32_t len) {
    const char *id = usbnic_req_path(r) + strlen("/api/action/");
    const usbnic_action_t *a = NULL;
    for (unsigned i = 0; i < n_actions; i++)
        if (strcmp(actions[i]->id, id) == 0) { a = actions[i]; break; }
    if (!a) {
        usbnic_resp_printf(r, 404, "application/json", "{\"ok\":false,\"why\":\"unknown action\"}");
        return 404;
    }
    if (fwupd_active()) {
        usbnic_resp_printf(r, 409, "application/json", "{\"ok\":false,\"why\":\"firmware update running\"}");
        return 409;
    }
    if (J.res.state == JOB_RUNNING || S.req) {
        usbnic_resp_printf(r, 409, "application/json",
                           "{\"ok\":false,\"why\":\"busy\",\"job\":%lu,\"action\":\"%s\"}",
                           (unsigned long)J.res.id, J.res.act ? J.res.act->id : "");
        return 409;
    }
    bool src = a->flags & USBNIC_ACT_NEEDS_SOURCE;
    if (!src && len > PARAMS_MAX) return 413;
    if (src && len > SOURCE_MAX_BODY) return 413;

    /* the job's own fields; the shown result changes only when it starts */
    memset(&J.job, 0, sizeof J.job);
    J.job.params = J.params;
    copy_str(J.params, sizeof J.params, usbnic_req_query(r));
    S.req = r;
    S.act = a;
    S.body_fill = 0;
    if (!src) {
        if (len) J.params[0] = 0;                 /* the body replaces the query */
        return 0;                                 /* started in end() */
    }
    memset(&upload, 0, sizeof upload);
    upload.ring = malloc(SRC_RING_SIZE);
    if (!upload.ring) { S.req = NULL; return 503; }
    upload.size = len;
    upload.req = r;
    J.job.src = &upload;
    int rc = job_start(a);
    if (rc) {
        source_release();
        S.req = NULL;
        return rc;
    }
    return 0;
}

static size_t action_data(usbnic_req_t *r, const void *p, size_t len) {
    (void)r;
    if (!(S.act->flags & USBNIC_ACT_NEEDS_SOURCE)) {      /* params body */
        size_t n = len < PARAMS_MAX - S.body_fill ? len : PARAMS_MAX - S.body_fill;
        memcpy(J.params + S.body_fill, p, n);
        S.body_fill += (uint32_t)n;
        J.params[S.body_fill] = 0;
        return len;
    }
    if (J.res.state != JOB_RUNNING) return len;               /* job ended: discard the rest */
    uint32_t space = SRC_RING_SIZE - (upload.in - upload.out);
    size_t n = len < space ? len : space;
    for (size_t i = 0; i < n;) {
        uint32_t pos = upload.in & (SRC_RING_SIZE - 1);
        size_t run = SRC_RING_SIZE - pos < n - i ? SRC_RING_SIZE - pos : n - i;
        memcpy(upload.ring + pos, (const uint8_t *)p + i, run);
        i += run;
        upload.in += (uint32_t)run;
    }
    if (n < len) upload.paused = true;
    return n;
}

static void action_end(usbnic_req_t *r, bool complete) {
    const usbnic_action_t *a = S.act;
    S.req = NULL;
    if (!(a->flags & USBNIC_ACT_NEEDS_SOURCE)) {
        if (!complete) return;                    /* never started */
        /* strip a trailing newline some clients add to form bodies */
        while (S.body_fill && (J.params[S.body_fill - 1] == '\n' || J.params[S.body_fill - 1] == '\r'))
            J.params[--S.body_fill] = 0;
        int rc = job_start(a);
        if (rc) {
            usbnic_resp_printf(r, rc, "application/json", "{\"ok\":false,\"why\":\"%s\"}",
                               refuse_why[0] ? refuse_why : "refused");
            return;
        }
        started_resp(r);
        return;
    }
    upload.req = NULL;
    upload.paused = false;
    if (!complete) {
        upload.failed = true;
        job_abort("upload aborted");
        source_release();
        return;
    }
    if (J.res.state != JOB_RUNNING) source_release();         /* ended during the upload */
    started_resp(r);
}

static const usbnic_post_ops_t action_ops = {action_begin, action_data, action_end};

static void cancel_end(usbnic_req_t *r, bool complete) {
    if (!complete) return;
    bool was = J.res.state == JOB_RUNNING;
    job_abort("cancelled");
    usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true,\"cancelled\":%s,\"job\":%lu}",
                       was ? "true" : "false", (unsigned long)J.res.id);
}

static const usbnic_post_ops_t cancel_ops = {NULL, NULL, cancel_end};

/* ---- core hooks ---- */

void action_api_init(void) {
    usbnic_http_get("/api/actions", get_actions);
    usbnic_http_get("/api/job", get_job);
    usbnic_http_post("/api/job/cancel", &cancel_ops, 64);
    usbnic_http_post("/api/action/*", &action_ops, SOURCE_MAX_BODY);
}

void action_task(void) {
    /* the action has read from the ring: let more of the upload in */
    if (upload.req && upload.paused && SRC_RING_SIZE - (upload.in - upload.out) >= SRC_RESUME_FREE) {
        upload.paused = false;
        usbnic_http_post_resume(upload.req);
    }
    /* a job that ended while its upload was arriving keeps no ring after the body is in */
    if (J.res.state == JOB_DONE && J.job.src && !upload.req && upload.ring) source_release();
}

void action_abort_job(const char *why) { job_abort(why); }

const char *action_running(uint32_t *job) {
    if (J.res.state != JOB_RUNNING) return NULL;
    if (job) *job = J.res.id;
    return J.res.act->id;
}
