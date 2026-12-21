#include "test_helper.hpp"
#include "env/issue.hpp"
#include <sstream>

class IssueTest : public JieppTest {};

TEST_F(IssueTest, IsSevere) {
    EXPECT_TRUE(Issue::is_severe(Issue::Code::FATAL));
    EXPECT_TRUE(Issue::is_severe(Issue::Code::OPERATION_NOT_ALLOWED));
    EXPECT_FALSE(Issue::is_severe(Issue::Code::FILE_NOT_FOUND));
    EXPECT_FALSE(Issue::is_severe(Issue::Code::WARNING_MESSAGE));
    EXPECT_FALSE(Issue::is_severe(Issue::Code::INFO_MESSAGE));
    EXPECT_TRUE(Issue::is_severe(Issue::Code::STACK_EXHAUSTED));
}

TEST_F(IssueTest, IsError) {
    EXPECT_TRUE(Issue::is_error(Issue::Code::FILE_NOT_FOUND));
    EXPECT_TRUE(Issue::is_error(Issue::Code::EXPR_TYPE_ERROR));
    EXPECT_TRUE(Issue::is_error(Issue::Code::ARG_SEPARATOR_MISSING));
    EXPECT_FALSE(Issue::is_error(Issue::Code::FATAL));
    EXPECT_FALSE(Issue::is_error(Issue::Code::WARNING_MESSAGE));
    EXPECT_FALSE(Issue::is_error(Issue::Code::INFO_MESSAGE));
}

TEST_F(IssueTest, IsWarning) {
    EXPECT_TRUE(Issue::is_warning(Issue::Code::WARNING_MESSAGE));
    EXPECT_TRUE(Issue::is_warning(Issue::Code::INVALID_PRAGMA_STYLE_OPERAND));
    EXPECT_TRUE(Issue::is_warning(Issue::Code::MISSING_WHITESPACE_AFTER_MACRO_NAME));
    EXPECT_TRUE(Issue::is_warning(Issue::Code::EXTRA_TOKENS_AT_END_OF_DIRECTIVE));
    EXPECT_TRUE(Issue::is_warning(Issue::Code::VA_OPT_OUTSIDE_VARIADIC_MACRO));
    EXPECT_FALSE(Issue::is_warning(Issue::Code::FILE_NOT_FOUND));
    EXPECT_FALSE(Issue::is_warning(Issue::Code::FATAL));
    EXPECT_FALSE(Issue::is_warning(Issue::Code::INFO_MESSAGE));
}

TEST_F(IssueTest, IsInfo) {
    EXPECT_TRUE(Issue::is_info(Issue::Code::INFO_MESSAGE));
    EXPECT_FALSE(Issue::is_info(Issue::Code::WARNING_MESSAGE));
    EXPECT_FALSE(Issue::is_info(Issue::Code::FILE_NOT_FOUND));
    EXPECT_FALSE(Issue::is_info(Issue::Code::FATAL));
}

TEST_F(IssueTest, IsFatal) {
    EXPECT_TRUE(Issue::is_fatal(Issue::Code::FATAL));
    EXPECT_FALSE(Issue::is_fatal(Issue::Code::FILE_NOT_FOUND));
}

TEST_F(IssueTest, Codename) {
    EXPECT_EQ("FILE_NOT_FOUND", Issue::codename(Issue::Code::FILE_NOT_FOUND));
    EXPECT_EQ("EXPR_TYPE_ERROR", Issue::codename(Issue::Code::EXPR_TYPE_ERROR));
    EXPECT_EQ("FATAL", Issue::codename(Issue::Code::FATAL));
    EXPECT_EQ("STACK_EXHAUSTED", Issue::codename(Issue::Code::STACK_EXHAUSTED));
}

TEST_F(IssueTest, RetiredCode3Unassigned) {
    // PP03 was retired (U3); the enum value is no longer assigned to any
    // code, so codename() falls through to the empty default.
    EXPECT_EQ("", Issue::codename(Issue::Code(3)));
}

TEST_F(IssueTest, Initialize) {
    std::ostringstream local_stream;
    Issue::initialize(local_stream);
    Issue::push({1, "test.iec"});
    EXPECT_THROW(ISSUE(FILE_NOT_FOUND), Issue::Exception);
    Issue::pop();
    EXPECT_FALSE(local_stream.str().empty());
}

