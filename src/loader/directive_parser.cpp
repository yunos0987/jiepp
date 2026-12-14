#include "directive_parser.hpp"
#include "../env/issue.hpp"

#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

bool is_directive_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r'
        || c == '\f' || c == '\v';
}

std::size_t skip_directive_ws(std::string_view text, std::size_t pos) {
    while (pos < text.size() && is_directive_ws(static_cast<unsigned char>(text[pos]))) {
        ++pos;
    }
    return pos;
}

// Skips whitespace and comments -- (* *), /* */, and // (which runs to the
// end: a raw newline already ended it in read_pragma_body()) -- the way
// gcc/clang accept "#/*c*/define". A document comment ((*!, /*!, //!) is a
// token in jiepp and is not skipped; an unclosed block comment is not a
// comment here, so "{# /*}" keeps "/*" as the (unknown) name.
// comment_or_ws_at() below must make the same decision as this function
// (skip(text, pos) != pos); change both together.
std::size_t skip_directive_ws_and_comments(std::string_view text, std::size_t pos) {
    for (;;) {
        pos = skip_directive_ws(text, pos);
        if (pos + 1 >= text.size())
            return pos;
        const char c = text[pos], d = text[pos + 1];
        const bool doc = pos + 2 < text.size() && text[pos + 2] == '!';
        if ((c == '(' || c == '/') && d == '*' && !doc) {
            const std::size_t e = text.find(c == '(' ? "*)" : "*/", pos + 2);
            if (e == std::string_view::npos)
                return pos;
            pos = e + 2;
            continue;
        }
        if (c == '/' && d == '/' && !doc)
            return text.size();
        return pos;
    }
}

// Answers "is the block comment that starts here closed" (by a later closer)
// in O(1) per query. skip_directive_ws_and_comments() searches forward for
// the closer ("*)" / "*/") on every call, which is quadratic when the key
// scan below calls it at every character of a name full of unclosed
// openers. Here the last "*)" and the last "*/" are located once (lazily,
// only when an opener is actually met); a closer at or after `from` exists
// exactly when the last one does not lie before `from`.
class CommentCloserIndex {
public:
    explicit CommentCloserIndex(std::string_view text) : text_(text) {}

    // True if text_ contains the closer of `opener` ('(' -> "*)", '/' -> "*/")
    // starting at or after `from`.
    bool closes_after(char opener, std::size_t from) {
        std::optional<std::size_t>& slot = opener == '(' ? paren_ : slash_;
        if (!slot) {
            const std::size_t last =
                text_.rfind(opener == '(' ? std::string_view("*)") : std::string_view("*/"));
            slot = last;
        }
        return *slot != std::string_view::npos && *slot >= from;
    }

private:
    std::string_view text_;
    std::optional<std::size_t> paren_, slash_;
};

// Same decision as `skip_directive_ws_and_comments(text, pos) != pos`: is
// there whitespace or a (closed, non-document) comment at pos?
bool comment_or_ws_at(std::string_view text, std::size_t pos, CommentCloserIndex& ix) {
    if (is_directive_ws(static_cast<unsigned char>(text[pos])))
        return true;
    if (pos + 1 >= text.size())
        return false;
    const char c = text[pos], d = text[pos + 1];
    const bool doc = pos + 2 < text.size() && text[pos + 2] == '!';
    if (doc)
        return false;
    if ((c == '(' || c == '/') && d == '*')
        return ix.closes_after(c, pos + 2);
    return c == '/' && d == '/';
}

} // namespace

std::optional<char> decode_directive_escape(char nc) {
    switch (nc) {
    case '$': return '$';
    case '\'': return '\'';
    case '"': return '"';
    case 'l': case 'L': return '\x0a';
    case 'n': case 'N': return '\n';
    case 'p': case 'P': return '\x0c';
    case 'r': case 'R': return '\r';
    case 't': case 'T': return '\t';
    case '{': return '{';
    case '}': return '}';
    case ':': return ':';
    case ' ': return ' ';
    default: return std::nullopt;
    }
}

std::optional<char> decode_directive_only_escape(char nc) {
    switch (nc) {
    case '{': return '{';
    case '}': return '}';
    case ':': return ':';
    case ' ': return ' ';
    default: return std::nullopt;
    }
}

void DirectiveLexState::feed(char c, bool raw, std::size_t off) {
    const bool nl = (c == '\n' || c == '\r');
    switch (state_) {
    case State::Normal:
        if (prev_ == '/' && c == '/') { state_ = State::Line; start_ = prev_off_; prev_ = 0; return; }
        if ((prev_ == '/' || prev_ == '(') && c == '*') {
            closer_ = (prev_ == '(') ? ')' : '/'; state_ = State::Block; star_ = false; prev_ = 0; return;
        }
        if (c == '\'' || c == '"') {
            quote_ = c; raw_str_ = raw; esc_ = false; state_ = State::Str; prev_ = 0; return;
        }
        prev_ = c; prev_off_ = off; return;
    case State::Str:                       // mirrors tokenize()'s string loop
        if (esc_) { esc_ = false; return; } // '$'-escaped char
        if (c == '$') { esc_ = true; return; }
        if (c == quote_ || nl) state_ = State::Normal;
        return;
    case State::Line:                      // a decoded $n/$r/$0A/$0D ends it
        if (nl) { state_ = State::Normal; prev_ = 0; }
        return;
    case State::Block:
        if (star_ && c == closer_) { state_ = State::Normal; prev_ = 0; return; }
        star_ = (c == '*');
        return;
    }
}

