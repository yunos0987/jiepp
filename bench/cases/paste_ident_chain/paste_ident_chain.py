# coding: utf-8
"""Perf test case: a chain of @@ pastes onto one identifier.

{#define M a@@a@@...@@a} pastes n - 1 times onto a left operand that keeps
growing. Guards Token::pasted_ident (glue_tokens(), expand_subst.cpp): the
next paste must not scan the whole pasted identifier again, which made the
time grow with n squared (160000 pastes: 39.9 s before the fix, 0.2 s after).
"""
import io

ns = (20000, 40000, 80000)


def file(o: io.IOBase, n: int) -> None:
    o.write("{#define M a" + "@@a" * (n - 1) + "}\n")
    o.write("M;\n")