TEST_F(IssueTest, SetOutput) {
    std::ostringstream local_stream;
    Issue::set_output(local_stream);
    Issue::push({1, "test.iec"});
    EXPECT_THROW(ISSUE(FILE_NOT_FOUND), Issue::Exception);
    Issue::pop();
    EXPECT_FALSE(local_stream.str().empty());
}

TEST_F(IssueTest, PushPopTop) {
    Issue::LocationEntry loc{42, "foo.iec"};
    Issue::push(loc);
    EXPECT_EQ(42, Issue::top().first);
    EXPECT_EQ("foo.iec", Issue::top().second);
    auto popped = Issue::pop();
    EXPECT_EQ(42, popped.first);
    EXPECT_EQ("foo.iec", popped.second);
    //
    auto empty = Issue::pop();
    EXPECT_EQ(1, empty.first);
    EXPECT_EQ("<unknown location>", empty.second);
}

TEST_F(IssueTest, FilepathAndLineno) {
    Issue::push({10, "bar.iec"});
    EXPECT_EQ("bar.iec", Issue::filepath());
    EXPECT_EQ(10, Issue::lineno());
    Issue::pop();
    //
    EXPECT_EQ("<unknown location>", Issue::filepath());
    EXPECT_EQ(1, Issue::lineno());


}

TEST_F(IssueTest, AddIgnoring) {
    // EXPR_TYPE_ERROR (PP50) is an ordinary ERROR code: add_ignoring() works
    // for it. (FILE_NOT_FOUND used to be tested here; PP10-PP14 can no longer
    // be ignored, see AddIgnoringHasNoEffectOnFileCodes.)
    EXPECT_FALSE(Issue::is_ignored(Issue::Code::EXPR_TYPE_ERROR));
    Issue::add_ignoring(Issue::Code::EXPR_TYPE_ERROR);
    EXPECT_TRUE(Issue::is_ignored(Issue::Code::EXPR_TYPE_ERROR));
}

TEST_F(IssueTest, AddIgnoringHasNoEffectOnFileCodes) {
    // PP10-PP14 cannot be suppressed (SPEC 10): add_ignoring() accepts the
    // call but is_ignored() stays false.
    EXPECT_FALSE(Issue::is_ignored(Issue::Code::FILE_NOT_FOUND));
    Issue::add_ignoring(Issue::Code::FILE_NOT_FOUND);
    EXPECT_FALSE(Issue::is_ignored(Issue::Code::FILE_NOT_FOUND));
}

TEST_F(IssueTest, AbortSet) {
    // SEVERE, PP10-PP14, PP60-PP61 and PP70-PP76 stop processing
    EXPECT_TRUE(Issue::aborts(Issue::Code::FATAL));
    EXPECT_TRUE(Issue::aborts(Issue::Code::OPERATION_NOT_ALLOWED));
    EXPECT_TRUE(Issue::aborts(Issue::Code::TOO_MANY_ERRORS));
    EXPECT_TRUE(Issue::aborts(Issue::Code::FILE_ERROR));
    EXPECT_TRUE(Issue::aborts(Issue::Code::FILE_NOT_FOUND));
    EXPECT_TRUE(Issue::aborts(Issue::Code::MAX_INCLUDE_DEPTH_EXCEEDED));
    EXPECT_TRUE(Issue::aborts(Issue::Code::INVALID_COMMAND));
    EXPECT_TRUE(Issue::aborts(Issue::Code::INCLUDE_TARGET_IS_DIRECTORY));
    EXPECT_TRUE(Issue::aborts(Issue::Code::MAX_EXPANSION_DEPTH_EXCEEDED));
    EXPECT_TRUE(Issue::aborts(Issue::Code::MAX_IF_NESTING_EXCEEDED));
    EXPECT_TRUE(Issue::aborts(Issue::Code::UNKNOWN_OPTION));
    EXPECT_TRUE(Issue::aborts(Issue::Code::INVALID_OPTION_VALUE));
    EXPECT_TRUE(Issue::aborts(Issue::Code::MISSING_OPTION_VALUE));
    EXPECT_TRUE(Issue::aborts(Issue::Code::INVALID_MACRO_DEF));
    EXPECT_TRUE(Issue::aborts(Issue::Code::RECURSION_LIMIT_RANGE));
    EXPECT_TRUE(Issue::aborts(Issue::Code::THREAD_CREATE_FAILED));
    EXPECT_TRUE(Issue::aborts(Issue::Code::STACK_LIMIT_FAILED));
    // Every other ERROR is counted instead
    EXPECT_FALSE(Issue::aborts(Issue::Code::EXPR_TYPE_ERROR));
    EXPECT_FALSE(Issue::aborts(Issue::Code::UNKNOWN_DIRECTIVE));
    EXPECT_FALSE(Issue::aborts(Issue::Code::INVALID_PARAMETER_VALUE));
    EXPECT_FALSE(Issue::aborts(Issue::Code::SANDBOX_RESTRICTED_DIRECTIVE));
    EXPECT_FALSE(Issue::aborts(Issue::Code::ERROR_MESSAGE));
    // WARNING and INFO codes never stop processing
    EXPECT_FALSE(Issue::aborts(Issue::Code::WARNING_MESSAGE));
    EXPECT_FALSE(Issue::aborts(Issue::Code::INFO_MESSAGE));
}

