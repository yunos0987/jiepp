#include "preprocessor.hpp"
#include "../loader/directive_parser.hpp"
#include "line_compaction.hpp"
#include "preprocessor_internal.hpp"

#include "../loader/lexer.hpp"
#include "../loader/loader.hpp"
#include "../util/text.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

void preprocess(std::istream& input, std::ostream& output, Env& env) {
    // C4: start Issue's top-of-stack line at this call's own Env line, not
    // wherever a previous preprocess()/preprocess_text() call left it (see
    // Issue::set_top_lineno()). The CLI path never calls preprocess()
    // directly (it uses jiepp_command()'s own file-driven loc_stack_
    // pushes), so this only affects library callers of preprocess()/
    // preprocess_text().
    Issue::set_top_lineno(env.get_lineno());
    // One expansion-step budget (PP64) per call; a previous call's count,
    // including one that stopped at the limit, does not carry over.
    env.reset_expansion_steps();
    // Same for the executed-include count (PP66).
    env.reset_include_count();
    // Same for the input size (PP67). The stream is read through the
    // bounded reader; a read error is PP10 '<input>' (the stream has no
    // path; the location is the caller's current Issue location).
    env.reset_input_bytes();
    // Same for the error count (Env::error_count()): this call's ERRORs
    // only, counted into the Env until the call returns or throws.
    env.reset_error_count();
    Issue::CountInto count_errors(env.error_count_sink());
    const std::optional<std::string> text = Loader::read_stream(input, env, "<input>");
    // The stream starts on this call's own Env line, so lexer diagnostics
    // (PP20/22/23) use the same line base as set_top_lineno() above.
    const LineNo first_lineno = env.get_lineno();
    auto its = iec3_tokens_from_string(text ? *text : std::string(), env.get_remove_comments(),
                                       first_lineno);
    std::vector<Token> ots;
    // `its` is not used again: reversed in place, it is expand()'s work
    // stack itself, instead of a reversed copy next to it.
    std::reverse(its.begin(), its.end());
    jiepp::preprocessor_detail::expand_reversed(std::move(its), ots, env);
    // No leading line marker here (unlike the jiepp command line), so tell
    // the compaction which line the stream starts on.
    jiepp::compact_blank_lines(ots, env.get_max_blank_lines(),
                               jiepp::BlankLineMode::Markers, env.is_standard_pragma_style(),
                               first_lineno);
    for (auto& t : ots)
        output << t.text;
}

