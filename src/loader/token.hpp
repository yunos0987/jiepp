#pragma once
#include "../env/lineno.hpp"
#include "hideset.hpp"

#include <string>
#include <string_view>
#include <vector>
#include <optional>
#include <algorithm>
#include <cstddef>
#include <utility>

// Where the source lines of a directive or pragma body break, for the
// diagnostics of its re-lex (task d1). The lexer folds the raw newlines of a
// body into spaces and drops a "$"+newline, so a body's text no longer
// shows its lines; this map keeps them. Positions are offsets into the text
// the map belongs to (a body: the text after its opening '{'). A
// diagnostic at offset `pos` is on line_of(pos) lines below the line the
// text is reported from (the current Issue location while the text is
// re-lexed). Diagnostic-only: never changes the output.
struct LineMap {
    // Lines before the text's first character: a token cut from a longer
    // re-lexed text starts that many lines below the longer text's start.
    std::size_t lines_before = 0;
    // Ascending: a new line starts at the character at each offset (a
    // folded newline's space, if any, is on the new line).
    std::vector<std::size_t> breaks;

    // Binary search, so a text with many lines and many diagnostics is not
    // quadratic.
    std::size_t line_of(std::size_t pos) const {
        return lines_before +
               static_cast<std::size_t>(std::upper_bound(breaks.begin(), breaks.end(), pos) -
                                        breaks.begin());
    }
};

// A shared, immutable LineMap behind a pointer-sized handle with a
// non-atomic reference count (like HideSet: tokens are not shared between
// threads). Pointer-sized rather than std::shared_ptr so Token grows by 8
// bytes, not 16: a Debug build keeps many Token temporaries in each frame
// of a nested expansion, and the nesting the PP63 stack guard allows
// depends on the frame sizes.
class LineMapRef {
public:
    LineMapRef() noexcept = default;
    explicit LineMapRef(LineMap m) : p_(new Node{std::move(m), 1}) {}
    LineMapRef(const LineMapRef& o) noexcept : p_(o.p_) {
        if (p_)
            ++p_->refs;
    }
    LineMapRef(LineMapRef&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    LineMapRef& operator=(LineMapRef o) noexcept {
        std::swap(p_, o.p_);
        return *this;
    }
    ~LineMapRef() { release(); }

    const LineMap* get() const noexcept { return p_ ? &p_->map : nullptr; }
    const LineMap* operator->() const noexcept { return &p_->map; }
    explicit operator bool() const noexcept { return p_ != nullptr; }
    void reset() noexcept {
        release();
        p_ = nullptr;
    }

private:
    struct Node {
        LineMap map;
        std::size_t refs;
    };
    void release() noexcept {
        if (p_ && --p_->refs == 0)
            delete p_;
    }
    Node* p_ = nullptr;
};

struct Token {
    static constexpr int MASK_WS    = 0b1000'0000;

#define JIEPP_TOKEN(name, val) static constexpr int name = val;
#include "token.def"
#undef JIEPP_TOKEN

    // Prosser hide set (task_slug hideset-linear): a value handle to an
    // immutable, structurally shared trie -- see hideset.hpp. Kept as an
    // alias so hsadd()/subst()'s `const Token::HideSet&` signatures stay
    // unchanged.
    using HideSet = ::HideSet;

