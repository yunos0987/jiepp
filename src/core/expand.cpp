// expand.cpp — Prosser's algorithm: §expand (main expansion loop).
// Corresponds to cpp.algo.md (X3J11/86-196): §expand.
// §subst, §glue, §hsadd, §Support functions are in expand_subst.cpp.
// Conditional compilation control (#if/#elif/#else/#endif) is in expand_ctrl.cpp.

#include "expand_helpers.hpp"
#include "preprocessor.hpp"
#include "../loader/loader.hpp"
#include "../loader/lexer.hpp"
#include "../loader/directive_parser.hpp"
#include "preprocessor_internal.hpp"

#include "../macro/macro.hpp"
#include "../util/path.hpp"
#include "../util/stack_guard.hpp"
#include "../util/text.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

using namespace jiepp::expand_detail;

namespace {

// True if body starts with a run of one-or-more whitespace characters
// (the lexer already collapses embedded newlines to a single space in
// non-directive pragma bodies) immediately followed by '#'. Such a body
// came from a '{'/'(*{'/'/*{'/'//{' opener followed by whitespace or a
// newline and then '#': the lexer treated it as an ordinary pragma rather
// than a directive (see lexer_pragma.cpp), and PP28 flags it here.
bool has_whitespace_before_hash(const std::string& body) {
    std::size_t i = 0;
    while (i < body.size() &&
           (body[i] == ' ' || body[i] == '\t' || body[i] == '\f' || body[i] == '\v'))
        ++i;
    return (i > 0) && (i < body.size()) && (body[i] == '#');
}

void advance_lineno(LineNo delta, Env& env) {
    if (delta == 0)
        return;
    // item a: set_lineno() applies the 32-bit wrap (wrap_lineno(), see
    // lineno.hpp); set_top_lineno() must be given that *wrapped* value, not
    // env.get_lineno() + delta recomputed separately -- otherwise the Issue
    // location stack and env's own counter could disagree right after a
    // wrap.
    env.set_lineno(env.get_lineno() + delta);
    Issue::set_top_lineno(env.get_lineno());
}

// Like clang's CheckEndOfDirective() for {#else}/{#endif}: `lex_operand`
// itself raises PP29 for each unterminated literal in the operand (a side
// effect of lexing it), and this then raises PP49 (EXTRA_TOKENS_AT_END_OF_
// DIRECTIVE) if a non-whitespace token remains after that. Comments are
// whitespace (silent); a document comment `(*! *)` is a token and counts.
// Callers gate whether this is even called; an empty raw_arg needs no scan.
void check_end_of_directive(const char* name, const std::string& raw_arg) {
    if (raw_arg.empty())
        return;
    auto ts = ts_trim(jiepp::preprocessor_detail::lex_operand(raw_arg, /*remove_comments=*/true));
    if (!ts.empty())
        ISSUE(EXTRA_TOKENS_AT_END_OF_DIRECTIVE,
              std::string("{#") + name + " " +
                  Util::escape_line_breaks(Util::trim_view(raw_arg)) + "}");
}

// ── jiepp extension: directive dispatch (not in Prosser) ──────────

void dispatch_directive(const Token& t,
                        std::vector<CtrlState>& ctrl,
                        Env& env,
                        std::vector<Token>& ots) {
    // Decode without raising PP21 yet (the 2-arg overload): whether this
    // directive's escape is worth reporting depends on whether the
    // directive is active/reachable at all, which is only known below, and
    // a directive is decoded here at most once (UD2/UD3: previously each of
    // key/value decoding, and any earlier re-parse by the macro-argument
    // collector in this file, could each raise its own PP21).
    std::optional<std::string> invalid_escape;
    DirectiveLines lines;
    lines.body = t.line_map.get();
    auto [key, raw_arg] = parse_directive(t.text, invalid_escape, &lines);
    int kind = DirectiveToken::name_to_kind(key);
    // Task d1: the lexer diagnostics of the operand's re-lex (by the
    // handlers below) and PP21 go to the lines the characters are written
    // on, counted from this directive's line.
    jiepp::preprocessor_detail::RelexScope relex_scope(raw_arg, lines.arg.get());
    auto report_invalid_escape = [&] {
        Issue::LineGuard guard(
            wrap_lineno(Issue::lineno() + static_cast<LineNo>(lines.invalid_escape_line)));
        ISSUE(INVALID_ESCAPE_SEQUENCE, *invalid_escape);
    };

    // The message of {#error}/{#warning}/{#info}/{#severe}: the whole text
    // as written, except for a directive with no closing '}', whose text runs
    // to the end of the input and is not a message anyone meant (its first
    // line, at most 64 bytes, is quoted: Util::diag_excerpt()). raw_arg is
    // a structured binding, which clang before 16 cannot capture, so it is
    // captured through an init-capture.
    auto message_arg = [&t, &arg = raw_arg]() -> std::string {
        return t.unclosed_directive ? Util::diag_excerpt(arg) : arg;
    };

    bool active = ctrl_is_active(ctrl);

    if (kind == -1) {
        // B1: PP45 (UNKNOWN_DIRECTIVE, ERROR) / PP46 (INVALID_DIRECTIVE_NAME,
        // ERROR) are reported here, at dispatch time, instead of at lex time
        // (the former DirectiveToken::ready(), which no longer diagnoses
        // this). Dispatch time has the correct line number and correctly
        // suppresses the diagnostic for a directive inside an inactive
        // {#if 0} block, matching gcc (see classify_unknown_directive()).
        if (active) {
            if (invalid_escape)
                report_invalid_escape();
            // `key` is decoded, so a $n/$r escape in the source is a real
            // line break here; re-escape it so the UNKNOWN_DIRECTIVE/
            // INVALID_DIRECTIVE_NAME diagnostic stays on one line, like the
            // directive-operand diagnostics in directive_handlers.cpp.
            Issue::happen(classify_unknown_directive(key), Util::escape_line_breaks(key));
            // Like gcc/clang, an unrecognised but active directive's operand
            // is still scanned for PP29 (the error above is counted and
            // processing goes on).
            if (!raw_arg.empty())
                (void)jiepp::preprocessor_detail::lex_operand(raw_arg, true);
        }
        return;
    }

    // C2: {#ifdef}/{#ifndef} are evaluated directly (eval_ifdef below), like
    // clang's HandleIfdefDirective -- NAME is not macro-expanded and a
    // missing/non-identifier NAME is diagnosed without ever building a
    // "defined(...)" string and round-tripping it through eval_cond.
    // {#elifdef}/{#elifndef} (C23/C++23) are {#elif} with that condition.
    bool ifdef_form = false, ifndef_form = false;
    const char* ifdef_name = nullptr;
    if (kind & DirectiveToken::MASK_CTRLEX) {
        ifdef_form = true;
        const bool is_elif = (kind == DirectiveToken::ELIFDEF || kind == DirectiveToken::ELIFNDEF);
        ifndef_form = (kind == DirectiveToken::IFNDEF || kind == DirectiveToken::ELIFNDEF);
        ifdef_name = is_elif ? (ifndef_form ? "elifndef" : "elifdef")
                             : (ifndef_form ? "ifndef" : "ifdef");
        kind = is_elif ? DirectiveToken::ELIF : DirectiveToken::IF;
    }

    if (kind & DirectiveToken::MASK_CTRL) {
        switch (kind) {
        case DirectiveToken::IF:
            if (static_cast<int>(ctrl.size()) > env.get_max_if_nesting()) {
                ISSUE(MAX_IF_NESTING_EXCEEDED);
            }
            if (active) {
                if (invalid_escape)
                    report_invalid_escape();
                bool cond = ifdef_form ? eval_ifdef(raw_arg, ifndef_form, ifdef_name, env)
                                       : eval_cond(raw_arg, env);
                ctrl.push_back({cond ? std::optional<bool>(true) : std::nullopt, false,
                                Issue::lineno(), {}});
            } else {
                ctrl.push_back({false, false, Issue::lineno(), {}});
            }
            break;
        case DirectiveToken::ELIF:
            if (ctrl.size() <= 1) {
                // Edge case: an unmatched {#elif} already errors below, so
                // an invalid escape in its operand is not itself reported
                // -- the ctrl_parent_active() gate for that report is never
                // reached, since ELIF_ERROR returns first.
                ISSUE(ELIF_ERROR, "elif without matching if");
                return;
            }
            if (ctrl_parent_active(ctrl) && invalid_escape)
                report_invalid_escape();
            {
                auto& last = ctrl.back();
                if (last.seen_else) {
                    ISSUE(ELIF_ERROR, "elif after else");
                }
                if (last.condition.has_value()) {
                    // A true branch was already taken earlier in this
                    // if/elif chain: this {#elif}'s condition is never
                    // evaluated (eval_cond() below is skipped), but gcc/clang
                    // still scan its operand for a warning, so PP29 is
                    // reported here explicitly.
                    if (ctrl_parent_active(ctrl))
                        (void)jiepp::preprocessor_detail::lex_operand(raw_arg, true);
                }
                // item: assign condition individually here
                // (instead of replacing the whole CtrlState) so seen_else --
                // already checked above -- survives into any further
                // {#elif}/{#else} in this same group; a later {#else} still
                // needs it to report ELSE_ERROR ("else after else"), matching
                // gcc/clang's "#elif after #else"/"#else after #else" for
                // `#if 0 / #else / #elif 1 / #else / #endif` (the first
                // ELIF_ERROR above is counted and processing goes on).
                if (last.condition.has_value() && last.condition.value()) {
                    last.condition = false;
                } else if (!last.condition.has_value()) {
                    if (ctrl_parent_active(ctrl)) {
                        bool cond = ifdef_form
                                        ? eval_ifdef(raw_arg, ifndef_form, ifdef_name, env)
                                        : eval_cond(raw_arg, env);
                        last.condition = cond ? std::optional<bool>(true) : std::nullopt;
                    } else {
                        last.condition = false;
                    }
                }
            }
            break;
        case DirectiveToken::ELSE:
            if (ctrl.size() <= 1) {
                // Unlike {#elif} above: clang scans an unmatched {#else}'s
                // operand too (R3), the top level always counting as
                // "active" for this purpose, so PP21/PP29/PP49 are reported
                // here before the "else without matching if" error.
                if (invalid_escape)
                    report_invalid_escape();
                check_end_of_directive("else", raw_arg);
                ISSUE(ELSE_ERROR, "else without matching if");
                return;
            }
            {
                auto& last = ctrl.back();
                // R1 (clang): a {#else} is "reached" -- and so has its
                // operand scanned for PP21/PP29/PP49 -- when the group right
                // before it is active, or was itself taken; not when an
                // earlier, non-adjacent branch of this same chain was
                // already taken (gcc scans that case too; clang wins ties,
                // see the design doc). This is narrower than the old
                // ctrl_parent_active() gate this replaces.
                const bool reached = ctrl_parent_active(ctrl) &&
                                     (!last.condition.has_value() || *last.condition);
                if (reached && invalid_escape)
                    report_invalid_escape();
                if (reached)
                    check_end_of_directive("else", raw_arg);
                if (last.seen_else) {
                    ISSUE(ELSE_ERROR, "else after else");
                }
                last.seen_else = true;
                if (last.condition.has_value() && last.condition.value()) {
                    last.condition = false;
                } else if (!last.condition.has_value()) {
                    last.condition =
                        ctrl_parent_active(ctrl) ? std::optional<bool>(true) : false;
                }
            }
            break;
        case DirectiveToken::ENDIF:
            if (ctrl.size() <= 1) {
                // Unlike {#elif} above: clang scans an unmatched {#endif}'s
                // operand too (R3), matching the {#else} case above.
                if (invalid_escape)
                    report_invalid_escape();
                check_end_of_directive("endif", raw_arg);
                ISSUE(ENDIF_ERROR, "endif without matching if");
                return;
            }
            if (ctrl_parent_active(ctrl) && invalid_escape)
                report_invalid_escape();
            // Like gcc/clang (R2), a reached {#endif}'s operand is still
            // scanned for PP29/PP49, before the group it closes is popped.
            if (ctrl_parent_active(ctrl))
                check_end_of_directive("endif", raw_arg);
            ctrl.pop_back();
            break;
        default:
            break;
        }
        return;
    }

    if (!active)
        return;

    if (invalid_escape)
        report_invalid_escape();

    switch (kind) {
    case DirectiveToken::DEFINE: {
        // Echo under -dD only if a macro was actually defined: a {#define}
        // rejected with an error (PP33/PP36/...), counted or under
        // {#ignore}, defined nothing and must not appear in the -dD stream.
        // Default: echo the original text (already correctly encoded). Under
        // -nC the echo must not carry comments the definition dropped, so
        // print the stored definition the way -dM does (gcc/clang -dD
        // without -C print no comments either).
        std::string name;
        if (jiepp::preprocessor_detail::handle_define(raw_arg, env, &name) && env.is_dd_mode()) {
            ots.push_back(Token::create(Token::DIRECTIVE, env.get_remove_comments()
                ? jiepp::preprocessor_detail::define_directive_text(name, *env.lookup(name))
                : t.text));
        }
        break;
    }
    case DirectiveToken::UNDEF: {
        // Echo under -dD only if a macro was actually undefined (C1): a
        // rejected {#undef} (missing/non-identifier name) changed nothing
        // and must not appear in the -dD stream, matching {#define} above.
        // Under -nC, echo the decoded name re-encoded, not raw_arg's
        // original text, so a comment around the name does not appear.
        std::string name;
        if (jiepp::preprocessor_detail::handle_undef(raw_arg, env, &name) && env.is_dd_mode()) {
            ots.push_back(Token::create(Token::DIRECTIVE, env.get_remove_comments()
                ? "{#undef " + encode_directive_text(name) + "}"
                : t.text));
        }
        break;
    }
    case DirectiveToken::TOKENIZE:
        jiepp::preprocessor_detail::handle_tokenize(raw_arg, env, ots);
        break;
    case DirectiveToken::STRING:
        jiepp::preprocessor_detail::handle_stringize(raw_arg, env, ots, false);
        break;
    case DirectiveToken::WSTRING:
        jiepp::preprocessor_detail::handle_stringize(raw_arg, env, ots, true);
        break;
    case DirectiveToken::SETLINE: {
        // U1(a)/C1/C2: key == "" is the nameless marker form ({#:N}); a
        // named key ("line"/"set_line"/"set-line") is the gcc-style form.
        // An open group whose {#if} was read under the old file name keeps
        // that name for its PP24 (CtrlState::file; clang/gcc).
        std::string before = ctrl.size() > 1 ? Issue::filepath() : std::string();
        jiepp::preprocessor_detail::handle_setline(raw_arg, key, env, ots);
        if (ctrl.size() > 1 && Issue::filepath() != before) {
            for (std::size_t i = 1; i < ctrl.size(); ++i)
                if (ctrl[i].file.empty())
                    ctrl[i].file = before;
        }
        break;
    }
    case DirectiveToken::SYSPATH:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "syspath");
#else
        jiepp::preprocessor_detail::handle_syspath(raw_arg, env, ots);
#endif
        break;
    case DirectiveToken::INCLUDE:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "include");
#else
        jiepp::preprocessor_detail::handle_include(raw_arg, env, ots, false);
        ots.push_back(Token::line_pragma(
            env.get_lineno(), Issue::filepath(), env.is_standard_pragma_style()));
#endif
        break;
    case DirectiveToken::SINCLUDE:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "sinclude");
