#include "test_helper.hpp"
#include "loader/lexer.hpp"

#include <algorithm>

class PreprocessTest : public JieppTest {};

// ---- test_simple ----

TEST_F(PreprocessTest, Simple) {
    // Fact: plain IEC ST source passes through with {pragmas} wrapped in (*{...}*)
    EXPECT_EQ(
        "program Main\nvar\n    v: int;\nend_var\n(*{my_pragma}*)\nv := 1 + 2;\n(*{my_pragma}*)\nend_program\n\nprogram Sub end_program",
        pp("program Main\nvar\n    v: int;\nend_var\n{my_pragma}\nv := 1 + 2;\n{my_pragma}\nend_program\n\nprogram Sub end_program")
    );
    EXPECT_TRUE(empty());
}

// ---- test_bom ----

TEST_F(PreprocessTest, Bom) {
    // UTF-8 BOM (U+FEFF) at the beginning of input is stripped
    const std::string bom = "\xEF\xBB\xBF";
    EXPECT_EQ("", pp(bom));

    const std::string bom_program = bom + "program Main\n        end_program";
    EXPECT_EQ("program Main\n        end_program", pp(bom_program));

    // irregular: BOM in the middle of content passes through
    const std::string irregular = bom + " " + bom;
    EXPECT_EQ(std::string(" ") + bom, pp(irregular));

    EXPECT_TRUE(empty());
}

// ---- lexer diagnostics start at the Env's own line ----

TEST_F(PreprocessTest, LexerDiagnosticLineStartsAtEnvLineno) {
    // A reused Env: each call's PP20 (unclosed comment, found by the lexer)
    // is reported relative to that call's Env line, not always from line 1.
    auto env = setup();
    env.set_lineno(7);
    (void)pp("\n(* x", env);
    auto first = messages();
    ASSERT_EQ(1u, first.size());
    EXPECT_THAT(first[0], ::testing::HasSubstr(":8.0: error: PP20"));

    env.set_lineno(50);
    (void)pp("\n(* x", env);
    auto second = messages();
    ASSERT_EQ(1u, second.size());
    EXPECT_THAT(second[0], ::testing::HasSubstr(":51.0: error: PP20"));

    // PP22 (a raw '{' inside a pragma) and PP23 use the same base.
    env.set_lineno(20);
    (void)pp("\n{ { a }", env);
    for (const auto& m : messages())
        EXPECT_THAT(m, ::testing::HasSubstr(":21.0:")) << m;
}

// ---- test_lexer_error ----

TEST_F(PreprocessTest, LexerError) {
    // Fact: pragmas with mismatched terminators in IEC block comments are INVALID_PRAGMA_SYNTAX
    // (no whitespace between '{' and '#': these stay directives, exercising the closer check
    // for DIRECTIVE-typed pragma bodies)
    (void)pp("(*{#line: 2 }*/ }*)");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("(*{#line  2 }*/ }*)");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());

    // Fact: bare '}' (without *)) as closer in IEC block comment pragmas is INVALID_PRAGMA_SYNTAX
    (void)pp("(*{#line: 2 }   }*)");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("(*{#line  2 }   }*)");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());

    // Fact: mismatched terminators in C block comment pragmas are INVALID_PRAGMA_SYNTAX
    (void)pp("/*{#line: 2 }*) }*/");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("/*{#line: 2 }   }*/");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("/*{#line  2 }*) }*/");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("/*{#line  2 }   }*/");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());

    // Fact: spurious }*) or }*/ after bare-brace pragma body is INVALID_PRAGMA_SYNTAX
    (void)pp("{#line: 2 }*) }");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("{#line: 2 }*/ }");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("{#line  2 }*) }");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());
    (void)pp("{#line  2 }*/ }");
    EXPECT_EQ(Issue::Code::INVALID_PRAGMA_SYNTAX, code());

    // Fact: the closer check also applies to an ordinary (non-directive) pragma body -- here
    // "{ #line..." is whitespace-before-'#', so it is lexed as a PRAGMA, not a DIRECTIVE, and
    // the mismatched-closer error is raised the same way (by the lexer, before expansion,
    // which then reports PP28 for the pragma).
    (void)pp("{ #line: 2 }*) }");
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::INVALID_PRAGMA_SYNTAX,
                                        Issue::Code::WHITESPACE_BEFORE_DIRECTIVE}),
              codes());

    EXPECT_TRUE(empty());
}

// ---- test_space_between_brace_and_hash ----