    int         type   = ANY;
    // Layout: the one-bit flags below share the 8 bytes that start with
    // `type`, and num_of_lines and src_line share the 8 bytes after `text`,
    // so the fields besides `text` take 32 bytes (static_assert after the
    // struct). Token is copied and moved for every token of every macro
    // expansion: with a plain bool for each flag it was 72 bytes instead of
    // 64 (x64, 32-byte std::string), and bench/cases/reused_fmacro_params ran
    // about 15% slower.
    //
    // True only for a whitespace token that select_arg() inserted around a
    // joining comma of the variable arguments and that only the stringize
    // consumer keeps (a newline-only edge, R6), for the shared memoised
    // expansion of a multi-use variadic parameter (task_slug arg-expand-once,
    // expand_subst.cpp D3). Never leaves subst(): consumers either keep it
    // (stringize context) or skip it (plain use). Excluded from operator==
    // like the other bookkeeping flags.
    bool        va_sep : 1 = false;
    // True only for a PRAGMA token that the lexer produced while re-lexing
    // a pragma body (expand_operand_tokens() with a pragma OperandKind),
    // with its text exactly as lexed. The body of such a token is re-lexed
    // without reporting a raw '{' inside a nested pragma body (PP22): the
    // enclosing pass already reported that same character (task_slug
    // security-impl, A2 / S-02; see read_pragma_body()). Cleared wherever
    // the text is rewritten (expand_pragma_token(), glue_tokens()).
    // Excluded from operator== like the other bookkeeping flags.
    bool        relexed_pragma : 1 = false;
    // True for a DIRECTIVE token with no closing '}': the lexer ran it to the
    // end of the input (PP23) and added the '}'. Excluded from operator==
    // like the other bookkeeping flags.
    bool        unclosed_directive : 1 = false;
    // True for a PRAGMA token whose rewritten text (expand_pragma_token())
    // came from a pass that already reported PP29 for an unterminated literal
    // or PP20 for an unclosed comment in its body: a later rescan of that
    // text (macro argument used in the body) lexes the same literal or
    // comment again and must not report it again.
    // Cleared wherever the text is rewritten again (glue_tokens()).
    // Excluded from operator== like the other bookkeeping flags.
    bool        pragma_unterminated_reported : 1 = false;
    // True when the token's left neighbour in the output is not the token
    // written before it in the same text: the token starts a macro's
    // replacement, follows a macro invocation (and so whatever its
    // replacement ends with), starts or follows a substituted argument or
    // __VA_OPT__ content, or is the right operand of a failed paste. Before
    // such a token is output, expand() puts one space between it and the
    // previous token if the two would otherwise read as other tokens
    // (iec3_needs_space(), SPEC §3.9). Kept when the token is rescanned,
    // since its left side stays such a meeting point. Excluded from
    // operator== like the other bookkeeping flags.
    bool        expansion_edge : 1 = false;
    // The source line the token is written on, when that is not the line
    // the Env line counter is at when the token is expanded (src_line valid
    // only while has_src_line): a token of a function-macro call's argument
    // on another line than the call's ')' (expand()'s argument collection),
    // a token on a later line of a multi-line directive operand or pragma
    // body (the re-lex with a line map, iec3_relex()), and the replacement
    // of a macro whose name -- or, for a function macro, whose ')' -- has
    // one (a function macro's replacement takes its ')' line only). A
    // built-in object macro (__LINE__) expanded from such a name reports
    // that line (SPEC §12.1), like gcc/clang. Excluded from operator== like
    // the other bookkeeping fields.
    bool        has_src_line : 1 = false;
    // True once this token's num_of_lines has already been applied to Env's line
    // counter (see expand.cpp's function-macro argument collection). Bookkeeping
    // only: deliberately excluded from operator== so existing token-equality
    // callers (macro redefinition checks, tests) are unaffected.
    bool        lineno_counted : 1 = false;
    // True if this token's num_of_lines are printed but are not source
    // lines: the token is part of a macro replacement or of a re-lexed
    // directive operand / pragma body, so its newlines come from a decoded
    // $n/$l/$r/$0A/$0D escape (or, for a function-macro argument, were
    // already re-emitted as a separate newline token by the call; see
    // expand.cpp). Such newlines never advance the Env line counter (like C,
    // where a macro expansion never changes __LINE__) and are not counted
    // as source lines by compact_blank_lines(). Excluded from operator==
    // like lineno_counted, so macro redefinition checks are unaffected.
    bool        output_only_lines : 1 = false;
    // True for a STRING/WSTRING token whose literal the lexer ended at a
    // newline or at the end of the input, not at its closing quote.
    // push_string_token() never merges the next literal into such a token
    // (it has no closing quote to drop). Excluded from operator== like
    // lineno_counted. core reports it as PP29 and clears the mark.
    bool        unterminated : 1 = false;
    // True for a newline token re-emitted after a function-macro replacement
    // for line-count fidelity (see expand.cpp's function-macro argument
    // collection), and for the space expand() puts at a macro-expansion
    // edge (expansion_edge): neither is whitespace that ever separated two
    // tokens of the replacement, so stringizing (R2) skips it as a separator
    // candidate. Excluded from operator== like lineno_counted.
    bool        line_filler : 1 = false;
    // True for the result of a token paste whose text glue_tokens() found to
    // be identifier characters only. Read only by the next paste onto this
    // token, which then does not scan the text again (a chain of n pastes
    // would otherwise scan n^2 / 2 characters). Never a claim about a token
    // it is not set on. It is set again at every paste, so a result that is
    // not identifier characters only (`ab` pasted with `#` gives `ab#`) clears
    // it. Excluded from operator== like the other bookkeeping flags.
    bool        pasted_ident : 1 = false;
    std::string text;
    int         num_of_lines = 0; // number of newlines this token contributes
    // The line of has_src_line.
    std::uint32_t src_line = 0;
    HideSet     hs;          // hide-set (persistent trie handle, O(1) copy)
    // The source lines of a DIRECTIVE/PRAGMA token's body (LineMap), or of
    // the start of an unterminated literal or a dropped directive lexed
    // from a multi-line text; null when the text is on one line (most
    // tokens). Set by the lexer; read when the text is re-lexed
    // (preprocessor_detail::RelexScope) or the literal reported. Dropped
    // wherever the text is rewritten (expand_pragma_token(), glue_tokens())
    // and once a pragma body's PP20/PP29 are reported
    // (report_pragma_body_issues()). Excluded from operator== like the
    // other bookkeeping fields.
    LineMapRef  line_map;