#else
        jiepp::preprocessor_detail::handle_include(raw_arg, env, ots, true);
        ots.push_back(Token::line_pragma(
            env.get_lineno(), Issue::filepath(), env.is_standard_pragma_style()));
#endif
        break;
    case DirectiveToken::ERROR:
        jiepp::preprocessor_detail::handle_message(message_arg(), env, Issue::Code::ERROR_MESSAGE);
        break;
    case DirectiveToken::WARNING:
        jiepp::preprocessor_detail::handle_message(message_arg(), env, Issue::Code::WARNING_MESSAGE);
        break;
    case DirectiveToken::INFO:
        jiepp::preprocessor_detail::handle_message(message_arg(), env, Issue::Code::INFO_MESSAGE);
        break;
    case DirectiveToken::SEVERE:
        jiepp::preprocessor_detail::handle_message(message_arg(), env, Issue::Code::SEVERE_MESSAGE);
        break;
    case DirectiveToken::IGNORE:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "ignore");
#else
        jiepp::preprocessor_detail::handle_ignore(raw_arg);
#endif
        break;
    case DirectiveToken::MAX_INCLUDE_DEPTH:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "max_include_depth");
#else
        jiepp::preprocessor_detail::handle_max_include_depth(raw_arg, env);
#endif
        break;
    case DirectiveToken::MAX_EXPANSION_DEPTH:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "max_expansion_depth");
#else
        jiepp::preprocessor_detail::handle_max_expansion_depth(raw_arg, env);
#endif
        break;
    case DirectiveToken::MAX_IF_NESTING:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "max_if_nesting");
#else
        jiepp::preprocessor_detail::handle_max_if_nesting(raw_arg, env);
#endif
        break;
    case DirectiveToken::MAX_BLANK_LINES:
#ifdef JIEPP_SANDBOX
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "max_blank_lines");
#else
        jiepp::preprocessor_detail::handle_max_blank_lines(raw_arg, env);
#endif
        break;
    case DirectiveToken::PP_OUTPUT_PRAGMA_STYLE:
        jiepp::preprocessor_detail::handle_pragma_style(raw_arg, env);
        break;
    case DirectiveToken::PRAGMA_ONCE: {
        // Under -dD a {#pragma pop_macro} that changed the definition is
        // echoed as the {#define}/{#undef} it amounts to, like those two
        // directives are echoed only when they change something. A restored
        // built-in macro has no {#define} form (as in -dM), so it is not
        // echoed. push_macro never changes anything and is not echoed.
        std::string name;
        if (jiepp::preprocessor_detail::handle_pragma(raw_arg, env, &name) && env.is_dd_mode()) {
            const Macro* m = env.lookup(name);
            std::string text = m ? jiepp::preprocessor_detail::define_directive_text(name, *m)
                                 : "{#undef " + encode_directive_text(name) + "}";
            if (!text.empty())
                ots.push_back(Token::create(Token::DIRECTIVE, std::move(text)));
        }
        break;
    }
    case DirectiveToken::NOP:
        break;
    default:
        break;
    }
}

