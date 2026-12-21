#include "preprocessor.hpp"
#include "preprocessor_internal.hpp"
#include "expand_helpers.hpp"

#include "../env/lineno.hpp"
#include "../env/param_constants.hpp"
#include "../loader/lexer.hpp"
#include "../loader/directive_parser.hpp"
#include "../macro/macro.hpp"
#include "../util/path.hpp"
#include "../util/text.hpp"
#include "../util/iec_61131-3.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

// The PP49 context of a directive: "{#name operand}" ("{#:operand}" for the
// nameless marker form of {#line}), as for {#undef} and {#pragma}.
std::string directive_context(const std::string& name, const std::string& raw_arg) {
    const std::string arg = Util::escape_line_breaks(Util::trim_view(raw_arg));
    return name.empty() ? "{#:" + arg + "}" : "{#" + name + " " + arg + "}";
}

using jiepp::preprocessor_detail::ExpandedPath;
using jiepp::preprocessor_detail::expanded_path;
using jiepp::preprocessor_detail::is_terminated_literal;
using jiepp::preprocessor_detail::lex_operand;
using jiepp::preprocessor_detail::read_header_name;
using jiepp::preprocessor_detail::skip_blanks;

// The path of an {#include}/{#sinclude}/{#syspath} operand (SPEC §7), read
// on its tokens as gcc/clang read an #include operand:
// - a terminated string literal written as the first token is the path,
//   not macro-expanded; it was left with its IEC 61131-3 escapes as written
//   (SPEC §2), so they are decoded here (decode_path_literal(), PP21);
// - a '<' written as the first token starts a header name, read by
//   read_header_name() up to the first '>' character, not macro-expanded
//   (its $ escapes were decoded with the rest of the operand);
// - otherwise the operand is macro-expanded and must start with a string
//   literal or with '<' ... '>' tokens (expanded_path()).
// Tokens after the path (macro-expanded, when the path was written
// directly) are PP49 and the directive still runs (gcc/clang
// -Wextra-tokens). Comments are whitespace, except inside a header name
// written directly. The operand is lexed with its comments kept whatever
// -nC says, so that header name keeps them. Returns nullopt for an operand
// that is not a path (the caller's PP47); `angle` is true for <...>.
struct IncludePath {
    std::string path;
    bool angle = false;
    // The line the path is written on (SPEC 16: the include point, like
    // clang's location of the file name token): the line of its first token
    // -- for a path made by a macro, that of the macro name, or of the ')' of
    // a function-macro call -- when that is a later line of a multi-line
    // directive (Token::src_line), else the directive's line.
    LineNo line = 0;
};

// The line of token `t` of an operand (see IncludePath::line).
LineNo operand_token_line(const Token& t) {
    return t.has_src_line ? static_cast<LineNo>(t.src_line) : Issue::lineno();
}

std::optional<IncludePath> read_include_operand(const std::string& raw_arg, const char* directive,
                                                Env& env) {
    // Work budget (PP64), as expand_operand_tokens() charges an operand.
    env.charge_expansion_steps(raw_arg.size());
    auto ts = lex_operand(raw_arg, /*remove_comments=*/false);
    // Every newline in an operand is a decoded escape (see
    // expand_operand_tokens()).
    ts_mark_output_only(ts);
    const std::size_t i = skip_blanks(ts, 0);
    IncludePath r;
    std::vector<Token> after; // the tokens after a path written directly
    std::vector<Token> expanded;
    std::size_t rest = 0;     // tokens of `expanded` from here on follow the path
    if (i < ts.size() && (ts[i].type == Token::STRING || ts[i].type == Token::WSTRING)) {
        if (!is_terminated_literal(ts[i]))
            return std::nullopt;
        r.line = operand_token_line(ts[i]);
        r.path = decode_path_literal(ts[i].text);
        after.assign(ts.begin() + static_cast<std::ptrdiff_t>(i) + 1, ts.end());
    } else if (i < ts.size() && ts[i].type == Token::ANY && ts[i].text == "<") {
        r.line = operand_token_line(ts[i]);
        std::vector<Token> work(ts.rbegin(), ts.rend() - static_cast<std::ptrdiff_t>(i) - 1);
        std::vector<Token> read;
        if (!read_header_name(work, r.path, read))
            return std::nullopt;
        r.angle = true;
        after.assign(work.rbegin(), work.rend());
    } else {
        expand(ts, expanded, env);
        ExpandedPath p = expanded_path(expanded);
        if (p.kind == ExpandedPath::Kind::none)
            return std::nullopt;
        r.angle = p.kind == ExpandedPath::Kind::angle;
        r.path = r.angle ? std::move(p.text) : decode_path_literal(p.text);
        r.line = operand_token_line(expanded[skip_blanks(expanded, 0)]);
        rest = p.end;
    }
    if (!after.empty())
        expand(after, expanded, env);
    if (skip_blanks(expanded, rest) < expanded.size())
        ISSUE(EXTRA_TOKENS_AT_END_OF_DIRECTIVE, directive_context(directive, raw_arg));
    return r;
}

// A '//' comment from a directive operand has no newline after it once it
// is spliced into the output ({#token}, a macro body), so it would comment
// out the rest of the output line ("{#token a // c} b;" gave "a // c b;").
// Rewrite it as a block comment, like gcc/clang -CC do for a '//' comment in
// a macro expansion: "//x" -> "/*x*/", "//!x" -> "/*!x*/". The text is kept
// as is, except that every "*/" inside x is written "*|", like gcc -CC
// (clang leaves it, so the block comment ends early there); this keeps the
// result a single comment. A "*" at the end of x is fine: "/*a **/" ends at
// the appended "*/". A '(* *)' closer inside x is harmless: the target is
// '/* */', so only "*/" can end it. A '//' comment that already ends with
// its newline (num_of_lines != 0, from a $n/$r escape) cannot swallow
// anything and is kept.
void line_comments_to_block_comments(std::vector<Token>& ts) {
    for (auto& t : ts) {
        if ((t.type != Token::C && t.type != Token::DOCUMENT) || t.num_of_lines != 0 ||
            t.text.compare(0, 2, "//") != 0)
            continue;
        std::string body = t.text.substr(2);
        for (std::size_t p = body.find("*/"); p != std::string::npos; p = body.find("*/", p + 2))
            body[p + 1] = '|';
        t.text = "/*" + body + "*/";
    }
}

