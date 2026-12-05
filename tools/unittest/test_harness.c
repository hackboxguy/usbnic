/* SPDX-License-Identifier: Apache-2.0 */
/* Self-test of the unit-test helpers, so the CI job is meaningful before
 * phase 1 adds tests for real core code. */
#include "utest.h"

int main(void) {
    CHECK(1 + 1 == 2);
    CHECK_EQ_INT(sizeof(unsigned int) >= 4, 1);
    CHECK_EQ_STR("usbnic", "usbnic");
    /* the helpers must count a failure without aborting */
    int before = utest_failures;
    utest_failures = 0;
    CHECK_EQ_INT(1, 2);
    int caught = utest_failures;
    utest_failures = before;
    CHECK_EQ_INT(caught, 1);
    UTEST_MAIN_END();
}