// Every code with an id in 70-79 (CLI/Option) must stop processing: option.cpp
// reads argv[++i] after reporting, so counting and going on would be undefined.
TEST_F(IssueTest, CliCodesAbort) {
    int checked = 0;
#define JIEPP_ISSUE_CODE(name, id, severity, message, description) \
    if ((id) >= 70 && (id) <= 79) {                                   \
        EXPECT_TRUE(Issue::aborts(Issue::Code::name)) << #name;       \
        ++checked;                                                    \
    }
#include "env/issue_codes.def"
#undef JIEPP_ISSUE_CODE
    EXPECT_GT(checked, 0);
}

TEST_F(IssueTest, HappenError) {
    Issue::push({1, "test.iec"});
    EXPECT_THROW(ISSUE(FILE_NOT_FOUND), Issue::Exception);
    EXPECT_EQ("test.iec:1.0: error: PP11: No such file or directory", message());
    Issue::pop();
}

TEST_F(IssueTest, HappenWarning) {
    Issue::push({1, "test.iec"});
    EXPECT_NO_THROW(ISSUE(WARNING_MESSAGE));
    EXPECT_EQ("test.iec:1.0: warning: PP92: ''", message());
    Issue::pop();
}

TEST_F(IssueTest, HappenInfo) {
    Issue::push({1, "test.iec"});
    EXPECT_NO_THROW(ISSUE(INFO_MESSAGE));
    EXPECT_EQ("test.iec:1.0: info: PP93: ''", message());
    Issue::pop();
}

TEST_F(IssueTest, HappenSevere) {
    Issue::push({1, "test.iec"});
    EXPECT_THROW(ISSUE(OPERATION_NOT_ALLOWED), Issue::Exception);
    EXPECT_EQ("test.iec:1.0: error: PP02: Operation not allowed", message());
    Issue::pop();
}

TEST_F(IssueTest, SevereBypassesIgnore) {
    Issue::push({1, "test.iec"});
    Issue::add_ignoring(Issue::Code::OPERATION_NOT_ALLOWED);
    EXPECT_THROW(ISSUE(OPERATION_NOT_ALLOWED), Issue::Exception);
    EXPECT_EQ("test.iec:1.0: error: PP02: Operation not allowed", message());
    Issue::pop();
}

TEST_F(IssueTest, Fatal) {
    Issue::push({1, "test.iec"});
    EXPECT_THROW(Issue::fatal(), Issue::Exception);
    EXPECT_EQ("test.iec:1.0: error: PP01: A fatal error occurred.", message());
    Issue::pop();
}

TEST_F(IssueTest, LineGuard) {
    EXPECT_EQ("<unknown location>", Issue::filepath());
    {
        Issue::LineGuard g(5, std::string("guarded.iec"));
        EXPECT_EQ(5, Issue::lineno());
        EXPECT_EQ("guarded.iec", Issue::filepath());
    }
    EXPECT_EQ("<unknown location>", Issue::filepath());
    EXPECT_EQ(1, Issue::lineno());
}