// item a: the shared upper bound for both {#line}/{#set_line}/{#set-line}
// and the marker form {#:N} -- 2^32 - 1, matching gcc/clang's unsigned
// 32-bit line counter. A value above this is PP41 (clang; gcc instead
// warns and wraps -- jiepp follows clang where the two disagree, per the
// coordinator's rev2 decision).
constexpr LineNo kLineNoMax = 4294967295;

// C3, item a (rev2): the line number of a {#line} operand is one token of
// unsigned decimal digits (the lexer starts a number only at a digit, so a
// '+'/'-' sign is a token of its own) whose value is at most kLineNoMax.
// "5.0", "5_0" and "5abc" are not. Both the named form and the marker form
// share this range (0..4294967295); there is no form-specific bound.
std::optional<LineNo> lineno_token_value(const Token& t) {
    if (t.type != Token::ANY || t.text.empty())
        return std::nullopt;
    std::uint64_t v = 0;
    for (char ch : t.text) {
        if (ch < '0' || ch > '9')
            return std::nullopt;
        v = v * 10 + static_cast<std::uint64_t>(ch - '0');
        if (v > static_cast<std::uint64_t>(kLineNoMax))
            return std::nullopt; // above 4294967295 (C3, item a)
    }
    return static_cast<LineNo>(v);
}

// Resolve a {#syspath} operand relative to the directory of the file
// containing the directive (same rule as {#include}'s relative-path lookup
// in Loader::fullpath: an absolute operand, or a Windows '/x'/'C:x' operand
// that fs::path::operator/ treats as rooted, replaces the base outright).
// When no file is currently open (e.g. library/string input, stdin), falls
// back to the current working directory.
std::string resolve_syspath_base(const std::string& raw_syspath, Env& env) {
    const std::string& cur_file = env.current_file();
    fs::path base_dirpath = cur_file.empty() ? fs::current_path() : fs::path(cur_file).parent_path();
    fs::path candidate = base_dirpath / raw_syspath;
    return candidate.lexically_normal().generic_string();
}

// Number of tokens forming '...' at ts[i], or 0. The lexer emits every '.'
// as its own one-character Token::ANY, so '...' is three adjacent '.'
// tokens; ". . ." (whitespace between) is not an ellipsis, as in C/clang.
std::size_t ellipsis_at(const std::vector<Token>& ts, std::size_t i) {
    for (std::size_t k = i; k < i + 3; ++k) {
        if (k >= ts.size() || ts[k].type != Token::ANY || ts[k].text != ".")
            return 0;
    }
    return 3;
}

// PP35 context for redefining `existing` as `name`. is_builtin_macro() is
// defined in macro.hpp (shared with __has_builtin).
std::string redefinition_context(const std::string& name, const Macro* existing) {
    return is_builtin_macro(existing) ? name + ": redefining built-in macro" : name;
}

// Operators that have no symbol-table entry but are built-in for PP35 and
// __has_builtin: __has_builtin always, __has_include in a normal build (in a
// sandbox build the operator itself is restricted, PP62, so no warning).
bool is_builtin_operator_name(const std::string& name) {
#ifndef JIEPP_SANDBOX
    if (name == "__has_include")
        return true;
#endif
    return name == "__has_builtin";
}

bool is_va_opt_token(const Token& t) {
    return t.type == Token::ANY && t.text == FunctionMacro::VA_OPT;
}

// A problem clang notices while it reads a function-like macro's body, left
// to right: a malformed __VA_OPT__ (PP37) or a `@` not followed by a
// parameter (PP31). `at` is the body index of the token clang is reading
// when it notices it (body.size() at the end of the body), which decides
// which of the two is reported. `tokens` is how many __VA_OPT__ tokens of
// the body clang has read by then (the offending token included), which
// decides where the PP80 warnings of handle_define() go around the error.
struct BodyError {
    Issue::Code code;
    const char* what;
    std::size_t at;
    std::size_t tokens;
};

// The first malformed __VA_OPT__ in the body of function-like macro `m`, if
// any. Like clang, the body is checked left to right and the first problem
// wins: a __VA_OPT__ not followed by '(' (or ending the body), a __VA_OPT__
// inside the parentheses of another one, or a __VA_OPT__( without its ')'.
// A well-formed __VA_OPT__(...) is skipped as a whole, so a __VA_OPT__ inside
// it is always "nested". Reads the VaOptSpan table the macro already holds,
// so there is no second body scan.
std::optional<BodyError> malformed_va_opt(const FunctionMacro& m) {
    const auto& body = m.body();
    const auto& spans = m.va_opt_spans();
    std::size_t seen = 0; // __VA_OPT__ tokens up to and including body[i]
    for (std::size_t i = 0; i < spans.size();) {
        if (!is_va_opt_token(body[i])) {
            ++i;
            continue;
        }
        ++seen;
        const std::size_t lp = i + spans[i].next;
        if (lp >= body.size() || body[lp].type != Token::LP) {
            // The token after __VA_OPT__ is read before the problem is seen.
            const bool next_is_va_opt = lp < body.size() && is_va_opt_token(body[lp]);
            return BodyError{Issue::Code::INVALID_VA_OPT,
                             "__VA_OPT__ requires parenthesized argument",
                             std::min(lp, body.size()), seen + (next_is_va_opt ? 1 : 0)};
        }
        // The first __VA_OPT__ inside the parentheses is the one that is read.
        if (spans[i].nested > 0) {
            std::size_t at = lp + 1;
            while (at < body.size() && !is_va_opt_token(body[at]))
                ++at;
            return BodyError{Issue::Code::INVALID_VA_OPT, "nested __VA_OPT__ is not allowed", at,
                             seen + 1};
        }
        if (spans[i].close == 0)
            return BodyError{Issue::Code::INVALID_VA_OPT,
                             "__VA_OPT__ requires parenthesized argument", body.size(), seen};
        i += spans[i].close + 1;
    }
    return std::nullopt;
}

