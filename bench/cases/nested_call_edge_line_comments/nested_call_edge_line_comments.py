# coding: utf-8
"""Perf test case: many // comments at the start and at the end of the
argument of a call that is itself an argument (F(G(...))).

Guards drop_counted_edge_comments() (expand.cpp): the edges of the argument
must be found once per argument, not again for every comment, which made
the time grow with n squared (80000 comment lines: 11.7 s before the fix,
0.1 s after).
"""
import io

ns = (20000, 40000, 80000)


def file(o: io.IOBase, n: int) -> None:
    comments = "//c\n" * n
    o.write("{#define F(x) x}{#define G(x) x}\n")
    o.write("F(G(\n" + comments + "1));\n")
    o.write("F(G(1\n" + comments + "));\n")
