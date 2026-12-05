#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Static checks for the host test tools, run by `make test` (no third-party
modules needed).

1. A name bound in one scope both as a function, class or import AND by an
   assignment (or loop, with, except target): the assignment shadows the
   helper, and the next call fails only on the path that reaches it. hosttest
   once crashed that way in the middle of an endless train on a real tip;
   pyflakes does not report it when the helper was used before.
2. Two functions or classes with the same name in one scope.
3. pyflakes (undefined names, unused imports, ...), if it is installed.

usage: lint.py FILE...    lint.py --selftest
"""
import ast
import sys


def scope_nodes(tree):
    yield tree
    for n in ast.walk(tree):
        if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef, ast.Lambda)):
            yield n


def own_statements(scope):
    """Nodes that bind names in this scope, not in nested ones."""
    body = scope.body if not isinstance(scope, ast.Lambda) else []
    todo = list(body)
    while todo:
        n = todo.pop()
        yield n
        if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef, ast.Lambda)):
            continue                                   # its body is another scope
        for c in ast.iter_child_nodes(n):
            if isinstance(c, (ast.Lambda, ast.GeneratorExp, ast.ListComp, ast.SetComp, ast.DictComp)):
                continue
            todo.append(c)


def target_names(t):
    if isinstance(t, ast.Name):
        yield t.id
    elif isinstance(t, (ast.Tuple, ast.List)):
        for e in t.elts:
            yield from target_names(e)
    elif isinstance(t, ast.Starred):
        yield from target_names(t.value)


def check(src, fname):
    errors = []
    tree = ast.parse(src, fname)
    for scope in scope_nodes(tree):
        defs, others = {}, {}
        for n in own_statements(scope):
            if n is scope:
                continue
            if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                if n.name in defs:
                    errors.append(f"{fname}:{n.lineno}: '{n.name}' defined twice in one scope "
                                  f"(first at line {defs[n.name]})")
                defs.setdefault(n.name, n.lineno)
            elif isinstance(n, (ast.Import, ast.ImportFrom)):
                for a in n.names:
                    defs.setdefault((a.asname or a.name).split(".")[0], n.lineno)
            elif isinstance(n, (ast.Assign, ast.AugAssign, ast.AnnAssign)):
                for t in (n.targets if isinstance(n, ast.Assign) else [n.target]):
                    for name in target_names(t):
                        others.setdefault(name, n.lineno)
            elif isinstance(n, (ast.For, ast.AsyncFor)):
                for name in target_names(n.target):
                    others.setdefault(name, n.lineno)
            elif isinstance(n, ast.withitem) and n.optional_vars is not None:
                for name in target_names(n.optional_vars):
                    others.setdefault(name, n.optional_vars.lineno)
            elif isinstance(n, ast.ExceptHandler) and n.name:
                others.setdefault(n.name, n.lineno)
            elif isinstance(n, ast.NamedExpr):
                for name in target_names(n.target):
                    others.setdefault(name, n.lineno)
        for name, line in others.items():
            if name in defs:
                errors.append(f"{fname}:{line}: '{name}' is assigned in the scope where it is a "
                              f"function, class or import (line {defs[name]}): rename one")
    return errors


SELFTEST_BAD = '''
def t():
    def pulse(a):
        return a
    pulse(1)
    pulse = b"x"
    return pulse
'''
SELFTEST_OK = '''
import os
def t():
    def pulse(a):
        return a
    msg = pulse(1)
    for i in range(3):
        msg = i
    return msg, os.sep
'''


def main(argv):
    if argv == ["--selftest"]:
        bad, ok = check(SELFTEST_BAD, "bad"), check(SELFTEST_OK, "ok")
        if len(bad) == 1 and not ok:
            print("lint selftest: ok")
            return 0
        print("lint selftest FAILED:", bad, ok)
        return 1
    errors = []
    for f in argv:
        with open(f, encoding="utf-8") as fh:
            errors += check(fh.read(), f)
    try:
        from pyflakes.api import checkPath
        from pyflakes.reporter import Reporter
        rep = Reporter(sys.stdout, sys.stderr)
        n = sum(checkPath(f, rep) for f in argv)
        if n:
            errors.append(f"pyflakes: {n} warning(s)")
    except ImportError:
        print("lint: pyflakes not installed, scope checks only")
    for e in errors:
        print(e)
    print(f"lint: {len(argv)} file(s), {len(errors)} problem(s)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
