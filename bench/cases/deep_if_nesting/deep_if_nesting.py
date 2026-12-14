# coding: utf-8
"""Perf test case: ordinary lines inside deeply nested {#if} groups.

Every token read checks whether the groups around it are active. The lines
sit inside 250 nested groups (the default --max-if-nesting is 256), first in
taken groups and then in a skipped one, so the check costs the same as with
no nesting only if it does not walk the {#if} stack.
"""
import io

ns = (4096, 16384, 65536)

DEPTH = 250


def file(o: io.IOBase, n: int) -> None:
    o.write("{#if 1}\n" * DEPTH)
    for i in range(n):
        o.write(f"x{i} := a + b * c; y := F(x{i}, 1);\n")
    o.write("{#if 0}\n")
    for i in range(n):
        o.write(f"z{i} := a + b * c; w := G(z{i}, 2);\n")
    o.write("{#endif}\n")
    o.write("{#endif}\n" * DEPTH)