std::string decode_directive_text(std::string_view t, bool* has_invalid, DecodeTrace* trace) {
    // Every decision below is about a '$': without one the text decodes to
    // itself, and most directives have none (trace's offsets stay as they are).
    if (t.find('$') == std::string_view::npos)
        return std::string(t);
    std::string r;
    r.reserve(t.size());
    DirectiveLexState lex;
    std::size_t i = 0;
    // Next trace position to rewrite: one cursor over the ascending offsets.
    std::size_t next_pos = 0;
    auto trace_upto = [&](std::size_t upto) {
        if (!trace || !trace->positions)
            return;
        auto& ps = *trace->positions;
        for (; next_pos < ps.size() && ps[next_pos] <= upto; ++next_pos)
            ps[next_pos] = r.size();
    };
    auto put = [&](char c, bool raw) {
        r += c;
        lex.feed(c, raw);
    };
    // Keep the n raw characters of an invalid escape as they are.
    auto keep_invalid = [&](std::size_t n) {
        if (trace && trace->first_invalid == std::string_view::npos)
            trace->first_invalid = i;
        for (std::size_t k = 0; k < n; ++k)
            put(t[i + k], true);
        i += n;
        if (has_invalid)
            *has_invalid = true;
    };
    while (i < t.size()) {
        trace_upto(i);
        const char c = t[i];
        if (c != '$') {
            // A raw quote opens a raw string only if its literal closes
            // within t; an unclosed one is decoded like the text around it.
            put(c, !lex.opens_string(c) || string_literal_end(t, i) != std::string_view::npos);
            ++i;
            continue;
        }
        if (lex.in_raw_string()) {
            // An IEC 61131-3 string escape ("$'", "$n", "$$", "$41", ...)
            // stays as written for the compiler; only "${" "$}" "$:" "$ "
            // are decoded, since they cannot be written otherwise.
            if (i + 1 < t.size()) {
                if (auto decoded = decode_directive_only_escape(t[i + 1])) {
                    put(*decoded, false);
                } else {
                    put('$', true);
                    put(t[i + 1], true);
                }
                i += 2;
            } else {
                put('$', true);            // unterminated string; not ours to report
                ++i;
            }
            continue;
        }
        if (i + 1 >= t.size()) {   // trailing "$"
            keep_invalid(1);
            continue;
        }
        const unsigned char nc = static_cast<unsigned char>(t[i + 1]);
        if (auto decoded = decode_directive_escape(static_cast<char>(nc))) {
            put(*decoded, false);
            i += 2;
            continue;
        }
        if (is_directive_hex_digit(nc) && i + 2 < t.size()
            && is_directive_hex_digit(static_cast<unsigned char>(t[i + 2]))) {
            put(static_cast<char>((directive_hex_value(nc) << 4)
                                  | directive_hex_value(static_cast<unsigned char>(t[i + 2]))), false);
            i += 3;
            continue;
        }
        // "$q", or "$X" without a second hex digit: keep both characters;
        // whatever follows (possibly another '$') is decoded afresh.
        keep_invalid(2);
    }
    trace_upto(std::string_view::npos);
    return r;
}

std::string decode_directive_text(std::string_view t) {
    bool has_invalid = false;
    std::string r = decode_directive_text(t, &has_invalid);
    if (has_invalid)
        ISSUE(INVALID_ESCAPE_SEQUENCE, std::string(t));
    return r;
}

std::size_t string_literal_end(std::string_view s, std::size_t pos) {
    const char quote = s[pos];
    for (std::size_t i = pos + 1; i < s.size(); ++i) {
        if (s[i] == '\n' || s[i] == '\r')
            break;
        if (s[i] == '$') {
            ++i;                       // skip the escaped character
            if (i < s.size() && (s[i] == '\n' || s[i] == '\r'))
                break;
            continue;
        }
        if (s[i] == quote)
            return i + 1;
    }
    return std::string_view::npos;
}

std::string decode_path_literal(std::string_view lit) {
    bool has_invalid = false;
    std::string r = decode_directive_text(lit.substr(1, lit.size() - 2), &has_invalid);
    if (has_invalid)
        ISSUE(INVALID_ESCAPE_SEQUENCE, std::string(lit));
    return r;
}

std::string encode_directive_text(std::string_view t) {
    std::string r;
    r.reserve(t.size() * 2);
    for (unsigned char c : t) {
        switch (c) {
        case '$': r += "$$"; break;
        case '\'': r += "$'"; break;
        case '"': r += "$\""; break;
        case '\n': r += "$n"; break;
        case '\x0c': r += "$p"; break;
        case '\r': r += "$r"; break;
        case '\t': r += "$t"; break;
        case '{': r += "${"; break;
        case '}': r += "$}"; break;
        case ':': r += "$:"; break;
        default:   r += static_cast<char>(c); break;
        }
    }
    return r;
}