TEST_F(PreprocessTest, SpaceBetweenBraceAndHashIsOrdinaryPragma) {
    // Fact: whitespace (space/tab/newline) between '{' and '#' makes the pragma
    // ordinary (not a directive): the directive is not executed, the whitespace
    // is preserved verbatim in the pragma body, and PP28 is raised.
    EXPECT_EQ("(*{ #define X 1}*)X", pp("{ #define X 1}X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    EXPECT_EQ("(*{\t#define X 1}*)X", pp("{\t#define X 1}X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    EXPECT_EQ("(*{ #define X 1}*)\nX", pp("{\n#define X 1}X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());
}

TEST_F(PreprocessTest, SpaceNewlineMixBetweenBraceAndHash) {
    // Fact: a run mixing plain whitespace and newlines between '{' and '#' is
    // treated the same as a pure-whitespace run: ordinary pragma, PP28, and the
    // run is preserved (embedded newlines collapsed to a single space -- the
    // same normalisation ordinary pragmas already apply, see lexer_pragma.cpp's
    // "Actual newline" handling).
    EXPECT_EQ("(*{ #define X 1}*)\nX", pp("{ \n#define X 1}X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    EXPECT_EQ("(*{\t #x}*)\n", pp("{\t\n #x}"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    // Line counting inside the pragma body stays correct.
    EXPECT_EQ("(*{ #define X 1}*)\n2", pp("{ \n#define X 1}__LINE__"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    // PP28 is reported on the line of the opening '{', not after the embedded newline.
    pp("\n\n{ \n#define X 1}X");
    EXPECT_EQ(
        "<unknown location>:3.0: warning: PP28: Whitespace between '{' and '#'; treated as an ordinary pragma",
        message());
}

TEST_F(PreprocessTest, SpaceBetweenBraceAndHashInCommentForms) {
    // Fact: the same whitespace-before-'#' rule applies uniformly to the
    // "(*{ #", "/*{ #", "//{ #" and "// { #" opener spellings.
    EXPECT_EQ("(*{ #define X 1}*)X", pp("(*{ #define X 1}*)X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    EXPECT_EQ("(*{ #define X 1}*)X", pp("/*{ #define X 1}*/X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    EXPECT_EQ("(*{ #define X 1}*)X", pp("//{ #define X 1}X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());

    EXPECT_EQ("(*{ #define X 1}*)X", pp("// { #define X 1}X"));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());
}

TEST_F(PreprocessTest, SpaceBetweenBraceAndHashStandardStyle) {
    // Fact: with the "standard" pragma style, the ordinary pragma re-renders as
    // a bare {...} (no (* *) wrapper), same as any other pragma.
    auto env = setup();
    env.set_pragma_style("standard");
    EXPECT_EQ("{ #define X 1}X", pp("{ #define X 1}X", env));
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());
}

TEST_F(PreprocessTest, SpaceBetweenBraceAndHashNoWarningInInactiveBlock) {
    // Fact: inside a false {#if} branch, the ordinary-pragma body is never
    // expanded, so PP28 is not raised.
    EXPECT_EQ("", pp("{#if 0}{ #x}{#endif}"));
    EXPECT_TRUE(empty());
}

TEST_F(PreprocessTest, SpaceBetweenBraceAndHashIgnoredByIgnoreDirective) {
    // Fact: {#ignore PP28} suppresses the warning for subsequent ordinary pragmas.
    EXPECT_EQ("(*{ #x}*)", pp("{#ignore PP28}{ #x}"));
    EXPECT_TRUE(empty());
}

TEST_F(PreprocessTest, CommentBetweenBraceAndHashNoWarning) {
    // Fact: a comment (not whitespace) between '{' and '#' is intentional and is
    // not flagged by PP28.
    EXPECT_EQ("(*{(*c*)#x}*)", pp("{(*c*)#x}"));
    EXPECT_TRUE(empty());
}

TEST_F(PreprocessTest, SpaceBetweenBraceAndHashOutputIsIdempotent) {
    // Fact: pp(pp(x)) == pp(x): the ordinary-pragma re-render is stable under
    // repeated preprocessing (each pass re-raises PP28, which is expected).
    std::string x = "{ #define X 1}X";
    std::string once = pp(x);
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code()); // PP28 of the first pass
    std::string twice = pp(once);
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code()); // and of the second
    EXPECT_EQ(once, twice);
}

TEST_F(PreprocessTest, WerrorPromotesWhitespaceBeforeDirective) {
    // Fact: -Werror promotes PP28 from WARNING to ERROR (counted).
    Issue::werror_ = true;
    (void)pp("{ #x}");
    EXPECT_EQ(Issue::Code::WHITESPACE_BEFORE_DIRECTIVE, code());
    Issue::werror_ = false;
}

// ---- test_linecomment ----

TEST_F(PreprocessTest, LineComment) {
    // Fact: line comments pass through unchanged
    EXPECT_EQ("// abc", pp("// abc"));
    EXPECT_EQ("// abc\n//\n//", pp("// abc\n//\n//"));
    EXPECT_EQ(
        "// abc\nprogram Main //\n    // abc\nend_program //",
        pp("// abc\nprogram Main //\n    // abc\nend_program //")
    );
    EXPECT_TRUE(empty());
}

// ---- test_blockcomment1 ----

TEST_F(PreprocessTest, BlockComment1) {
    // Fact: IEC block comments (* *) pass through unchanged
    EXPECT_EQ("(* abc *)", pp("(* abc *)"));
    EXPECT_EQ("(* abc */*)", pp("(* abc */*)"));
    EXPECT_EQ(
        "program (* abc *) Main\n(**)end_program(**)",
        pp("program (* abc *) Main\n(**)end_program(**)")
    );
    EXPECT_TRUE(empty());
}

// ---- test_blockcomment2 ----

TEST_F(PreprocessTest, BlockComment2) {
    // Fact: C block comments /* */ pass through unchanged
    EXPECT_EQ("/* abc */", pp("/* abc */"));
    EXPECT_EQ("/* abc *)*/", pp("/* abc *)*/"));
    EXPECT_EQ(
        "program /* abc */ Main\n/**/end_program/**/",
        pp("program /* abc */ Main\n/**/end_program/**/")
    );
    EXPECT_TRUE(empty());
}

// ---- test_ieccomment1 ----

TEST_F(PreprocessTest, IecComment1) {
    // Fact: IEC doc comments (** *) pass through unchanged
    EXPECT_EQ("(** abc *)", pp("(** abc *)"));
    EXPECT_EQ(
        "program (** abc *) Main\n(***)end_program(***)",
        pp("program (** abc *) Main\n(***)end_program(***)")
    );
    EXPECT_TRUE(empty());
}

// ---- test_ieccomment2 ----

TEST_F(PreprocessTest, IecComment2) {
    // Fact: C doc comments /** */ pass through unchanged
    EXPECT_EQ("/** abc */", pp("/** abc */"));
    EXPECT_EQ(
        "program /** abc */ Main\n/***/end_program/***/",
        pp("program /** abc */ Main\n/***/end_program/***/")
    );
    EXPECT_TRUE(empty());
}

// ---- test_pragma ----

TEST_F(PreprocessTest, Pragma) {
    // Fact: pragmas are wrapped in (*{...}*) regardless of their original form
    EXPECT_EQ("(*{a:0}*)",  pp("{a:0}"));
    EXPECT_EQ("(*{a 0}*)",  pp("{a 0}"));
    EXPECT_EQ("(*{a:0}*)",  pp("//{a:0}"));
    EXPECT_EQ("(*{a:0}*)",  pp("(*{a:0}*)"));
    EXPECT_EQ("(*{a:0}*)",  pp("/*{a:0}*/"));

    // Fact: leading space inside braces is stripped (Python: [ \t\f\v\xa0]* in pragma regex)
    EXPECT_EQ("(*{a : 0 }*)", pp("{ a : 0 }"));
    EXPECT_EQ("(*{a   0 }*)", pp("{ a   0 }"));

    // Fact: pragma in line comment strips the '//' prefix and leading space
    EXPECT_EQ("(*{a : 0 }*)", pp("// { a : 0 }"));

    // Fact: block comment with optional space before '{' is treated as a pragma
    EXPECT_EQ("(*{a : 0 }*)", pp("(* { a : 0 } *)"));
    EXPECT_EQ("(*{a : 0 }*)", pp("/* { a : 0 } */"));

    // Fact: single and double quotes in pragma values pass through unchanged in C++
    EXPECT_EQ("(*{doc: it's a test}*)", pp("{doc: it's a test}"));
    // "it's a test" contains an unterminated 's a test literal (no closing
    // quote before the pragma body ends): PP29 once.
    EXPECT_EQ("<unknown location>:1.0: warning: PP29: Missing terminating quote character; '\'s a test'",
              message());
    EXPECT_EQ("(*{doc: say \"hello\"}*)", pp("{doc: say \"hello\"}"));
    EXPECT_EQ("(*{doc: 'helloworld' }*)", pp("{doc: 'hello' 'world'}"));

    EXPECT_TRUE(empty());
}

// ---- test_pragma_lineno ----

TEST_F(PreprocessTest, PragmaLineno) {
    // Fact: $\n in a pragma acts as a line continuation; newlines are preserved as blank lines
    EXPECT_EQ("(*{id a}*)\n\n\n\n;5", pp("{id $\n$\na$\n$\n};__LINE__"));

    // Fact: bare newlines in pragma body behave like whitespace in the output.
    EXPECT_EQ("(*{id a }*)\n\n\n\n;5", pp("{id \n\na\n\n};__LINE__"));

    EXPECT_EQ("(*{id:a}*)\n\n\n\n;5", pp("{id:$\n$\na$\n$\n};__LINE__"));
    EXPECT_EQ("(*{id: a }*)\n\n\n\n;5", pp("{id:\n\na\n\n};__LINE__"));

    EXPECT_EQ("(*{id }*)\n;2", pp("{id $\n};__LINE__"));
    EXPECT_EQ("(*{id }*)\n;2", pp("{id \n};__LINE__"));

    EXPECT_EQ("(*{id:}*)\n;2", pp("{id:$\n};__LINE__"));
    EXPECT_EQ("(*{id: }*)\n;2", pp("{id:\n};__LINE__"));

    EXPECT_TRUE(empty());
}

// ---- test_utf8_trailing_byte_a0 ----

TEST_F(PreprocessTest, Utf8TrailingByteA0NotWhitespace) {
    // Fact: byte 0xA0 (the trailing byte of U+30E0 "ム", encoded as E3 83 A0 in
    // UTF-8) must not be misclassified as whitespace: doing so would let
    // whitespace-trimming logic (macro body/argument trimming) split the
    // multi-byte character and drop its last byte.
    const std::string word = "\xE3\x82\xB7\xE3\x82\xB9\xE3\x83\x86\xE3\x83\xA0"; // "システム"

    // At the end of a macro body
    EXPECT_EQ("[" + word + "]", pp("{#define T " + word + "}[T]"));

    // Inside a string literal
    EXPECT_EQ("'" + word + "'", pp("'" + word + "'"));

    // As a directive argument (message text of {#error})
    (void)pp("{#error " + word + "}");
    EXPECT_EQ("<unknown location>:1.0: error: PP91: '" + word + "'", message());
}

// ---- __INCLUDE_LEVEL__ ----

TEST_F(PreprocessTest, IncludeLevel) {
    // At top level (no push_file), include_level is 0
    EXPECT_EQ("0", pp("__INCLUDE_LEVEL__"));
    EXPECT_TRUE(empty());
}

// ---- __BASE_FILE__ ----

TEST_F(PreprocessTest, BaseFile) {
    // With no file context, base_file is '<unknown location>'
    EXPECT_EQ("'<unknown location>'", pp("__BASE_FILE__"));
    EXPECT_TRUE(empty());
}

// ---- __FILE_NAME__ ----

TEST_F(PreprocessTest, FileName) {
    // With no file context, filename is empty -> '<unknown location>'
    EXPECT_EQ("'<unknown location>'", pp("__FILE_NAME__"));
    EXPECT_TRUE(empty());
}

// ---- blank-line compaction start line (X1) ----

// The string API (pp()/preprocess_text()) has no leading line marker, unlike
// a jiepp command-line stream, so blank-line compaction must start counting
// from the stream's own first line (1) instead of 0: a synthetic marker N
// means "the next line is N + 1" (SPECIFICATION.md §9), which must equal
// that line's __LINE__.
TEST_F(PreprocessTest, BlankLineCompactionStartsAtFirstLine) {
    EXPECT_EQ("(*{#:10}*)\nx 11;", pp(std::string(10, '\n') + "x __LINE__;"));      // before: (*{#:9}*)
    EXPECT_EQ("a;\n(*{#:11}*)\nx 12;",
              pp("a;" + std::string(11, '\n') + "x __LINE__;"));                    // before: (*{#:10}*)
    EXPECT_TRUE(empty());
}

// ---- diagnostic line does not leak across preprocess()/preprocess_text() calls (C4) ----

// A library caller normally pairs setup() with each preprocess_text() call
// (one fresh Env per call). Before C4, Issue::loc_stack_'s top line was a
// free-running counter only ever moved by advance_lineno(), shared across
// every such call regardless of Env, so the first text's ending line leaked
// into the second (unrelated) Env's early diagnostics.
TEST_F(PreprocessTest, DiagnosticLineStartsAtEnvLineAcrossSeparateSetupCalls) {
    auto env1 = setup();
    pp("a;\nb;\nc;\n", env1); // 3 lines of plain text, no diagnostics
    EXPECT_TRUE(empty());

    auto env2 = setup();
    (void)pp("{#error x}", env2);
    EXPECT_EQ("<unknown location>:1.0: error: PP91: 'x'", message());
}

// The same fix must not break the opposite, intended case: one Env used for
// two preprocess_text() calls in a row still reports the second call's
// diagnostics starting from that Env's own current line (its counter having
// advanced past the first call's text), not reset back to line 1.
TEST_F(PreprocessTest, DiagnosticLineFollowsEnvCounterAcrossRepeatedCalls) {
    auto env = setup();
    pp("a;\nb;\nc;\n", env); // leaves env's own line counter at line 4
    EXPECT_TRUE(empty());
    EXPECT_EQ(4, env.get_lineno());

    (void)pp("{#error x}", env);
    EXPECT_EQ("<unknown location>:4.0: error: PP91: 'x'", message());
}

// ---- nested pragma brace diagnostics are linear (A2 / S-02) ----
//
// expand_pragma_token() re-lexes a pragma body, and every '{' nested in it
// was reported again (PP22) at each re-lex level: N nested braces gave
// N(N+1)/2 lines. A raw '{' inside the body of a pragma produced by a
// re-lex is no longer reported (the enclosing pass already reported it);
// the "unclosed pragma" PP22 of every level, the closer mismatches and PP23
// still are. For N nested braces: (N-1)+1 at the source lex, (N-2)+1 at the
// first re-lex, then one "unclosed" PP22 for each of the N-2 deeper levels:
// 3N-3 lines.

namespace {

// "PPnn: text" of each diagnostic, without the location prefix (and
// without anything after the closing quote of the context).
std::vector<std::string> diag_tails(std::vector<std::string> ms) {
    std::vector<std::string> r;
    for (auto& m : ms) {
        auto pos = m.find(": PP");
        std::string s = (pos == std::string::npos) ? m : m.substr(pos + 2);
        auto q = s.rfind('\'');
        if (q != std::string::npos)
            s.resize(q + 1);
        r.push_back(s);
    }
    return r;
}

std::string nested_annotated_pragmas(int n, const std::string& inner) {
    std::string s;
    for (int i = 0; i < n; ++i)
        s += "(*{";
    s += inner;
    for (int i = 0; i < n; ++i)
        s += "}*)";
    return s;
}

} // namespace

TEST_F(PreprocessTest, NestedPragmaBraceErrorsAreLinear) {
    constexpr int kN = 100;
    const std::string out = pp(std::string(kN, '{') + "x\n");
    // Same output as before the fix.
    EXPECT_EQ(nested_annotated_pragmas(kN, "x ") + "\n", out);
    auto cs = codes();
    // Pre-fix: 5050 = N(N+1)/2.
    EXPECT_EQ(static_cast<std::size_t>(3 * kN - 3), cs.size());
    EXPECT_EQ(cs.size(),
              static_cast<std::size_t>(std::count(cs.begin(), cs.end(),
                                                  Issue::Code::INVALID_PRAGMA_SYNTAX)));
}

TEST_F(PreprocessTest, NestedPragmaBraceErrorsExactList) {
    // N = 3: 3N-3 = N(N+1)/2 = 6, so the list is the same as before the fix.
    EXPECT_EQ(nested_annotated_pragmas(3, "x"), pp("{{{x"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{{{x'",
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{{x'",
                  "PP22: Invalid syntax for pragma; '{x'",
              }),
              diag_tails(messages()));

    // N = 4: the raw '{' in "{{x" (the second re-lex) is no longer
    // reported; before the fix it was, after "{{{x" (10 lines, now 9).
    EXPECT_EQ(nested_annotated_pragmas(4, "x"), pp("{{{{x"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{{{{x'",
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{{{x'",
                  "PP22: Invalid syntax for pragma; '{{x'",
                  "PP22: Invalid syntax for pragma; '{x'",
              }),
              diag_tails(messages()));
}

// Guard: an unclosed nested pragma whose opener is written "${" is reported
// at every level (only raw '{' characters inside a re-lexed body are
// deduplicated), the same two messages as before the fix.
TEST_F(PreprocessTest, EscapedNestedPragmaOpenerStillErrors) {
    EXPECT_EQ("(*{$(*{$(*{x }*)}*)}*)", pp("{ ${ ${ x }"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{ ${ x '",
                  "PP22: Invalid syntax for pragma; '{ x '",
              }),
              diag_tails(messages()));
    EXPECT_EQ(2, Issue::error_count_);
}

// Guard: the diagnostics of the source lex and of the first re-lex of a
// pragma body are unchanged (PP20/PP29 come from the re-lex of the body).
TEST_F(PreprocessTest, FirstLevelPragmaRelexDiagnosticsUnchanged_Guard) {
    EXPECT_EQ("(*{(* x }*)", pp("{ (* x }"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP20: Unclosed comment; '(* x '",
              }),
              diag_tails(messages()));

    EXPECT_EQ("(*{(*{(* x }*)}*)", pp("{ { (* x }"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP22: Invalid syntax for pragma; '{ (* x '",
                  "PP20: Unclosed comment; '(* x '",
              }),
              diag_tails(messages()));

    EXPECT_EQ("(*{'abc }*)", pp("{ 'abc }"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP29: Missing terminating quote character; ''abc '",
              }),
              diag_tails(messages()));
}

// Guard (design review H2): a pragma rescanned in a macro argument can be
// re-lexed from expanded text that holds a closed nested pragma whose body
// opens an unclosed pragma with "${". That PP22 is the only diagnostic of
// the input and must stay (it decides the error status).
TEST_F(PreprocessTest, RescannedPragmaUnclosedEscapedOpenerStillErrors) {
    auto env = setup();
    env.set_pragma_style("standard");
    const std::string out = pp("{#define N ${z$}}\n"
                               "{#define QM ${B $$N$}}\n"
                               "{#define PM ${ QM $}}\n"
                               "{#define F(x) x}\n"
                               "F(PM)\n", env);
    EXPECT_NE(std::string::npos, out.find("{{B ${z}}} }")) << out;
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{z'",
              }),
              diag_tails(messages()));
    EXPECT_EQ(1, Issue::error_count_);
}

// Guard for clearing Token::relexed_pragma in expand_pragma_token() (design
// review M1): the expanded pragma text, rescanned in a macro argument, holds
// a raw '{' that no earlier pass reported, so its re-lex must report it.
// Keeping the mark on the rewritten token drops that PP22, the only error
// of the input (verified by removing the clearing line: error count 0).
TEST_F(PreprocessTest, RewrittenPragmaRescanStillReportsRawBrace) {
    auto env = setup();
    env.set_pragma_style("standard");
    const std::string out = pp("{#define F(x) x}\n"
                               "{#define E}\n"
                               "{#define B ${b$}}\n"
                               "{#define S(x) @x}\n"
                               "{#define S2(x) S(x)}\n"
                               "{#define M() ${q S2(B)$}}\n"
                               "{#define IN ${ M E () $}}\n"
                               "{#define OUT ${ F E (IN) $}}\n"
                               "F(OUT)\n", env);
    EXPECT_NE(std::string::npos, out.find("{{{q '{b}'} } }")) << out;
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP29: Missing terminating quote character; ''} '",
                  "PP29: Missing terminating quote character; ''{b'",
              }),
              diag_tails(messages()));
    EXPECT_EQ(1, Issue::error_count_);
}

// Guard (design review H1): PP23 for an unclosed directive found by a
// deeper re-lex is never suppressed. With PP22 ignored it is the only
// error, so dropping it would turn the run into a success. The re-lex of
// the pragma body does not run the directive (R1): it drops it and reports
// PP23 again, so Q stays undefined.
TEST_F(PreprocessTest, UnclosedDirectiveInDeepRelexStillReportsPP23) {
    Issue::Ignoring ignoring({Issue::Code::INVALID_PRAGMA_SYNTAX});
    const std::string out = pp("{ { {#define Q 1 }\nQ\n");
    EXPECT_NE(std::string::npos, out.find("\nQ\n")) << out;
    EXPECT_EQ((std::vector<std::string>{
                  "PP23: Invalid preprocessor syntax; '{#define Q 1 '",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1 }'",
              }),
              diag_tails(messages()));
    EXPECT_EQ(2, Issue::error_count_);
}

// A directive written "${#...$}" in a pragma body is not a directive (the
// source lexer pairs "${" as an escaped '{'), so the re-lex of the body must
// not run it: Q stays undefined, the directive is dropped from the pragma
// text, and PP23 is reported (the first PP23 is the source lexer's own, for
// the unclosed directive it reads from the "$}" pair).
TEST_F(PreprocessTest, EscapedDirectiveInBarePragmaBodyDoesNotRun) {
    EXPECT_EQ("(*{$}*)\nQ\n", pp("{ ${#define Q 1$} }\nQ\n"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP23: Invalid preprocessor syntax; '{#define Q 1$} '",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1$} }'",
              }),
              diag_tails(messages()));
    EXPECT_EQ(2, Issue::error_count_);
}

// With PP23 ignored, both reports (the lexer's and the drop's, same code) are
// hidden by the user's request, but the directive is still not run.
TEST_F(PreprocessTest, EscapedDirectiveInBarePragmaBodyIgnoredPP23StillDropped) {
    Issue::Ignoring ignoring({Issue::Code::INVALID_PP_SYNTAX});
    EXPECT_EQ("(*{$}*)\nQ\n", pp("{ ${#define Q 1$} }\nQ\n"));
    EXPECT_TRUE(messages().empty());
}

// {#undef}, {#line} and {#include} are not run either.
TEST_F(PreprocessTest, EscapedOtherDirectivesInBarePragmaBodyDoNotRun) {
    EXPECT_EQ("\n(*{a $}*)\n5\n", pp("{#define Q 5}\n{ a ${#undef Q$} b }\nQ\n"));
    EXPECT_EQ(2, Issue::error_count_);
    EXPECT_EQ("(*{$}*)\n2\n", pp("{ ${#line 100$} }\n__LINE__\n")); // 100 if {#line} ran
    EXPECT_EQ("(*{$}*)\nx\n", pp("{ ${#include \"no_such_file.h\"$} }\nx\n"));
    for (const auto& m : messages())
        EXPECT_EQ(std::string::npos, m.find("PP11")) << m;
}

// A pragma in a macro argument is expanded at the argument pre-expansion
// and on every rescan; the directive does not run in any of them.
TEST_F(PreprocessTest, EscapedDirectiveInPragmaInMacroArgumentDoesNotRun) {
    // The lexer's PP23 and the drop's PP23, as for a bare pragma, once per
    // call: the first expansion drops the directive from the pragma body, so
    // the later expansions have nothing to report.
    const std::vector<std::string> dropped = {
        "PP23: Invalid preprocessor syntax; '{#define Q 1$} '",
        "PP23: Invalid preprocessor syntax; '{#define Q 1$} }'",
    };
    EXPECT_EQ("\n(*{$}*)\nQ\n",
              pp("{#define M(x) x}\nM({ ${#define Q 1$} })\nQ\n"));
    EXPECT_EQ(2, Issue::error_count_);
    EXPECT_EQ(dropped, diag_tails(messages()));
    EXPECT_EQ("\n(*{$}*)\nQ\n",
              pp("{#define M(x) x}\nM(M({ ${#define Q 1$} }))\nQ\n"));
    EXPECT_EQ(dropped, diag_tails(messages()));
}

// A pragma in a macro replacement list.
TEST_F(PreprocessTest, EscapedDirectiveInPragmaInMacroBodyDoesNotRun) {
    // The replacement list is "{ ${#define Q 1$} }" ($24 = '$').
    EXPECT_EQ("\n(*{$}*)\nQ\n", pp("{#define P ${ $24$7B#define Q 1$24$7D $}}\nP\nQ\n"));
    EXPECT_EQ(2, Issue::error_count_);
    EXPECT_EQ((std::vector<std::string>{
                  "PP23: Invalid preprocessor syntax; '{#define Q 1$} '",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1$} }'",
              }),
              diag_tails(messages()));
}

// A nested pragma body: the directive does not run at any depth.
TEST_F(PreprocessTest, EscapedDirectiveInNestedPragmaBodyDoesNotRun) {
    // The outer body " ${ ${#define Q 1$} " re-lexes to '$' and the unclosed
    // nested pragma "{ ${#define Q 1$} " (PP22); its body re-lexes to '$' and
    // the unclosed directive "{#define Q 1$} " (PP23 from the lexer), which
    // lex_operand() drops (PP23 again, with the '}' the lexer appended).
    EXPECT_EQ("(*{$(*{$}*)}*)\nQ\n", pp("{ ${ ${#define Q 1$} }\nQ\n"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{ ${#define Q 1$} '",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1$} '",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1$} }'",
              }),
              diag_tails(messages()));
}

// The {#pragma ...} form never ran such a directive; it now reports the drop
// like every other re-lexed text (R1).
TEST_F(PreprocessTest, EscapedDirectiveInPragmaDirectiveIsReported) {
    EXPECT_EQ("\nQ\n", pp("{#pragma x ${#define Q 1$}}\nQ\n"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP23: Invalid preprocessor syntax; '{#define Q 1}'",
              }),
              diag_tails(messages()));
}

// A directive after an even number of '$' has a raw '{' in the pragma body:
// PP22 from the source lex, PP23 from the source lex (unclosed), and the
// re-lex drops it too (R1) instead of running it as before.
TEST_F(PreprocessTest, DirectiveAfterEvenDollarsInPragmaBodyIsDropped) {
    EXPECT_EQ("(*{$$}*)\nQ\n", pp("{ $${#define Q 1 }\nQ\n"));
    EXPECT_EQ((std::vector<std::string>{
                  "PP22: Invalid syntax for pragma; '{'",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1 '",
                  "PP23: Invalid preprocessor syntax; '{#define Q 1 }'",
              }),
              diag_tails(messages()));
}

// R1: text that jiepp re-lexes never forms a directive. A directive decoded
// from "${#...$}" or "$7B#...$7D" in a directive operand is not run, not
// output, and reported with PP23; the operand continues without it.
TEST_F(PreprocessTest, DecodedDirectiveInOperandIsDropped) {
    const char* ops[] = {"{#string ${#define Q 1$}} Q",
                         "{#wstring ${#define Q 1$}} Q",
                         "{## ${#define Q 1$}} Q",
                         "{#token ${#define Q 1$}} Q",
                         "{#string $7B#define Q 1$7D} Q",
                         "{#if 0${#define Q 1$}}{#endif} Q",
                         "{#warning ${#define Q 1$}} Q",
                         "{#error ${#define Q 1$}} Q"};
    for (const char* src : ops) {
        SCOPED_TRACE(src);
        const std::string out = pp(src);
        EXPECT_NE(std::string::npos, out.rfind(" Q")) << out; // Q stays undefined
        EXPECT_EQ(std::string::npos, out.find('1')) << out;
        bool found = false;
        for (const auto& m : messages())
            if (m.find("PP23") != std::string::npos && m.find("{#define Q 1}") != std::string::npos)
                found = true;
        EXPECT_TRUE(found);
    }
}

// R1 in a replacement list: the gap that let a directive run through macro
// expansion. Z must stay undefined however R is used.
TEST_F(PreprocessTest, DecodedDirectiveInReplacementListIsDropped) {
    // The body is re-lexed once, at the {#define} on line 1 (handle_define()),
    // so each run reports the drop once there, however often R is used.
    const std::vector<std::string> dropped = {
        "<unknown location>:1.0: error: PP23: Invalid preprocessor syntax; '{#define Z 1}'"};
    EXPECT_EQ("\n\n(*{a  b }*)\nZ\n", pp("{#define R ${#define Z 1$}}\n{#define M(x) x}\n{ a R b }\nZ\n"));
    EXPECT_EQ(1, Issue::error_count_);
    EXPECT_EQ(dropped, messages());
    EXPECT_EQ("\n\n \nZ\n", pp("{#define R ${#define Z 1$}}\n{#define M(x) x}\nR M(R)\nZ\n"));
    EXPECT_EQ(dropped, messages());
    EXPECT_EQ("\n''\nZ\n", pp("{#define R ${#define Z 1$}}\n{#string R}\nZ\n"));
    EXPECT_EQ(dropped, messages());
}

// A -D value is re-lexed like a {#define} body.
TEST_F(PreprocessTest, DecodedDirectiveInCommandLineDefineIsDropped) {
    Env e = setup({{"R", "{#define Z 1}"}}, false);
    EXPECT_EQ("a  b Z", pp("a R b Z", e));
    EXPECT_EQ(1, Issue::error_count_);
    EXPECT_EQ(std::vector<std::string>{"PP23: Invalid preprocessor syntax; '{#define Z 1}'"},
              diags());
}

// Guard: a directive written literally in a macro argument (not in a
// pragma body) still runs.
TEST_F(PreprocessTest, DirectiveInMacroArgumentStillRuns_Guard) {
    EXPECT_EQ("\nx 1\n", pp("{#define M(x) x}\nM({#define Q 1} x) Q\n"));
}

// ---- T2: Env::error_count() ----
//
// An ERROR that is not in the abort set (Issue::aborts()) is reported and
// counted, and processing goes on. env.error_count() is the number of such
// ERRORs of the Env's last preprocess() call (reset on entry, like the
// expansion-step budget), plus what setup()'s -D and direct expand() calls
// add; Issue::error_count_ counts the same ERRORs for the whole process.

TEST_F(PreprocessTest, ErrorCountIsTheNumberOfErrorsOfTheCall) {
    Env env = setup();
    EXPECT_EQ(0, env.error_count());
    const std::string out = pp("{#error e}\nafter", env);
    EXPECT_NE(std::string::npos, out.find("after")) << out;
    EXPECT_EQ(Issue::Code::ERROR_MESSAGE, code());
    EXPECT_EQ(1, env.error_count());
    EXPECT_EQ(1, Issue::error_count_);
}

TEST_F(PreprocessTest, ErrorCountStartsFromZeroAtEveryCall) {
    Env env = setup();
    (void)pp("{#error a}{#error b}", env);
    EXPECT_EQ(2, env.error_count());
    (void)pp("x", env);
    EXPECT_EQ(0, env.error_count());
    (void)pp("{#error c}", env);
    EXPECT_EQ(1, env.error_count());
    EXPECT_EQ(3, Issue::error_count_);
    EXPECT_EQ(3u, codes().size());
}

// A code of the abort set still throws; the errors counted before it stay
// counted (the aborting code itself is not).
TEST_F(PreprocessTest, AbortCodeThrowsAndKeepsTheErrorsCountedBeforeIt) {
    Env env = setup();
    EXPECT_THROW(pp("{#error a}{#severe s}{#error b}", env), Issue::Exception);
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::ERROR_MESSAGE,
                                        Issue::Code::SEVERE_MESSAGE}),
              codes());
    EXPECT_EQ(1, env.error_count());
#ifndef JIEPP_SANDBOX
    EXPECT_THROW(pp("{#error a}{#error b}{#include 'no_such_t2_error_count.iec'}{#error c}", env),
                 Issue::Exception);
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::ERROR_MESSAGE,
                                        Issue::Code::ERROR_MESSAGE,
                                        Issue::Code::FILE_NOT_FOUND}),
              codes());
    EXPECT_EQ(2, env.error_count());
#endif
}

// A warning promoted by -Werror is an ERROR and counts; a plain warning or
// info does not.
TEST_F(PreprocessTest, ErrorCountIncludesWerrorPromotedWarnings) {
    IssueStateReset reset;
    Issue::initialize(output());
    Env env = setup();
    (void)pp("{#warning w}{#info i}", env);
    EXPECT_EQ(0, env.error_count());
    Issue::werror_ = true;
    (void)pp("{#warning w}{#info i}", env);
    EXPECT_EQ(1, env.error_count());
    Issue::werror_ = false;
    Issue::add_werror(Issue::Code::WARNING_MESSAGE);
    (void)pp("{#warning w}{#warning v}", env);
    EXPECT_EQ(2, env.error_count());
    const auto ms = messages();
    ASSERT_EQ(6u, ms.size());
    EXPECT_THAT(ms[0], ::testing::HasSubstr("warning: PP92"));
    EXPECT_THAT(ms[2], ::testing::HasSubstr("error: PP92"));
    EXPECT_THAT(ms[3], ::testing::HasSubstr("info: PP93"));
    EXPECT_THAT(ms[4], ::testing::HasSubstr("error: PP92"));
    EXPECT_THAT(ms[5], ::testing::HasSubstr("error: PP92"));
}

// Issue::error_limit_ is 0 (no limit) unless the caller sets it: any number
// of errors is counted. Set, it stops processing with PP65 once that many
// errors have been counted since Issue::initialize().
TEST_F(PreprocessTest, ErrorLimitIsOffByDefaultAndStopsWhenSet) {
    EXPECT_EQ(0, Issue::error_limit_);
    Env env = setup();
    std::string src;
    for (int i = 0; i < 50; ++i)
        src += "{#error e}";
    EXPECT_NO_THROW((void)pp(src, env));
    EXPECT_EQ(50, env.error_count());
    EXPECT_EQ(50u, codes().size());

    Issue::initialize(output());
    Issue::error_limit_ = 3;
    try {
        (void)pp(src, env);
        ADD_FAILURE() << "expected Issue::Exception";
    } catch (const Issue::Exception& e) {
        EXPECT_EQ(Issue::Code::TOO_MANY_ERRORS, e.code);
    }
    Issue::error_limit_ = 0;
    EXPECT_EQ(3, env.error_count());
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::ERROR_MESSAGE, Issue::Code::ERROR_MESSAGE,
                                        Issue::Code::ERROR_MESSAGE, Issue::Code::TOO_MANY_ERRORS}),
              codes());
}

