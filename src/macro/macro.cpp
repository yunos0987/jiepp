#include "macro.hpp"
#include "../env/env.hpp"
#include "../env/issue.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

// Remove whitespace tokens adjacent to each Token::GLUE (@@) token.
// Shared by UserDefinedObjectMacro::normalize and FunctionMacro::normalize.
std::vector<Token> normalize_glue(std::vector<Token> ts) {
    std::vector<bool> keep(ts.size(), true);
    for (std::size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].type != Token::GLUE)
            continue;
        // Remove whitespace immediately before @@
        for (std::size_t j = i; j-- > 0;) {
            if (!(ts[j].type & Token::MASK_WS))
                break;
            keep[j] = false;
        }
        // Remove whitespace immediately after @@
        for (std::size_t j = i + 1; j < ts.size(); ++j) {
            if (!(ts[j].type & Token::MASK_WS))
                break;
            keep[j] = false;
        }
    }
    std::vector<Token> result;
    result.reserve(ts.size());
    for (std::size_t i = 0; i < ts.size(); ++i)
        if (keep[i])
            result.push_back(std::move(ts[i]));
    return result;
}

#ifndef NDEBUG
// subst() decides `@@` adjacency of a formal parameter from its direct
// neighbours only (S-01), which is exact because normalize_glue() leaves no
// MASK_WS token next to a GLUE. Checked once per definition.
bool glue_is_normalized(const std::vector<Token>& ts) {
    for (std::size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].type != Token::GLUE)
            continue;
        if (i > 0 && (ts[i - 1].type & Token::MASK_WS))
            return false;
        if (i + 1 < ts.size() && (ts[i + 1].type & Token::MASK_WS))
            return false;
    }
    return true;
}
#endif

bool is_va_opt(const Token& t) {
    return t.type == Token::ANY && t.text == FunctionMacro::VA_OPT;
}

// Whether whitespace (a comment included) is written before and after each
// `@@` and `@` of a trimmed replacement list: bit 0 before, bit 1 after, one
// entry per such token in order. normalize_glue() and FunctionMacro::
// normalize() remove that whitespace, which subst() never needs, but C17
// 6.10.3p2 compares its presence between every two tokens of a redefinition
// (gcc/clang warn for `a ## b` -> `a##b` and `# a` -> `#a`), so it is kept
// here for Macro::equal(). Whitespace the normalization keeps is compared
// with the body as well; that is harmless.
std::vector<std::uint8_t> operator_spacing(const std::vector<Token>& ts) {
    std::vector<std::uint8_t> r;
    for (std::size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].type != Token::GLUE && ts[i].type != Token::STRINGIZE)
            continue;
        const bool before = i > 0 && (ts[i - 1].type & Token::MASK_WS);
        const bool after = i + 1 < ts.size() && (ts[i + 1].type & Token::MASK_WS);
        r.push_back(static_cast<std::uint8_t>((before ? 1 : 0) | (after ? 2 : 0)));
    }
    return r;
}