TEST_F(IssueTest, IgnoringRAII) {
    Issue::push({1, "test.iec"});
    EXPECT_FALSE(Issue::is_ignored(Issue::Code::EXPR_TYPE_ERROR));
    {
        // Scope: EXPR_TYPE_ERROR is ignorable; FILE_NOT_FOUND (PP11) is
        // accepted by the guard but never reported as ignored (SPEC 10).
        Issue::Ignoring guard({Issue::Code::EXPR_TYPE_ERROR, Issue::Code::FILE_NOT_FOUND});
        EXPECT_TRUE(Issue::is_ignored(Issue::Code::EXPR_TYPE_ERROR));
        EXPECT_FALSE(Issue::is_ignored(Issue::Code::FILE_NOT_FOUND));
        // An ignored code emits nothing
        EXPECT_NO_THROW(ISSUE(EXPR_TYPE_ERROR));
        EXPECT_TRUE(empty());
    }
    // Restored: EXPR_TYPE_ERROR is reported (and counted) again
    EXPECT_FALSE(Issue::is_ignored(Issue::Code::EXPR_TYPE_ERROR));
    EXPECT_NO_THROW(ISSUE(EXPR_TYPE_ERROR));
    EXPECT_EQ(Issue::Code::EXPR_TYPE_ERROR, code());
    EXPECT_EQ(1, Issue::error_count_);
    Issue::pop();
}

// ---- -w / -Werror tests ----

TEST_F(IssueTest, SuppressWarningsKeepsErrors) {
    Issue::push({1, "test.iec"});
    Issue::suppress_warnings_ = true;
    // WARNING suppressed
    EXPECT_NO_THROW(ISSUE(WARNING_MESSAGE));
    EXPECT_TRUE(empty());
    // ERROR not suppressed
    EXPECT_THROW(ISSUE(FILE_NOT_FOUND), Issue::Exception);
    EXPECT_EQ("test.iec:1.0: error: PP11: No such file or directory", message());
    Issue::pop();
}

TEST_F(IssueTest, WerrorPromotion) {
    Issue::push({1, "test.iec"});
    Issue::werror_ = true;
    // WARNING with -Werror: promoted to error, counted, not thrown
    EXPECT_NO_THROW(ISSUE(WARNING_MESSAGE));
    EXPECT_EQ("test.iec:1.0: error: PP92: ''", message());
    EXPECT_EQ(1, Issue::error_count_);
}

TEST_F(IssueTest, WerrorDoesNotAffectErrors) {
    Issue::push({1, "test.iec"});
    Issue::werror_ = true;
    // ERROR code: should behave exactly as before
    EXPECT_THROW(ISSUE(FILE_NOT_FOUND), Issue::Exception);
    EXPECT_EQ("test.iec:1.0: error: PP11: No such file or directory", message());
}

// ---- E0/E7: counting errors and going on ----
//
// Only a code in the abort set (Issue::aborts()) throws; every other ERROR
// is counted in error_count_ and processing goes on.

TEST_F(IssueTest, CountsNonAbortErrorInsteadOfThrowing) {
    Issue::push({1, "test.iec"});
    EXPECT_EQ(0, Issue::error_count_);
    // EXPR_TYPE_ERROR is ERROR-severity but not in the abort set: counted
    // instead of thrown.
    EXPECT_NO_THROW(ISSUE(EXPR_TYPE_ERROR));
    EXPECT_EQ("test.iec:1.0: error: PP50: Type error in expression", message());
    EXPECT_EQ(1, Issue::error_count_);
    Issue::pop();
}

TEST_F(IssueTest, AbortSetCodeThrowsNotCounted) {
    Issue::push({1, "test.iec"});
    EXPECT_THROW(ISSUE(FILE_NOT_FOUND), Issue::Exception);
    // The aborting code itself is not counted: only the codes that let
    // processing go on are.
    EXPECT_EQ(0, Issue::error_count_);
    // It is still reported.
    EXPECT_EQ("test.iec:1.0: error: PP11: No such file or directory", message());
    Issue::pop();
}