// The first `@` in the body of function-like macro `m` that is not followed
// by a parameter (__VA_ARGS__ and __VA_ARGC__ of a variadic macro included)
// or by __VA_OPT__, like clang's "'#' is not followed by a macro parameter".
// clang notices it at the token after the `@` (at the `@` itself when it
// ends the body). Comments between `@` and its operand are whitespace.
std::optional<BodyError> stray_stringize(const FunctionMacro& m) {
    const auto& body = m.body();
    std::size_t seen = 0; // __VA_OPT__ tokens before body[i]
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (is_va_opt_token(body[i]))
            ++seen;
        if (body[i].type != Token::STRINGIZE)
            continue;
        std::size_t j = i + 1;
        while (j < body.size() && (body[j].type & Token::MASK_WS))
            ++j;
        if (j < body.size() && body[j].type == Token::ANY &&
            (is_va_opt_token(body[j]) || m.args().count(body[j].text) != 0))
            continue;
        return BodyError{Issue::Code::INVALID_STRINGIZING, nullptr,
                         j < body.size() ? j : i, seen};
    }
    return std::nullopt;
}

} // namespace

namespace jiepp::preprocessor_detail {

// Returns true iff a macro was actually (re)defined. Every rejection path
// (ISSUE + early return: the ERROR is counted, or ignored) returns false,
// so the caller does not echo a directive that defined nothing (-dD).
bool handle_define(const std::string& raw_arg, Env& env, std::string* defined_name) {
    // Body comments follow the -nC policy like the rest of the input: kept
    // by default (gcc/clang -CC keep them in macro bodies too), whitespace
    // with -nC (gcc/clang without -C). Either way a comment is whitespace to
    // the checks below (Token::C has MASK_WS), so the definition is the same.
    auto ts = lex_operand(raw_arg, env.get_remove_comments());
    // The replacement list is expanded where the macro is used: a body
    // token has no source line of its own (Token::src_line).
    for (auto& t : ts)
        t.has_src_line = false;
    // Task d1: like clang, which lexes a macro body once at its definition,
    // the PP20/PP29 of a pragma body in the replacement list are reported
    // here, at the lines the body is written on, and not again at each
    // expansion. A -D value (handle_define() outside dispatch_directive(),
    // so no RelexScope) keeps reporting them at the expansion.
    const LineMap* operand_lines = nullptr;
    if (RelexScope::find(raw_arg, &operand_lines)) {
        for (auto& t : ts)
            if (t.type == Token::PRAGMA)
                report_pragma_body_issues(t, env);
    }
    ts = ts_ltrim(std::move(ts));

    // PP80 (__VA_OPT__ outside a variadic macro), one per __VA_OPT__ token,
    // placed around the other diagnostics of this directive as clang does:
    // it warns for every __VA_OPT__ it reads from the macro name on, up to the
    // end of the parameter list, and for the body of a non-variadic macro.
    // When it finds an error it reports it right after the token it was
    // reading, and then reads (and warns about) the rest of the line while
    // discarding it. The body of a variadic macro never warns here, unlike
    // clang, which also warns about a GNU named variadic (`args...`) and
    // about the rest of a rejected variadic body: those say "outside a
    // variadic macro" about a macro that is variadic.
    // ts[0, warned) is settled: warned about or deliberately skipped. The
    // context is the macro name (or the first token, when that is not a
    // valid name).
    std::size_t warned = 0;
    auto warn_until = [&](std::size_t end) {
        for (; warned < end && warned < ts.size(); ++warned)
            if (is_va_opt_token(ts[warned]))
                ISSUE(VA_OPT_OUTSIDE_VARIADIC_MACRO, ts[0].text);
    };
    auto warn_rest = [&]() { warn_until(ts.size()); };

    // C1: like gcc/clang, the macro name must be an identifier (comments
    // are whitespace, already stripped by ts_ltrim above). A missing name
    // and a non-identifier name are separate diagnoses so the message names
    // the actual operand in the latter case.
    if (ts.empty()) {
        ISSUE(INVALID_DEFINE_SYNTAX, "macro name missing");
        return false;
    }
    if (ts[0].type != Token::ANY || !iec3_is_identifier(ts[0].text)) {
        ISSUE(INVALID_DEFINE_SYNTAX,
              "macro name must be an identifier: " + Util::diag_clip(Util::escape_line_breaks(raw_arg)));
        warn_rest();
        return false;
    }

    std::string name = ts[0].text;
    if (name == "defined") {
        // Like gcc/clang: an error, the rest of the input is still processed
        // and nothing is defined. It is PP30, like any other name that cannot
        // be a macro name (a severe PP02 would stop the run).
        ISSUE(INVALID_DEFINE_SYNTAX, "defined cannot be used as a macro name");
        warn_rest();
        return false;
    }
    // A macro named __VA_OPT__ warns for its name token, variadic or not.
    warn_until(1);

    // Like gcc/clang ("ISO C99 requires whitespace after the macro name"),
    // NAME directly followed by a token other than '(' -- e.g.
    // {#define A.B 1}, {#define X-1 2}, {#define T#1s 1} -- is a warning.
    // The definition proceeds unchanged (NAME = A, body ".B 1"). A comment
    // (Token::C has MASK_WS) and a decoded $n/$l newline are whitespace; a
    // DOCUMENT comment (*! *) is a body token, so it warns. Checked before
    // the body's '@@' check, so {#define A@@B} gives PP38 then PP32, like
    // gcc/clang.
    if (ts.size() > 1 && !(ts[1].type & Token::MASK_WS) && ts[1].type != Token::LP)
        ISSUE(MISSING_WHITESPACE_AFTER_MACRO_NAME,
              Util::escape_line_breaks(Util::trim_view(raw_arg)));

    std::size_t i = 1;
    bool is_function = (i < ts.size() && ts[i].type == Token::LP);
    std::vector<std::string> param_names;
    // O(1) duplicate-parameter lookup (was an O(k^2) nested scan). The views
    // point into ts[i].text: `ts` is not modified until the parameter loop
    // is done, so they stay valid. Views into param_names would dangle when
    // the vector reallocates.
    std::unordered_set<std::string_view> seen_params;
    bool named_variadic = false;

    // Like gcc/clang: the first duplicate parameter is reported once and the
    // whole {#define} is abandoned -- the macro is not defined and any
    // existing definition of `name` is left untouched.
    // A regular parameter named __VA_ARGS__/__VA_ARGC__ collides with the
    // implicit names a trailing '...' introduces (FunctionMacro's args_ map
    // would silently let the variadic entry win), so it is a duplicate too.
    // A GNU named variadic `args...` introduces only __VA_ARGC__ (`args`
    // replaces __VA_ARGS__), so there __VA_ARGS__ is an ordinary name.
    // `n` tokens of '...' start at ts[i]. clang accepts such a macro as a
    // variadic one, so only the tokens up to the '...' warn (PP80) and the
    // body, which jiepp does not read, does not.
    auto variadic_name_clash = [&](bool named, std::size_t n) -> bool {
        const char* clash = nullptr;
        if (!named && seen_params.count(FunctionMacro::VA_ARGS))
            clash = FunctionMacro::VA_ARGS;
        else if (seen_params.count(FunctionMacro::VA_ARGC))
            clash = FunctionMacro::VA_ARGC;
        if (!clash)
            return false;
        warn_until(i + n);
        ISSUE(DUPLICATE_MACRO_PARAMETER, clash);
        warned = ts.size();
        return true;
    };

    if (is_function) {
        // Parameter list, following C17 6.10.3 / clang:
        //   '(' ')'  |  '(' '...' ')'  |  '(' id (',' id)* [',' '...' | '...'] ')'
        // where id is an identifier as the lexer tokenizes it
        // (iec3_is_identifier). The last id may be followed directly by
        // '...' (GNU named variadic, accepted by gcc/clang). Whitespace,
        // newlines and comments may appear between any two items. The first
        // error found left to right is reported once and the whole
        // {#define} is abandoned, like PP33/PP36:
        // nothing is defined, an existing definition is kept, and -dD does
        // not echo it.
        auto skip_ws = [&]() {
            while (i < ts.size() && (ts[i].type & Token::MASK_WS))
                ++i;
        };
        // ts[i] is the token the error is found at (i == ts.size() at the
        // end of the line); clang has read it, and warned about it, by then.
        auto list_error = [&](const std::string& what) {
            warn_until(i + 1);
            ISSUE(INVALID_DEFINE_SYNTAX,
                  what + " in macro parameter list: " + Util::diag_clip(Util::escape_line_breaks(raw_arg)));
            warn_rest();
        };
        // '...' not last (PP33), found at ts[i]; same order as list_error.
        auto placement_error = [&]() {
            warn_until(i + 1);
            ISSUE(INVALID_VARIADIC_PLACEMENT, Util::diag_clip(Util::escape_line_breaks(raw_arg)));
            warn_rest();
        };
        ++i; // '('
        skip_ws();
        if (i < ts.size() && ts[i].type == Token::RP) {
            ++i; // "()": no parameters
        } else {
            for (;;) {
                // Expect a parameter name or '...'.
                if (i >= ts.size()) {
                    list_error("missing ')'");
                    return false;
                }
                if (std::size_t n = ellipsis_at(ts, i)) {
                    if (variadic_name_clash(false, n))
                        return false;
                    param_names.push_back(FunctionMacro::VA_SYM);
                    i += n;
                    skip_ws();
                    if (i >= ts.size()) {
                        list_error("missing ')'");
                        return false;
                    }
                    if (ts[i].type != Token::RP) {
                        placement_error();
                        return false;
                    }
                    ++i; // ')'
                    break;
                }
                if (ts[i].type != Token::ANY || !iec3_is_identifier(ts[i].text)) {
                    list_error("expected parameter name or '...'");
                    return false;
                }
                if (!seen_params.insert(ts[i].text).second) {
                    warn_until(i + 1);
                    ISSUE(DUPLICATE_MACRO_PARAMETER, ts[i].text);
                    warn_rest();
                    return false;
                }
                param_names.push_back(ts[i].text);
                ++i;
                // Expect ',' or ')'.
                skip_ws();
                if (i >= ts.size()) {
                    list_error("missing ')'");
                    return false;
                }
                if (ts[i].type == Token::RP) {
                    ++i;
                    break;
                }
                if (ts[i].type != Token::SEP) {
                    if (std::size_t n = ellipsis_at(ts, i)) {
                        // GNU named variadic `args...` (gcc/clang): `args`
                        // takes the variable arguments instead of
                        // __VA_ARGS__. As after a plain '...', only ')' may
                        // follow.
                        if (variadic_name_clash(true, n))
                            return false;
                        named_variadic = true;
                        i += n;
                        skip_ws();
                        if (i >= ts.size()) {
                            list_error("missing ')'");
                            return false;
                        }
                        if (ts[i].type != Token::RP) {
                            placement_error();
                            return false;
                        }
                        ++i; // ')'
                        break;
                    }
                    list_error("expected ',' or ')'");
                    return false;
                }
                ++i; // ','
                skip_ws();
            }
        }
    }
    // The macro name and the parameter list are read; clang warns for a
    // __VA_OPT__ there whether or not the macro turns out to be variadic.
    warn_until(i);
    const bool variadic =
        named_variadic ||
        std::find(param_names.begin(), param_names.end(), FunctionMacro::VA_SYM) != param_names.end();

    // A comment that starts the body is kept (SPEC §2, like gcc/clang -CC);
    // with -nC it is whitespace already.
    while (i < ts.size() && ts[i].type == Token::WS)
        ++i;
    std::vector<Token> body(ts.begin() + i, ts.end());
    // An unclosed comment (PP20, reported by the lexer) runs to the end of
    // the body; kept, it would swallow the text after each use. It is
    // whitespace, as before comments at the ends of a body were kept.
    {
        std::size_t last = body.size();
        while (last > 0 && body[last - 1].type == Token::WS)
            --last;
        if (last > 0 && body[last - 1].type == Token::C) {
            // A closed block comment may carry the newline after it.
            std::string_view c = body[last - 1].text;
            while (!c.empty() && (c.back() == '\n' || c.back() == '\r'))
                c.remove_suffix(1);
            const bool closed =
                c.starts_with("//") ||
                (c.size() >= 4 && ((c.starts_with("(*") && c.ends_with("*)")) ||
                                   (c.starts_with("/*") && c.ends_with("*/"))));
            if (!closed)
                body.resize(last - 1);
        }
    }
    line_comments_to_block_comments(body);

    // C6/U1: '@@' (GLUE) at either end of the replacement list has nothing
    // to paste with, like gcc/clang ("'##' cannot appear at either end of
    // macro expansion"). Comments at either end of the body are whitespace
    // here. Returns true (after the report) when the definition is rejected
    // for it.
    auto glue_at_an_end = [&]() {
        std::size_t first = 0, last = body.size();
        while (first < last && (body[first].type & Token::MASK_WS))
            ++first;
        while (last > first && (body[last - 1].type & Token::MASK_WS))
            --last;
        if (first == last ||
            (body[first].type != Token::GLUE && body[last - 1].type != Token::GLUE))
            return false;
        // The whole line is read before this is noticed: the body of a
        // non-variadic macro has warned, that of a variadic one has not.
        if (variadic)
            warned = ts.size();
        else
            warn_rest();
        ISSUE(INVALID_TOKEN_PASTING,
              "'@@' cannot appear at either end of a macro expansion: " + Util::escape_line_breaks(raw_arg));
        return true;
    };

    // Returns false (nothing defined) for a definition rejected for its
    // body. Like the checks above this abandons the whole {#define}: an
    // existing definition of `name`, user or built-in, stays, and there is no
    // PP35. Like clang, the body of a function-like macro is read left to
    // right, and the first malformed __VA_OPT__ (PP37) or `@` not followed by
    // a parameter (PP31) is reported; '@@' at either end (PP32) is noticed
    // only once the whole body is read, so after them (clang 22: `F(x) @@ @y`
    // is '#' is not followed by a macro parameter, `F(...) @@ __VA_OPT__ x`
    // missing '(' following __VA_OPT__). Object-like macros have neither
    // check: there `@` is an ordinary token and __VA_OPT__ an identifier.
    // The PP80 warnings of the body come first, so before a PP37/PP31 (up to
    // the token clang is reading when it finds the problem, and the rest of
    // the line after it) and before a PP35.
    auto make_and_define = [&]() {
        if (is_function) {
            // body is still read by glue_at_an_end() below, so it is copied.
            auto nm = std::make_unique<FunctionMacro>(std::move(param_names), body, named_variadic);
            std::optional<BodyError> bad = malformed_va_opt(*nm);
            if (auto stray = stray_stringize(*nm); stray && (!bad || stray->at < bad->at))
                bad = stray;
            if (bad) {
                if (variadic) {
                    warned = ts.size();
                } else {
                    // ts index just past the bad->tokens-th __VA_OPT__ of the body.
                    std::size_t cut = i;
                    for (std::size_t seen = 0; seen < bad->tokens && cut < ts.size(); ++cut)
                        if (is_va_opt_token(ts[cut]))
                            ++seen;
                    warn_until(cut);
                }
                if (bad->code == Issue::Code::INVALID_STRINGIZING)
                    ISSUE(INVALID_STRINGIZING,
                          "'@' is not followed by a macro parameter: " + Util::escape_line_breaks(raw_arg));
                else
                    ISSUE(INVALID_VA_OPT, bad->what);
                warn_rest();
                return false;
            }
            if (glue_at_an_end())
                return false;
            if (!variadic)
                warn_rest();
            if (env.exist(name)) {
                Macro* existing = env.lookup(name);
                // An identical redefinition changes nothing (C17 6.10.3p2):
                // the existing definition stays, with the comments it was
                // written with (they count as whitespace in equal()).
                if (existing->equal(*nm))
                    return true;
                ISSUE(MACRO_REDEFINED, redefinition_context(name, existing));
            } else if (is_builtin_operator_name(name)) {
                ISSUE(MACRO_REDEFINED, name + ": redefining built-in macro");
            }
            env.define(name, std::move(nm));
        } else {
            if (glue_at_an_end())
                return false;
            auto nm = std::make_unique<UserDefinedObjectMacro>(std::move(body));
            warn_rest();
            if (env.exist(name)) {
                Macro* existing = env.lookup(name);
                // An identical redefinition changes nothing (C17 6.10.3p2):
                // the existing definition stays, with the comments it was
                // written with (they count as whitespace in equal()).
                if (existing->equal(*nm))
                    return true;
                ISSUE(MACRO_REDEFINED, redefinition_context(name, existing));
            } else if (is_builtin_operator_name(name)) {
                ISSUE(MACRO_REDEFINED, name + ": redefining built-in macro");
            }
            env.define(name, std::move(nm));
        }
        return true;
    };
    if (!make_and_define())
        return false;
    if (defined_name)
        *defined_name = name;
    return true;
}

// Returns true iff the {#undef} operand was accepted (a valid name, even
// if it was never defined); false if it was rejected (missing/non-identifier
// name) and nothing changed. See handle_define()'s matching comment: the
// caller uses this to decide whether to echo the directive under -dD.
bool handle_undef(const std::string& raw_arg, Env& env, std::string* undefined_name) {
    // C1: same name validation as {#define} (comments removed, as whitespace).
    auto ts = ts_trim(lex_operand(raw_arg, /*remove_comments=*/true));
    if (ts.empty()) {
        ISSUE(INVALID_DEFINE_SYNTAX, "macro name missing");
        return false;
    }
    if (ts[0].type != Token::ANY || !iec3_is_identifier(ts[0].text)) {
        ISSUE(INVALID_DEFINE_SYNTAX,
              "macro name must be an identifier: " + Util::escape_line_breaks(raw_arg));
        return false;
    }
    if (ts[0].text == "defined") {
        ISSUE(INVALID_DEFINE_SYNTAX, "defined cannot be used as a macro name");
        return false;
    }
    if (ts.size() > 1) {
        // Tokens after NAME (e.g. "{#undef A B}", "{#undef A(x)}"): like
        // gcc/clang ("extra tokens at end of #undef directive"), a warning,
        // and NAME alone is still undefined. Comments were removed above
        // (whitespace); a DOCUMENT comment (*! *) is a token and counts.
        ISSUE(EXTRA_TOKENS_AT_END_OF_DIRECTIVE,
              "{#undef " + Util::escape_line_breaks(Util::trim_view(raw_arg)) + "}");
    }
    // Undefining a built-in macro warns PP35, like clang ("undefining
    // builtin macro"). __has_include and __has_builtin have no symbol-table
    // entry and keep working after {#undef} (SPEC 5.2), but clang warns for
    // them too; in a sandbox build __has_include is restricted (PP62), so no
    // warning for it there.
    bool builtin = is_builtin_macro(env.lookup(ts[0].text)) ||
                   is_builtin_operator_name(ts[0].text);
    if (builtin)
        ISSUE(MACRO_REDEFINED, ts[0].text + ": undefining built-in macro");
    env.undef(ts[0].text);
    if (undefined_name)
        *undefined_name = ts[0].text;
    return true;
}

void handle_tokenize(const std::string& raw_arg, Env& env, std::vector<Token>& ots) {
    auto ts = lex_operand(raw_arg, env.get_remove_comments());
    // Operand newlines are decoded escapes, not source lines (see
    // expand_operand_tokens()).
    ts_mark_output_only(ts);
    line_comments_to_block_comments(ts);
    // The output is spliced into the text around the directive as written
    // (`Main{### __COUNTER__}` is `Main0`, `{### 1}F(x)` is `1x`, SPEC
    // §4.4): its first token is not a macro-expansion edge there, even when
    // it starts a replacement, and an empty whitespace token after it keeps
    // a replacement that follows from being checked against it. The edges
    // inside the operand are (SPEC §3.9).
    std::vector<Token> out;
    expand(ts, out, env);
    if (out.empty())
        return;
    out.front().expansion_edge = false;
    for (auto& t : out)
        ots.push_back(std::move(t));
    Token end = Token::create(Token::WS, "");
    end.line_filler = true;
    ots.push_back(std::move(end));
}

void handle_stringize(const std::string& raw_arg,
                      Env& env,
                      std::vector<Token>& ots,
                      bool wide) {
    // The stringizing whitespace rule (R1-R5, expand_subst.cpp's
    // stringize_text()) applies to the macro-expanded operand, same as the
    // `@` operator: expand first (expand_operand_tokens(), unchanged "expand
    // first" semantics incl. PP29 reporting), then build the text at the
    // token level instead of via expand_operand_text()'s plain concatenation.
    std::string raw_text =
        jiepp::expand_detail::stringize_text(expand_operand_tokens(raw_arg, env));
    if (wide) {
        ots.push_back(Token::create(Token::WSTRING, Util::encode_iec_string(raw_text, '"')));
    } else {
        ots.push_back(Token::create(Token::STRING, Util::encode_iec_string(raw_text, '\'')));
    }
}

void handle_setline(const std::string& raw_arg, const std::string& key, Env& env, std::vector<Token>& ots) {
    const bool is_marker_form = key.empty();
    // C4: a nameless, operand-less directive ({#}, {#:}, and their
    // whitespace-only variants) is gcc's "empty directive" -- a no-op, not
    // an error. A *named* form with an empty operand ({#line}, {#set_line})
    // still reaches the PP41 report below: there is no line number token.
    if (is_marker_form && raw_arg.empty())
        return;

    // Like gcc/clang, the whole operand is macro-expanded and then read on
    // its tokens (comments are whitespace): a line number token
    // (lineno_token_value()), then optionally a terminated string literal as
    // the file name ('<...>' or anything else is PP41). Tokens after that
    // are PP49 and the line is still set (gcc/clang -Wextra-tokens).
    const std::vector<Token> ts = expand_operand_tokens(raw_arg, env);
    std::size_t i = skip_blanks(ts, 0);
    const std::optional<LineNo> parsed = i < ts.size() ? lineno_token_value(ts[i]) : std::nullopt;
    if (parsed) {
        // Both forms accept 0..4294967295, enforced by lineno_token_value()
        // above (anything outside it is nullopt).
        const LineNo new_lineno = *parsed;
        // The file name is one literal token, so it may contain spaces.
        std::string new_fp;
        i = skip_blanks(ts, i + 1);
        bool ok = true;
        if (i < ts.size()) {
            ok = is_terminated_literal(ts[i]);
            if (ok) {
                new_fp = decode_path_literal(ts[i].text);
                i = skip_blanks(ts, i + 1);
            }
        }
        if (ok && i < ts.size())
            ISSUE(EXTRA_TOKENS_AT_END_OF_DIRECTIVE, directive_context(key, raw_arg));
        if (ok) {
            // C1/U1(a): a named form sets the line number of the *next*
            // physical line (gcc semantics) to new_lineno, by advancing
            // the running counter to one less than new_lineno; the nameless
            // marker form sets the counter to new_lineno, so the next line
            // is new_lineno + 1.
            // item a: the counter wraps mod 2^32 (wrap_lineno(), see
            // lineno.hpp), like gcc/clang, so a named `{#line 0}` is
            // valid: new_lineno - 1 = -1 wraps to 4294967295, and the
            // next physical line is 0.
            const LineNo effective_lineno = wrap_lineno(is_marker_form ? new_lineno : new_lineno - 1);
            env.set_lineno(effective_lineno);
            // The current file path is kept when the operand has no file
            // name. Sandbox: the file name is always ignored.
#ifdef JIEPP_SANDBOX
            const bool keep_filepath = true;
#else
            const bool keep_filepath = new_fp.empty();
#endif
            std::string fp = keep_filepath ? Issue::filepath() : new_fp;
            Issue::pop();
            Issue::push({effective_lineno, std::move(fp)});
            ots.push_back(Token::line_pragma(effective_lineno,
                                             keep_filepath ? std::nullopt : std::optional<std::string_view>(new_fp),
                                             env.is_standard_pragma_style()));
            return;
        }
    }
    // raw_arg is decoded, so re-escape it before it reaches the
    // diagnostic, so a $n/$r escape in the source does not split the
    // message onto multiple lines (same reasoning as {#define} above).
    ISSUE(INVALID_SETLINE_OPERAND, Util::escape_line_breaks(raw_arg));
}

void handle_syspath(const std::string& raw_arg, Env& env, std::vector<Token>& ots) {
    // Read like an {#include} operand (read_include_operand()).
    const std::optional<IncludePath> p = read_include_operand(raw_arg, "syspath", env);
    // A9: a NUL (decoded from $00) would end the path early in the C-string
    // filesystem calls, so it is an invalid path, like a malformed operand.
    if (p && p->path.find('\0') == std::string::npos) {
        const std::string& syspath = p->path;
        // The directory as a reached-by path names it: under the reached-by
        // directory of the file holding this directive (the same base the
        // lookup uses), not made absolute.
        env.add_syspath(resolve_syspath_base(syspath, env),
                        Util::reached_path(Util::reached_dir(env.current_reached_path()), syspath));
        ots.push_back(Token::pragma("syspath", Util::encode_syspath_path(syspath), env.is_standard_pragma_style()));
        return;
    }
    // raw_arg is decoded, so re-escape it before it reaches the
    // diagnostic, so a $n/$r escape in the source does not split the
    // message onto multiple lines (same reasoning as {#define} above).
    ISSUE(INVALID_PATH, Util::diag_clip(Util::escape_line_breaks(raw_arg)));
}

void handle_include(const std::string& raw_arg,
                    Env& env,
                    std::vector<Token>& ots,
                    bool syspath_only) {
    const std::optional<IncludePath> p =
        read_include_operand(raw_arg, syspath_only ? "sinclude" : "include", env);
    // A9: same NUL rule as {#syspath} above.
    if (p && p->path.find('\0') == std::string::npos) {
        const std::string& include_path = p->path;
        const bool syspath_only_path = p->angle;

        // PP66: count the executed directive (valid path, read by
        // read_include_operand() and past the NUL check above, about to
        // resolve and include; a {#pragma once} skip is counted too, since
        // the path is resolved either way), once, before any file system
        // work and before expand() includes the file.
        env.count_include();

        Loader::LoadType loadtype = (syspath_only || syspath_only_path) ? Loader::LoadType::SINCLUDE : Loader::LoadType::INCLUDE;
        // Included from this directive, at the line of the path (SPEC 16).
        expand(include_path, loadtype, ots, env, std::nullopt, /*main_input=*/false,
               Issue::IncludeOrigin{Issue::IncludeOrigin::Kind::directive, p->line});
        return;
    }
    // raw_arg is decoded, so re-escape it before it reaches the
    // diagnostic, so a $n/$r escape in the source does not split the
    // message onto multiple lines (same reasoning as {#define} above).
    ISSUE(INVALID_PATH, Util::diag_clip(Util::escape_line_breaks(raw_arg)));
}

void handle_message(const std::string& raw_arg, Env& env, Issue::Code code) {
    // Unlike the operand diagnostics above, this one is *not* re-escaped.
    // {#error}/{#warning}/{#info}/{#severe} print the user's message
    // verbatim. A newline typed directly in the directive has already been
    // folded into one space by the lexer (read_pragma_body()), like in any
    // multi-line directive; a $n/$r escape decodes to a real line break and
    // is printed as one. NewlineInStringAndMessageDirectives checks both.
    // A quote in the message text is not scanned for PP29, like clang's
    // #error/#warning (gcc does scan it).
    // (A directive with no closing '}' arrives here already cut to its first
    // line: dispatch_directive().)
    report_message(expand_operand_text(raw_arg, env, /*report_unterminated=*/false), code);
}

// The single place a message-passthrough diagnostic (PP90-PP93) is raised:
// {#error}/{#warning}/{#info}/{#severe} (handle_message() above) and the
// built-ins __error/__assert (builtin_function_macros.cpp) all report here.
// The message is passed on verbatim: in sandbox builds Issue::happen()
// strips control characters from the context and file path of every
// diagnostic, these included (Util::strip_control_chars(), SPEC 14).
void report_message(std::string msg, Issue::Code code) {
    Issue::happen(code, std::move(msg));
}

void handle_ignore(const std::string& raw_arg) {
    // Tokenize the operand (mirroring {#pragma_style}) so a trailing comment
    // is stripped rather than rejected as garbage, and require exactly one
    // non-whitespace token matching "PP" followed by exactly two digits
    // (e.g. PP41). Well-formed but unassigned/retired codes are accepted
    // silently by design (§10); only the format is validated here.
    auto ts = ts_trim(lex_operand(raw_arg, /*remove_comments=*/true));
    if (ts.size() == 1 && ts[0].type == Token::ANY) {
        const std::string& s = ts[0].text;
        if (s.size() == 4 && s[0] == 'P' && s[1] == 'P' &&
            std::isdigit(static_cast<unsigned char>(s[2])) &&
            std::isdigit(static_cast<unsigned char>(s[3]))) {
            unsigned int val = static_cast<unsigned int>((s[2] - '0') * 10 + (s[3] - '0'));
            Issue::add_ignoring(Issue::Code(val));
            return;
        }
    }
    // raw_arg is decoded, so re-escape it before it reaches the
    // diagnostic, so a $n/$r escape in the source does not split the
    // message onto multiple lines (same reasoning as {#define} above).
    ISSUE(INVALID_IGNORE_OPERAND, Util::escape_line_breaks(raw_arg));
}

namespace {

// The value of a {#max_*} operand (SPEC §11): one decimal integer, judged on
// the operand's tokens. Comments are whitespace. The integer is one token of
// decimal digits, optionally preceded, with nothing in between, by a '+' or
// '-' token (try_push_number() starts a number only at a digit); its value
// must fit an int. Anything else is nullopt: a trailing token ("2x" is one
// token, "2 3" two), a literal, "2.9", "16#10", "1_0", a sign apart from
// the digits ("- 3"), a document comment, a pragma, and a directive that the
// lexer read from the decoded text ("${#x$}"), which lex_operand() drops.
//
// This replaced a text scan (comments blanked out, then std::stoi()) that
// accepted and rejected the same operands without lexing them, so the lex
// here adds no diagnostic: the lexer's PP20/PP22 and lex_operand()'s PP23
// are ignored while it runs, and PP29 is not reported.
std::optional<int> limit_operand_value(const std::string& raw_arg) {
    std::vector<Token> ts;
    bool directive = false;
    {
        Issue::Ignoring quiet({Issue::Code::UNCLOSED_COMMENT, Issue::Code::INVALID_PRAGMA_SYNTAX,
                               Issue::Code::INVALID_PP_SYNTAX});
        ts = ts_trim(lex_operand(raw_arg, /*remove_comments=*/true,
                                 /*report_unterminated=*/false, /*report_nested_brace=*/true,
                                 /*found_unterminated=*/nullptr,
                                 /*report_unclosed_comment=*/true, &directive));
    }
    if (directive || ts.empty())
        return std::nullopt;
    bool negative = false;
    std::size_t i = 0;
    if (ts.size() == 2 && ts[0].type == Token::ANY && (ts[0].text == "+" || ts[0].text == "-")) {
        negative = ts[0].text == "-";
        i = 1;
    }
    if (ts.size() != i + 1 || ts[i].type != Token::ANY || ts[i].text.empty())
        return std::nullopt;
    // The digits of the one number token; its value, like std::stoi(), in
    // the range of int.
    const std::int64_t bound = negative ? -static_cast<std::int64_t>(INT_MIN) : INT_MAX;
    std::int64_t v = 0;
    for (char ch : ts[i].text) {
        if (ch < '0' || ch > '9')
            return std::nullopt;
        v = v * 10 + (ch - '0');
        if (v > bound)
            return std::nullopt;
    }
    return static_cast<int>(negative ? -v : v);
}

// Parse raw_arg as an integer and call setter.
// Validation (n <= 0, n > 2^24) is handled by the Env setter via ISSUE.
// Parse failure is reported here as INVALID_LIMIT_OPERAND.
void handle_limit_directive(const std::string& raw_arg, Env& env,
                            bool (Env::*setter)(int)) {
    const std::optional<int> n = limit_operand_value(raw_arg);
    if (!n) {
        // raw_arg is decoded, so re-escape it (see {#define} above).
        ISSUE(INVALID_LIMIT_OPERAND, Util::escape_line_breaks(raw_arg));
        return;
    }
    (env.*setter)(*n);
}

} // namespace

void handle_max_include_depth(const std::string& raw_arg, Env& env) {
    handle_limit_directive(raw_arg, env, &Env::set_max_include_depth);
}

void handle_max_expansion_depth(const std::string& raw_arg, Env& env) {
    handle_limit_directive(raw_arg, env, &Env::set_max_expansion_depth);
}

void handle_max_if_nesting(const std::string& raw_arg, Env& env) {
    handle_limit_directive(raw_arg, env, &Env::set_max_if_nesting);
}

void handle_max_blank_lines(const std::string& raw_arg, Env& env) {
    handle_limit_directive(raw_arg, env, &Env::set_max_blank_lines);
}

void handle_pragma_style(const std::string& raw_arg, Env& env) {
    // Tokenize the operand (mirroring the {#max_*} limit directives) so a
    // trailing comment is stripped rather than rejected as garbage, and
    // require exactly one non-whitespace token equal to VAL_PRAGMA_STANDARD
    // or VAL_PRAGMA_ANNOTATED.
    auto ts = ts_trim(lex_operand(raw_arg, /*remove_comments=*/true));
    if (ts.size() != 1 || ts[0].type != Token::ANY ||
        (ts[0].text != VAL_PRAGMA_STANDARD && ts[0].text != VAL_PRAGMA_ANNOTATED)) {
        // raw_arg is decoded, so re-escape it before it reaches the
        // diagnostic, so a $n/$r escape in the source does not split the
        // message onto multiple lines (same reasoning as {#define} above).
        ISSUE(INVALID_PRAGMA_STYLE_OPERAND, Util::escape_line_breaks(raw_arg));
        return;
    }
    env.set_pragma_style(ts[0].text);
}

namespace {

// The operand of {#pragma push_macro(...)} / {#pragma pop_macro(...)}, read
// from its tokens `ts` (ts[0] is the pragma name; blanks and comments are
// MASK_WS): '(' then one terminated '...' or "..." literal then ')'. On
// success stores the literal's text without its quotes in `name` (escapes
// as written, so a $ escape never forms an identifier) and whether tokens
// follow the ')' in `extra`. The lexer has already joined adjacent literals
// of the same quote (SPEC 2), so ('X' 'Y') names XY.
bool push_pop_macro_name(const std::vector<Token>& ts, std::string& name, bool& extra) {
    std::size_t i = 1;
    auto at_token = [&]() {
        while (i < ts.size() && (ts[i].type & Token::MASK_WS))
            ++i;
        return i < ts.size();
    };
    if (!at_token() || ts[i].type != Token::LP)
        return false;
    ++i;
    // lex_operand() has reported PP29 and cleared Token::unterminated, so
    // the literal's own text is what tells whether it is closed.
    if (!at_token() || !is_terminated_literal(ts[i]))
        return false;
    name = ts[i].text.substr(1, ts[i].text.size() - 2);
    ++i;
    if (!at_token() || ts[i].type != Token::RP)
        return false;
    ++i;
    extra = at_token();
    return true;
}

} // namespace

bool handle_pragma(const std::string& raw_arg, Env& env, std::string* restored_name) {
    // Recognised names: "once", "push_macro" and "pop_macro" (SPEC 3.8);
    // other pragma names are silently ignored.
    // Comments are whitespace; tokens after "once" are a warning and the
    // pragma still applies, like clang. A document comment is a token.
    // lex_operand() reports PP29 before the name check below, so an
    // unrecognised pragma name still gets it, e.g. {#pragma foo 'x}.
    auto ts = ts_trim(lex_operand(raw_arg, /*remove_comments=*/true));
    if (ts.empty() || ts[0].type != Token::ANY)
        return false;
    const std::string context =
        "{#pragma " + Util::escape_line_breaks(Util::trim_view(raw_arg)) + "}";
    if (ts[0].text == "once") {
        if (ts.size() > 1)
            ISSUE(EXTRA_TOKENS_AT_END_OF_DIRECTIVE, context);
        env.record_pragma_once(env.current_file(), env.current_file_from_disk());
        return false;
    }
    const bool push = ts[0].text == "push_macro";
    if (!push && ts[0].text != "pop_macro")
        return false;
    // Like gcc/clang: a malformed operand is an error and the pragma is
    // ignored; tokens after the ')' only warn (gcc), as for "once" above.
    std::string name;
    bool extra = false;
    if (!push_pop_macro_name(ts, name, extra)) {
        ISSUE(INVALID_PUSH_POP_MACRO, context);
        return false;
    }
    if (extra)
        ISSUE(EXTRA_TOKENS_AT_END_OF_DIRECTIVE, context);
    // A string that is not an identifier ('1', 'X Y', '') never names a
    // macro, so there is nothing to save or restore (gcc/clang are silent
    // too). 'defined' cannot be {#define}d or {#undef}ined (PP30), so it is
    // never saved or restored either.
    if (!iec3_is_identifier(name) || name == "defined")
        return false;
    if (push) {
        env.push_macro(name);
        return false;
    }
    // Restoring is silent (no PP35 for a built-in macro, no redefinition
    // warning). Report a change for -dD only if the definition differs.
    Macro* before = env.lookup(name);
    if (!env.pop_macro(name))
        return false;
    Macro* after = env.lookup(name);
    if (before == after || (before && after && before->equal(*after)))
        return false;
    if (restored_name)
        *restored_name = name;
    return true;
}

} // namespace jiepp::preprocessor_detail