// ── jiepp extension: pragma expansion (not in Prosser) ────────────

void expand_pragma_token(const Token& t, Env& env, std::vector<Token>& ots) {
    const auto& ptext = t.text;
    std::string body;
    bool is_annotated = (ptext.size() >= 5 && ptext.substr(0, 3) == "(*{" &&
                         ptext.substr(ptext.size() - 3) == "}*)");
    if (is_annotated) {
        body = ptext.substr(3, ptext.size() - 6);
    } else if (ptext.size() >= 2 && ptext.front() == '{' && ptext.back() == '}') {
        body = ptext.substr(1, ptext.size() - 2);
    } else {
        ots.push_back(t);
        return;
    }

    if (has_whitespace_before_hash(body)) {
        ISSUE(WHITESPACE_BEFORE_DIRECTIVE);
    }

    std::string expanded_body;
    int body_lines = 0;
    using jiepp::preprocessor_detail::OperandKind;
    // PP29 for an unterminated literal and PP20 for an unclosed comment in
    // the body: a pragma in a macro argument is expanded here once when the
    // argument is pre-expanded and again on every rescan of the substituted
    // text (one per use of the parameter). The rewritten text still holds
    // the same literal or comment, so the first pass reports it and marks
    // `out`; a later pass over that text (pragma_unterminated_reported) only
    // lexes it silently.
    bool found_unterminated = false;
    // The body's lexer diagnostics go to the lines its characters are
    // written on (task d1); a rewritten "(*{...}*)" text has no line map.
    jiepp::preprocessor_detail::RelexScope relex_scope(
        body, is_annotated ? nullptr : t.line_map.get());
    for (const auto& et : jiepp::preprocessor_detail::expand_operand_tokens(
             body, env, !t.pragma_unterminated_reported,
             t.relexed_pragma ? OperandKind::nested_pragma_body : OperandKind::pragma_body,
             &found_unterminated, !t.pragma_unterminated_reported)) {
        expanded_body += et.text;
        body_lines += et.num_of_lines;
    }
    Token out = t;
    // The text is rewritten below, so it is no longer the lexer's own text:
    // a rescan (macro argument) re-lexes it with every diagnostic reported
    // (except the PP29 and PP20 already reported above).
    out.relexed_pragma = false;
    out.line_map.reset();
    // Marked by what the rewritten text still holds, not inherited from t:
    // t's mark may only say that its own body was reported where it is
    // written (report_pragma_body_issues()), which says nothing about a
    // literal the expansion brought in.
    out.pragma_unterminated_reported = found_unterminated;
    // A newline printed inside the pragma text comes from a macro
    // replacement (the lexer already folded the raw newlines of the body),
    // so it is not a source line (see Token::output_only_lines).
    if (body_lines > 0) {
        out.num_of_lines = body_lines;
        out.mark_output_only();
    }
    if (env.is_standard_pragma_style()) {
        out.text = "{" + expanded_body + "}";
    } else {
        out.text = "(*{" + expanded_body + "}*)";
    }
    ots.push_back(std::move(out));
}