TEST_F(IssueTest, SevereThrowsNotCounted) {
    Issue::push({1, "test.iec"});
    EXPECT_THROW(Issue::fatal(), Issue::Exception);
    EXPECT_EQ(0, Issue::error_count_);
    EXPECT_EQ("test.iec:1.0: error: PP01: A fatal error occurred.", message());
    Issue::pop();
}

TEST_F(IssueTest, WerrorPromotedWarningCountedNotThrown) {
    // E0: a -Werror-promoted WARNING is judged by its own original code,
    // not by the fact that it was promoted -- WARNING_MESSAGE is not in the
    // abort set, so it is counted rather than thrown.
    Issue::push({1, "test.iec"});
    Issue::werror_ = true;
    EXPECT_NO_THROW(ISSUE(WARNING_MESSAGE));
    EXPECT_EQ(1, Issue::error_count_);
    EXPECT_EQ("test.iec:1.0: error: PP92: ''", message());
    Issue::pop();
}

TEST_F(IssueTest, IgnoredNotCounted) {
    // E2: a {#ignore}'d diagnostic is neither displayed nor counted.
    Issue::push({1, "test.iec"});
    Issue::add_ignoring(Issue::Code::EXPR_TYPE_ERROR);
    EXPECT_NO_THROW(ISSUE(EXPR_TYPE_ERROR));
    EXPECT_EQ(0, Issue::error_count_);
    Issue::pop();
}

TEST_F(IssueTest, SilentStillCounts) {
    // E2: --silent suppresses the printed diagnostic but not the count.
    Issue::push({1, "test.iec"});
    Issue::silent_ = true;
    EXPECT_NO_THROW(ISSUE(EXPR_TYPE_ERROR));
    EXPECT_EQ(1, Issue::error_count_);
    EXPECT_TRUE(empty());
    Issue::pop();
}

// CountInto adds each counted ERROR to one more counter (an Env's) for its
// scope, besides error_count_; guards nest, and the innermost one gets the
// count; each restores the previous counter on exit, also on an exception.
TEST_F(IssueTest, CountIntoAddsToItsCounterAndRestoresOnScopeExit) {
    Issue::push({1, "test.iec"});
    int outer = 0;
    int inner = 0;
    EXPECT_EQ(nullptr, Issue::error_sink_);
    {
        Issue::CountInto count_outer(outer);
        EXPECT_EQ(&outer, Issue::error_sink_);
        ISSUE(EXPR_TYPE_ERROR);
        {
            Issue::CountInto count_inner(inner);
            EXPECT_EQ(&inner, Issue::error_sink_);
            ISSUE(EXPR_TYPE_ERROR);
            ISSUE(EXPR_TYPE_ERROR);
            // Not an ERROR: not counted anywhere.
            ISSUE(WARNING_MESSAGE);
        }
        EXPECT_EQ(&outer, Issue::error_sink_);
        try {
            Issue::CountInto count_inner(inner);
            ISSUE(EXPR_TYPE_ERROR);
            // An abort code is not counted either.
            ISSUE(FILE_NOT_FOUND);
            ADD_FAILURE() << "expected Issue::Exception";
        } catch (const Issue::Exception& e) {
            EXPECT_EQ(Issue::Code::FILE_NOT_FOUND, e.code);
        }
        EXPECT_EQ(&outer, Issue::error_sink_);
    }
    EXPECT_EQ(nullptr, Issue::error_sink_);
    // Outside every guard only error_count_ grows.
    ISSUE(EXPR_TYPE_ERROR);
    EXPECT_EQ(1, outer);
    EXPECT_EQ(3, inner);
    EXPECT_EQ(5, Issue::error_count_);
    EXPECT_EQ(7u, codes().size());
    Issue::pop();
}

TEST_F(IssueTest, InitializeResetsErrorCount) {
    Issue::push({1, "test.iec"});
    EXPECT_NO_THROW(ISSUE(EXPR_TYPE_ERROR));
    EXPECT_EQ(1, Issue::error_count_);
    EXPECT_EQ(Issue::Code::EXPR_TYPE_ERROR, code());
    std::ostringstream local_stream;
    Issue::initialize(local_stream);
    EXPECT_EQ(0, Issue::error_count_);
    EXPECT_EQ(nullptr, Issue::error_sink_);
}