// Compare two replacement-list token sequences the way C17 6.10.3p2 requires
// for macro redefinition: "identical" ignores the AMOUNT of white-space
// between tokens, only whether a separation is present or absent. Each
// maximal run of whitespace-type tokens on either side collapses to a single
// "whitespace present" marker before comparison; everything else is compared
// with Token::operator== (type, text and num_of_lines; not hide-sets).
// Token::operator== itself is left untouched (tests/loader/test_token.cpp
// depends on its current exact-text semantics).
//
// A comment counts as whitespace here, also at either end of the list, where
// normalize() keeps it for the output: like whitespace there, it is not part
// of the replacement list, so `{#define O 1 (*c*)}` and `{#define O 1}` are
// the same definition. (clang -CC, which keeps comments as tokens, warns.)
bool token_lists_equal_ignoring_ws_amount(const std::vector<Token>& a,
                                          const std::vector<Token>& b) {
    auto is_ws = [](const Token& t) { return (t.type & Token::MASK_WS) != 0; };
    std::size_t ia = 0, ib = 0;
    std::size_t na = a.size(), nb = b.size();
    while (ia < na && is_ws(a[ia])) ++ia;
    while (ib < nb && is_ws(b[ib])) ++ib;
    while (na > ia && is_ws(a[na - 1])) --na;
    while (nb > ib && is_ws(b[nb - 1])) --nb;
    while (ia < na && ib < nb) {
        bool a_ws = (a[ia].type & Token::MASK_WS) != 0;
        bool b_ws = (b[ib].type & Token::MASK_WS) != 0;
        if (a_ws || b_ws) {
            if (!a_ws || !b_ws)
                return false; // whitespace present on only one side
            while (ia < na && is_ws(a[ia])) ++ia;
            while (ib < nb && is_ws(b[ib])) ++ib;
            continue;
        }
        if (!(a[ia] == b[ib]))
            return false;
        ++ia;
        ++ib;
    }
    return ia == na && ib == nb;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// __VA_OPT__ layout (S-01)
// ---------------------------------------------------------------------------

std::vector<VaOptSpan> compute_va_opt_spans(std::span<const Token> body) {
    if (std::none_of(body.begin(), body.end(), is_va_opt))
        return {};
    if (body.size() >= std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("macro body too large");
    const auto n = static_cast<std::uint32_t>(body.size());
    std::vector<VaOptSpan> spans(n);

    // next: one backward pass.
    std::uint32_t nxt = n;
    for (std::uint32_t i = n; i-- > 0;) {
        spans[i].next = nxt - i;
        if (!(body[i].type & Token::MASK_WS))
            nxt = i;
    }

    // Matching ')' of every '(' with one stack pass. An unmatched '(' stays
    // below in the stack, so this gives the same ')' as scanning forward
    // from the '(' with a depth counter (the old collect_va_opt_content()).
    constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> rp_of(n, kNone);
    std::vector<std::uint32_t> open;
    // Prefix counts of __VA_OPT__ tokens: count[k] = number in [0, k).
    std::vector<std::uint32_t> count(static_cast<std::size_t>(n) + 1, 0);
    for (std::uint32_t i = 0; i < n; ++i) {
        count[i + 1] = count[i] + (is_va_opt(body[i]) ? 1 : 0);
        if (body[i].type == Token::LP) {
            open.push_back(i);
        } else if (body[i].type == Token::RP && !open.empty()) {
            rp_of[open.back()] = i;
            open.pop_back();
        }
    }

    for (std::uint32_t i = 0; i < n; ++i) {
        if (!is_va_opt(body[i]))
            continue;
        const std::uint32_t lp = i + spans[i].next;
        if (lp >= n || body[lp].type != Token::LP)
            continue; // malformed: close = nested = 0
        const std::uint32_t rp = rp_of[lp];
        const std::uint32_t end = rp == kNone ? n : rp;
        spans[i].nested = count[end] - count[lp + 1];
        spans[i].close = rp == kNone ? 0 : rp - i;
    }
    return spans;
}

// ---------------------------------------------------------------------------
// UserDefinedObjectMacro
// ---------------------------------------------------------------------------

std::vector<Token> UserDefinedObjectMacro::normalize(std::vector<Token> ts,
                                                      std::vector<std::uint8_t>& op_spacing) {
    // A comment at either end stays (SPEC §2: kept like gcc/clang -CC);
    // with -nC it is whitespace already and goes.
    ts = ts_trim_spaces(std::move(ts));
    op_spacing = operator_spacing(ts);
    ts = normalize_glue(std::move(ts));
    return ts;
}

UserDefinedObjectMacro::UserDefinedObjectMacro(std::vector<Token> ts) {
    ts_ = normalize(std::move(ts), op_spacing_);
    assert(glue_is_normalized(ts_));
    va_opt_spans_ = compute_va_opt_spans(ts_);
}

std::vector<Token> UserDefinedObjectMacro::replacement(Env& /*env*/) const {
    return ts_;
}

bool UserDefinedObjectMacro::equal(const Macro& other) const {
    auto* p = dynamic_cast<const UserDefinedObjectMacro*>(&other);
    if (!p)
        return false;
    return op_spacing_ == p->op_spacing_ && token_lists_equal_ignoring_ws_amount(ts_, p->ts_);
}

std::string UserDefinedObjectMacro::str() const {
    std::string s;
    for (const auto& t : ts_)
        s += t.text;
    return s;
}

// ---------------------------------------------------------------------------
// FunctionMacro
// ---------------------------------------------------------------------------

FunctionMacro::FunctionMacro(std::vector<std::string> args_list, std::vector<Token> body,
                             bool named_variadic)
    : args_list_(args_list), named_variadic_(named_variadic) {
    if (named_variadic && args_list.empty())
        throw std::logic_error("FunctionMacro: named variadic without a parameter name");
    bool has_va = named_variadic || (!args_list.empty() && args_list.back() == VA_SYM);

    int regular_count = static_cast<int>(args_list.size()) - (has_va ? 1 : 0);

    for (int i = 0; i < regular_count; ++i) {
        args_[args_list[i]] = {i, false};
    }

    if (has_va) {
        int va_idx = regular_count;
        args_[VA_SYM] = {va_idx, true};
        // '...' names the variable arguments __VA_ARGS__; `args...` names
        // them `args` instead (gcc/clang).
        args_[named_variadic ? args_list.back() : std::string(VA_ARGS)] = {va_idx, true};
        // __VA_ARGC__ (jiepp extension) counts them in both forms.
        args_[VA_ARGC] = {va_idx, true};
        num_params_min_ = va_idx;
        num_params_max_ = NUM_OF_MAX_ARGS;
    } else {
        num_params_min_ = regular_count;
        num_params_max_ = regular_count;
    }

    body_ = normalize(std::move(body), args_, op_spacing_);
    assert(glue_is_normalized(body_));
    const int num_formals = regular_count + (has_va ? 1 : 0);
    compute_arg_slots(body_, args_, num_formals, arg_slots_, arg_slot_uses_);
    va_opt_spans_ = compute_va_opt_spans(body_);
}

void FunctionMacro::compute_arg_slots(
    const std::vector<Token>& body,
    const std::unordered_map<std::string, std::pair<int, bool>>& args,
    int num_formals,
    std::vector<int>& out_slots,
    std::vector<int>& out_slot_uses) {
    std::vector<int> use_count(static_cast<std::size_t>(num_formals), 0);
    // A __VA_OPT__ asks for the expansion of the variable arguments too (it
    // is left out when they expand to nothing, expand_subst.cpp's
    // va_opt_active()), so it counts as a use of them: the expansion is
    // then made once and shared with __VA_ARGS__.
    const auto va = args.find(VA_SYM);
    for (const auto& t : body) {
        if (t.type != Token::ANY)
            continue;
        if (t.text == VA_ARGC)
            continue; // __VA_ARGC__ is substituted as a count, never expanded
        if (t.text == VA_OPT && va != args.end()) {
            const int pidx = va->second.first;
            if (pidx >= 0 && pidx < num_formals)
                ++use_count[static_cast<std::size_t>(pidx)];
            continue;
        }
        auto it = args.find(t.text);
        if (it == args.end())
            continue;
        int pidx = it->second.first;
        if (pidx >= 0 && pidx < num_formals)
            ++use_count[static_cast<std::size_t>(pidx)];
    }
    out_slots.assign(static_cast<std::size_t>(num_formals), -1);
    out_slot_uses.clear();
    for (int pidx = 0; pidx < num_formals; ++pidx) {
        int count = use_count[static_cast<std::size_t>(pidx)];
        if (count >= 2) {
            out_slots[static_cast<std::size_t>(pidx)] = static_cast<int>(out_slot_uses.size());
            out_slot_uses.push_back(count);
        }
    }
}

std::vector<Token> FunctionMacro::normalize(
    std::vector<Token> ts,
    const std::unordered_map<std::string, std::pair<int, bool>>& args,
    std::vector<std::uint8_t>& op_spacing) {

    // As UserDefinedObjectMacro::normalize(): a comment at either end stays.
    ts = ts_trim_spaces(std::move(ts));
    op_spacing = operator_spacing(ts);
    ts = normalize_glue(std::move(ts));

    // For Token::STRINGIZE (@): remove whitespace between @ and its argument.
    std::vector<bool> keep(ts.size(), true);
    for (std::size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].type != Token::STRINGIZE)
            continue;
        // Find the next non-WS token
        std::size_t j = i + 1;
        while (j < ts.size() && (ts[j].type & Token::MASK_WS))
            ++j;
        if (j < ts.size() && args.count(ts[j].text))
            // Remove whitespace between @ and the argument token.
            for (std::size_t k = i + 1; k < j; ++k)
                keep[k] = false;
    }
    std::vector<Token> result;
    result.reserve(ts.size());
    for (std::size_t i = 0; i < ts.size(); ++i)
        if (keep[i])
            result.push_back(std::move(ts[i]));
    return result;
}