namespace jiepp::preprocessor_detail {

namespace {

// Runs fn at the current Issue location, moved down by `below` lines.
template <typename F>
void at_lines_below(std::size_t below, F&& fn) {
    if (below == 0) {
        fn();
        return;
    }
    Issue::LineGuard guard(wrap_lineno(Issue::lineno() + static_cast<LineNo>(below)));
    fn();
}

thread_local RelexScope* relex_scope_top = nullptr;

} // namespace

RelexScope::RelexScope(const std::string& text, const LineMap* map) noexcept
    : text_(&text), map_(map), prev_(relex_scope_top) {
    relex_scope_top = this;
}

RelexScope::~RelexScope() {
    relex_scope_top = prev_;
}

bool RelexScope::find(const std::string& text, const LineMap** map) noexcept {
    const RelexScope* s = relex_scope_top;
    if (!s || (s->text_ != &text && *s->text_ != text))
        return false;
    *map = s->map_;
    return true;
}

void report_unterminated_literal(Token& t) {
    if (!t.unterminated)
        return;
    t.unterminated = false;
    const std::size_t below = t.line_map ? t.line_map->line_of(0) : 0;
    t.line_map.reset();
    // Opening quote to the end of the literal's first line, and no more than
    // diag_clip() quotes: a "$"+newline continuation would otherwise put a
    // line break in the diagnostic, and a literal in a directive with no
    // closing '}' runs to the end of the input.
    at_lines_below(below, [&] {
        ISSUE(UNTERMINATED_STRING_LITERAL,
              Util::diag_clip(std::string_view(t.text).substr(0, t.text.find_first_of("\r\n"))));
    });
}

std::vector<Token> lex_operand(const std::string& text, bool remove_comments,
                               bool report_unterminated, bool report_nested_brace,
                               bool* found_unterminated, bool report_unclosed_comment,
                               bool* found_directive) {
    // U1: re-lexed text is not source text, so its diagnostics go to the
    // current Issue location (the directive/pragma being processed), moved
    // down to the line of the character when the text's lines are known.
    const LineMap* line_map = nullptr;
    (void)RelexScope::find(text, &line_map);
    auto ts = iec3_relex(text, remove_comments, report_nested_brace,
                         report_unclosed_comment, found_unterminated, line_map);
    // A directive is only what the source-file lexer reads as a raw "{#".
    // Re-lexed text (a $-decoded operand, a macro replacement list, a pragma
    // body, a -D value) never forms one: a "{#" found here came from "${#" /
    // "$7B#" decoding or, in a pragma body, was already reported by the
    // source lexer, so the directive is not run and not output. Drop it and
    // report PP23 with its text (the lexer's appended '}' of an unclosed
    // directive stays in the text; the source text cannot be rebuilt).
    std::erase_if(ts, [found_directive](const Token& t) {
        if (t.type != Token::DIRECTIVE)
            return false;
        if (found_directive)
            *found_directive = true;
        at_lines_below(t.line_map ? t.line_map->line_of(0) : 0, [&] {
            ISSUE(INVALID_PP_SYNTAX, t.text);
        });
        return true;
    });
    for (auto& t : ts) {
        if (t.unterminated && found_unterminated)
            *found_unterminated = true;
        if (report_unterminated)
            report_unterminated_literal(t);
        else
            t.unterminated = false;
        // Only a pragma's body is re-lexed again (its expansion).
        if (t.type != Token::PRAGMA)
            t.line_map.reset();
    }
    return ts;
}

void report_pragma_body_issues(Token& pragma, Env& env) {
    if (pragma.pragma_unterminated_reported || pragma.text.size() < 2 ||
        pragma.text.front() != '{' || pragma.text.back() != '}')
        return;
    const std::string body = pragma.text.substr(1, pragma.text.size() - 2);
    // Work budget (PP64) for the extra lex, like expand_operand_tokens().
    env.charge_expansion_steps(body.size());
    {
        RelexScope scope(body, pragma.line_map.get());
        // PP22/PP23 stay with the expansion (it reports them as before);
        // added to whatever {#ignore} already suppresses.
        std::set<Issue::Code> quiet = Issue::ignorings_;
        quiet.insert(Issue::Code::INVALID_PRAGMA_SYNTAX);
        quiet.insert(Issue::Code::INVALID_PP_SYNTAX);
        Issue::Ignoring guard(std::move(quiet));
        (void)lex_operand(body, env.get_remove_comments(), /*report_unterminated=*/true,
                          /*report_nested_brace=*/false);
    }
    pragma.pragma_unterminated_reported = true;
    pragma.line_map.reset();
}

bool is_terminated_literal(const Token& t) {
    return (t.type == Token::STRING || t.type == Token::WSTRING) && !t.text.empty() &&
           string_literal_end(t.text, 0) == t.text.size();
}

std::size_t skip_blanks(const std::vector<Token>& ts, std::size_t i) {
    while (i < ts.size() && (ts[i].type & Token::MASK_WS))
        ++i;
    return i;
}

bool read_header_name(std::vector<Token>& work, std::string& name, std::vector<Token>& read) {
    while (!work.empty()) {
        Token u = std::move(work.back());
        work.pop_back();
        const std::size_t gt = u.text.find('>');
        if (gt == std::string::npos) {
            name += u.text;
            read.push_back(std::move(u));
            continue;
        }
        name.append(u.text, 0, gt);
        if (gt + 1 < u.text.size()) {
            // The rest of a comment or literal that the '>' ends early. Its
            // newlines stay counted on the cut token, which keeps
            // num_of_lines.
            std::vector<Token> rest;
            {
                Issue::Ignoring quiet({Issue::Code::UNCLOSED_COMMENT,
                                       Issue::Code::INVALID_PRAGMA_SYNTAX,
                                       Issue::Code::INVALID_PP_SYNTAX});
                rest = lex_operand(u.text.substr(gt + 1), /*remove_comments=*/false,
                                   /*report_unterminated=*/false);
            }
            ts_mark_output_only(rest);
            for (auto it = rest.rbegin(); it != rest.rend(); ++it)
                work.push_back(std::move(*it));
            u.text.resize(gt + 1);
        }
        read.push_back(std::move(u));
        return true;
    }
    return false;
}

ExpandedPath expanded_path(const std::vector<Token>& ts) {
    ExpandedPath p;
    std::size_t i = skip_blanks(ts, 0);
    if (i >= ts.size())
        return p;
    if (is_terminated_literal(ts[i])) {
        p.kind = ExpandedPath::Kind::quoted;
        p.text = ts[i].text;
        p.end = i + 1;
        return p;
    }
    if (ts[i].type != Token::ANY || ts[i].text != "<")
        return p;
    std::string name;
    for (std::size_t j = i + 1; j < ts.size(); ++j) {
        if (ts[j].type == Token::ANY && ts[j].text == ">") {
            p.kind = ExpandedPath::Kind::angle;
            p.text = std::move(name);
            p.end = j + 1;
            return p;
        }
        if (!ts[j].is_edge_space())
            name += ts[j].type == Token::C ? std::string(" ") : ts[j].text;
    }
    return p;
}

std::vector<Token> expand_operand_tokens(const std::string& text, Env& env,
                                         bool report_unterminated, OperandKind kind,
                                         bool* found_unterminated,
                                         bool report_unclosed_comment) {
    // Work budget (PP64): one step per byte, charged BEFORE lexing, so an
    // operand (pragma body, {#if} condition, {#include} path, message, ...)
    // costs work in proportion to its size even if it expands to nothing.
    env.charge_expansion_steps(text.size());
    auto its = lex_operand(text, env.get_remove_comments(), report_unterminated,
                           kind != OperandKind::nested_pragma_body, found_unterminated,
                           report_unclosed_comment);
    // A2 / S-02: a pragma lexed from a pragma body is still the lexer's own
    // text here; every raw '{' in its body was met by this lex and reported
    // by it or by an enclosing pass (see read_pragma_body()), so its own
    // re-lex need not report them again.
    if (kind != OperandKind::operand) {
        for (auto& t : its)
            if (t.type == Token::PRAGMA)
                t.relexed_pragma = true;
    }
    // Every newline in an operand is a decoded $n/$l/$r/$0A/$0D escape: the
    // raw newlines of the directive are counted by the lexer separately
    // (the extra newline tokens of read_pragma_body()), so none is a source line.
    ts_mark_output_only(its);
    std::vector<Token> ots;
    expand(its, ots, env);
    return ots;
}

std::string expand_operand_text(const std::string& text, Env& env,
                                bool report_unterminated) {
    std::string r;
    for (const auto& t : expand_operand_tokens(text, env, report_unterminated))
        if (!t.is_edge_space())
            r += t.text;
    return r;
}

} // namespace jiepp::preprocessor_detail