// ---- B1: library API usable without a prior Issue::initialize() call ----
//
// Issue::initialize() is only ever called by main() (src/jiepp/main.cpp) in
// the real CLI process; a library caller that links jiepp_lib directly and
// calls setup() + preprocess()/preprocess_text() without separately calling
// Issue::initialize() first used to crash the whole process with a silent
// stack overflow on the very first diagnostic (Issue::top() on an empty
// loc_stack_ -> FATAL() -> Issue::fatal() -> happen() -> filepath() -> top()
// -> ... unbounded recursion, verified against the shipped release
// build). loc_stack_.clear() below
// mirrors that "never initialized" process state (the only state that
// matters for this bug) without needing a dedicated test-only reset, since
// Issue::loc_stack_ is itself a public static member.

TEST_F(IssueTest, SetupWorksWithoutPriorInitialize) {
    // Simulate a fresh process that never called Issue::initialize(): the
    // JieppTest fixture's own SetUp() already called it once, so undo just
    // the part that matters (the empty loc_stack_ from before initialize()
    // ever ran).
    Issue::loc_stack_.clear();
    ASSERT_TRUE(Issue::loc_stack_.empty());

    // setup() itself must not crash: B1's repro showed the very first
    // diagnostic (even from setup()'s own -D/predefine_macros handling)
    // could already trigger the recursion before preprocess() ever runs.
    Env env;
    ASSERT_NO_THROW(env = setup());
    EXPECT_FALSE(Issue::loc_stack_.empty());
}

TEST_F(IssueTest, PreprocessTextWorksWithoutPriorInitializeAndStillWarns) {
    // Same "never initialized" simulation as above, but through the full
    // public API: setup() + preprocess_text(), with input that raises a
    // PP35 (MACRO_REDEFINED) warning -- exactly B1's repro input. Before the
    // fix this crashed the process (STATUS_STACK_OVERFLOW, no output at
    // all) instead of reaching this assertion.
    Issue::loc_stack_.clear();
    ASSERT_TRUE(Issue::loc_stack_.empty());

    Env env = setup();
    std::string out;
    ASSERT_NO_THROW(out = preprocess_text("{#define X 1}\n{#define X 2}\n", env));

    // Normal preprocessing output: both {#define} directive lines are
    // consumed (no directive text leaks into the output).
    EXPECT_EQ(std::string::npos, out.find("#define"));

    // The PP35 warning was printed (not swallowed, not crashed past).
    auto cs = codes();
    ASSERT_EQ(1u, cs.size());
    EXPECT_EQ(Issue::Code::MACRO_REDEFINED, cs.front());
}

TEST_F(IssueTest, EmptyStackFatalThrowsInsteadOfRecursing) {
    // B1 defensive fix: happen()'s own location rendering must not call
    // filepath()/lineno() (which call top(), which calls FATAL() on an
    // empty stack) while loc_stack_ is itself empty -- that chain is exactly
    // how a single misuse used to turn into unbounded recursion. With the
    // fix, Issue::fatal() on an empty stack still reports (with a literal
    // placeholder location) and still throws, it just does not recurse.
    Issue::loc_stack_.clear();
    ASSERT_TRUE(Issue::loc_stack_.empty());

    EXPECT_THROW(Issue::fatal(), Issue::Exception);
    EXPECT_THAT(message(), ::testing::HasSubstr("PP01"));
}

// A default-off code (PP54, -Wundef) prints nothing, counts nothing and
// throws nothing until enable() is called.
TEST_F(IssueTest, DefaultOffCodeNeedsEnable) {
    IssueStateReset reset;
    Issue::initialize(output());
    EXPECT_TRUE(Issue::is_default_off(Issue::Code::UNDEFINED_IDENTIFIER));
    EXPECT_FALSE(Issue::is_default_off(Issue::Code::MACRO_REDEFINED));
    EXPECT_FALSE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));
    EXPECT_TRUE(Issue::is_enabled(Issue::Code::MACRO_REDEFINED));

    Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER, "FOO");
    EXPECT_TRUE(empty());

    Issue::enable(Issue::Code::UNDEFINED_IDENTIFIER);
    EXPECT_TRUE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));
    Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER, "FOO");
    EXPECT_THAT(message(), ::testing::HasSubstr(
        "warning: PP54: 'FOO' is not defined, evaluates to 0"));

    // Without a context the generic text is used.
    Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER);
    EXPECT_THAT(message(), ::testing::HasSubstr("warning: PP54: Identifier is not defined, evaluates to 0"));
}