std::pair<std::string, std::string> parse_directive(std::string_view text,
                                                      std::optional<std::string>& invalid_escape,
                                                      DirectiveLines* lines) {
    invalid_escape.reset();
    if (lines) {
        lines->arg.reset();
        lines->invalid_escape_line = 0;
    }
    if (text.size() < 3 || text.front() != '{' || text.back() != '}') {
        ISSUE(INVALID_PP_SYNTAX, std::string(text));
        return {"", ""};
    }
    std::string_view inner = text.substr(2, text.size() - 3);
    if (text[1] != '#') {
        ISSUE(INVALID_PP_SYNTAX, std::string(text));
        return {"", ""};
    }

    std::size_t pos = skip_directive_ws_and_comments(inner, 0);
    std::size_t key_start = pos;
    CommentCloserIndex ix(inner);
    while (pos < inner.size()) {
        unsigned char c = static_cast<unsigned char>(inner[pos]);
        if (c == '$') {
            if (pos + 1 >= inner.size()) {
                break;
            }
            if (pos + 2 < inner.size()
                && is_directive_hex_digit(static_cast<unsigned char>(inner[pos + 1]))
                && is_directive_hex_digit(static_cast<unsigned char>(inner[pos + 2]))) {
                pos += 3;
            } else {
                pos += 2;
            }
            continue;
        }
        // A comment ends the name, like whitespace ("{#define(*c*)X 1}").
        // comment_or_ws_at() must make the same decision as
        // skip_directive_ws_and_comments(text, pos) != pos (change both
        // together), so a document comment (a token, kept as part of an
        // unrecognized name, e.g. "{#(*! d *)define X 1}" stays PP45) and an
        // unclosed block comment (not a comment at all, e.g. "{# /*}") are
        // treated the same way here as in the leading skip.
        if (comment_or_ws_at(inner, pos, ix))
            break;
        if (c == ':' || c == ';' || c == '\'' || c == '"' || c == '<' || is_directive_ws(c)) {
            break;
        }
        // '(' after at least one name character ends the name, like gcc/clang
        // ("#if(1)" is "#if (1)"): "{#if(1)}" is "{#if (1)}" and
        // "{#ifdef(X)}" is "{#ifdef (X)}". A '(' that starts the name (e.g.
        // "{#(5)}", or a document comment "{#(*! d *)define X 1}") is kept
        // in the name, as before, so those stay PP45.
        if (c == '(' && pos > key_start)
            break;
        ++pos;
    }
    std::string_view raw_key = inner.substr(key_start, pos - key_start);

    std::string_view raw_rem = inner.substr(pos);
    std::size_t value_pos = skip_directive_ws(raw_rem, 0);
    if (value_pos < raw_rem.size() && raw_rem[value_pos] == ':') {
        ++value_pos;
        value_pos = skip_directive_ws(raw_rem, value_pos);
    }
    std::string_view raw_value = raw_rem.substr(value_pos);

    // Decode key and value without raising PP21 (the flag overload); report
    // at most one invalid escape for the whole directive to the caller, key
    // preferred over value, so a caller that ends up raising PP21 does so
    // exactly once no matter how many "$q"-style escapes the directive has.
    bool key_invalid = false, value_invalid = false;
    const LineMap* body_map = lines ? lines->body : nullptr;
    // Offsets in the body (Token::line_map's coordinates) start after the
    // '{': inner[k] is body[k + 1].
    const std::size_t key_at = 1 + key_start;
    const std::size_t value_at = 1 + pos + value_pos;
    DecodeTrace key_trace, value_trace;
    std::vector<std::size_t> value_breaks;
    if (body_map) {
        // The breaks inside the raw value, as offsets into it, to be moved
        // to the decoded value's offsets by the decoding below.
        for (std::size_t b : body_map->breaks)
            if (b > value_at)
                value_breaks.push_back(b - value_at);
        value_trace.positions = &value_breaks;
    }
    std::string key = decode_directive_text(raw_key, &key_invalid, &key_trace);
    std::string value = decode_directive_text(raw_value, &value_invalid, &value_trace);
    if (key_invalid)
        invalid_escape = std::string(raw_key);
    else if (value_invalid)
        invalid_escape = std::string(raw_value);

    if (body_map) {
        const std::size_t before = body_map->line_of(value_at);
        if (before != 0 || !value_breaks.empty())
            lines->arg = LineMapRef(LineMap{before, std::move(value_breaks)});
        if (key_invalid)
            lines->invalid_escape_line = body_map->line_of(key_at + key_trace.first_invalid);
        else if (value_invalid)
            lines->invalid_escape_line = body_map->line_of(value_at + value_trace.first_invalid);
    }
    return {std::move(key), std::move(value)};
}

std::pair<std::string, std::string> parse_directive(std::string_view text) {
    std::optional<std::string> invalid_escape;
    auto r = parse_directive(text, invalid_escape);
    if (invalid_escape)
        ISSUE(INVALID_ESCAPE_SEQUENCE, *invalid_escape);
    return r;
}
