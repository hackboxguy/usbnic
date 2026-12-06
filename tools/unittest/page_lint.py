#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The pages' CSP (default-src 'self', no 'unsafe-inline') drops inline
scripts, <style> blocks, style= attributes and on*= handlers without a
word, so none may appear in a page. The same rule as hosttest's check on
the running device, applied to every page source at build time.

  page_lint.py FILE.html...      exit 1 and name the line on a match
"""
import re
import sys

BAD = re.compile(r"<script>|<style|\son[a-z]+=|style=")

bad = 0
for path in sys.argv[1:]:
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if BAD.search(line):
                print(f"{path}:{n}: inline script, style or handler (blocked by the CSP): {line.strip()}")
                bad += 1
sys.exit(1 if bad or len(sys.argv) < 2 else 0)