TEST_F(IssueTest, InitializeResetsEnabled) {
    IssueStateReset reset;
    Issue::enable(Issue::Code::UNDEFINED_IDENTIFIER);
    ASSERT_TRUE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));
    Issue::initialize(output());
    EXPECT_FALSE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));
    Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER, "FOO");
    EXPECT_TRUE(empty());
}

// add_werror() enables the code and promotes only that code; initialize()
// clears both sets.
TEST_F(IssueTest, AddWerrorPromotesOnlyThatCode) {
    IssueStateReset reset;
    Issue::initialize(output());
    Issue::add_werror(Issue::Code::UNDEFINED_IDENTIFIER);
    EXPECT_TRUE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));

    Issue::push({1, "test.iec"});
    EXPECT_NO_THROW(Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER, "FOO"));
    EXPECT_EQ("test.iec:1.0: error: PP54: 'FOO' is not defined, evaluates to 0", message());
    EXPECT_EQ(1, Issue::error_count_);

    // Another warning is not promoted.
    EXPECT_NO_THROW(Issue::happen(Issue::Code::MACRO_REDEFINED, "X"));
    EXPECT_THAT(message(), ::testing::HasSubstr("warning: PP35"));

    Issue::initialize(output());
    EXPECT_FALSE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));
    EXPECT_NO_THROW(Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER, "FOO"));
    EXPECT_TRUE(empty());
    Issue::enable(Issue::Code::UNDEFINED_IDENTIFIER);
    EXPECT_NO_THROW(Issue::happen(Issue::Code::UNDEFINED_IDENTIFIER, "FOO"));
    EXPECT_THAT(message(), ::testing::HasSubstr("warning: PP54"));
}

// ensure_location_stack() (setup()) must not reset the enabled set.
TEST_F(IssueTest, EnsureLocationStackKeepsEnabled) {
    IssueStateReset reset;
    Issue::enable(Issue::Code::UNDEFINED_IDENTIFIER);
    Issue::ensure_location_stack();
    EXPECT_TRUE(Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER));
}

// ---- P2-4: --error-limit (PP65) ----
//
// error_limit_ is 0 (no limit) unless a caller sets it. N counted errors
// are allowed; the next ERROR that would be counted is not printed, PP65 is
// printed (SEVERE, at the location of that error) and processing stops.

class IssueErrorLimitTest : public JieppTest {
protected:
    void SetUp() override {
        JieppTest::SetUp();
        Issue::push({5, "lim.iec"});
        Issue::error_limit_ = 3;
    }
    void TearDown() override {
        Issue::error_limit_ = 0;
        JieppTest::TearDown();
    }
};

TEST_F(IssueErrorLimitTest, StopsInsteadOfTheFourthError) {
    for (int i = 0; i < 3; ++i)
        EXPECT_NO_THROW(Issue::happen(Issue::Code::INVALID_EXPRESSION, "e" + std::to_string(i)));
    EXPECT_EQ(3, Issue::error_count_);
    try {
        Issue::happen(Issue::Code::INVALID_EXPRESSION, "e3");
        ADD_FAILURE() << "expected Issue::Exception";
    } catch (const Issue::Exception& e) {
        EXPECT_EQ(Issue::Code::TOO_MANY_ERRORS, e.code);
    }
    // The stopped error itself is not printed or counted.
    EXPECT_EQ(3, Issue::error_count_);
    const auto ms = messages();
    ASSERT_EQ(4u, ms.size());
    EXPECT_EQ(std::string::npos, ms[3].find("e3"));
    EXPECT_NE(std::string::npos, ms[3].find("lim.iec:5.0: error: PP65: Too many errors emitted, stopping now"))
        << ms[3];
    EXPECT_NE(std::string::npos, ms[3].find("limit 3; use --error-limit N to raise it (0 = no limit)"))
        << ms[3];
}

TEST_F(IssueErrorLimitTest, ExactlyNErrorsNoPP65) {
    for (int i = 0; i < 3; ++i)
        Issue::happen(Issue::Code::INVALID_EXPRESSION, "e");
    EXPECT_EQ(3, Issue::error_count_);
    EXPECT_EQ(3u, messages().size());
}