// A -D of setup() that is rejected is counted in the Env (the other -D
// still apply); the next preprocess() starts from 0 again.
TEST_F(PreprocessTest, ErrorCountIncludesTheRejectedDefinesOfSetup) {
    Env env = setup({{"F(a,a)", "x"}, {"G", "1"}});
    EXPECT_EQ(1, env.error_count());
    EXPECT_EQ(Issue::Code::DUPLICATE_MACRO_PARAMETER, code());
    EXPECT_EQ("1", pp("G", env));
    EXPECT_EQ(0, env.error_count());
}

// A rejected -U (apply_undef_option) is counted in the Env like a -D.
TEST_F(PreprocessTest, ErrorCountIncludesTheRejectedUndef) {
    Env env = setup();
    EXPECT_EQ(0, env.error_count());
    apply_undef_option("1", env);
    EXPECT_EQ(1, env.error_count());
    EXPECT_EQ(1u, codes().size());
}

// A direct expand() call adds to the Env's count without a reset, however
// deeply the files it reads include each other (each error once).
TEST_F(PreprocessTest, ErrorCountAddsUpAcrossDirectExpandCalls) {
    Env env = setup();
    (void)pp("{#error a}", env);
    EXPECT_EQ(1, env.error_count());
    std::vector<Token> ots;
    expand(iec3_tokens_from_string("{#error b}", false), ots, env);
    EXPECT_EQ(2, env.error_count());
    const fs::path dir = fs::temp_directory_path() / "jiepp_t2_error_count";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    write_file(dir / "top.iec", "{#error c}\n{#error d}\n");
    expand((dir / "top.iec").generic_string(), Loader::LoadType::INCLUDE, ots, env);
    EXPECT_EQ(4, env.error_count());
    EXPECT_EQ(4u, codes().size());
#ifndef JIEPP_SANDBOX
    write_file(dir / "inner.iec", "{#error f}\n");
    write_file(dir / "outer.iec",
               "{#error e}\n{#include '" + (dir / "inner.iec").generic_string() + "'}\n");
    expand((dir / "outer.iec").generic_string(), Loader::LoadType::INCLUDE, ots, env);
    EXPECT_EQ(6, env.error_count());
    EXPECT_EQ(2u, codes().size());
#endif
    EXPECT_EQ(Issue::error_count_, env.error_count());
    fs::remove_all(dir, ec);
}