std::string preprocess_text(const std::string& input, Env& env) {
    std::istringstream input_stream(input);
    std::ostringstream output_stream;
    preprocess(input_stream, output_stream, env);
    return output_stream.str();
}

Env setup(const std::vector<std::pair<std::string, std::string>>& predefine_macros,
          bool remove_comments) {
    // B1: this is the library's public entry point (see preprocessor.hpp),
    // and the predefine_macros loop below can itself raise a diagnostic
    // (MACRO_REDEFINED, via handle_define()) before preprocess()/preprocess_text()
    // is ever called. Seed Issue::loc_stack_'s bottom dummy entry here, unconditionally
    // and before anything else, so a caller that links jiepp_lib directly without
    // separately calling Issue::initialize() first does not crash on the first
    // diagnostic raised during or after setup(). A no-op when already seeded
    // (in particular, on the CLI path, where main() already called
    // Issue::initialize() before setup() ever runs).
    Issue::ensure_location_stack();
#ifndef JIEPP_VERSION_MAJOR
#define JIEPP_VERSION_MAJOR 0
#endif
#ifndef JIEPP_VERSION_MINOR
#define JIEPP_VERSION_MINOR 0
#endif
#ifndef JIEPP_VERSION_PATCH
#define JIEPP_VERSION_PATCH 0
#endif
#ifndef JIEPP_VERSION
#define JIEPP_VERSION "0.0.0"
#endif
    Env env;
    // Set before -D processing below (U5): -D's body follows the same
    // comment policy as {#define} (handle_define() reads it via
    // env.get_remove_comments()).
    env.set_remove_comments(remove_comments);

    env.define("__COUNTER__",           std::make_unique<CounterMacro>());
    env.define("__LINE__",              std::make_unique<LineMacro>());
    env.define("__FILE__",              std::make_unique<FileMacro>());
    env.define("__DATE__",              std::make_unique<DateMacro>());
    env.define("__TIME__",              std::make_unique<TimeMacro>());
    env.define("__TIMESTAMP__",         std::make_unique<TimeStampMacro>());
    env.define("__INCLUDE_LEVEL__",     std::make_unique<IncludeLevelMacro>());
    env.define("__BASE_FILE__",         std::make_unique<BaseFileMacro>());
    env.define("__FILE_NAME__",         std::make_unique<FileNameMacro>());
    // Built-in function-like macros (SPEC 12.9-12.11): ordinary symbol-table
    // entries like __COUNTER__, so {#ifdef} sees them and {#undef} removes
    // them (with a PP35 warning); -dM does not list them. The named-counter
    // values live in the Env (Param), not in these objects.
    env.define("__error",               std::make_unique<ErrorBuiltin>());
    env.define("__assert",              std::make_unique<AssertBuiltin>());
    env.define("__counter",             std::make_unique<CounterBuiltin>(CounterBuiltin::Kind::next));
    env.define("__counter_peek",        std::make_unique<CounterBuiltin>(CounterBuiltin::Kind::peek));
    env.define("__counter_set",         std::make_unique<CounterSetBuiltin>());
    env.define("__nosplit",             std::make_unique<NosplitBuiltin>());
    env.define("__xmlattr",             std::make_unique<XmlBuiltin>(XmlBuiltin::Kind::attr));
    env.define("__xmltext",             std::make_unique<XmlBuiltin>(XmlBuiltin::Kind::text));
    env.define("__arg_lhs",             std::make_unique<ArgSplitBuiltin>(ArgSplitBuiltin::Kind::lhs));
    env.define("__arg_rhs",             std::make_unique<ArgSplitBuiltin>(ArgSplitBuiltin::Kind::rhs));
    env.define("__arg_dir",             std::make_unique<ArgSplitBuiltin>(ArgSplitBuiltin::Kind::dir));
    // NOTE: "defined" is NOT installed permanently; DefinedScope
    // (expand_ctrl.cpp) installs it temporarily for each condition evaluation
    // ({#if}/{#elif} via eval_cond_str, __assert/__counter_set via
    // eval_cond_value_tokens).

    // Predefined IEC 61131-3 type range/mask macros (matching jiecc_config.py)
    static const std::vector<std::pair<std::string, std::string>> builtin_macros = {
#define JIEPP_BUILTIN_STR(name, val) {name, val},
#include "builtin_macros.def"
#undef JIEPP_BUILTIN_STR
    };
    for (auto& [k, v] : builtin_macros) {
        auto ts = iec3_tokens_from_string(v, false, 0);
        env.define(k, std::make_unique<UserDefinedObjectMacro>(std::move(ts)));
    }

    // Version macros derived from CMake PROJECT_VERSION
    {
        constexpr int full_ver = JIEPP_VERSION_MAJOR * 10000
                               + JIEPP_VERSION_MINOR * 100
                               + JIEPP_VERSION_PATCH;
        constexpr int ver      = JIEPP_VERSION_MAJOR * 100
                               + JIEPP_VERSION_MINOR;
        auto define_str = [&](const std::string& name, const std::string& val) {
            auto ts = iec3_tokens_from_string(val, false, 0);
            env.define(name, std::make_unique<UserDefinedObjectMacro>(std::move(ts)));
        };
        define_str("_JIEPP_FULL_VER", std::to_string(full_ver));
        define_str("_JIEPP_VER",      std::to_string(ver));
        define_str("_JIEPP_VERSION",  "'" JIEPP_VERSION "'");
    }

    // C4: -D NAME[=VALUE] is {k, v} split at its first '=' (v == "1" if
    // none, see define_macro_option()). Like gcc's cpp_define()/clang's
    // DefineBuiltinMacro(), process it as "{#define k v}" instead of
    // defining an object macro unconditionally: k may be a function-like
    // head such as "F(x)", is validated the same as any {#define} name, and
    // redefining an existing macro (including a builtin one already
    // installed above) with a different body is MACRO_REDEFINED (PP35).
    for (const auto& kv : predefine_macros)
        apply_define_option(kv, env);

    return env;
}