// SPEC §3.9: before the token `t` that meets the previous output token at a
// macro-expansion edge (Token::expansion_edge) is output, one space goes
// between them if the two would otherwise read as other tokens. The texts
// on both sides of the edge are a few tokens -- up to three output tokens
// before it, and t with up to two tokens after it in `work` -- up to the
// nearest whitespace, so a number split by the edge ("1" ".5", "1." "5")
// is seen. A token after it that is still to be expanded counts with its
// own text; its replacement is checked again when it is output. Out of line
// and never inlined so its locals do not enlarge expand()'s frame.
[[gnu::noinline]] void space_before_edge(std::vector<Token>& ots, const Token& t,
                                         const std::vector<Token>& work) {
    if (ots.empty() || t.type == Token::WS || t.text.empty())
        return;
    const Token& prev = ots.back();
    // A literal, comment or pragma on the left ends where it is closed or
    // takes in everything after it; a space changes neither.
    if ((prev.type & Token::MASK_WS) || prev.type == Token::STRING ||
        prev.type == Token::WSTRING || prev.type == Token::DOCUMENT ||
        prev.type == Token::PRAGMA || prev.type == Token::DIRECTIVE)
        return;
    constexpr std::size_t kTokens = 3;
    constexpr std::size_t kMaxText = 256;
    auto usable = [](const Token& u) {
        return !(u.type & Token::MASK_WS) && u.type != Token::DIRECTIVE &&
               u.type != Token::PRAGMA && u.text.size() <= kMaxText;
    };
    const std::string_view before_prev =
        (ots.size() >= 2 && usable(ots[ots.size() - 2])) ? std::string_view(ots[ots.size() - 2].text)
                                                         : std::string_view();
    const char right2 = t.text.size() > 1                                   ? t.text[1]
                        : (!work.empty() && usable(work.back()) && !work.back().text.empty())
                            ? work.back().text.front()
                            : '\0';
    if (!iec3_may_join(before_prev, prev.text, t.text.front(), right2))
        return;
    // Identifier and number characters on both sides always read as one
    // token, and one space always keeps them apart: no need to lex.
    // Likewise a decimal integer before '.' and a digit always reads as one
    // real number ("10" ".5").
    auto word_char = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    auto digits = [](const std::string& s) {
        return std::all_of(s.begin(), s.end(),
                           [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
    };
    bool needs = (word_char(prev.text.back()) && word_char(t.text.front())) ||
                 (t.text.front() == '.' && std::isdigit(static_cast<unsigned char>(right2)) &&
                  digits(prev.text));
    if (!needs) {
        std::size_t first = ots.size() - 1;
        while (first > 0 && ots.size() - first < kTokens && usable(ots[first - 1]))
            --first;
        std::string before;
        for (std::size_t i = first; i < ots.size(); ++i)
            before += ots[i].text;
        std::string after = t.text;
        for (std::size_t k = work.size(), n = 0; k > 0 && n < kTokens - 1 && usable(work[k - 1]);
             --k, ++n)
            after += work[k - 1].text;
        needs = iec3_needs_space(before, after);
    }
    if (needs) {
        // Not written between the tokens: stringizing an expansion that
        // holds it ({#string}, `@` of a relayed argument) does not count it
        // as a separator, as gcc/clang spell such tokens without a space.
        Token sp = Token::create(Token::WS, " ");
        sp.line_filler = true;
        ots.push_back(std::move(sp));
    }
}

// Task d1: the two reports below run while collecting a function macro's
// arguments, inside expand(); kept out of line so their locals do not
// enlarge expand()'s frame, which every level of a nested expansion pays
// (PP63 stack guard).

// PP21 for a directive token that is not run (a control or output
// directive in a macro argument), at the line of its first invalid escape,
// as dispatch_directive() reports it.
[[gnu::noinline]] void report_invalid_escape_at_its_line(const Token& t) {
    std::optional<std::string> invalid_escape;
    DirectiveLines lines;
    lines.body = t.line_map.get();
    (void)parse_directive(t.text, invalid_escape, &lines);
    if (!invalid_escape)
        return;
    Issue::LineGuard guard(
        wrap_lineno(Issue::lineno() + static_cast<LineNo>(lines.invalid_escape_line)));
    ISSUE(INVALID_ESCAPE_SEQUENCE, *invalid_escape);
}

// PP20/PP29 of a pragma body in a macro argument, once, at `line` (that
// of the pragma's '{') -- see report_pragma_body_issues().
[[gnu::noinline]] void report_argument_pragma_body(Token& pragma, Env& env, LineNo line) {
    Issue::LineGuard guard(wrap_lineno(line));
    jiepp::preprocessor_detail::report_pragma_body_issues(pragma, env);
}

} // namespace

// ── §expand — main expansion loop (cpp.algo.md) ──────────────────

namespace jiepp::expand_detail {

void raise_stack_exhausted(const Env& env) {
    const std::size_t kib = Util::stack_budget() >> 10;
    ISSUE(STACK_EXHAUSTED,
          "expansion depth " + std::to_string(env.expansion_depth()) +
          " with a " + std::to_string(kib) + " KiB stack; retry with --recursion-limit greater than " +
          std::to_string(kib / 8));
    // STACK_EXHAUSTED is SEVERE: happen() always throws for it
    // (the ignore list cannot stop it, see Issue::aborts()). This explicit throw is defense-in-depth so a
    // future change there cannot silently turn this back into a
    // stack overflow.
    throw Issue::Exception(Issue::Code::STACK_EXHAUSTED);
}

} // namespace jiepp::expand_detail

namespace {

struct ExpansionDepthGuard {
    Env& env;
    explicit ExpansionDepthGuard(Env& e) : env(e) {
        // Checked first, before the depth counter moves and before PP60, so
        // a throw here leaves expansion_depth() untouched, and {#ignore
        // PP60} cannot turn deep nesting into a crash by letting expansion
        // continue past the depth limit on a near-exhausted stack.
        if (Util::stack_nearly_exhausted())
            raise_stack_exhausted(env);
        env.inc_expansion_depth();
        if (env.expansion_depth() > env.get_max_expansion_depth()) {
            // U6: unless PP60 is ignored ({#ignore PP60}: ISSUE() returns and
            // expansion goes deeper), ISSUE() throws before this constructor
            // finishes, so this object never completes construction and its
            // destructor never runs -- without this catch, the increment
            // above would leak,
            // permanently inflating expansion_depth() for the rest of the
            // process (observable e.g. in a caller that catches the
            // exception and keeps using the same Env).
            try {
                ISSUE(MAX_EXPANSION_DEPTH_EXCEEDED);
            } catch (...) {
                env.dec_expansion_depth();
                throw;
            }
        }
    }
    ~ExpansionDepthGuard() { env.dec_expansion_depth(); }
    ExpansionDepthGuard(const ExpansionDepthGuard&) = delete;
    ExpansionDepthGuard& operator=(const ExpansionDepthGuard&) = delete;
};

// Token::src_line: the tokens of `ts` that have no source line of their own
// get `line`, the line of the macro name (or ')') they replace.
void inherit_src_line(std::vector<Token>& ts, std::uint32_t line) noexcept {
    for (auto& u : ts) {
        if (!u.has_src_line) {
            u.has_src_line = true;
            u.src_line = line;
        }
    }
}

// Token::src_line of a function-macro call's replacement: every token gets
// the line of the call's ')' token `rp` (none when `rp` has none).
void set_replacement_src_line(std::vector<Token>& ts, const Token& rp) noexcept {
    for (auto& u : ts) {
        u.has_src_line = rp.has_src_line;
        u.src_line = rp.src_line;
    }
}

// Token::src_line of a function-macro call's arguments, after they are
// collected: each token without a line of its own holds, in src_line, the
// number of uncounted lines read before it (the collection loop stores it).
// A call on one line (`lines` == 0) leaves them all without a line: the
// counter is at their line when they are expanded. Otherwise each token that
// is not on the ')' line gets its line, counted from `call_line` (the
// counter's line before the call's lines were applied).
[[gnu::noinline]] void set_argument_src_lines(std::vector<std::vector<Token>>& params,
                                              LineNo call_line, int lines) noexcept {
    if (lines == 0)
        return;
    for (auto& p : params) {
        for (auto& u : p) {
            if (u.has_src_line || u.src_line == static_cast<std::uint32_t>(lines))
                continue;
            u.has_src_line = true;
            u.src_line = static_cast<std::uint32_t>(
                wrap_lineno(call_line + static_cast<LineNo>(u.src_line)));
        }
    }
}

// subst() of a "()-less macro" (object macro). Kept out of expand() so its
// locals do not enlarge expand()'s frame, which is on the stack once per
// nesting level (unoptimized builds give every local its own slot). S-01: a
// user object macro's body is substituted by reference instead of being
// copied on every use. Safe: subst() of an object macro never calls
// expand(), and a superseded macro is retired, never destroyed (symtab.hpp
// lifetime invariant, F14).
std::vector<Token> subst_object_macro(ObjectMacro& om, const Token& name, Env& env) {
    static const std::unordered_map<std::string, std::pair<int, bool>> no_params;
    static const std::vector<std::vector<Token>> no_actuals;
    const Token::HideSet new_hs = name.hs.with(name.text);
    std::vector<Token> r;
    if (auto* um = dynamic_cast<UserDefinedObjectMacro*>(&om)) {
        r = subst(um->tokens(), um->va_opt_spans(), no_params, no_actuals, nullptr, new_hs, env);
    } else if (name.has_src_line) {
        // A built-in (__LINE__) written on another line than the one the
        // counter is at (an argument of a call spanning lines, a later line
        // of a directive operand): its own line, like gcc/clang (SPEC §12.1).
        Issue::LineGuard at_name(name.src_line);
        auto repl = om.replacement(env);
        r = subst(repl, {}, no_params, no_actuals, nullptr, new_hs, env);
    } else {
        auto repl = om.replacement(env);
        r = subst(repl, {}, no_params, no_actuals, nullptr, new_hs, env);
    }
    if (name.has_src_line)
        inherit_src_line(r, name.src_line);
    return r;
}

// The call of a built-in function macro (__error/__assert/__counter*/__nosplit/
// __xml*/__arg_*) on its collected, flattened, unexpanded arguments. Out of
// line and never inlined so its locals do not enlarge expand()'s frame (on the
// stack once per nesting level). No hide set is added: __nosplit returns its arguments'
// expansion, whose tokens keep the hide sets that expansion gave them; the
// others return no identifiers.
[[gnu::noinline]] std::vector<Token> invoke_builtin_call(const BuiltinFunctionMacro& bm,
                                                         std::vector<std::vector<Token>>& params,
                                                         const std::vector<ArgWs>& arg_ws,
                                                         Env& env) {
    std::vector<Token> replaced = bm.invoke(params, arg_ws, env);
    // See the function-macro case: a replacement never contributes source lines.
    ts_mark_output_only(replaced);
    return replaced;
}

// The __has_include(...) operator (SPEC 7.5): the branch of expand() for the
// keyword `kw`, already taken from `work`, while the transient 'defined'
// operator is active and not suspended -- in an {#if}/{#elif} condition
// (eval_cond_str()) and in the expression of __assert and __counter_set
// (eval_cond_value_tokens()), written there or made by a macro, like
// gcc/clang. A keyword not followed by '(' (whitespace may come between
// them) is an operand error
// reported through `defop` (PP52 "missing '('", the whole condition false,
// like __has_builtin and gcc/clang); in a sandbox build it is an ordinary
// identifier (false is returned). Returns false, leaving `work` as it was,
// for a call that the main loop can pass through itself; otherwise the call
// has been consumed and its result, or the text of a malformed call, written
// to `ots`. A malformed call is left as text so the evaluator reports it
// (PP52), as before: for a malformed header name or macro-expanded operand,
// the tokens read (the expanded ones, for a macro) are copied to `ots` after
// the keyword.
//
// The operand follows the path rules of {#include} (SPEC §7) and gcc/clang:
// - a terminated string literal (is_terminated_literal()) right after the
//   '(' is the path, decoded (PP21) whether or not a ')' follows it;
// - a '<' right after the '(' starts a header name up to the first '>'
//   character (read_header_name()), not macro-expanded;
// - an identifier that names a macro starts an operand that is
//   macro-expanded up to the matching ')' and must give a string literal or
//   '<' ... '>' tokens (expanded_path());
// - anything else is malformed.
// Only blanks may follow the path before the ')'. Comments are whitespace,
// so a __has_include written in a comment or a literal is never read.
//
// Linear time: a call whose operand is a string literal or a non-macro
// token reads a bounded number of tokens before deciding, and a malformed
// one is passed through, so the next token is read by the main loop. A
// header name consumes every token it reads, the call resolved or not, so
// no token is read by two header names; the same holds for the operand of a
// macro-expanded call once its ')' is found, and when the ')' is not there
// the search reads to the end of `work` once and consumes everything it read
// as the text of the malformed call. The HasIncludeTest *_TimingGuard tests
// (tests/core/test_has_include.cpp) check this.
// In a sandbox build the operator is a filesystem probe: its first use in a
// condition is PP62 (sandbox_has_include_reported()), and the call is left
// as text.
[[gnu::noinline]] bool expand_has_include(Token& kw, std::vector<Token>& work,
                                          std::vector<Token>& ots, Env& env,
                                          DefinedOperator& defop) {
    namespace pd = jiepp::preprocessor_detail;
    // work[n - 1] is the next unread token.
    auto skip_ws = [&work](std::size_t n) {
        while (n > 0 && (work[n - 1].type & Token::MASK_WS))
            --n;
        return n;
    };
    std::size_t n = skip_ws(work.size());
    if (n == 0 || work[n - 1].type != Token::LP) {
#ifdef JIEPP_SANDBOX
        (void)defop;
        return false;
#else
        // Like gcc/clang (and __has_builtin, SPEC 5.2): the operator needs
        // its '('. PP52, and the whole condition is false.
        fail_operator_operand(defop, ots, Issue::Code::INVALID_EXPRESSION,
                              "missing '(' after '__has_include'");
        return true;
#endif
    }
#ifdef JIEPP_SANDBOX
    (void)kw;
    (void)ots;
    (void)env;
    bool& reported = sandbox_has_include_reported();
    if (!reported) {
        reported = true;
        ISSUE(SANDBOX_RESTRICTED_DIRECTIVE, "__has_include");
    }
    return false;
#else
    n = skip_ws(n - 1);
    if (n == 0)
        return false;
    // Takes the next token from `work` the way the main loop does.
    auto take = [&]() {
        Token u = std::move(work.back());
        work.pop_back();
        env.charge_expansion_steps(1 + u.text.size() / 64);
        if (u.unterminated)
            pd::report_unterminated_literal(u);
        if (u.num_of_lines > 0 && !u.lineno_counted) {
            advance_lineno(u.num_of_lines, env);
            u.lineno_counted = true;
        }
        return u;
    };
    // Takes work[to] and the tokens above it (work.size() becomes `to`), in
    // order.
    auto take_head = [&](std::size_t to) {
        std::vector<Token> head;
        while (work.size() > to)
            head.push_back(take());
        return head;
    };
    auto resolve = [&](const std::string& path, bool angle) {
        const auto load = angle ? Loader::LoadType::SINCLUDE : Loader::LoadType::INCLUDE;
        const bool exists = !Loader::fullpath(path, load, env).empty();
        ots.push_back(Token::create(Token::ANY, exists ? "1" : "0"));
    };
    // The text of a malformed call that was consumed.
    auto pass = [&](std::vector<Token>& head, std::vector<Token>& rest) {
        ots.push_back(std::move(kw));
        for (auto& u : head)
            ots.push_back(std::move(u));
        for (auto& u : rest)
            ots.push_back(std::move(u));
    };
    // Whether blanks and ')' follow; if so, takes them.
    auto take_close = [&]() {
        const std::size_t m = skip_ws(work.size());
        if (m == 0 || work[m - 1].type != Token::RP)
            return false;
        take_head(m - 1);
        return true;
    };

    const Token& first = work[n - 1];
    if (first.type == Token::STRING || first.type == Token::WSTRING) {
        if (!pd::is_terminated_literal(first))
            return false;
        const std::string path = decode_path_literal(first.text);
        const std::size_t m = skip_ws(n - 1);
        if (m == 0 || work[m - 1].type != Token::RP)
            return false;
        take_head(m - 1);
        resolve(path, /*angle=*/false);
        return true;
    }
    if (first.type == Token::ANY && first.text == "<") {
        std::vector<Token> head = take_head(n - 1);
        std::string name;
        std::vector<Token> read;
        const bool closed = pd::read_header_name(work, name, read);
        for (auto& u : read) {
            env.charge_expansion_steps(1 + u.text.size() / 64);
            if (u.unterminated)
                pd::report_unterminated_literal(u);
            if (u.num_of_lines > 0 && !u.lineno_counted) {
                advance_lineno(u.num_of_lines, env);
                u.lineno_counted = true;
            }
        }
        if (closed && take_close()) {
            resolve(name, /*angle=*/true);
            return true;
        }
        pass(head, read);
        return true;
    }
    if (first.type != Token::ANY || first.hs.contains(first.text))
        return false;
    Macro* m = env.lookup(first.text);
    if (!m || dynamic_cast<DefinedOperator*>(m))
        return false;
    // The ')' that closes the call.
    std::size_t close = n - 1;
    for (int depth = 0;; --close) {
        if (close == 0) {
            // No ')' in the rest of the condition: the call is malformed
            // whatever follows (the evaluator reports PP52 for the text), so
            // the rest is consumed as its text, unexpanded, instead of being
            // searched again by every later __has_include (linear time).
            std::vector<Token> head = take_head(0);
            std::vector<Token> none;
            pass(head, none);
            return true;
        }
        const int ty = work[close - 1].type;
        if (ty == Token::RP && depth == 0)
            break;
        if (ty == Token::LP)
            ++depth;
        else if (ty == Token::RP)
            --depth;
    }
    // work[close - 1] is the ')'.
    std::vector<Token> head = take_head(n);
    std::vector<Token> operand;
    while (work.size() > close)
        operand.push_back(take());
    std::vector<Token> rp = take_head(close - 1);
    std::vector<Token> expanded;
    expand(operand, expanded, env);
    const pd::ExpandedPath p = pd::expanded_path(expanded);
    if (p.kind != pd::ExpandedPath::Kind::none && pd::skip_blanks(expanded, p.end) == expanded.size()) {
        const bool angle = p.kind == pd::ExpandedPath::Kind::angle;
        resolve(angle ? p.text : decode_path_literal(p.text), angle);
        return true;
    }
    for (auto& u : rp)
        expanded.push_back(std::move(u));
    pass(head, expanded);
    return true;
#endif
}

} // namespace

std::vector<Token>& expand(const std::vector<Token>& its, std::vector<Token>& ots, Env& env) {
    // Errors count in the Env, with no reset (preprocess() resets it).
    Issue::CountInto count_errors(env.error_count_sink());
    return jiepp::preprocessor_detail::expand_reversed(
        std::vector<Token>(its.rbegin(), its.rend()), ots, env);
}

// `work` is the input reversed (back() = next token to process) and is
// consumed as the work stack: pop_back/push_back are O(1), eliminating the
// O(N²) erase+insert pattern that previously shifted the entire vector on
// every macro expansion. Taking it from the caller lets a caller that has
// to copy its input anyway build it reversed (the file wrapper below), or
// one that owns its input reverse it in place (preprocess()), instead of
// expand() copying it once more.
std::vector<Token>& jiepp::preprocessor_detail::expand_reversed(std::vector<Token>&& work,
                                                                std::vector<Token>& ots,
                                                                Env& env) {
    ExpansionDepthGuard depth_guard(env);

    std::vector<CtrlState> ctrl = {{true, false, 0, {}}};

    while (!work.empty()) {
        Token t = std::move(work.back());
        work.pop_back();

        // Work budget (PP64): charged for every token taken off the work
        // stack, before the active/inactive check below, so skipped
        // {#if 0} groups, directive tokens and repeated {#include}s cost
        // steps too. See Param::charge_expansion_steps().
        env.charge_expansion_steps(1 + t.text.size() / 64);

        // PP29 only where the literal is processed (not in a skipped group,
        // like clang; gcc also warns there), before its own "$"+newline
        // continuations advance the counter, so its first line is reported.
        // Only source tokens still carry the mark: operands, macro bodies and
        // arguments were reported and cleared already.
        if (t.unterminated && ctrl_is_active(ctrl))
            jiepp::preprocessor_detail::report_unterminated_literal(t);

        if (t.num_of_lines > 0 && !t.lineno_counted) {
            advance_lineno(t.num_of_lines, env);
        }

        // A token of a skipped group outputs nothing: the macro-expansion
        // edge before it (SPEC §3.9) moves on to the next token, which is
        // what meets the output before it.
        if (t.expansion_edge && !work.empty() && t.type != Token::DIRECTIVE &&
            !ctrl_is_active(ctrl))
            work.back().expansion_edge = true;

        // ── jiepp extension: directive processing ──
        if (t.type == Token::DIRECTIVE) {
            // Likewise a directive, but only one that output nothing: the
            // output of {#token}, {#string}, ... is joined to the text
            // around the directive as written (SPEC §4.4).
            const std::size_t before = ots.size();
            dispatch_directive(t, ctrl, env, ots);
            if (t.expansion_edge && !work.empty() && ots.size() == before)
                work.back().expansion_edge = true;
            continue;
        }

        if (!ctrl_is_active(ctrl)) {
            if (t.num_of_lines > 0)
                ots.push_back(Token::newline(t.num_of_lines));
            continue;
        }

        // ── jiepp extension: pragma expansion ──
        if (t.type == Token::PRAGMA) {
            expand_pragma_token(t, env, ots);
            continue;
        }

        // ── jiepp extension: __has_builtin(NAME) operator ──
        // Recognised only while the transient 'defined' operator is active
        // and not suspended (same places as 'defined'), before the hide-set
        // check and the macro lookup so no {#define}/-D can replace it.
        // The size/first-character test keeps the common token cheap.
        if (t.type == Token::ANY && t.text.size() == 13 && t.text[0] == '_' &&
            t.text == "__has_builtin") {
            auto* hb_defop = dynamic_cast<DefinedOperator*>(env.lookup("defined"));
            if (hb_defop && !hb_defop->suspended) {
                expand_has_builtin(work, ots, env, *hb_defop);
                continue;
            }
        }

        // ── __has_include(...) operator (SPEC 7.5) ──
        // In the same places as __has_builtin, also before the hide-set
        // check and the macro lookup; without a '(' after it the keyword is
        // an operand error (PP52; an identifier in a sandbox build).
        if (t.type == Token::ANY && t.text.size() == 13 && t.text[0] == '_' &&
            t.text == "__has_include") {
            auto* hi_defop = dynamic_cast<DefinedOperator*>(env.lookup("defined"));
            if (hi_defop && !hi_defop->suspended && expand_has_include(t, work, ots, env, *hi_defop))
                continue;
        }

        // ── Prosser's algorithm (cpp.algo.md §expand) ──

        if (t.type == Token::ANY && !t.hs.contains(t.text)) {
            Macro* macro = env.lookup(t.text);
            if (macro) {

            // defined operator (jiepp extension). While suspended (a
            // built-in's message expanded inside a condition), the word is an
            // ordinary identifier and falls through to the output below.
            auto* defop = dynamic_cast<DefinedOperator*>(macro);
            if (defop && !defop->suspended) {
                while (!work.empty() && (work.back().type & Token::MASK_WS))
                    work.pop_back();

                bool has_paren = false;
                if (!work.empty() && work.back().type == Token::LP) {
                    has_paren = true;
                    work.pop_back();
                    while (!work.empty() && (work.back().type & Token::MASK_WS))
                        work.pop_back();
                }

                // C3: the operand must be an identifier, like clang. Only
                // the first such error within one #if/#elif condition is
                // reported (defop->operand_error, reset per condition by
                // DefinedScope); every later 'defined' in the same
                // condition just pushes "0" silently, since eval_cond()
                // discards the whole (already-erroring) condition anyway.
                std::string operand;
                if (!work.empty() && work.back().type == Token::ANY && iec3_is_identifier(work.back().text)) {
                    operand = std::move(work.back().text);
                    work.pop_back();
                } else {
                    if (!defop->operand_error) {
                        defop->operand_error = true;
                        defop->operand_error_code = Issue::Code::INVALID_DEFINED_OPERAND;
                        ISSUE(INVALID_DEFINED_OPERAND,
                              work.empty() ? "macro name missing"
                                           : "macro name must be an identifier: " +
                                                 Util::escape_line_breaks(work.back().text));
                    }
                    ots.push_back(Token::create(Token::ANY, "0"));
                    continue;
                }

                if (has_paren) {
                    while (!work.empty() && (work.back().type & Token::MASK_WS))
                        work.pop_back();
                    if (!work.empty() && work.back().type == Token::RP) {
                        work.pop_back();
                    } else {
                        if (!defop->operand_error) {
                            defop->operand_error = true;
                            defop->operand_error_code = Issue::Code::INVALID_EXPRESSION;
                            ISSUE(INVALID_EXPRESSION, "missing ')' after 'defined'");
                        }
                        ots.push_back(Token::create(Token::ANY, "0"));
                        continue;
                    }
                }

                ots.push_back(Token::create(Token::ANY,
                                            macro_name_is_defined(operand, env) ? "1" : "0"));
                continue;
            }

            // Case: T is a "()'d macro" → expand(subst(ts(T), fp(T), actuals, (HS∩HS')∪{T}, {}) • TS'')
            // Built-in function macros (__error, __assert, __counter*, __nosplit, __xml*,
            // __arg_*) share the call handling below (opening parenthesis, argument collection,
            // PP34 recovery, line accounting); only the final step differs:
            // invoke() on the unexpanded arguments instead of subst().
            auto* fm = dynamic_cast<FunctionMacro*>(macro);
            // is_function_macro() is true only for FunctionMacro and
            // BuiltinFunctionMacro, so an object macro pays one virtual call
            // here instead of a second dynamic_cast.
            auto* bm = (!fm && macro->is_function_macro())
                           ? static_cast<BuiltinFunctionMacro*>(macro) : nullptr;
            if (fm || bm) {
                const int pmin = fm ? fm->num_of_params_min() : bm->min_args();
                const int pmax = fm ? fm->num_of_params_max() : bm->max_args();
                // Find '(' after macro name, skipping whitespace
                std::vector<Token> pre_lp;
                bool found_lp = false;
                while (!work.empty()) {
                    if (work.back().type & Token::MASK_WS) {
                        env.charge_expansion_steps(1 + work.back().text.size() / 64);
                        pre_lp.push_back(std::move(work.back()));
                        work.pop_back();
                    } else if (work.back().type == Token::LP) {
                        env.charge_expansion_steps(1);
                        pre_lp.push_back(std::move(work.back()));
                        work.pop_back();
                        found_lp = true;
                        break;
                    } else {
                        break;
                    }
                }

                if (found_lp) {
                    // Collect parameters until matching ')'
                    // sum_num_of_lines: every newline consumed while scanning past the
                    // macro name and its argument list, for output line-count fidelity.
                    // sum_uncounted: the subset not already applied to env's line
                    // counter by an earlier (outer) pass over these same tokens, used
                    // to advance the counter exactly once per physical newline.
                    // sum_output_only: the subset that came from an earlier macro
                    // replacement (Token::output_only_lines), e.g. {#define H F(a$nb}
                    // then H): re-emitted as output-only lines, not source lines.
                    int sum_num_of_lines = 0;
                    int sum_uncounted = 0;
                    int sum_output_only = 0;
                    for (auto& s : pre_lp) {
                        sum_num_of_lines += s.num_of_lines;
                        if (!s.lineno_counted)
                            sum_uncounted += s.num_of_lines;
                        if (s.output_only_lines)
                            sum_output_only += s.num_of_lines;
                    }

                    std::vector<std::vector<Token>> params;
                    std::vector<Token> cur;
                    // `//` comments whose line was already counted when they were
                    // collected (see the edge-comment handling before ts_flatten below).
                    struct CountedLineComment { std::size_t param; std::size_t pos; };
                    std::vector<CountedLineComment> counted_line_comments;
                    int depth = 0;
                    bool found_rp = false;
                    Token rp_token;

                    // C2: where a "too many arguments" PP34 should be reported if the
                    // call turns out to have one, following clang -- the line of the
                    // first non-whitespace, non-comment token after the comma that
                    // ends the last allowed argument (param fm->num_of_params_max()),
                    // or after '(' itself for a 0-parameter macro; if every token up to
                    // the closing ')' is whitespace/comments, the line of that comma
                    // (or '(') instead. Both line markers are sum_uncounted snapshots
                    // (the same accounting advance_lineno() below uses), so they
                    // already exclude output-only lines the same way sum_uncounted
                    // does. Harmless to compute when the call does not turn out to
                    // have too many arguments.
                    const int excess_after_params = pmax;
                    bool excess_past_trigger = (excess_after_params == 0);
                    int excess_trigger_uncounted = sum_uncounted; // pre_lp's value, i.e. right after '('
                    int excess_token_uncounted = -1;

                    while (!work.empty()) {
                        Token pt = std::move(work.back());
                        work.pop_back();
                        // Work budget (PP64): macro arguments are tokens
                        // popped off the work stack too.
                        env.charge_expansion_steps(1 + pt.text.size() / 64);

                        // PP29 once, as the argument is read (the argument is
                        // expanded at most once per invocation regardless of
                        // how many times its parameter is used in the body --
                        // see expand_subst.cpp's ArgExpansionMemo -- or never,
                        // if the parameter is never substituted), at the
                        // literal's own line: the counter has not yet been
                        // advanced past the newlines collected so far.
                        if (pt.unterminated) {
                            Issue::with_lineno(wrap_lineno(env.get_lineno() + sum_uncounted), [&] {
                                jiepp::preprocessor_detail::report_unterminated_literal(pt);
                            });
                        }
                        // Task d1: likewise PP20/PP29 in a pragma's body, once,
                        // at the line of its '{' (plus the body's own lines),
                        // whether or not the parameter is used; the body's
                        // expansion then lexes it without reporting them.
                        if (pt.type == Token::PRAGMA && !pt.pragma_unterminated_reported)
                            report_argument_pragma_body(pt, env, env.get_lineno() + sum_uncounted);

                        const bool was_counted_comment =
                            pt.lineno_counted && pt.type == Token::C && pt.text.starts_with("//");
                        // Token::src_line: the uncounted lines before this
                        // token, made a line by set_argument_src_lines() below.
                        if (!pt.has_src_line)
                            pt.src_line = static_cast<std::uint32_t>(sum_uncounted);
                        sum_num_of_lines += pt.num_of_lines;
                        if (pt.output_only_lines)
                            sum_output_only += pt.num_of_lines;
                        if (!pt.lineno_counted) {
                            sum_uncounted += pt.num_of_lines;
                            pt.lineno_counted = true;
                        }

                        // C2: comments carry MASK_WS (see N2), so "non-whitespace,
                        // non-comment" is just "not MASK_WS". The top-level closing
                        // ')' is excluded here (handled by the fallback to
                        // excess_trigger_uncounted below); a nested ')'/']' (depth > 0)
                        // is an ordinary token.
                        if (!excess_past_trigger) {
                            if (depth == 0 && pt.type == Token::SEP &&
                                static_cast<int>(params.size()) + 1 == excess_after_params) {
                                excess_past_trigger = true;
                                excess_trigger_uncounted = sum_uncounted;
                            }
                        } else if (excess_token_uncounted < 0 && !(pt.type & Token::MASK_WS) &&
                                   !(depth == 0 && pt.type == Token::RP)) {
                            excess_token_uncounted = sum_uncounted;
                        }

                        // jiepp extension: a directive found while collecting a macro
                        // call's argument list is executed exactly once here, and
                        // dropped from the argument stream, instead of being captured
                        // as a raw token and re-executed once per occurrence of the
                        // parameter in the macro body (see subst()'s formal-parameter
                        // substitution, which expands the actual at most once per
                        // invocation -- see expand_subst.cpp's ArgExpansionMemo --
                        // and shares that one expansion's output tokens, including
                        // any this directive produced, across every occurrence).
                        if (pt.type == Token::DIRECTIVE) {
                            // Report any diagnostic from this directive at the
                            // physical line it is written on, like a directive
                            // outside an argument. env's counter has not been
                            // advanced past the argument tokens collected so far
                            // (advance_lineno(sum_uncounted) runs once after the
                            // whole list is collected), so add sum_uncounted
                            // here -- the same accounting as the PP29 / PP34
                            // reports in this loop. No directive that moves the
                            // counter runs here: {#line}/{#set_line}/{#include}
                            // are MASK_OUTPUT and rejected below.
                            Issue::LineGuard dir_line_guard(
                                wrap_lineno(env.get_lineno() + sum_uncounted));
                            // UD2: decode without raising PP21 yet (the 2-arg
                            // overload) -- dispatch_directive() below decodes
                            // this same text again and does raise it, so
                            // raising it here too would report it twice for
                            // the else-branch case. The two OPERATION_NOT_ALLOWED
                            // branches never reach dispatch_directive(), so
                            // they raise it themselves first, right here.
                            std::optional<std::string> dinvalid_escape;
                            auto [dkey, draw_arg] = parse_directive(pt.text, dinvalid_escape);
                            int dkind = DirectiveToken::name_to_kind(dkey);
                            if (dkind != -1 &&
                                (dkind & (DirectiveToken::MASK_CTRL | DirectiveToken::MASK_CTRLEX))) {
                                if (dinvalid_escape)
                                    report_invalid_escape_at_its_line(pt);
                                ISSUE(OPERATION_NOT_ALLOWED,
                                      "control directive inside macro argument");
                            } else if (dkind != -1 &&
                                       (dkind & DirectiveToken::MASK_OUTPUT)) {
                                // F3: a directive whose handler pushes tokens directly to
                                // `ots` cannot run here — its output would be emitted
                                // before the enclosing macro call's own expansion. Note:
                                // dkind == -1 (unrecognised directive name) must NOT take
                                // this branch: in two's-complement, -1 has every bit set,
                                // so it would spuriously match MASK_OUTPUT. It falls
                                // through to the `else` branch instead, which calls
                                // dispatch_directive() below — the sole place that now
                                // reports UNKNOWN_DIRECTIVE/INVALID_DIRECTIVE_NAME (B1) —
                                // so it is still diagnosed exactly once, correctly.
                                if (dinvalid_escape)
                                    report_invalid_escape_at_its_line(pt);
                                ISSUE(OPERATION_NOT_ALLOWED,
                                      "'" + dkey + "' inside macro argument: its output "
                                      "would be emitted before the enclosing macro call's "
                                      "expansion");
                            } else {
                                dispatch_directive(pt, ctrl, env, ots);
                            }
                            continue;
                        }

                        if (depth == 0 && pt.type == Token::RP) {
                            rp_token = std::move(pt);
                            params.push_back(std::move(cur));
                            found_rp = true;
                            break;
                        }

                        if (depth == 0 && pt.type == Token::SEP) {
                            params.push_back(std::move(cur));
                            cur.clear();
                            continue;
                        }

                        if (pt.type == Token::LP || pt.type == Token::LB) ++depth;
                        else if ((pt.type == Token::RP || pt.type == Token::RB) && depth > 0) --depth;

                        if (was_counted_comment)
                            counted_line_comments.push_back({params.size(), cur.size()});
                        cur.push_back(std::move(pt));
                    }

                    // task_slug argcount-error-output (D2): a call with the wrong
                    // argument count is not expanded (G1/gcc/clang). An unterminated
                    // call (no ')' before the end of the token stream) skips the
                    // count check entirely -- it is always an error on its own, and
                    // checking the count too would report PP34 twice for one call --
                    // and, unlike a terminated wrong-count call, outputs nothing at
                    // all, not even the macro name (clang; gcc differs and keeps the
                    // name, but the project follows clang where they disagree).
                    // An edge `//` comment of an argument is dropped by the
                    // flatten below, and with it the newline that ended it.
                    // When the comment was already line-counted as it was
                    // collected here, an enclosing call has kept it (see
                    // Token::flatten) and re-emits that newline itself;
                    // counting it again would print a stray line break after
                    // this inner call. A comment that comes straight from the
                    // source (not yet counted) still compensates the dropped
                    // line as before. Indexes `params`, so it must run while
                    // the arguments recorded in counted_line_comments are
                    // still there (see the zero-args check below).
                    auto drop_counted_edge_comments = [&] {
                        // The edges of an argument are found once, not once
                        // per comment in it (the comments are recorded in
                        // argument order).
                        std::size_t edges_of = std::string::npos;
                        std::size_t lead = 0;
                        std::size_t last = 0;
                        for (const auto& c : counted_line_comments) {
                            const auto& p = params[c.param];
                            if (c.param != edges_of) {
                                edges_of = c.param;
                                lead = 0;
                                while (lead < p.size() && (p[lead].type & Token::MASK_WS)) ++lead;
                                last = p.size();
                                while (last > lead && (p[last - 1].type & Token::MASK_WS)) --last;
                            }
                            if (c.pos < lead || c.pos >= last) {
                                sum_num_of_lines -= p[c.pos].num_of_lines;
                                if (p[c.pos].output_only_lines)
                                    sum_output_only -= p[c.pos].num_of_lines;
                            }
                        }
                        counted_line_comments.clear();
                    };

                    bool call_error = false;
                    bool unterminated_call = false;
                    if (!found_rp) {
                        ISSUE(ARGUMENT_COUNT_MISMATCH, t.text + ": missing closing parenthesis");
                        call_error = true;
                        unterminated_call = true;
                    } else {
                        // Zero-args check: M() with min_params == 0
                        if (params.size() == 1) {
                            bool empty = true;
                            for (auto& tok : params[0]) {
                                if (!(tok.type & Token::MASK_WS)) {
                                    empty = false;
                                    break;
                                }
                            }
                            if (empty && pmin == 0) {
                                // The whitespace-only argument goes away, and
                                // every comment in it is an edge comment. A
                                // call with zero arguments is never a count
                                // error here (pmin == 0), so this is the same
                                // compensation the non-error path does below.
                                drop_counted_edge_comments();
                                params.clear();
                            }
                        }

                        int n = static_cast<int>(params.size());
                        if (n < pmin || n > pmax) {
                            std::string msg =
                                t.text + ": expected " + std::to_string(pmin)
                                + (pmin == pmax ? "" : "-" + std::to_string(pmax))
                                + ", got " + std::to_string(n);
                            // C2: too many arguments reports at the excess-argument
                            // line derived above (clang); too few reports at the
                            // closing ')' line (gcc and clang agree there), i.e. the
                            // same line sum_uncounted resolves to once fully
                            // accumulated below -- same as advance_lineno()'s target.
                            if (n > pmax) {
                                int excess_uncounted = (excess_token_uncounted >= 0)
                                    ? excess_token_uncounted : excess_trigger_uncounted;
                                Issue::with_lineno(wrap_lineno(env.get_lineno() + excess_uncounted), [&] {
                                    ISSUE(ARGUMENT_COUNT_MISMATCH, msg);
                                });
                            } else {
                                Issue::with_lineno(wrap_lineno(env.get_lineno() + sum_uncounted), [&] {
                                    ISSUE(ARGUMENT_COUNT_MISMATCH, msg);
                                });
                            }
                            call_error = true;
                        }
                    }

                    // Advance the line counter to the closing ')' (or, on an
                    // unterminated call, to the end of the collected tokens) BEFORE
                    // subst(), so a __LINE__ reference inside the macro body reports
                    // the invocation's closing-paren line (clang behaviour for a
                    // function-macro call spanning multiple lines), not the line the
                    // macro name appeared on; one in an argument has its own line
                    // (set_argument_src_lines(), gcc/clang, SPEC §12.1). Also shared
                    // by the error path below, so line counting is identical whether
                    // or not the call errors.
                    set_argument_src_lines(params, env.get_lineno(), sum_uncounted);
                    advance_lineno(sum_uncounted, env);

                    std::vector<Token> replaced;
                    if (call_error) {
                        // PP34 recovery (G1-G3, gcc/clang): the call is not expanded.
                        // On a terminated call with the wrong argument count, the
                        // macro name is output as is -- pushed directly to `ots`
                        // (not rescanned via `work`, so it is NOT re-examined
                        // against whatever follows in this same scan: P(1,2)(5) ->
                        // P(5), not a second call attempt) with its own hide set,
                        // unpainted. When this expand() call is itself pre-expanding
                        // an argument, that argument's `ots` becomes the expanded
                        // argument text, so the name IS re-examined once the outer
                        // replacement using it is rescanned (K(P(1,2))(5) -> 5+1).
                        // An unterminated call outputs nothing at all (gcc differs
                        // and keeps the name; the project follows clang). Either way
                        // the argument list is dropped unexpanded: no diagnostics or
                        // __COUNTER__ increments come from inside it, and `replaced`
                        // stays empty so only the newline tail below is emitted.
                        if (!unterminated_call) {
                            if (t.expansion_edge)
                                space_before_edge(ots, t, work);
                            ots.push_back(std::move(t));
                        }
                    } else {
                        // Per-actual-argument leading/trailing whitespace/comment
                        // presence, from the raw (pre-flatten) argument tokens -- needed
                        // only for a variadic macro, whose select_arg() reproduces the
                        // call's spacing around the joining commas (C6, and R6 when the
                        // variable arguments are stringized); every other
                        // function-macro call pays nothing for it.
                        std::vector<jiepp::expand_detail::ArgWs> arg_ws;
                        if (fm ? fm->args().count(FunctionMacro::VA_SYM) != 0
                               : bm->max_args() == FunctionMacro::NUM_OF_MAX_ARGS) {
                            auto is_ws = [](const Token& tk) { return (tk.type & Token::MASK_WS) != 0; };
                            auto ends_nl = [](const Token& tk) {
                                return !tk.text.empty() &&
                                       (tk.text.back() == '\n' || tk.text.back() == '\r');
                            };
                            arg_ws.reserve(params.size());
                            for (const auto& p : params) {
                                std::size_t j = 0;
                                while (j < p.size() && is_ws(p[j])) ++j;
                                const bool lead = !p.empty() && is_ws(p.front());
                                const bool trail = !p.empty() && is_ws(p.back());
                                arg_ws.push_back({lead, trail,
                                                  j > 0 && j < p.size() && !ends_nl(p[j - 1]),
                                                  trail && !ends_nl(p.back())});
                            }
                        }

                        drop_counted_edge_comments();

                        for (auto& p : params)
                            p = ts_flatten(std::move(p));

                        if (bm) {
                            replaced = invoke_builtin_call(*bm, params, arg_ws, env);
                        } else {
                            Token::HideSet new_hs = Token::HideSet::intersect(t.hs, rp_token.hs).with(t.text);

                            // task_slug arg-expand-once (D2): a memo is allocated only when
                            // this macro has at least one parameter spelled >= 2 times in its
                            // body (fm->num_arg_slots() > 0); otherwise nullptr is passed and
                            // subst() takes its original per-occurrence expand() path for
                            // every parameter, with no allocation. fm must stay valid across
                            // this call (already required; see symtab.hpp F14).
                            std::optional<ArgExpansionMemo> arg_memo;
                            if (fm->num_arg_slots() > 0) {
                                // Filled in place (no aggregate temporary in this
                                // frame, which is on the stack once per nesting
                                // level). `stringized` stays empty until the first
                                // stringize (S-01).
                                arg_memo.emplace();
                                arg_memo->slots = &fm->arg_slots();
                                arg_memo->remaining = fm->arg_slot_uses();
                                arg_memo->expanded.resize(
                                    static_cast<std::size_t>(fm->num_arg_slots()));
                            }
                            replaced = subst(fm->body(), fm->va_opt_spans(), fm->args(), params,
                                             arg_ws.empty() ? nullptr : &arg_ws, new_hs, env,
                                             /*va_sep_ws=*/false,
                                             arg_memo ? &*arg_memo : nullptr);
                            // A macro replacement never contributes source lines: a newline
                            // in it is either a decoded $n in the body or a copy of an
                            // argument newline, whose source line the call newline token
                            // below already re-emits.
                            ts_mark_output_only(replaced);
                        }
                    }

                    // The replacement is at the line of this call's ')'
                    // (clang): the line of the ')' token when it has one (a
                    // call completed inside an argument or a multi-line
                    // directive operand), else the counter's line. A token
                    // that brought its own line from an argument loses it:
                    // a call it then forms with what follows the replacement
                    // is also at this ')' line.
                    set_replacement_src_line(replaced, rp_token);

                    // SPEC §3.9: the replacement meets what was before the
                    // macro name and what follows the ')'.
                    if (!replaced.empty())
                        replaced.front().expansion_edge = true;
                    if (!work.empty())
                        work.back().expansion_edge = true;

                    const int source_lines = sum_num_of_lines - sum_output_only;
                    if (sum_output_only > 0) {
                        Token nl = Token::newline(sum_output_only);
                        nl.mark_output_only();
                        // R2: this newline re-emits line count, not an actual
                        // separator between two tokens of the replacement -- it
                        // must not become a stringized space (group 11/C13).
                        nl.line_filler = true;
                        replaced.push_back(std::move(nl));
                    }
                    if (source_lines > 0) {
                        Token nl = Token::newline(source_lines);
                        // Already reflected in env's line counter above; prevent the
                        // main loop from advancing it a second time when this token is
                        // later popped.
                        nl.lineno_counted = true;
                        nl.line_filler = true;
                        replaced.push_back(std::move(nl));
                    }

                    // Push replacement in reverse for re-scanning
                    for (auto rit = replaced.rbegin(); rit != replaced.rend(); ++rit) {
                        work.push_back(std::move(*rit));
                    }
                    continue;
                }

                for (auto rit = pre_lp.rbegin(); rit != pre_lp.rend(); ++rit)
                    work.push_back(std::move(*rit));
            }
            // Case: T is a "()-less macro" → expand(subst(ts(T), {}, {}, HS∪{T}, {}) • TS')
            else if (auto* om = dynamic_cast<ObjectMacro*>(macro)) {
                auto repl = subst_object_macro(*om, t, env);
                // See the function-macro case above: never source lines.
                ts_mark_output_only(repl);
                // SPEC §3.9: as for a function macro.
                if (!repl.empty())
                    repl.front().expansion_edge = true;
                if (!work.empty())
                    work.back().expansion_edge = true;

                // Push replacement in reverse for re-scanning
                for (auto rit = repl.rbegin(); rit != repl.rend(); ++rit) {
                    work.push_back(std::move(*rit));
                }
                continue;
            }
            }
        }

        // Prosser's fallthrough: T_HS • expand(TS')
        // O2: `t` is a local by-value copy already popped off `work` above
        // (its home in `work` is dead), so moving it into `ots`
        // avoids a redundant Token copy (string + HideSet handle) for every
        // non-macro token passed through unchanged -- the majority of
        // tokens in most inputs.
        if (t.expansion_edge)
            space_before_edge(ots, t, work);
        ots.push_back(std::move(t));
    }

    // One PP24 per group still open at the end of the text, innermost first,
    // each at the line (and file name) of the {#if} that opened it (clang;
    // also after an {#elif}/{#else} of the group or a {#line}).
    for (std::size_t i = ctrl.size(); i-- > 1;) {
        Issue::LineGuard at_if(ctrl[i].line, ctrl[i].file.empty()
                                                 ? std::nullopt
                                                 : std::optional<std::string>(ctrl[i].file));
        ISSUE(UNTERMINATED_CONDITIONAL, "unclosed if");
    }

    return ots;
}

// ── expand — file inclusion wrapper ──────────────────────────

std::vector<Token>& expand(const std::string& filepath,
                           Loader::LoadType load_type,
                           std::vector<Token>& ots,
                           Env& env,
                           const std::optional<std::string>& shown_as,
                           bool main_input,
                           const Issue::IncludeOrigin& origin)
{
    // Errors count in the Env, with no reset (preprocess() resets it).
    Issue::CountInto count_errors(env.error_count_sink());
    // An empty path names no file, whatever directory it would be joined
    // onto: a plain, non-aborting error (gcc/clang "empty filename"; the
    // input goes on), unlike a path that is missing (PP11) or is a directory
    // (PP14), which stop the run.
    if (filepath.empty()) {
        ISSUE(INVALID_PATH, "empty filename");
        return ots;
    }
    bool found_directory = false;
    bool in_system_dir = false;
    std::string found_as;
    std::string fullpath = Loader::fullpath(filepath, load_type, env, &found_directory, &found_as,
                                            &in_system_dir);
    if (fullpath.empty()) {
        if (found_directory)
            ISSUE(INCLUDE_TARGET_IS_DIRECTORY, filepath);
        else
            ISSUE(FILE_NOT_FOUND, filepath);
        return ots;
    }

    // A system header is one found under an -isystem directory or included
    // from a system header, wherever it is found (gcc/clang; how the operand
    // is written does not matter). The main input never is one.
    const bool system = !main_input && (in_system_dir || env.current_file_is_system());

    // The file's name in line markers, __FILE__, diagnostics and the
    // dependency output is the path it was reached by (found_as), like
    // gcc/clang: the operand under the directory it was found in, which
    // opens the file from the working directory -- the operand alone
    // ('a.iec' next to the including file, or under a system path) does
    // not. A caller may name the file itself (shown_as: --disppath for
    // the main input); what the file includes is still based on found_as,
    // where the file really is.
    // Recorded before the {#pragma once} check, so an include that is
    // skipped still counts: a header first read from a system header is
    // listed by -MM when a later, skipped include of it is not from one
    // (clang; gcc lists a file only if its first include is not).
    // Recorded once per file and system-ness (FileContext::add_dependency),
    // so a repeated include costs one lookup; the main input always gets its
    // own entry (the CLI finds it by index, even if -include read it first).
    const std::string& disppath = shown_as ? *shown_as : found_as;
    if (env.records_dependencies() && (main_input || !env.has_dependency(fullpath, system)))
        env.add_dependency(fullpath, shown_as ? *shown_as : Util::dependency_path(found_as), system);

    // {#pragma once}: skip this file if it was already processed
    if (env.is_pragma_once_seen(fullpath)) return ots;

    if (env.num_of_files() >= env.get_max_include_depth()) {
        ISSUE(MAX_INCLUDE_DEPTH_EXCEEDED, filepath);
        return ots;
    }

    // item f: RAII-guarded, so an exception raised while processing this
    // file (or a file it includes) still pops both stacks correctly.
    // Declaration order matters: file_guard is constructed (pushed) first
    // and destructed (popped) last, matching the pre-RAII manual pairing.
    FileContext::FileScope file_guard(env, fullpath, /*from_disk=*/true, found_as, system);
    Issue::LineGuard line_guard(1, disppath);
    // The "In file included from" lines of a diagnostic in this file (SPEC
    // 16): only a file with an include point (an {#include}/{#sinclude} or
    // -include) gets one; a top-level file does not.
    Issue::IncludeScope include_scope(origin);

    ots.push_back(Token::line_pragma(0, disppath, env.is_standard_pragma_style()));
    ots.push_back(Token::newline());
    // The work stack is the one copy of the cached tokens this include
    // makes: built reversed, and with comments removed in place
    // (iec3_remove_comments()) under -nC (the cache keeps the tokens as
    // lexed, since comment removal can be switched between runs on one Env,
    // Param::set_remove_comments()), so a
    // header included again and again under -nC is not copied twice.
    std::vector<Token> work;
    {
        const auto cached = Loader::tokens(fullpath, env);
        work.assign(cached->rbegin(), cached->rend());
    }
    if (env.get_remove_comments())
        iec3_remove_comments(work);
    jiepp::preprocessor_detail::expand_reversed(std::move(work), ots, env);

    return ots;
}