    // Factories
    static Token create(int type, std::string text, int num_of_lines = 0);
    static Token newline(int num_of_lines = 1);
    static Token pragma(std::string_view key,
                        std::optional<std::string_view> value = std::nullopt,
                        bool standard = false,
                        int num_of_lines = 0);
    static Token line_pragma(LineNo lineno,
                             std::optional<std::string_view> filepath = std::nullopt,
                             bool standard = false,
                             int num_of_lines = 0);

    Token clone() const;

    // Sets output_only_lines, and lineno_counted so expand() never applies
    // this token's num_of_lines to the Env line counter.
    void mark_output_only() noexcept {
        output_only_lines = true;
        lineno_counted = true;
    }

    // True for the space expand() puts at a macro-expansion edge (SPEC
    // §3.9; also the empty token after a {#token} output). An operand whose
    // expansion is used as text (an {#include} path, a message) leaves it
    // out, as stringizing does: gcc/clang spell those tokens without it.
    bool is_edge_space() const noexcept {
        return type == WS && line_filler && num_of_lines == 0;
    }

    // Convert newlines inside whitespace/any tokens to spaces (for macro arg flattening)
    Token& flatten();

    bool operator==(const Token& o) const noexcept {
        return type == o.type && text == o.text && num_of_lines == o.num_of_lines;
    }
};
// See "Layout" at the top of Token: a new flag goes in as a one-bit field
// next to the others, so that Token does not grow.
static_assert(sizeof(Token) <= sizeof(std::string) + 32,
              "Token grew: keep the flags as one-bit fields next to `type`");

// The directive kinds (directive_token.def) are classified by bit mask: each
// kind is a small number OR'ed with the MASK_* bits of its classes.
struct DirectiveToken : Token {
    static constexpr int MASK_CTRL      = 0b1000'0000'0000'0000;
    static constexpr int MASK_CTRLEX    = 0b0100'0000'0000'0000;
    static constexpr int MASK_INCLUDE   = 0b0010'0000'0000'0000;
    static constexpr int MASK_MESSAGE   = 0b0001'0000'0000'0000;
    static constexpr int MASK_STRINGIZE = 0b0000'1000'0000'0000;
    // Directives whose handler pushes token(s) directly to the output stream
    // (`ots`) rather than only mutating Env's state. Such a directive found
    // while collecting a macro call's argument list cannot be executed
    // safely there: its output would be emitted before the enclosing macro
    // call's own expansion, out of order (see expand.cpp's macro-argument
    // collection loop, F3).
    static constexpr int MASK_OUTPUT    = 0b0000'0100'0000'0000;

#define JIEPP_DIRECTIVE_TOKEN(name, val) static constexpr int name = val;
#include "directive_token.def"
#undef JIEPP_DIRECTIVE_TOKEN

    static int         name_to_kind(std::string_view name);
};

// Token list helpers
std::vector<Token> ts_trim(std::vector<Token> ts);
std::vector<Token> ts_ltrim(std::vector<Token> ts);
std::vector<Token> ts_rtrim(std::vector<Token> ts);
// ts_trim() that keeps a comment (Token::C) at either end: only the
// whitespace tokens (Token::WS: spaces, tabs, newlines) are removed.
std::vector<Token> ts_trim_spaces(std::vector<Token> ts);
std::vector<Token> ts_flatten(std::vector<Token> ts);
// Token::mark_output_only() on every token of ts.
void ts_mark_output_only(std::vector<Token>& ts) noexcept;