TEST_F(IssueErrorLimitTest, ZeroIsUnlimited) {
    Issue::error_limit_ = 0;
    for (int i = 0; i < 50; ++i) {
        EXPECT_NO_THROW(Issue::happen(Issue::Code::INVALID_EXPRESSION, "e"));
        EXPECT_EQ(Issue::Code::INVALID_EXPRESSION, code()) << i;
    }
    EXPECT_EQ(50, Issue::error_count_);
}

TEST_F(IssueErrorLimitTest, IgnoredAndWarningsNotCounted) {
    Issue::add_ignoring(Issue::Code::INVALID_EXPRESSION);
    for (int i = 0; i < 20; ++i) {
        EXPECT_NO_THROW(Issue::happen(Issue::Code::INVALID_EXPRESSION, "ignored"));
        EXPECT_NO_THROW(Issue::happen(Issue::Code::MACRO_REDEFINED, "warning"));
        EXPECT_NO_THROW(Issue::happen(Issue::Code::INFO_MESSAGE, "info"));
        // The ignored one is not printed; the warning and the info are.
        EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::MACRO_REDEFINED,
                                            Issue::Code::INFO_MESSAGE}),
                  codes()) << i;
    }
    EXPECT_EQ(0, Issue::error_count_);
}

TEST_F(IssueErrorLimitTest, PromotedWarningsCounted) {
    Issue::werror_ = true;
    for (int i = 0; i < 3; ++i)
        Issue::happen(Issue::Code::MACRO_REDEFINED, "w");
    EXPECT_EQ(3, Issue::error_count_);
    try {
        Issue::happen(Issue::Code::MACRO_REDEFINED, "w");
        ADD_FAILURE() << "expected Issue::Exception";
    } catch (const Issue::Exception& e) {
        EXPECT_EQ(Issue::Code::TOO_MANY_ERRORS, e.code);
    }
    // The three promoted warnings, then PP65 instead of the fourth.
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::MACRO_REDEFINED, Issue::Code::MACRO_REDEFINED,
                                        Issue::Code::MACRO_REDEFINED, Issue::Code::TOO_MANY_ERRORS}),
              codes());
}

// An abort code (PP11 here) at the limit keeps its own code: it stops the
// run itself, and PP65 would only hide the more specific diagnostic.
TEST_F(IssueErrorLimitTest, AbortCodeAtLimitKeepsItsOwnCode) {
    for (int i = 0; i < 3; ++i)
        Issue::happen(Issue::Code::INVALID_EXPRESSION, "e");
    try {
        Issue::happen(Issue::Code::FILE_NOT_FOUND, "x.iec");
        ADD_FAILURE() << "expected Issue::Exception";
    } catch (const Issue::Exception& e) {
        EXPECT_EQ(Issue::Code::FILE_NOT_FOUND, e.code);
    }
    // The PP11 is printed, and no PP65.
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::INVALID_EXPRESSION,
                                        Issue::Code::INVALID_EXPRESSION,
                                        Issue::Code::INVALID_EXPRESSION,
                                        Issue::Code::FILE_NOT_FOUND}),
              codes());
}

TEST_F(IssueErrorLimitTest, IgnorePP65HasNoEffect) {
    Issue::add_ignoring(Issue::Code::TOO_MANY_ERRORS);
    for (int i = 0; i < 3; ++i)
        Issue::happen(Issue::Code::INVALID_EXPRESSION, "e");
    EXPECT_THROW(Issue::happen(Issue::Code::INVALID_EXPRESSION, "e"), Issue::Exception);
    // PP65 is printed in spite of {#ignore}.
    EXPECT_EQ((std::vector<Issue::Code>{Issue::Code::INVALID_EXPRESSION,
                                        Issue::Code::INVALID_EXPRESSION,
                                        Issue::Code::INVALID_EXPRESSION,
                                        Issue::Code::TOO_MANY_ERRORS}),
              codes());
}

TEST_F(IssueErrorLimitTest, InitializeResetsTheLimit) {
    Issue::initialize(output());
    EXPECT_EQ(0, Issue::error_limit_);
}