std::vector<Token> FunctionMacro::replacement(Env& /*env*/) const {
    // Actual expansion with argument substitution is handled by the preprocessor core.
    return body_;
}

bool FunctionMacro::equal(const Macro& other) const {
    auto* p = dynamic_cast<const FunctionMacro*>(&other);
    if (!p)
        return false;
    if (num_params_min_ != p->num_params_min_)
        return false;
    if (num_params_max_ != p->num_params_max_)
        return false;
    // A GNU named variadic and a C99 '...' are different definitions even when
    // args_ coincides (F(__VA_ARGS__...) vs F(...)), as in clang.
    if (named_variadic_ != p->named_variadic_)
        return false;
    if (args_ != p->args_)
        return false;
    if (op_spacing_ != p->op_spacing_)
        return false;
    return token_lists_equal_ignoring_ws_amount(body_, p->body_);
}

std::string FunctionMacro::str() const {
    std::string s = "(";
    for (std::size_t i = 0; i < args_list_.size(); ++i) {
        if (i > 0)
            s += ",";
        s += args_list_[i];
    }
    if (named_variadic_)
        s += VA_SYM; // "args..." -- gcc/clang -dM print F(a,args...)
    s += ") ";
    for (const auto& t : body_)
        s += t.text;
    return s;
}