void apply_define_option(const std::pair<std::string, std::string>& name_value, Env& env) {
    // A rejected definition counts in the Env (Env::error_count()), so the
    // -D errors of setup() are there right after it; no reset, like expand().
    Issue::CountInto count_errors(env.error_count_sink());
    (void)jiepp::preprocessor_detail::handle_define(name_value.first + " " + name_value.second, env);
}

void apply_undef_option(const std::string& name, Env& env) {
    // -U NAME is {#undef NAME}: same name validation, 'defined' guard, and
    // extra-token warning (PP49, reported as "{#undef ...}", NAME alone is
    // undefined), like gcc/clang. Counted in the Env like a -D.
    Issue::CountInto count_errors(env.error_count_sink());
    (void)jiepp::preprocessor_detail::handle_undef(name, env);
}

// ---------------------------------------------------------------------------
// dump_macros
// ---------------------------------------------------------------------------

namespace jiepp::preprocessor_detail {

std::string define_directive_text(const std::string& name, const Macro& macro) {
    if (auto* om = dynamic_cast<const UserDefinedObjectMacro*>(&macro)) {
        std::string kv = encode_directive_text(name);
        std::string vv = encode_directive_text(om->str());
        return "{#define " + kv + " " + vv + "}";
    }
    if (auto* fm = dynamic_cast<const FunctionMacro*>(&macro)) {
        std::string kv = encode_directive_text(name);
        std::string vv = encode_directive_text(fm->str());
        return "{#define " + kv + vv + "}";
    }
    return "";
}

} // namespace jiepp::preprocessor_detail

void dump_macros(Env& env, std::ostream& output) {
    for (auto& [name, macro] : env.symbols()) {
        // Empty for a macro without a {#define} form (a built-in, the
        // transient 'defined' operator).
        std::string line = jiepp::preprocessor_detail::define_directive_text(name, *macro);
        if (!line.empty())
            output << line << "\n";
    }
}
