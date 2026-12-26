#include "test_helper.hpp"
#include "jiepp_command_test_helper.hpp"
#include "jiepp/jiepp.hpp"
#include "jiepp/option.hpp"

#include <cstdlib>
#include <regex>

static const fs::path I_DIR = "tests/jiepp/input";
static const fs::path O_DIR = "tests/jiepp/output";
// C8: actual (not golden) e2e output goes under the build tree, not into the
// source tree's input directory -- keeps the source tree clean after a test
// run and lets a Debug and a Release ctest run without racing on the same
// files (each build directory has its own e2e-actual/). Created on first use
// below, since CMake does not pre-create it.
static const fs::path ACTUAL_ROOT_DIR = JIEPP_E2E_ACTUAL_DIR;

// Several tests run the same testid (for example "include"), and `ctest -j`
// runs each test in its own process, so a path derived from the testid alone
// would be written by several processes at once. Put every test's actual
// output in a subdirectory named after the current gtest test
// (e2e-actual/<TestName>/<testid>.piec) so the paths never collide while the
// files stay inspectable after a run.
static fs::path actual_dir() {
    const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
    if (info == nullptr)
        return ACTUAL_ROOT_DIR;
    return ACTUAL_ROOT_DIR / info->name();
}

// Strip the Debug build's source location suffix from diagnostics. The suffix
// is "@<source file>:<line>" at the very end of a diagnostic line
// (PlainTextMessage in src/env/issue_message.cpp, #ifndef NDEBUG; the source
// file is a .cpp, or constfold.y / constfold.l for expression diagnostics).
// Like PlainTextMessage::strip_source_location(), the suffix starts at the
// last '@' of the line, so an '@' earlier in the message text is left alone
// (an '@' in the checkout path itself is not supported, there either).
static std::string strip_debug_suffix(const std::string& text) {
    static const std::regex suffix(R"(@[^@\n]*:\d+(?=\r?\n|$))");
    return std::regex_replace(text, suffix, "");
}

// The value of environment variable `name`, or "" if it is not set.
static std::string env_value(const char* name) {
#ifdef _WIN32
    // The MSVC CRT deprecates getenv (-Wdeprecated-declarations, an error
    // under CI's warnings-as-errors).
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
        return {};
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

// JIEPP_UPDATE_GOLDEN=1 makes run_e2e() write its actual output over the
// goldens in tests/jiepp/output/ before comparing (see CONTRIBUTING.md). Any
// other value, or none, leaves the goldens untouched. A test that wrote a
// golden fails, so a ctest run that keeps the variable set cannot pass while
// hiding a regression; a non-empty CI (GitHub Actions sets CI=true) refuses
// the mode altogether.
static bool update_golden_requested() {
    if (env_value("JIEPP_UPDATE_GOLDEN") != "1")
        return false;
    if (!env_value("CI").empty()) {
        ADD_FAILURE() << "JIEPP_UPDATE_GOLDEN=1 is refused because CI is set: "
                         "goldens are updated locally, not in CI";
        return false;
    }
    return true;
}

// Writes `content` to the golden `golden` byte for byte, unless the golden
// already holds exactly those bytes, and prints the path of a golden it
// wrote. Returns whether it wrote. Skipping unchanged goldens keeps their
// timestamps, and a test whose goldens were all unchanged still passes.
static bool update_golden(const fs::path& golden, const std::string& content) {
    if (fs::exists(golden) && read_file(golden) == content)
        return false;
    if (!golden.parent_path().empty())
        fs::create_directories(golden.parent_path());
    std::ofstream f(golden, std::ios::binary);
    f << content;
    f.close();
    if (!f) {
        ADD_FAILURE() << "failed to write golden: " << golden.generic_string();
        return false;
    }
    std::cout << "updated golden: " << golden.generic_string() << std::endl;
    return true;
}

// Like update_golden(), from an actual output file of run_e2e(), optionally
// with the Debug suffix stripped (for .log). A missing actual file is a
// failure, not an empty golden.
static bool update_golden_from(const fs::path& golden, const fs::path& actual,
                               bool strip_debug = false) {
    if (!fs::exists(actual)) {
        ADD_FAILURE() << "no actual output to update golden from: " << actual.generic_string();
        return false;
    }
    const std::string content = read_file(actual);
    return update_golden(golden, strip_debug ? strip_debug_suffix(content) : content);
}

static void run_e2e(const std::string& testid,
                    const std::vector<std::string>& syspaths = {},
                    const std::vector<std::pair<std::string,std::string>>& macros = {},
                    std::optional<std::string> pragma_style = std::nullopt,
                    bool remove_comments = false,
                    int max_include_depth = -1,
                    bool dM = false,
                    const std::vector<std::string>& include_files = {},
                    const std::vector<std::string>& undef_macros = {},
                    bool suppress_warnings = false,
                    bool werror = false)
{
    fs::current_path(jiepp_root_dir());

    fs::path input_filepath = I_DIR / (testid + ".iec");
    if (!fs::exists(input_filepath))
        FAIL() << "Input file does not exist for testid: " << testid << "; " << input_filepath.generic_string();

    // C8: testid may itself contain subdirectory components (e.g. "dM/dM"),
    // which tests/jiepp/input already has checked in; e2e-actual/ does not,
    // so create them here.
    const fs::path actual_base = actual_dir();
    fs::path actual_testid_path = actual_base / testid;
    fs::create_directories(actual_testid_path.parent_path());
    std::string actual_out_filepath = (actual_base / (testid + ".piec")).generic_string();
    std::string actual_log_filepath = (actual_base / (testid + ".log")).generic_string();
    std::string actual_dep_filepath = (actual_base / (testid + ".d")).generic_string();

    // e2e-actual/ survives between runs: remove this run's .piec and .d
    // first, so a jiepp that exits 0 without writing them cannot pass by
    // comparing the previous run's files (the .log is truncated below).
    for (const std::string& stale : {actual_out_filepath, actual_dep_filepath}) {
        std::error_code ec;
        fs::remove(stale, ec);
        if (ec)
            FAIL() << "cannot remove previous actual output: " << stale << ": " << ec.message();
    }

    std::ofstream actual_log_file(actual_log_filepath, std::ios::binary);
    Issue::initialize(actual_log_file);

    const bool error_mode = testid.ends_with(".error");

    // Build define_macros strings
    std::vector<std::string> define_macros;
    for (const auto& [k, v] : macros)
        define_macros.push_back(k + "=" + v);

    JieppOptions opts;
    opts.input_filepaths = {input_filepath.generic_string()};
    opts.add_defines(define_macros);
    opts.syspaths = syspaths;
    opts.output_filepath = actual_out_filepath;
    opts.include_filepaths = include_files;
    opts.add_undefs(undef_macros);
    opts.suppress_warnings = suppress_warnings;
    opts.werror = werror;
    if (max_include_depth >= 0)
        opts.max_include_depth = max_include_depth;
    opts.pp_output_pragma_style = pragma_style;
    opts.remove_comments = remove_comments;
    opts.dM = dM;
    opts.dep_mode = DepMode::ALL;
    // B16 fix: -M/-MM alone now suppress the preprocessed output. This
    // harness always requests a dependency file (below) for golden-output
    // coverage, so it must also set -MD to keep "preprocessed output + dep
    // file" semantics and preserve every existing golden byte-for-byte.
    opts.MD = true;
    opts.dep_file = actual_dep_filepath;
    // With -MD and -o the default target is the -o path, which is under the
    // build tree here; the goldens keep the target of the plain case.
    opts.dep_targets = {{input_filepath.stem().string() + ".output"}};

    int rc = jiepp_command(opts);
    actual_log_file.close();

    // Goldens are written only where they are compared below: not at all if
    // the exit code is not the expected one, and .piec/.d only outside
    // error mode.
    const bool update_golden_mode = update_golden_requested();
    int goldens_written = 0;

    if (error_mode) {
        ASSERT_NE(rc, 0) << "expected error for testid: " << testid;
    } else {
        ASSERT_EQ(rc, 0) << "unexpected error for testid: " << testid;

        if (update_golden_mode) {
            goldens_written += update_golden_from(O_DIR / (testid + ".piec"), actual_out_filepath);
            goldens_written += update_golden_from(O_DIR / (testid + ".d"), actual_dep_filepath);
        }

        // Compare .piec (preprocessor output). Every golden must exist: a
        // missing one would otherwise read as "" (or skip the comparison)
        // and pass silently.
        fs::path expect_out_filepath = O_DIR / (testid + ".piec");
        ASSERT_TRUE(fs::exists(expect_out_filepath)) << "missing golden: " << expect_out_filepath.generic_string();
        // Likewise every actual output must exist: read_file() of a missing
        // file is "", which would match an empty golden.
        ASSERT_TRUE(fs::exists(actual_out_filepath)) << "no actual output: " << actual_out_filepath;
        std::string expect_out = read_file(expect_out_filepath);
        std::string actual_out = read_file(actual_out_filepath);
        EXPECT_EQ(expect_out, actual_out) << "out mismatch for: " << testid;

        // Compare .d (dependency file)
        fs::path expect_dep_filepath = O_DIR / (testid + ".d");
        EXPECT_TRUE(fs::exists(expect_dep_filepath)) << "missing golden: " << expect_dep_filepath.generic_string();
        EXPECT_TRUE(fs::exists(actual_dep_filepath)) << "no actual dependency file: " << actual_dep_filepath;
        if (fs::exists(expect_dep_filepath) && fs::exists(actual_dep_filepath)) {
            std::string expect_dep = read_file(expect_dep_filepath);
            std::string actual_dep = read_file(actual_dep_filepath);
            EXPECT_EQ(expect_dep, actual_dep) << "dep mismatch for: " << testid;
        }
    }

    fs::path expect_log_filepath = O_DIR / (testid + ".log");
    // Strip the Debug suffix before writing, so a golden written from a
    // Debug build holds no local source path either.
    if (update_golden_mode)
        goldens_written += update_golden_from(expect_log_filepath, actual_log_filepath,
                                              /*strip_debug=*/true);
    EXPECT_TRUE(fs::exists(expect_log_filepath)) << "missing golden: " << expect_log_filepath.generic_string();
    if (fs::exists(expect_log_filepath)) {
        std::string expect_log = read_file(expect_log_filepath);
        std::string actual_log = read_file(actual_log_filepath);
        // Strip debug suffixes before comparing
        expect_log = strip_debug_suffix(expect_log);
        actual_log = strip_debug_suffix(actual_log);
        EXPECT_EQ(expect_log, actual_log) << "log mismatch for: " << testid;
    }

    // The comparisons above trivially pass for a golden just written, so a
    // test that changed a golden must not pass.
    if (goldens_written > 0)
        ADD_FAILURE() << "updated " << goldens_written << " golden(s) of " << testid
                      << " (printed above); check them with git diff, then run again "
                         "without JIEPP_UPDATE_GOLDEN to confirm the test passes";
}

class JieppCommandTest : public JieppTest {};

TEST_F(JieppCommandTest, MultipleInputFilesRejected) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {"file1.iec", "file2.iec"};
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP13: Invalid command; 'multiple input files not supported'", message());
}

// ---- R4/C4: -D/-U are processed like {#define}/{#undef} ---------------

TEST_F(JieppCommandTest, DOptionRejectsNonIdentifierName) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_defines({"1=2"});
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP30: Invalid define syntax; "
              "'macro name must be an identifier: 1 2'",
              message());
}

TEST_F(JieppCommandTest, UOptionRejectsNonIdentifierName) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_undefs({"1"});
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP30: Invalid define syntax; "
              "'macro name must be an identifier: 1'",
              message());
}

TEST_F(JieppCommandTest, UOptionRejectsDefined) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_undefs({"defined"});
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ(Issue::Code::INVALID_DEFINE_SYNTAX, code());
}

// U4: --silent must already be in effect for a diagnostic raised while
// processing -D/-U, not only for the main input's own expansion.
TEST_F(JieppCommandTest, SilentSuppressesDOptionDiagnostic) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.silent = true;
    opts.add_defines({"=1"});
    EXPECT_NE(0, jiepp_command(opts));
}

TEST_F(JieppCommandTest, SuppressWarningsSuppressesDOptionRedefineWarning) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.suppress_warnings = true;
    opts.add_defines({"A=1", "A=2"});
    EXPECT_EQ(0, jiepp_command(opts));
}

TEST_F(JieppCommandTest, WerrorPromotesDOptionRedefineWarning) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.werror = true;
    opts.add_defines({"A=1", "A=2"});
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP35: Macro redefined; 'A'", message());
}

// ---- R4/C5: a lexer diagnostic raised while processing -D/-U uses the
// same "jiepp: ..." CLI-stage location as other -D/-U errors -----------

TEST_F(JieppCommandTest, DOptionLexerDiagnosticUsesCliLocation) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_defines({"A=(* x"});
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP20: Unclosed comment; '(* x'", message());
}

// ---- R4 follow-up Q1: -U NAME with extra tokens (PP49) ----------------

// W11
TEST_F(JieppCommandTest, UOptionExtraTokensWarns) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_defines({"A=1"});
    opts.add_undefs({"A B"});
    EXPECT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: warning: PP49: Extra tokens at end of directive; '{#undef A B}'", message());
}

// W12
TEST_F(JieppCommandTest, WerrorPromotesUOptionExtraTokensWarning) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_defines({"A=1"});
    opts.add_undefs({"A B"});
    opts.werror = true;
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP49: Extra tokens at end of directive; '{#undef A B}'", message());
}

// W13
TEST_F(JieppCommandTest, SuppressWarningsSuppressesUOptionExtraTokensWarning) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_defines({"A=1"});
    opts.add_undefs({"A B"});
    opts.suppress_warnings = true;
    EXPECT_EQ(0, jiepp_command(opts));
}

// ---- R4 follow-up Q2: -D NAME.suffix=... with no whitespace/'(' (PP38) ----

// S7
TEST_F(JieppCommandTest, DOptionMissingWhitespaceWarns) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.add_defines({"A.B=1"});
    EXPECT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: warning: PP38: Missing whitespace after the macro name; 'A.B 1'", message());
}

TEST_F(JieppCommandTest, Regular) {
    run_e2e("none");
    run_e2e("not_directive");
}

TEST_F(JieppCommandTest, If) {
    run_e2e("if");
}

TEST_F(JieppCommandTest, Define) {
    run_e2e("define");
}

TEST_F(JieppCommandTest, FunctionMacro) {
    run_e2e("function_macro");
}

TEST_F(JieppCommandTest, FunctionMacroVaArgs) {
    run_e2e("function_macro_vaargs");
}

TEST_F(JieppCommandTest, StringizeDirective) {
    run_e2e("stringize_directive");
}

TEST_F(JieppCommandTest, Include) {
    run_e2e("include", {I_DIR.generic_string()});
}

TEST_F(JieppCommandTest, IncludeSingle) {
    run_e2e("include_single", {I_DIR.generic_string()});
}

TEST_F(JieppCommandTest, IncludeDouble) {
    run_e2e("include_double", {I_DIR.generic_string()});
}

TEST_F(JieppCommandTest, DOption) {
    run_e2e("D_option/D_option",
            {},
            {{"POU","Main"},{"X","1"},{"INITIAL_VALUE","2"},{"EXPR","INITIAL_VALUE+X+3"}});
}

TEST_F(JieppCommandTest, FileMacro) {
    run_e2e("file_macro/file_macro");
}

TEST_F(JieppCommandTest, FileMacroInclude) {
    run_e2e("file_macro/file_macro_include");
}

TEST_F(JieppCommandTest, FileMacroLineDirective) {
    run_e2e("file_macro/file_macro_line_directive");
}

TEST_F(JieppCommandTest, CounterMacro) {
    run_e2e("counter_macro/counter_macro");
}

TEST_F(JieppCommandTest, CounterMacroInclude) {
    run_e2e("counter_macro/counter_macro_include");
}

TEST_F(JieppCommandTest, LineMacro) {
    run_e2e("line_macro/line_macro");
}

TEST_F(JieppCommandTest, LineMacroInclude) {
    run_e2e("line_macro/line_macro_include");
}

TEST_F(JieppCommandTest, LineMacroOmacro) {
    run_e2e("line_macro/line_macro_omacro");
}

TEST_F(JieppCommandTest, LineMacroFmacro) {
    run_e2e("line_macro/line_macro_fmacro");
}

TEST_F(JieppCommandTest, PpOutputPragmaStyleAnnotated) {
    run_e2e("ppoutputpragmastyle_pragma_annotated", {}, {}, "annotated");
}

TEST_F(JieppCommandTest, PpOutputPragmaStyleStandard) {
    run_e2e("ppoutputpragmastyle_pragma_standard", {}, {}, "standard");
}

TEST_F(JieppCommandTest, RemoveCommentsOff) {
    run_e2e("remove_comments_option/remove_comments_option_off", {}, {}, std::nullopt, false);
}

TEST_F(JieppCommandTest, RemoveCommentsOn) {
    run_e2e("remove_comments_option/remove_comments_option_on", {}, {}, std::nullopt, true);
}

TEST_F(JieppCommandTest, BoostPreprocessorIntegration) {
    // The Boost.Preprocessor corpus is tracked in the repository, so a
    // missing directory is a broken checkout, not a reason to skip.
    if (!fs::exists(jiepp_root_dir() / I_DIR / "boost"))
        FAIL() << "Boost test input directory not found: "
               << (jiepp_root_dir() / I_DIR / "boost").generic_string()
               << " (it is tracked in the repository; check the checkout)";
    // Runs in every build type: a Debug build takes a few seconds here
    // (Release well under one), and its output matches the same goldens.
    run_e2e("boost", {I_DIR.generic_string()});
}

// ─── B1: samples regeneration guard ────────────────────────────────────────

TEST_F(JieppCommandTest, SamplesRegenerateIdentically) {
    // Every checked-in iec_61131-3/samples/*.iec (except files starting
    // with '_', which are includable fragments, not standalone samples)
    // must regenerate byte-identical to its committed .piec with no -I --
    // U1 makes {#syspath} relative to the containing file, so samples no
    // longer need -I to find their own lib/ directory. Output is written to a scratch
    // directory outside the repo; nothing under iec_61131-3/samples is ever
    // touched by this test.
    fs::current_path(jiepp_root_dir());
    fs::path samples_dir = jiepp_root_dir() / "iec_61131-3" / "samples";
    fs::path out_dir = fs::temp_directory_path() / "jiepp_samples_test";
    std::error_code ec;
    fs::remove_all(out_dir, ec);
    fs::create_directories(out_dir);

    int checked = 0;
    for (const auto& entry : fs::directory_iterator(samples_dir)) {
        if (!entry.is_regular_file())
            continue;
        const fs::path& p = entry.path();
        if (p.extension() != ".iec")
            continue;
        std::string stem = p.stem().generic_string();
        if (stem.starts_with("_"))
            continue;

        fs::path out = out_dir / (stem + ".piec");
        fs::path log = out_dir / (stem + ".log");
        std::ofstream log_file(log, std::ios::binary);
        Issue::initialize(log_file);

        // Match how CONTRIBUTING.md invokes jiepp: the input path is relative to the repo root (CWD), which
        // also keeps the (*{#:0 '...'}*) line markers in the regenerated
        // output identical to the committed golden's relative-path form.
        JieppOptions opts;
        opts.input_filepaths = {fs::relative(p, jiepp_root_dir()).generic_string()};
        opts.output_filepath = out.generic_string();

        int rc = jiepp_command(opts);
        log_file.close();
        ASSERT_EQ(0, rc) << "sample failed to regenerate without -I: " << p.generic_string();

        fs::path golden = p;
        golden.replace_extension(".piec");
        ASSERT_TRUE(fs::exists(golden)) << "missing golden: " << golden.generic_string();
        std::string expect = read_file(golden);
        std::string actual = read_file(out);
        EXPECT_EQ(expect, actual) << "sample regenerated differently than its committed .piec: "
                                   << p.generic_string();
        ++checked;
    }
    EXPECT_GT(checked, 0) << "no iec_61131-3/samples/*.iec files were found to check";

    fs::remove_all(out_dir, ec);
}

TEST_F(JieppCommandTest, IncludeWithSyspathDirectiveXTag) {
    run_e2e("include_with_syspath_directive/include_with_syspath_directive_x_tag", {I_DIR.generic_string()});
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveX) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_x", {I_DIR.generic_string()});
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirective3_1) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_3_1");
}
    
TEST_F(JieppCommandTest, MaxIncludeDepthDirective3_2) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_3_2");
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirective3_3) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_3_3");
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirective3_4) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_3_4.error");
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirectiveSinclude3_1) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_sinclude_3_1");
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirectiveSinclude3_2) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_sinclude_3_2");
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirectiveSinclude3_3) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_sinclude_3_3");
}

TEST_F(JieppCommandTest, MaxIncludeDepthDirectiveSinclude3_4) {
    run_e2e("max_include_depth_directive/max_include_depth_directive_sinclude_3_4.error");
}

TEST_F(JieppCommandTest, IncludeSyspathOptionNone) {
    run_e2e("include_syspath_option/include_syspath_option_none", {});
}

TEST_F(JieppCommandTest, IncludeSyspathOptionX) {
    fs::path dir = I_DIR / "include_syspath_option";
    run_e2e("include_syspath_option/include_syspath_option_x", {dir.generic_string()});
}

TEST_F(JieppCommandTest, IncludeSyspathOptionA) {
    fs::path dir = I_DIR / "include_syspath_option";
    run_e2e("include_syspath_option/include_syspath_option_a", {(dir / "a").generic_string()});
}

TEST_F(JieppCommandTest, IncludeSyspathOptionXA) {
    fs::path dir = I_DIR / "include_syspath_option";
    run_e2e("include_syspath_option/include_syspath_option_x_a", {dir.generic_string(), (dir / "a").generic_string()});
}

TEST_F(JieppCommandTest, IncludeSyspathOptionAX) {
    fs::path dir = I_DIR / "include_syspath_option";
    run_e2e("include_syspath_option/include_syspath_option_a_x", {(dir / "a").generic_string(), dir.generic_string()});
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveNoneError) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_none.error");
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveXSingle) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_x_single");
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveXDouble) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_x_double");
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveXTag) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_x_tag");
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveA) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_a");
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveXA) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_x_a");
}

TEST_F(JieppCommandTest, SincludeWithSyspathDirectiveAX) {
    run_e2e("sinclude_with_syspath_directive/sinclude_with_syspath_directive_a_x");
}

TEST_F(JieppCommandTest, SincludeSyspathOptionNoneError) {
    run_e2e("sinclude_syspath_option/sinclude_syspath_option_none.error", {});
}

TEST_F(JieppCommandTest, SincludeSyspathOptionX) {
    fs::path dir = I_DIR / "sinclude_syspath_option";
    run_e2e("sinclude_syspath_option/sinclude_syspath_option_x", {dir.generic_string()});
}

TEST_F(JieppCommandTest, SincludeSyspathOptionA) {
    fs::path dir = I_DIR / "sinclude_syspath_option";
    run_e2e("sinclude_syspath_option/sinclude_syspath_option_a", {(dir / "a").generic_string()});
}

TEST_F(JieppCommandTest, SincludeSyspathOptionXA) {
    fs::path dir = I_DIR / "sinclude_syspath_option";
    run_e2e("sinclude_syspath_option/sinclude_syspath_option_x_a", {dir.generic_string(), (dir / "a").generic_string()});
}

TEST_F(JieppCommandTest, SincludeSyspathOptionAX) {
    fs::path dir = I_DIR / "sinclude_syspath_option";
    run_e2e("sinclude_syspath_option/sinclude_syspath_option_a_x", {(dir / "a").generic_string(), dir.generic_string()});
}

TEST_F(JieppCommandTest, MaxIncludeDepthOption0) {
    run_e2e("max_include_depth_option/max_include_depth_option_include0", {}, {}, std::nullopt, false, 2);
}

TEST_F(JieppCommandTest, MaxIncludeDepthOption1) {
    run_e2e("max_include_depth_option/max_include_depth_option_include1", {}, {}, std::nullopt, false, 3);
}

TEST_F(JieppCommandTest, MaxIncludeDepthOption2) {
    run_e2e("max_include_depth_option/max_include_depth_option_include2", {}, {}, std::nullopt, false, 3);
}

TEST_F(JieppCommandTest, MaxIncludeDepthOption3) {
    run_e2e("max_include_depth_option/max_include_depth_option_include3.error", {}, {}, std::nullopt, false, 3);
}

TEST_F(JieppCommandTest, DM) {
    run_e2e("dM/dM", {}, {}, std::nullopt, false, -1, true);
}

TEST_F(JieppCommandTest, DMAddDefineMacros) {
    run_e2e("dM/dM_add_definemacros",
            {},
            {{"a","1"}, {"a","2"}, {"b","2"}, {"s","x\ty"}},
            std::nullopt, false, -1, true);
}

// R8: -dM output order must remain stable across an undef+redefine of the
// same name: A is undefined and redefined to 3, B is untouched. The -dM
// listing must show the final value of A (not the stale 1), must not still
// list A under its old value, and A must still precede B (definition order
// is preserved; undef+redefine does not move A to the end).
TEST_F(JieppCommandTest, DMOrderStableAcrossUndefRedefine) {
    fs::current_path(jiepp_root_dir());

    std::string input_filepath = (I_DIR / "dM/dM_order_undef_redefine.iec").generic_string();
    // C8: this test writes its own ephemeral output directly (not through
    // run_e2e()) and only reads it back for the assertions below -- send it
    // to the build tree too, like run_e2e()'s actual output.
    fs::create_directories(actual_dir() / "dM");
    std::string output_filepath = (actual_dir() / "dM/dM_order_undef_redefine.piec").generic_string();
    // As in run_e2e(): remove the previous run's output, so this run cannot
    // pass by reading it.
    std::error_code ec;
    fs::remove(output_filepath, ec);
    ASSERT_FALSE(ec) << "cannot remove previous output: " << output_filepath << ": " << ec.message();

    char* argv[] = {
        const_cast<char*>("jiepp"),
        const_cast<char*>("-dM"),
        const_cast<char*>(input_filepath.c_str()),
        const_cast<char*>("-o"),
        const_cast<char*>(output_filepath.c_str()),
    };
    JieppOptions opts = parse_args(5, argv);

    ASSERT_EQ(0, jiepp_command(opts));

    ASSERT_TRUE(fs::exists(output_filepath)) << "no output: " << output_filepath;
    std::string actual = read_file(output_filepath);

    auto pos_a3 = actual.find("{#define A 3}");
    auto pos_b2 = actual.find("{#define B 2}");
    EXPECT_NE(pos_a3, std::string::npos) << "expected final value of A (3) in -dM output:\n" << actual;
    EXPECT_NE(pos_b2, std::string::npos) << "expected B still listed in -dM output:\n" << actual;
    EXPECT_EQ(actual.find("{#define A 1}"), std::string::npos)
        << "stale pre-undef value of A must not appear in -dM output:\n" << actual;
    if (pos_a3 != std::string::npos && pos_b2 != std::string::npos)
        EXPECT_LT(pos_a3, pos_b2) << "A must still precede B after undef+redefine:\n" << actual;
}

// ---- New CLI feature tests ----

TEST_F(JieppCommandTest, UndefOption) {
    run_e2e("U_option/U_option", {}, {}, std::nullopt, false, -1, false, {}, {"EXTRA"});
}

TEST_F(JieppCommandTest, IncludeOption) {
    run_e2e("include_option/include_option", {}, {}, std::nullopt, false, -1, false, {(I_DIR / "include_option" / "header.iec").generic_string()});
}

TEST_F(JieppCommandTest, WarnSuppress) {
    run_e2e("U_option/U_option_warn", {}, {{"FOO", "99"}}, std::nullopt, false, -1, false, {}, {}, true);
}

TEST_F(JieppCommandTest, Werror) {
    run_e2e("U_option/U_option_werror.error", {}, {{"FOO", "99"}}, std::nullopt, false, -1, false, {}, {}, false, true);
}

// ---- Error format consistency tests ----

TEST_F(JieppCommandTest, ErrorFormatFileError) {
    // Uses a valid, existing input (B11/B12: -o is now opened only after
    // expansion succeeds, so an invalid input path would instead surface
    // FILE_NOT_FOUND for the input before -o is ever touched; use a real
    // input here so this test still exercises the -o open-failure message).
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.output_filepath = "/nonexistent/dir/output.iec";
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; '/nonexistent/dir/output.iec'", message());
}

// T2: -w + -Werror interaction: -Werror takes priority, warning is promoted
TEST_F(JieppCommandTest, WarnSuppressWithWerror) {
    run_e2e("U_option/U_option_w_werror.error", {}, {{"FOO", "99"}}, std::nullopt, false, -1, false,
            {}, {}, true, true);
}

// T3: -include with nonexistent file should produce error
TEST_F(JieppCommandTest, IncludeOptionMissing) {
    run_e2e("include_option/include_option_missing.error", {}, {}, std::nullopt, false, -1, false,
            {"/nonexistent/path/to/header.iec"});
}

// T4: -U of never-defined macro should be a silent no-op
TEST_F(JieppCommandTest, UndefOptionNoprior) {
    run_e2e("U_option/U_option_noprior", {}, {}, std::nullopt, false, -1, false,
            {}, {"NEVER_DEFINED_MACRO"});
}

// ---- Additional coverage: multiple -include ----

TEST_F(JieppCommandTest, IncludeOptionMultiple) {
    run_e2e("include_option/include_option_multi", {}, {}, std::nullopt, false, -1, false,
            {(I_DIR / "include_option" / "header.iec").generic_string(),
             (I_DIR / "include_option" / "header2.iec").generic_string()});
}


// ---- Additional coverage: multiple -U ----

TEST_F(JieppCommandTest, UndefMultiple) {
    run_e2e("dM/dM_undef_multiple", {}, {{"A", "1"}, {"B", "2"}, {"_JIEPP_FULL_VER", "75321"}, {"_JIEPP_VER", "753"}, {"_JIEPP_VERSION", "'7.53.21'"}}, std::nullopt, false, -1, true,
            {}, {"A"});
}

// ---- Additional coverage: -MF write failure ----

TEST_F(JieppCommandTest, DepOutputMFWriteFailure) {
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = "/nonexistent/deeply/nested/path/output.d";
    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; '/nonexistent/deeply/nested/path/output.d'", message());
}

// ---- -P flag (no line markers) tests ----

TEST_F(JieppCommandTest, PSuppressesLineMarkersEmptyFile) {
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path output = tmpdir / "test_P_none.piec";

    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("(*{#:")) << "annotated line marker in -P output";
    EXPECT_EQ(std::string::npos, content.find("{#:"))   << "standard line marker in -P output";
    EXPECT_TRUE(content.empty()) << "empty-input -P output should be empty";
}

TEST_F(JieppCommandTest, PSuppressesLineMarkersWithContent) {
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path output = tmpdir / "test_P_define.piec";

    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "define.iec").generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("(*{#:")) << "annotated line marker in -P output";
    EXPECT_EQ(std::string::npos, content.find("{#:"))   << "standard line marker in -P output";
    EXPECT_NE(std::string::npos, content.find("program Main")) << "content should be preserved";
}

TEST_F(JieppCommandTest, PPreservesUserPragmas) {
    // User IEC pragmas (non-linemarker) must NOT be suppressed by -P
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path output = tmpdir / "test_P_notdir.piec";

    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "not_directive.iec").generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("(*{#:")) << "line marker in -P output";
    EXPECT_NE(std::string::npos, content.find("(*{k:v}*)")) << "user pragma suppressed by -P";
    EXPECT_NE(std::string::npos, content.find("(*{my_pragma}*)"))  << "user pragma suppressed by -P";
}

TEST_F(JieppCommandTest, PDefaultFalseLineMarkersPresent) {
    // Without -P, output must contain line markers
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path output = tmpdir / "test_noP_none.piec";

    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "none.iec").generic_string()};
    opts.output_filepath = output.generic_string();
    // no_line_markers = false (default)

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_NE(std::string::npos, content.find("(*{#:")) << "expected line marker absent when -P not set";
}

TEST_F(JieppCommandTest, PWithStandardStyle) {
    // -P with standard pragma style: {#:...} markers must also be suppressed
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path output = tmpdir / "test_P_standard.piec";

    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "define.iec").generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    opts.pp_output_pragma_style = "standard";

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("{#:")) << "standard line marker in -P output";
    EXPECT_NE(std::string::npos, content.find("program Main")) << "content should be preserved";
}

TEST_F(JieppCommandTest, PDoesNotAffectDM) {
    // -P suppresses line markers but must not remove {#define ...} macro dump output
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path output = tmpdir / "test_P_dM.piec";

    JieppOptions opts;
    opts.input_filepaths = {(I_DIR / "define.iec").generic_string()};
    opts.output_filepath = output.generic_string();
    opts.dM = true;
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    // Macro dump ({#define NAME VALUE}) must be present
    EXPECT_NE(std::string::npos, content.find("{#define N 2}"))   << "-P removed macro dump";
    EXPECT_NE(std::string::npos, content.find("{#define M N + 3}")) << "-P removed macro dump";
    // Line markers (starts with {#:) must not appear
    EXPECT_EQ(std::string::npos, content.find("(*{#:")) << "line marker in -P + -dM output";
    EXPECT_EQ(std::string::npos, content.find("{#:"))   << "standard line marker in -P + -dM output";
}

TEST_F(JieppCommandTest, PDoesNotAffectDeps) {
    // -P should not affect dependency generation
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path out_P   = tmpdir / "test_P_deps.piec";
    fs::path dep_P   = tmpdir / "test_P_deps.d";
    fs::path out_noP = tmpdir / "test_noP_deps.piec";
    fs::path dep_noP = tmpdir / "test_noP_deps.d";

    auto run_with = [&](bool P, fs::path& out, fs::path& dep) {
        JieppOptions opts;
        opts.input_filepaths = {(I_DIR / "include.iec").generic_string()};
        opts.syspaths = {I_DIR.generic_string()};
        opts.output_filepath = out.generic_string();
        opts.dep_mode = DepMode::ALL;
        opts.dep_file = dep.generic_string();
        opts.no_line_markers = P;
        return jiepp_command(opts);
    };

    ASSERT_EQ(0, run_with(true,  out_P,   dep_P));
    ASSERT_EQ(0, run_with(false, out_noP, dep_noP));

    EXPECT_EQ(read_file(dep_P), read_file(dep_noP)) << "-P changed dependency output";
}

TEST_F(JieppCommandTest, PCollapsesBlankRunsToZero) {
    // -P runs blank-line compaction in CollapseAll mode: every blank run
    // (not just runs over the default 7-line threshold) collapses to zero
    // blank lines, with no marker inserted — matching D6/[A7]. Uses the
    // §2 worked example: "A;" then 12 indented {#define} lines (which
    // vanish, leaving only a 13-newline blank run) then "B __LINE__;".
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "blank_lines_P_worked_example.iec";
    {
        std::ofstream f(src);
        f << "A;\n";
        for (int k = 1; k <= 12; ++k)
            f << "    {#define M" << k << " " << k << "}\n";
        f << "B __LINE__;\n";
    }
    fs::path output = tmpdir / "blank_lines_P_worked_example.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ("A;\nB 14;\n", content);
}

TEST_F(JieppCommandTest, PPreservesCommentAfterIncludeNoNewline) {
    // Regression: C token immediately after a return-from-include line marker
    // must NOT be silently dropped by the skip_next_ws logic.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    // Create a simple header
    fs::path hdr = tmpdir / "p_hdr.iec";
    {
        std::ofstream f(hdr);
        f << "VAR x: INT; END_VAR\n";
    }

    // Main: include + comment with no newline between them
    fs::path main_iec = tmpdir / "p_main.iec";
    {
        std::ofstream f(main_iec);
        f << "{#include '" << hdr.generic_string() << "'}(* trailing comment *)\n";
    }

    fs::path output = tmpdir / "p_comment_after_include.piec";
    JieppOptions opts;
    opts.input_filepaths = {main_iec.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_NE(std::string::npos, content.find("(* trailing comment *)"))
        << "-P incorrectly dropped comment immediately after #include";
    EXPECT_NE(std::string::npos, content.find("x: INT"))
        << "included content missing";
}

// ─── F1: {#pragma once} ────────────────────────────────────────────────

TEST_F(JieppCommandTest, PragmaOnceBasic) {
    // A file with {#pragma once} included twice must emit its content only once.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path hdr = tmpdir / "po_basic_hdr.iec";
    {
        std::ofstream f(hdr);
        f << "{#pragma once}\nVAR x: INT; END_VAR\n";
    }
    fs::path main_iec = tmpdir / "po_basic_main.iec";
    {
        std::ofstream f(main_iec);
        f << "{#include '" << hdr.generic_string() << "'}\n";
        f << "{#include '" << hdr.generic_string() << "'}\n";
    }
    fs::path output = tmpdir / "po_basic.piec";
    JieppOptions opts;
    opts.input_filepaths = {main_iec.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    // "x : INT" should appear exactly once
    auto pos1 = content.find("x: INT");
    ASSERT_NE(std::string::npos, pos1) << "header content missing";
    auto pos2 = content.find("x: INT", pos1 + 1);
    EXPECT_EQ(std::string::npos, pos2) << "{#pragma once} failed: content duplicated";
}

TEST_F(JieppCommandTest, PragmaOnceDiamond) {
    // Diamond include: A→B, A→C, B→hdr{#pragma once}, C→hdr
    // hdr content should appear only once.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path hdr = tmpdir / "po_dia_hdr.iec";
    {
        std::ofstream f(hdr);
        f << "{#pragma once}\nVAR diamond: INT; END_VAR\n";
    }
    fs::path b = tmpdir / "po_dia_b.iec";
    {
        std::ofstream f(b);
        f << "{#include '" << hdr.generic_string() << "'}\n";
    }
    fs::path c = tmpdir / "po_dia_c.iec";
    {
        std::ofstream f(c);
        f << "{#include '" << hdr.generic_string() << "'}\n";
    }
    fs::path main_iec = tmpdir / "po_dia_main.iec";
    {
        std::ofstream f(main_iec);
        f << "{#include '" << b.generic_string() << "'}\n";
        f << "{#include '" << c.generic_string() << "'}\n";
    }
    fs::path output = tmpdir / "po_dia.piec";
    JieppOptions opts;
    opts.input_filepaths = {main_iec.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    auto pos1 = content.find("diamond: INT");
    ASSERT_NE(std::string::npos, pos1) << "diamond header content missing";
    auto pos2 = content.find("diamond: INT", pos1 + 1);
    EXPECT_EQ(std::string::npos, pos2) << "{#pragma once} diamond failed: content duplicated";
}

TEST_F(JieppCommandTest, PragmaOnceSelfInclude) {
    // A file with {#pragma once} that includes itself must not loop.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path selfhdr = tmpdir / "po_self.iec";
    {
        std::ofstream f(selfhdr);
        f << "{#pragma once}\nVAR self: INT; END_VAR\n";
        f << "{#include '" << selfhdr.generic_string() << "'}\n";
    }
    fs::path output = tmpdir / "po_self.piec";
    JieppOptions opts;
    opts.input_filepaths = {selfhdr.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    auto pos1 = content.find("self: INT");
    ASSERT_NE(std::string::npos, pos1) << "content missing";
    auto pos2 = content.find("self: INT", pos1 + 1);
    EXPECT_EQ(std::string::npos, pos2) << "self-include with pragma once duplicated content";
}

// ─── F5: -dD ────────────────────────────────────────────────────────────────

TEST_F(JieppCommandTest, DDEmitsDefineInline) {
    // -dD: {#define} lines must appear inline in the preprocessed output.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_define.iec";
    {
        std::ofstream f(src);
        f << "{#define FOO 42}\nVAR x: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dd_define.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    opts.dD = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_NE(std::string::npos, content.find("{#define FOO 42}")) << "define line missing from -dD output";
    EXPECT_NE(std::string::npos, content.find("x: INT"))           << "body content missing";
}

TEST_F(JieppCommandTest, DDEmitsUndefInline) {
    // -dD: {#undef} lines must also appear inline.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_undef.iec";
    {
        std::ofstream f(src);
        f << "{#define BAR 1}\n{#undef BAR}\nVAR z: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dd_undef.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    opts.dD = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_NE(std::string::npos, content.find("{#define BAR 1}")) << "#define missing";
    EXPECT_NE(std::string::npos, content.find("{#undef BAR}"))    << "#undef missing";
    EXPECT_NE(std::string::npos, content.find("z: INT"))          << "body missing";
}

TEST_F(JieppCommandTest, DDInactiveIfBranchNotEmitted) {
    // -dD: defines inside an inactive #if branch must NOT appear.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_inactive.iec";
    {
        std::ofstream f(src);
        f << "{#if 0}\n{#define HIDDEN 99}\n{#endif}\n";
        f << "{#define VISIBLE 1}\n";
    }
    fs::path output = tmpdir / "dd_inactive.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    opts.dD = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("HIDDEN"))    << "inactive define emitted";
    EXPECT_NE(std::string::npos, content.find("{#define VISIBLE 1}")) << "active define missing";
}

TEST_F(JieppCommandTest, DDWithPFlagPreservesDefines) {
    // -dD -P: line markers suppressed, {#define} lines must remain.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_p.iec";
    {
        std::ofstream f(src);
        f << "{#define X 10}\nVAR v: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dd_p.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.dD = true;
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("{#:"))        << "line marker survived -P";
    EXPECT_EQ(std::string::npos, content.find("(*{#:"))      << "annotated line marker survived -P";
    EXPECT_NE(std::string::npos, content.find("{#define X 10}")) << "define missing with -P -dD";
}

TEST_F(JieppCommandTest, DDDefaultFalse) {
    // Without -dD, no inline {#define} lines should appear.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_default.iec";
    {
        std::ofstream f(src);
        f << "{#define Y 5}\nVAR w: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dd_default.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    // opts.dD = false (default)

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    EXPECT_EQ(std::string::npos, content.find("{#define"))   << "define appeared without -dD";
    EXPECT_NE(std::string::npos, content.find("w: INT"))     << "body missing";
}

TEST_F(JieppCommandTest, DDDollarEscapePreserved) {
    // Regression: raw_arg is decoded; -dD must re-emit the original token text, not the
    // decoded form, to avoid corrupting dollar-escape sequences (e.g. $$ -> $).
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_dollar.iec";
    {
        std::ofstream f(src);
        // {#define DOLLAR $$} — body is a literal '$' encoded as '$$'
        f << "{#define DOLLAR $$}\n";
    }
    fs::path output = tmpdir / "dd_dollar.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    opts.dD = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    // Must preserve '$$' encoding, not emit decoded '$'
    EXPECT_NE(std::string::npos, content.find("{#define DOLLAR $$}"))
        << "-dD corrupted dollar-escape: expected {#define DOLLAR $$}";
}

TEST_F(JieppCommandTest, DDEchoesPopMacroOnlyWhenItChangesTheDefinition) {
    // -dD: a {#pragma pop_macro} that changes the definition is echoed as the
    // {#define}/{#undef} it amounts to; a pop that changes nothing and every
    // push echo nothing (SPECIFICATION.md 3.8).
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "dd_push_pop.iec";
    {
        std::ofstream f(src);
        f << "{#define X 1}\n"
             "{#pragma push_macro('X')}\n"
             "{#undef X}\n"
             "{#define X 2}\n"
             "{#pragma pop_macro('X')}\n"   // X: 2 -> 1, echoes {#define X 1}
             "{#pragma push_macro('X')}\n"
             "{#pragma pop_macro('X')}\n"   // unchanged, echoes nothing
             "{#pragma push_macro('Y')}\n"
             "{#define Y 1}\n"
             "{#pragma pop_macro('Y')}\n"   // Y: 1 -> undefined, echoes {#undef Y}
             "VAR v: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dd_push_pop.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;
    opts.dD = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);

    auto count = [&](const std::string& needle) {
        std::size_t n = 0;
        for (std::size_t pos = 0; (pos = content.find(needle, pos)) != std::string::npos;
             pos += needle.size())
            ++n;
        return n;
    };
    // The original {#define X 1} and the echo of the first pop.
    EXPECT_EQ(2u, count("{#define X 1}")) << content;
    EXPECT_EQ(1u, count("{#undef X}")) << content;
    EXPECT_EQ(1u, count("{#define X 2}")) << content;
    EXPECT_EQ(1u, count("{#define Y 1}")) << content;
    EXPECT_EQ(1u, count("{#undef Y}")) << content;
    EXPECT_EQ(0u, count("push_macro")) << content;
    EXPECT_EQ(0u, count("pop_macro")) << content;
    // The echo comes after {#define X 2}, in place of the pop.
    EXPECT_LT(content.find("{#define X 2}"), content.rfind("{#define X 1}")) << content;
    EXPECT_NE(std::string::npos, content.find("v: INT")) << content;
}

// ─── F6: -MD / -MMD ─────────────────────────────────────────────────────────

TEST_F(JieppCommandTest, MDWritesDepFileAndOutput) {
    // -MD: preprocessed output written AND .d file auto-created.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "md_test.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path output  = tmpdir / "md_test.piec";
    fs::path dep_out = tmpdir / "md_test.d";   // auto-derived from input stem
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    // Preprocessed output must exist and contain body
    std::string pout = read_file(output);
    EXPECT_NE(std::string::npos, pout.find("x: INT")) << "preprocessed output missing";

    // .d file must have been written
    ASSERT_TRUE(fs::exists(dep_out)) << ".d file not created by -MD";
    std::string dcontent = read_file(dep_out);
    EXPECT_NE(std::string::npos, dcontent.find(src.stem().generic_string())) << "dep file missing target";
    EXPECT_NE(std::string::npos, dcontent.find(src.generic_string()))        << "dep file missing source";
}

TEST_F(JieppCommandTest, MDWithMFOverridesDepFile) {
    // -MD -MF custom.d: explicit -MF wins over auto-derived name.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "md_mf.iec";
    {
        std::ofstream f(src);
        f << "VAR y: INT; END_VAR\n";
    }
    fs::path output   = tmpdir / "md_mf.piec";
    fs::path dep_custom = tmpdir / "custom_mf.d";
    fs::remove(dep_custom);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep_custom.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    EXPECT_TRUE(fs::exists(dep_custom)) << "custom dep file not created";
    EXPECT_FALSE(fs::exists(tmpdir / "md_mf.d")) << "auto-named dep file should not exist";

    // With -MD and -o the target is the -o path (clang), never the -MF
    // filename.
    ASSERT_TRUE(fs::exists(dep_custom)) << "cannot open dep file";
    const std::string dep_content = read_file(dep_custom);
    EXPECT_EQ(dep_content.rfind(output.generic_string() + ":", 0), 0u)
        << "target should be the -o path, got: " << dep_content;
    EXPECT_EQ(dep_content.find("custom_mf"), std::string::npos)
        << "-MF should not affect target name, got: " << dep_content;
}

TEST_F(JieppCommandTest, MMDExcludesIsystemHeaders) {
    // -MMD: a header found under an -isystem directory does NOT appear in the
    // .d file (gcc/clang). Until -isystem was added, this test used -I.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    // Create a "system" header in a separate dir
    fs::path sysdir = tmpdir / "mmd_sysdir";
    fs::create_directories(sysdir);
    fs::path syshdr = sysdir / "syshdr.iec";
    {
        std::ofstream f(syshdr);
        f << "VAR sys: INT; END_VAR\n";
    }
    // User header
    fs::path userhdr = tmpdir / "mmd_user.iec";
    {
        std::ofstream f(userhdr);
        f << "VAR user: INT; END_VAR\n";
    }
    fs::path src = tmpdir / "mmd_main.iec";
    {
        std::ofstream f(src);
        f << "{#include '" << userhdr.generic_string() << "'}\n";
        f << "{#sinclude 'syshdr.iec'}\n";
    }
    fs::path output  = tmpdir / "mmd_main.piec";
    fs::path dep_out = tmpdir / "mmd_main.d";
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.MMD = true;
    opts.dep_mode = DepMode::USER;
    opts.system_paths = {sysdir.generic_string()};
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    ASSERT_TRUE(fs::exists(dep_out)) << ".d file not created by -MMD";
    std::string dcontent = read_file(dep_out);
    EXPECT_NE(std::string::npos, dcontent.find("mmd_user.iec")) << "user dep missing";
    EXPECT_EQ(std::string::npos, dcontent.find("syshdr.iec"))   << "-MMD included -isystem dep";
}

TEST_F(JieppCommandTest, MDDefaultFalse) {
    // Without -MD, no .d file should be created.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();

    fs::path src = tmpdir / "md_nomd.iec";
    {
        std::ofstream f(src);
        f << "VAR z: INT; END_VAR\n";
    }
    fs::path output  = tmpdir / "md_nomd.piec";
    fs::path dep_out = tmpdir / "md_nomd.d";
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    EXPECT_FALSE(fs::exists(dep_out)) << ".d file created without -MD";
}

// ─── -MP ────────────────────────────────────────────────────────────────────

namespace {

// A fresh directory with mp_main.iec including mp_a.iec and mp_b.iec, where
// mp_b.iec includes mp_a.iec again; the current directory is that directory
// until destruction (relative names keep the expected rules exact). It is
// actual_dir()/mp (per build tree and per test), so `ctest -j` processes and
// a concurrent Debug/Release run never share it.
struct MpTree {
    fs::path dir;
    MpTree() {
        fs::current_path(jiepp_root_dir());
        dir = fs::absolute(actual_dir() / "mp");
        fs::remove_all(dir);
        fs::create_directories(dir);
        write("mp_main.iec", "{#include 'mp_a.iec'}{#include 'mp_b.iec'}m\n");
        write("mp_a.iec", "a\n");
        write("mp_b.iec", "{#include 'mp_a.iec'}b\n");
        fs::current_path(dir);
    }
    ~MpTree() { fs::current_path(jiepp_root_dir()); }
    void write(const std::string& name, const std::string& text) const {
        std::ofstream f(dir / name, std::ios::binary);
        f << text;
    }
    std::string read(const std::string& name) const {
        return read_file(dir / name);
    }
};

} // namespace

TEST_F(JieppCommandTest, DepMPAddsEmptyRulePerHeader) {
    // gcc/clang -MP: after the rule, one empty rule per prerequisite except
    // the main input, in rule order, each once (mp_a.iec is included twice).
    MpTree t;
    JieppOptions opts;
    opts.input_filepaths = {"mp_main.iec"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "x.d";
    opts.MP = true;
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mp_main.output: \\\n  mp_main.iec \\\n  mp_a.iec \\\n  mp_b.iec\n"
              "mp_a.iec:\nmp_b.iec:\n",
              t.read("x.d"));

    // Without -MP: the rule only.
    opts.MP = false;
    opts.dep_file = "y.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mp_main.output: \\\n  mp_main.iec \\\n  mp_a.iec \\\n  mp_b.iec\n", t.read("y.d"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, DepMMExcludesSystemHeadersInEveryOperandForm) {
    // -MM leaves out every header found under an -isystem directory,
    // whichever operand form names it ('...', "..." or <...>, {#include},
    // {#sinclude} or {#include <...>}); -M lists them, each once, under the
    // -isystem path (gcc/clang: `#include "a.h"` found there is left out too).
    MpTree t;
    fs::create_directories(t.dir / "sys");
    t.write("sys/s1.iec", "1\n");
    t.write("sys/s2.iec", "2\n");
    t.write("sys/s3.iec", "3\n");
    t.write("sys/s4.iec", "4\n");
    t.write("mm_main.iec", "{#include 'mp_a.iec'}{#sinclude 's1.iec'}{#sinclude \"s2.iec\"}"
                           "{#include <s3.iec>}{#sinclude <s1.iec>}{#include 's4.iec'}m\n");
    JieppOptions opts;
    opts.input_filepaths = {"mm_main.iec"};
    opts.system_paths = {"sys"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "mm.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mm_main.output: \\\n  mm_main.iec \\\n  mp_a.iec\n", t.read("mm.d"));

    opts.dep_mode = DepMode::ALL;
    opts.dep_file = "m.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mm_main.output: \\\n  mm_main.iec \\\n  mp_a.iec \\\n  sys/s1.iec \\\n"
              "  sys/s2.iec \\\n  sys/s3.iec \\\n  sys/s4.iec\n",
              t.read("m.d"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, DepMMListsHeadersFoundUnderIAndSyspath) {
    // -I and {#syspath} directories are not system directories: -MM lists
    // what is found there, even when written <...> or with {#sinclude}
    // (gcc/clang: `#include <a.h>` found through -I is listed). Before
    // -isystem, -MM left out every <...> and {#sinclude} include.
    MpTree t;
    fs::create_directories(t.dir / "inc");
    fs::create_directories(t.dir / "lib");
    t.write("inc/a.iec", "a\n");
    t.write("lib/b.iec", "b\n");
    t.write("mm_main.iec", "{#syspath 'lib'}{#include <a.iec>}{#sinclude 'b.iec'}m\n");
    JieppOptions opts;
    opts.input_filepaths = {"mm_main.iec"};
    opts.syspaths = {"inc"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "mm.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mm_main.output: \\\n  mm_main.iec \\\n  inc/a.iec \\\n  lib/b.iec\n", t.read("mm.d"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, DepMMSystemHeaderRules) {
    // Measured with clang 22.1 and gcc 13.3 (-MM, the same files, `#include`
    // for {#include}); every case below gives the same prerequisites there.
    MpTree t;
    fs::create_directories(t.dir / "sys");
    fs::create_directories(t.dir / "inc");
    auto mm = [&](JieppOptions opts, const std::string& main) {
        opts.input_filepaths = {main};
        opts.dep_mode = DepMode::USER;
        opts.dep_file = "mm.d";
        EXPECT_EQ(0, jiepp_command(opts)) << main;
        return t.read("mm.d");
    };
    JieppOptions both;
    both.syspaths = {"inc"};
    both.system_paths = {"sys"};

    // A header included from a system header is a system header too,
    // whether it is found next to it ("t") or through -I (<u>).
    t.write("sys/s.iec", "{#include 't.iec'}{#include <u.iec>}\n");
    t.write("sys/t.iec", "T\n");
    t.write("inc/u.iec", "U\n");
    t.write("m1.iec", "{#include <s.iec>}\n");
    EXPECT_EQ("m1.output: \\\n  m1.iec\n", mm(both, "m1.iec"));

    // ... but an include of the same file from a user file is listed, also
    // after one from a system header, and also when {#pragma once} skips it
    // (clang; gcc lists it only when its first include is a user one).
    t.write("m2.iec", "{#include <s.iec>}{#include <u.iec>}\n");
    EXPECT_EQ("m2.output: \\\n  m2.iec \\\n  inc/u.iec\n", mm(both, "m2.iec"));
    t.write("inc/u.iec", "{#pragma once}U\n");
    EXPECT_EQ("m2.output: \\\n  m2.iec \\\n  inc/u.iec\n", mm(both, "m2.iec"));

    // A header found in the including user file's own directory is a user
    // header, even when that directory is also an -isystem one.
    t.write("a.iec", "A\n");
    t.write("b.iec", "B\n");
    t.write("m3.iec", "{#include 'a.iec'}{#include <b.iec>}\n");
    JieppOptions dot;
    dot.system_paths = {"."};
    EXPECT_EQ("m3.output: \\\n  m3.iec \\\n  a.iec\n", mm(dot, "m3.iec"));

    // A directory given to both -I and -isystem is a system directory,
    // whichever comes first and however it is spelled.
    t.write("inc/c.iec", "C\n");
    t.write("m4.iec", "{#include <c.iec>}\n");
    const std::vector<std::pair<std::string, std::string>> spellings = {
        {"inc", "inc"}, {"./inc", "inc"}, {"inc/", "inc"}, {"inc", "./inc"}};
    for (const auto& [i, s] : spellings) {
        JieppOptions o;
        o.syspaths = {i};
        o.system_paths = {s};
        EXPECT_EQ("m4.output: \\\n  m4.iec\n", mm(o, "m4.iec")) << i;
    }
    // A {#syspath} naming an -isystem directory is the same.
    t.write("m5.iec", "{#syspath 'inc'}{#include <c.iec>}\n");
    JieppOptions isys_inc;
    isys_inc.system_paths = {"inc"};
    EXPECT_EQ("m5.output: \\\n  m5.iec\n", mm(isys_inc, "m5.iec"));

    // A -include file found under -isystem is a system header; the main
    // input never is one.
    t.write("sys/p.iec", "P\n");
    t.write("m6.iec", "M\n");
    JieppOptions pre = both;
    pre.include_filepaths = {"p.iec"};
    EXPECT_EQ("m6.output: \\\n  m6.iec\n", mm(pre, "m6.iec"));
    t.write("sys/m7.iec", "M\n");
    EXPECT_EQ("m7.output: \\\n  sys/m7.iec\n", mm(both, "m7.iec"));

    // -MP: the empty rules leave out the same headers.
    t.write("q.iec", "Q\n");
    t.write("m8.iec", "{#include <s.iec>}{#include 'q.iec'}\n");
    JieppOptions mp = both;
    mp.MP = true;
    EXPECT_EQ("m8.output: \\\n  m8.iec \\\n  q.iec\nq.iec:\n", mm(mp, "m8.iec"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, DepMMUserSystemUserNesting) {
    // A user header includes a system header, which includes a header found
    // through -I ("v") and one the main input includes later (<w>). Measured
    // with -MM -MP: clang 22.1 lists main.c u.h inc/w.h (w is listed for the
    // main input's own include); gcc 13.3 lists main.c u.h. jiepp follows
    // clang.
    MpTree t;
    fs::create_directories(t.dir / "sys");
    fs::create_directories(t.dir / "inc");
    t.write("n_main.iec", "{#include 'u.iec'}{#include <w.iec>}\n");
    t.write("u.iec", "{#include <s.iec>}\n");
    t.write("sys/s.iec", "{#include 'v.iec'}{#include <w.iec>}\n");
    t.write("inc/v.iec", "V\n");
    t.write("inc/w.iec", "W\n");
    JieppOptions opts;
    opts.input_filepaths = {"n_main.iec"};
    opts.syspaths = {"inc"};
    opts.system_paths = {"sys"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "n.d";
    opts.MP = true;
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("n_main.output: \\\n  n_main.iec \\\n  u.iec \\\n  inc/w.iec\nu.iec:\ninc/w.iec:\n", t.read("n.d"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, IsystemSameDirectoryByIdentity) {
    // The same directory spelled so that the text differs (another letter
    // case on Windows, a symbolic link elsewhere) is still one directory: the
    // -I entry is dropped and the file is a system header (clang 22.1 and gcc
    // 13.3 give main.c only for -MM -IINC -isystem inc).
    MpTree t;
    fs::create_directories(t.dir / "inc");
    t.write("inc/c.iec", "C\n");
    t.write("id_main.iec", "{#include <c.iec>}\n");
#ifdef _WIN32
    const std::string other = "INC";
#else
    const std::string other = "inc_link";
    std::error_code ec;
    fs::create_directory_symlink("inc", t.dir / other, ec);
    ASSERT_FALSE(ec) << ec.message();
#endif
    JieppOptions opts;
    opts.input_filepaths = {"id_main.iec"};
    opts.syspaths = {other};
    opts.system_paths = {"inc"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "id.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("id_main.output: \\\n  id_main.iec\n", t.read("id.d"));
    // The other way round: -isystem names it with the other spelling.
    opts.syspaths = {"inc"};
    opts.system_paths = {other};
    opts.dep_file = "id2.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("id_main.output: \\\n  id_main.iec\n", t.read("id2.d"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, EmptyIAndIsystemAreIgnored) {
    // -I '' and -isystem '' name no directory (gcc/clang ignore them without
    // a diagnostic): <b.iec> in the working directory is not found.
    MpTree t;
    t.write("b.iec", "B\n");
    t.write("e_main.iec", "{#include <b.iec>}\n");
    for (int k = 0; k < 2; ++k) {
        JieppOptions opts;
        opts.input_filepaths = {"e_main.iec"};
        opts.output_filepath = "e.piec";
        (k == 0 ? opts.syspaths : opts.system_paths) = {""};
        EXPECT_NE(0, jiepp_command(opts)) << k;
        EXPECT_EQ(Issue::Code::FILE_NOT_FOUND, code()) << k;
    }
    // An empty value next to a real one leaves the real one in place.
    fs::create_directories(t.dir / "inc");
    t.write("inc/b.iec", "IB\n");
    JieppOptions opts;
    opts.input_filepaths = {"e_main.iec"};
    opts.output_filepath = "e.piec";
    opts.no_line_markers = true;
    opts.syspaths = {"", "inc"};
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("IB\n", t.read("e.piec"));
}

TEST_F(JieppCommandTest, RepeatedIncludesAddOneDependencyEach) {
    // Each (file, system header or not) pair is recorded once, also when
    // {#pragma once} or a guard skips or re-reads it; -M still lists the
    // first name.
    MpTree t;
    t.write("once.iec", "{#pragma once}O\n");
    t.write("guard.iec", "{#ifndef G}{#define G}G{#endif}\n");
    t.write("r_main.iec", "{#include 'once.iec'}{#include 'once.iec'}{#include './once.iec'}"
                          "{#include 'guard.iec'}{#include 'guard.iec'}\n");
    Env env = setup();
    std::vector<Token> ots;
    expand((t.dir / "r_main.iec").generic_string(), Loader::LoadType::INCLUDE, ots, env);
    ASSERT_EQ(3u, env.dependencies().size());
    EXPECT_FALSE(env.dependencies()[1].is_system);
    EXPECT_NE(std::string::npos, env.dependencies()[1].display_path.find("once.iec"));
    EXPECT_EQ(std::string::npos, env.dependencies()[1].display_path.find("./once.iec"));
    EXPECT_NE(std::string::npos, env.dependencies()[2].display_path.find("guard.iec"));
}

TEST_F(JieppCommandTest, IsystemSearchOrderAndNames) {
    // -isystem directories are searched after every -I directory, whatever
    // the order written; a directory also given to -I moves to its -isystem
    // position. A file found there is named under the path as given, like
    // -I (line markers, __FILE__). clang 22.1 and gcc 13.3 give I1 for both.
    MpTree t;
    fs::create_directories(t.dir / "s1");
    fs::create_directories(t.dir / "i1");
    t.write("s1/a.iec", "S1 __FILE__\n");
    t.write("i1/a.iec", "I1 __FILE__\n");
    t.write("o.iec", "{#include <a.iec>}\n");
    JieppOptions opts;
    opts.input_filepaths = {"o.iec"};
    opts.output_filepath = "o.piec";
    opts.no_line_markers = true;
    opts.system_paths = {"s1"};
    opts.syspaths = {"i1"};
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("I1 'i1/a.iec'\n", t.read("o.piec"));
    opts.syspaths = {"s1", "i1"};
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("I1 'i1/a.iec'\n", t.read("o.piec"));
    opts.syspaths = {};
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("S1 's1/a.iec'\n", t.read("o.piec"));
    t.write("h.iec", "{#if __has_include(<a.iec>)}yes{#endif}\n");
    opts.input_filepaths = {"h.iec"};
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("yes\n", t.read("o.piec"));
    EXPECT_TRUE(messages().empty());
}

// A prerequisite is the path the file was reached by, like gcc/clang: the
// operand as written under the including file's directory (itself a
// reached-by path, so it composes through nested includes) or under the
// system path that held it, so a build tool can open every prerequisite from
// the working directory. Nothing is normalised ("." and ".." stay); only a
// leading "./" is dropped from a prerequisite.
TEST_F(JieppCommandTest, DepPathsOpenFromTheWorkingDirectory) {
    MpTree t;
    fs::create_directories(t.dir / "sub" / "inc");
    fs::create_directories(t.dir / "sub" / "lib");
    t.write("sub/main.iec", "{#include 'inc/a.iec'}{#syspath 'lib'}{#sinclude 's.iec'}m\n");
    t.write("sub/inc/a.iec", "{#include '../inc/b.iec'}{#include './c.iec'}a\n");
    t.write("sub/inc/b.iec", "b\n");
    t.write("sub/inc/c.iec", "c\n");
    t.write("sub/lib/s.iec", "{#include 't.iec'}s\n");
    t.write("sub/lib/t.iec", "t\n");
    JieppOptions opts;
    opts.input_filepaths = {"sub/main.iec"};
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = "x.d";
    opts.dep_targets = {{"tgt"}};
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("tgt: \\\n  sub/main.iec \\\n  sub/inc/a.iec \\\n  sub/inc/../inc/b.iec \\\n"
              "  sub/inc/./c.iec \\\n  sub/lib/s.iec \\\n  sub/lib/t.iec\n",
              t.read("x.d"));
    for (const char* dep : {"sub/main.iec", "sub/inc/a.iec", "sub/inc/../inc/b.iec", "sub/inc/./c.iec",
                            "sub/lib/s.iec", "sub/lib/t.iec"})
        EXPECT_TRUE(fs::exists(dep)) << dep;

    // The same tree through -I, with the main input one level up.
    t.write("top.iec", "{#sinclude 's.iec'}{#include 'sub/inc/c.iec'}x\n");
    opts.input_filepaths = {"top.iec"};
    opts.syspaths = {"./sub/lib"};
    opts.dep_file = "y.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("tgt: \\\n  top.iec \\\n  sub/lib/s.iec \\\n  sub/lib/t.iec \\\n  sub/inc/c.iec\n",
              t.read("y.d"));

    // A file given by the caller is listed by where it was found, too: a
    // -include file found only under -I, and what it includes. The main
    // input comes first (gcc/clang), then the others as they were read.
    t.write("sub/lib/pre.iec", "{#include 't.iec'}p\n");
    opts.include_filepaths = {"pre.iec"};
    opts.dep_file = "z.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("tgt: \\\n  top.iec \\\n  sub/lib/pre.iec \\\n  sub/lib/t.iec \\\n  sub/lib/s.iec \\\n"
              "  sub/inc/c.iec\n",
              t.read("z.d"));
    opts.include_filepaths.clear();

    // --disppath renames the main input only; what it includes is listed
    // where it really is. A leading "./" is dropped from a prerequisite.
    opts.input_filepaths = {"./sub/main.iec"};
    opts.syspaths.clear();
    opts.dep_file = "w.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("tgt: \\\n  sub/main.iec \\\n  sub/inc/a.iec \\\n  sub/inc/../inc/b.iec \\\n"
              "  sub/inc/./c.iec \\\n  sub/lib/s.iec \\\n  sub/lib/t.iec\n",
              t.read("w.d"));
    opts.disppath = "shown/x.iec";
    opts.dep_file = "v.d";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("tgt: \\\n  shown/x.iec \\\n  sub/inc/a.iec \\\n  sub/inc/../inc/b.iec \\\n"
              "  sub/inc/./c.iec \\\n  sub/lib/s.iec \\\n  sub/lib/t.iec\n",
              t.read("v.d"));
    opts.disppath.reset();

    // An absolute operand, and an absolute {#syspath}, stay absolute.
    // Skipped when the build tree's path has a character that Make or a
    // string literal would escape; the expected text is built unescaped.
    const std::string abs_dir = t.dir.generic_string();
    if (abs_dir.find_first_of(" #$'\"{}") == std::string::npos) {
        t.write("abs.iec", "{#include '" + abs_dir + "/sub/inc/c.iec'}{#syspath '" + abs_dir +
                           "/sub/lib'}{#sinclude 't.iec'}x\n");
        opts.input_filepaths = {"abs.iec"};
        opts.dep_file = "u.d";
        ASSERT_EQ(0, jiepp_command(opts));
        EXPECT_EQ("tgt: \\\n  abs.iec \\\n  " + abs_dir + "/sub/inc/c.iec \\\n  " + abs_dir +
                      "/sub/lib/t.iec\n",
                  t.read("u.d"));
    }
    EXPECT_TRUE(messages().empty());
}

// The name of an included file in its line marker and in __FILE__ is the
// path it was reached by, joined as gcc/clang join it (SPEC 13 "The Name of
// an Included File"): nothing is normalised, {#line} does not move the base,
// and --disppath renames the main input only.
TEST_F(JieppCommandTest, IncludedFileNamesFollowGccClang) {
    MpTree t;
    fs::create_directories(t.dir / "sub" / "inc");
    fs::create_directories(t.dir / "lib");
    t.write("sub/main.iec", "{#include 'inc/a.iec'}\n{#line 10 'other.iec'}\n{#include 'inc/c.iec'}\n"
                            "M __FILE__\n{#sinclude 's.iec'}\n");
    t.write("sub/inc/a.iec", "{#include './c.iec'}\nA __FILE__\n");
    t.write("sub/inc/c.iec", "C __FILE__ __FILE_NAME__ __BASE_FILE__\n");
    t.write("lib/s.iec", "S __FILE__\n");
    auto has = [](const std::string& out, const std::string& what) {
        return out.find(what) != std::string::npos;
    };

    JieppOptions opts;
    opts.input_filepaths = {"sub/main.iec"};
    opts.syspaths = {"./lib"};
    opts.output_filepath = "out.piec";
    ASSERT_EQ(0, jiepp_command(opts));
    std::string out = t.read("out.piec");
    EXPECT_TRUE(has(out, "(*{#:0 'sub/main.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "(*{#:0 'sub/inc/a.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "(*{#:0 'sub/inc/./c.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "C 'sub/inc/./c.iec' 'c.iec' 'sub/main.iec'")) << out;
    EXPECT_TRUE(has(out, "A 'sub/inc/a.iec'")) << out;
    // After {#line 10 'other.iec'}: the including file is shown as other.iec,
    // but what it includes is still found and named under sub/.
    EXPECT_TRUE(has(out, "(*{#:0 'sub/inc/c.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "C 'sub/inc/c.iec' 'c.iec' ")) << out;
    EXPECT_TRUE(has(out, "M 'other.iec'")) << out;
    EXPECT_TRUE(has(out, " 'other.iec'}*)")) << out;
    // A header under -I ./lib keeps the path as given.
    EXPECT_TRUE(has(out, "(*{#:0 './lib/s.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "S './lib/s.iec'")) << out;

    // --disppath: the main input is shown by that name; nested files are
    // named by where they are.
    opts.disppath = "shown/x.iec";
    ASSERT_EQ(0, jiepp_command(opts));
    out = t.read("out.piec");
    EXPECT_TRUE(has(out, "(*{#:0 'shown/x.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "(*{#:0 'sub/inc/a.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "C 'sub/inc/./c.iec' 'c.iec' 'shown/x.iec'")) << out;
    opts.disppath.reset();

    // {#syspath ''} is the directory of the file holding it. In a file
    // whose own name has no directory that is the working directory, and a
    // header found there is named by its operand alone (never by an
    // absolute path); in ./sub/dir.iec it is ./sub/.
    t.write("cwd.iec", "{#syspath ''}{#sinclude 'sub/inc/c.iec'}\n");
    opts.input_filepaths = {"cwd.iec"};
    opts.syspaths.clear();
    opts.dep_mode = DepMode::ALL;
    opts.MD = true;
    opts.dep_file = "cwd.d";
    opts.dep_targets = {{"tgt"}};
    ASSERT_EQ(0, jiepp_command(opts));
    out = t.read("out.piec");
    EXPECT_TRUE(has(out, "(*{#:0 'sub/inc/c.iec'}*)")) << out;
    EXPECT_TRUE(has(out, "C 'sub/inc/c.iec' 'c.iec' 'cwd.iec'")) << out;
    EXPECT_EQ("tgt: \\\n  cwd.iec \\\n  sub/inc/c.iec\n", t.read("cwd.d"));

    t.write("sub/dir.iec", "{#syspath ''}{#sinclude 'inc/c.iec'}\n");
    opts.input_filepaths = {"./sub/dir.iec"};
    ASSERT_EQ(0, jiepp_command(opts));
    out = t.read("out.piec");
    EXPECT_TRUE(has(out, "C './sub/inc/c.iec' 'c.iec' './sub/dir.iec'")) << out;
    EXPECT_EQ("tgt: \\\n  sub/dir.iec \\\n  sub/inc/c.iec\n", t.read("cwd.d"));
    EXPECT_TRUE(messages().empty());
}

TEST_F(JieppCommandTest, DepMPIncludesForceIncludedFile) {
    // A -include file is a prerequisite other than the main input, so it gets
    // an empty rule too (gcc/clang).
    MpTree t;
    t.write("mp_pre.iec", "p\n");
    JieppOptions opts;
    opts.input_filepaths = {"mp_main.iec"};
    opts.include_filepaths = {"mp_pre.iec"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "x.d";
    opts.MP = true;
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mp_main.output: \\\n  mp_main.iec \\\n  mp_pre.iec \\\n  mp_a.iec \\\n  mp_b.iec\n"
              "mp_pre.iec:\nmp_a.iec:\nmp_b.iec:\n",
              t.read("x.d"));
}

TEST_F(JieppCommandTest, DepMPWithMTKeepsHeaderNames) {
    // -MT renames the rule's target only.
    MpTree t;
    JieppOptions opts;
    opts.input_filepaths = {"mp_main.iec"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "x.d";
    opts.dep_targets = {{"tgt"}};
    opts.MP = true;
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("tgt: \\\n  mp_main.iec \\\n  mp_a.iec \\\n  mp_b.iec\nmp_a.iec:\nmp_b.iec:\n", t.read("x.d"));
}

TEST_F(JieppCommandTest, DepMPEscapesLikePrerequisites) {
    MpTree t;
    t.write("mp_s.iec", "{#include 'mp s.iec'}\n");
    t.write("mp s.iec", "s\n");
    JieppOptions opts;
    opts.input_filepaths = {"mp_s.iec"};
    opts.dep_mode = DepMode::USER;
    opts.dep_file = "x.d";
    opts.MP = true;
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ("mp_s.output: \\\n  mp_s.iec \\\n  mp\\ s.iec\nmp\\ s.iec:\n", t.read("x.d"));
}

TEST_F(JieppCommandTest, DepMPAloneChangesNothing) {
    // -MP without -M/-MM/-MD/-MMD: same output, no .d file, no diagnostic.
    MpTree t;
    JieppOptions opts;
    opts.input_filepaths = {"mp_main.iec"};
    opts.output_filepath = "plain.iec";
    ASSERT_EQ(0, jiepp_command(opts));
    opts.MP = true;
    opts.output_filepath = "mp.iec";
    ASSERT_EQ(0, jiepp_command(opts));
    EXPECT_EQ(t.read("plain.iec"), t.read("mp.iec"));
    EXPECT_FALSE(fs::exists(t.dir / "mp_main.d"));
    EXPECT_FALSE(fs::exists(t.dir / "mp.d"));
    EXPECT_TRUE(messages().empty());
}

// ─── F3: __VA_OPT__ ─────────────────────────────────────────────────────────

TEST_F(JieppCommandTest, VaOptBasicEmpty) {
    // __VA_OPT__(content) with empty VA_ARGS: content must NOT be emitted.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "vaopt_empty.iec";
    {
        std::ofstream f(src);
        f << "{#define F(...) __VA_OPT__(PRESENT)}\nF()\n";
    }
    fs::path output = tmpdir / "vaopt_empty.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_EQ(std::string::npos, content.find("PRESENT")) << "__VA_OPT__ emitted content with empty VA_ARGS";
}

TEST_F(JieppCommandTest, VaOptBasicNonEmpty) {
    // __VA_OPT__(content) with non-empty VA_ARGS: content MUST be emitted.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "vaopt_nonempty.iec";
    {
        std::ofstream f(src);
        f << "{#define F(...) __VA_OPT__(PRESENT)}\nF(a)\n";
    }
    fs::path output = tmpdir / "vaopt_nonempty.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_NE(std::string::npos, content.find("PRESENT")) << "__VA_OPT__ did not emit content with non-empty VA_ARGS";
}

TEST_F(JieppCommandTest, VaOptEmptyBody) {
    // __VA_OPT__() with non-empty VA_ARGS: empty body still expands to nothing.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "vaopt_emptybody.iec";
    {
        std::ofstream f(src);
        // F(x) with empty __VA_OPT__ body should produce nothing (no PREFIX, no SUFFIX)
        f << "{#define F(...) PREFIX __VA_OPT__() SUFFIX}\nF(x)\n";
    }
    fs::path output = tmpdir / "vaopt_emptybody.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_NE(std::string::npos, content.find("PREFIX")) << "PREFIX missing";
    EXPECT_NE(std::string::npos, content.find("SUFFIX")) << "SUFFIX missing";
}

TEST_F(JieppCommandTest, VaOptStringize) {
    // __VA_OPT__ in stringize context: S() → '', S(hello) → 'hello'.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "vaopt_stringize.iec";
    {
        std::ofstream f(src);
        f << "{#define S(...) @__VA_OPT__(__VA_ARGS__)}\n"
          << "S();\n"
          << "S(hello);\n";
    }
    fs::path output = tmpdir / "vaopt_stringize.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    // S() → stringize of empty → '' (empty IEC string)
    EXPECT_NE(std::string::npos, content.find("'';")) << "S() should produce empty string ''";
    // S(hello) → stringize of 'hello' → 'hello'
    EXPECT_NE(std::string::npos, content.find("'hello';")) << "S(hello) should produce 'hello'";
}

TEST_F(JieppCommandTest, VaOptOutsideVariadic) {
    // __VA_OPT__ in a non-variadic macro body is a PP80 warning at the
    // definition; F() has no parameters, so __VA_OPT__ stays as written.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "vaopt_nonvariadic.iec";
    {
        std::ofstream f(src);
        f << "{#define BAD() __VA_OPT__(X)}\n"
          << "BAD()\n";
    }
    fs::path output = tmpdir / "vaopt_nonvariadic.piec";
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts)) << "PP80 is a warning, not an error";
    const std::string msg = message();
    EXPECT_NE(std::string::npos, msg.find("warning: PP80")) << msg;
    EXPECT_NE(std::string::npos, msg.find("; 'BAD'")) << msg;
    std::string content = read_file(output);
    EXPECT_NE(std::string::npos, content.find("__VA_OPT__(X)")) << content;
}

// ─── B11/B12: -o safety (open only after expansion succeeds) ───────────────

TEST_F(JieppCommandTest, OutputSameAsInputRoundTrips) {
    // B11: -o naming the same path as the input file must not lose the
    // input content -- the whole preprocessed output is now accumulated in
    // memory before -o is (re)opened, so the input is fully read before its
    // own path is truncated.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path self_path = tmpdir / "self_roundtrip.iec";
    {
        std::ofstream f(self_path);
        f << "x := 1;\ny := 2;\n";
    }

    JieppOptions opts;
    opts.input_filepaths = {self_path.generic_string()};
    opts.output_filepath = self_path.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(self_path);
    EXPECT_NE(std::string::npos, content.find("x := 1;")) << "input content lost when -o == input path";
    EXPECT_NE(std::string::npos, content.find("y := 2;")) << "input content lost when -o == input path";
}

TEST_F(JieppCommandTest, OutputFileNotTruncatedOnFailure) {
    // B12: a failing run must not truncate a pre-existing -o target. Since
    // -o is now opened only after expansion has fully succeeded, a failure
    // during expansion (before -o is ever opened) leaves the target
    // completely untouched.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "fail_err.iec";
    {
        std::ofstream f(src);
        f << "before;\n{#error boom}\nafter;\n";
    }
    fs::path output = tmpdir / "fail_stale.out";
    const std::string preexisting = "PREEXISTING\n";
    {
        std::ofstream f(output, std::ios::binary);
        f << preexisting;
    }

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.no_line_markers = true;

    ASSERT_NE(0, jiepp_command(opts)) << "expected failure for {#error}";
    EXPECT_EQ(std::vector<std::string>{"PP91: 'boom'"}, diags());

    ASSERT_TRUE(fs::exists(output)) << "-o target should still exist after a failing run";
    std::string content = read_file(output);
    EXPECT_EQ(preexisting, content) << "-o target was truncated on a failing run";
}

TEST_F(JieppCommandTest, DepFileFailureLeavesMainOutputUntouched) {
    // F2: the separate dependency file (-MF, or auto-named by -MD/-MMD) is
    // now written before -o is opened, so a failure writing it (e.g. -MF
    // names a file inside a nonexistent directory) must leave a pre-existing
    // -o target completely untouched -- not deleted (the old bug: a
    // perfectly good, just-written -o used to be removed by the catch block
    // solely because of this unrelated, later failure) and not overwritten
    // with fresh content either, since -o is never opened at all in this path.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "dep_fail_main.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dep_fail_main.piec";
    const std::string preexisting = "PREEXISTING\n";
    {
        std::ofstream f(output, std::ios::binary);
        f << preexisting;
    }

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = "/nonexistent/deeply/nested/path/dep_fail_main.d";
    opts.no_line_markers = true;

    ASSERT_NE(0, jiepp_command(opts)) << "expected failure writing the dep file";
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; "
              "'/nonexistent/deeply/nested/path/dep_fail_main.d'",
              message());

    ASSERT_TRUE(fs::exists(output)) << "-o target should still exist after a dep-file failure";
    std::string content = read_file(output);
    EXPECT_EQ(preexisting, content) << "-o target was modified by an unrelated dep-file failure";
}

TEST_F(JieppCommandTest, OutputOpenFailureRemovesFreshDepFile) {
    // Companion to DepFileFailureLeavesMainOutputUntouched, covering the
    // opposite failure order: the separate dependency file (-MD, in this
    // case) is written successfully first -- per the F2 ordering, the
    // dep file is always written before -o is opened -- but the later
    // opening of -o then fails (nonexistent directory). Without cleanup
    // this would leave a well-formed .d file on disk naming an output that
    // this run never produced, which a Make-based build could mistake for
    // proof that the target is already up to date. This run created the
    // dep file fresh (it did not exist beforehand), so it must be removed;
    // a dep file left over from an earlier, unrelated run that this run
    // never touched would not be (see the catch-site comment in jiepp.cpp).
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "output_open_fail.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path dep = tmpdir / "output_open_fail.d";
    std::error_code ec;
    fs::remove(dep, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = "/nonexistent/deeply/nested/path/output_open_fail.piec";
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep.generic_string();

    ASSERT_NE(0, jiepp_command(opts)) << "expected failure opening -o";
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; "
              "'/nonexistent/deeply/nested/path/output_open_fail.piec'",
              message());

    EXPECT_FALSE(fs::exists(dep)) << "fresh dep file written by this failed run should have been removed";
}

// ─── B16: -M / -MM / -MD / -MMD / -dM output gating ────────────────────────

TEST_F(JieppCommandTest, MSuppressesPreprocessedOutput) {
    // B16: plain -M (dep_mode ALL without -MD/-MMD) must suppress the
    // preprocessed output. F2 addendum: when a separate dep file (-MF) is
    // also given, -o has nothing left to receive (no preprocessed body, and
    // no dep rule either -- that went to -MF), so -o must not even be
    // created; this supersedes the old "created but empty" behavior, which
    // used to truncate/create a 0-byte -o for no functional reason.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "m_alone.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path output  = tmpdir / "m_alone.piec";
    fs::path dep_out = tmpdir / "m_alone.d";
    fs::remove(output);
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep_out.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    // -o has nothing to write (preprocessed body suppressed by -M, dep rule
    // already went to -MF) and must not be created at all.
    EXPECT_FALSE(fs::exists(output)) << "plain -M with -MF must not create -o";

    ASSERT_TRUE(fs::exists(dep_out));
    std::string dcontent = read_file(dep_out);
    EXPECT_NE(std::string::npos, dcontent.find(src.generic_string())) << "dep file missing source";
}

TEST_F(JieppCommandTest, MOnlyWithOutputWritesRuleToOutput) {
    // F2 addendum: plain -M (no -MD/-MMD) with -o and no -MF has nowhere
    // else to put the dependency rule, so (matching gcc) the rule itself is
    // written into -o; the preprocessed body remains suppressed.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "m_only_out.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "m_only_out.d";
    fs::remove(output);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.dep_mode = DepMode::ALL;
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    ASSERT_TRUE(fs::exists(output));
    std::string pout = read_file(output);
    EXPECT_EQ(std::string::npos, pout.find("x: INT")) << "preprocessed body must stay suppressed, got: " << pout;
    EXPECT_NE(std::string::npos, pout.find(src.generic_string())) << "dependency rule should be written to -o, got: " << pout;
}

TEST_F(JieppCommandTest, MDKeepsPreprocessedOutput) {
    // -MD combines dependency output with normal preprocessed output --
    // positive control for the MSuppressesPreprocessedOutput fix above.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "md_keeps.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path output  = tmpdir / "md_keeps.piec";
    fs::path dep_out = tmpdir / "md_keeps.d";
    fs::remove(output);
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep_out.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string pout = read_file(output);
    EXPECT_NE(std::string::npos, pout.find("x: INT")) << "-MD must keep preprocessed output";

    ASSERT_TRUE(fs::exists(dep_out));
}

TEST_F(JieppCommandTest, DMAloneSuppressesPreprocessedOutput) {
    // -dM alone (no -M/-MM/-MD/-MMD) must dump macros only, suppressing the
    // preprocessed body -- SPECIFICATION.md already documents this; the old
    // not_out formula gated suppression on an unrelated dep-file check.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "dm_alone.iec";
    {
        std::ofstream f(src);
        f << "{#define FOO 1}\nVAR x: INT; END_VAR\n";
    }
    fs::path output = tmpdir / "dm_alone.piec";
    fs::remove(output);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.dM = true;
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string pout = read_file(output);
    EXPECT_NE(std::string::npos, pout.find("{#define FOO 1}")) << "-dM must dump macro definitions";
    EXPECT_EQ(std::string::npos, pout.find("VAR x: INT")) << "-dM alone must suppress preprocessed body";
}

// ─── I1: dependency-rule path escaping ──────────────────────────────────────

TEST_F(JieppCommandTest, DepRulePathEscaping) {
    // I1: a dependency prerequisite path containing a space must be escaped
    // as "\ " in the generated Makefile rule (gcc/clang convention);
    // otherwise a consuming make/ninja would misparse the rule.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path inc_dir = tmpdir / "dep escape dir";
    fs::create_directories(inc_dir);
    fs::path hdr = inc_dir / "esc_hdr.iec";
    {
        std::ofstream f(hdr);
        f << "VAR h: INT; END_VAR\n";
    }
    fs::path src = tmpdir / "dep_escape_main.iec";
    {
        std::ofstream f(src);
        f << "{#include 'dep escape dir/esc_hdr.iec'}\n";
    }
    fs::path output  = tmpdir / "dep_escape_main.piec";
    fs::path dep_out = tmpdir / "dep_escape_main.d";
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep_out.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    ASSERT_TRUE(fs::exists(dep_out));
    std::string dcontent = read_file(dep_out);
    EXPECT_NE(std::string::npos, dcontent.find("dep\\ escape\\ dir/esc_hdr.iec"))
        << "space in dependency path not escaped: " << dcontent;
    EXPECT_EQ(std::string::npos, dcontent.find("dep escape dir/esc_hdr.iec"))
        << "unescaped space present in dep rule: " << dcontent;
}

TEST_F(JieppCommandTest, DepRulePathTabIsEscaped) {
    // F13: a dependency path containing a TAB must be escaped as backslash +
    // an actual TAB byte, mirroring how a space is escaped as backslash + an
    // actual space byte (gcc/clang mkdeps munge() convention) -- not the
    // 2-character C-style "\t" sequence the old code emitted. A raw tab
    // (0x09) is a control character that Win32 itself refuses in real
    // filenames, so this test cannot use an actual tab-named file/directory
    // on disk (confirmed: creating one from a POSIX shell silently remaps
    // the byte into the Private-Use-Area surrogate range, which is not the
    // same file from a native Win32 program's point of view). --disppath
    // overrides only the *displayed* dependency path (see expand.cpp's
    // add_dependency call), independent of the real file read from disk, so
    // it exercises write_dep_rules()/escape_make_path()'s tab branch through
    // the real production seam without needing such a file to exist.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "dep_tab_main.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path dep_out = tmpdir / "dep_tab_main.d";
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.disppath = "dep\ttab\tname.iec";
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep_out.generic_string();
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    ASSERT_TRUE(fs::exists(dep_out));
    std::string dcontent = read_file(dep_out);
    EXPECT_NE(std::string::npos, dcontent.find("dep\\\ttab\\\tname.iec"))
        << "TAB in dependency path must be escaped as backslash + an actual TAB byte, got: " << dcontent;
    EXPECT_EQ(std::string::npos, dcontent.find("\\tname"))
        << "TAB must not be escaped as the literal 2-character \"\\t\" sequence, got: " << dcontent;
}

TEST_F(JieppCommandTest, DepTargetFromMTIsVerbatim) {
    // F10: unlike an auto-derived target, a user-supplied -MT value must be
    // emitted verbatim in the rule head (gcc/clang convention -- only the
    // unimplemented -MQ would Make-escape it), even though it contains
    // Make-special characters ('$' and a space) that would otherwise be
    // escaped if this were the auto-derived target.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "mt_verbatim.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path dep_out = tmpdir / "mt_verbatim.d";
    fs::remove(dep_out);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep_out.generic_string();
    opts.dep_targets = {{"my$target with space"}};
    opts.no_line_markers = true;

    ASSERT_EQ(0, jiepp_command(opts));

    ASSERT_TRUE(fs::exists(dep_out));
    std::string dcontent = read_file(dep_out);
    EXPECT_EQ(0u, dcontent.find("my$target with space:"))
        << "-MT value must be emitted verbatim as the rule head, got: " << dcontent;
    EXPECT_EQ(std::string::npos, dcontent.find("my$$target"))
        << "-MT value must not be Make-escaped, got: " << dcontent;
}

// ─── F6: {#max_blank_lines N} directive ────────────────────────────────────

namespace {
// Counts occurrences of the annotated-style compaction/entry marker prefix
// in `s`. A run compiled with no compaction beyond the file's own entry
// marker yields 1; a compacted run adds one marker per compacted run.
std::size_t count_annotated_markers(const std::string& s) {
    std::size_t n = 0;
    for (std::size_t pos = 0; (pos = s.find("(*{#:", pos)) != std::string::npos; pos += 5)
        ++n;
    return n;
}
} // namespace

TEST_F(JieppCommandTest, MaxBlankLinesDirectiveLowersThreshold) {
    // F6: {#max_blank_lines N} lowers the compaction threshold below the
    // built-in default of 7 -- a run of blank lines too short to compact at
    // the default is compacted once the directive takes effect.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "max_blank_lines_directive_lowers.iec";
    {
        std::ofstream f(src);
        f << "{#max_blank_lines 2}\nA;" << std::string(4, '\n') << "B;\n";
    }
    fs::path output = tmpdir / "max_blank_lines_directive_lowers.piec";

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_EQ(2u, count_annotated_markers(content))
        << "expected the 4-line blank run to be compacted under the "
           "directive-lowered threshold (2); output:\n" << content;
}

TEST_F(JieppCommandTest, MaxBlankLinesDirectiveZeroDisables) {
    // F6: {#max_blank_lines 0} disables compaction entirely, even for a run
    // far longer than the default threshold.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "max_blank_lines_directive_zero.iec";
    {
        std::ofstream f(src);
        f << "{#max_blank_lines 0}\nA;" << std::string(20, '\n') << "B;\n";
    }
    fs::path output = tmpdir / "max_blank_lines_directive_zero.piec";

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_EQ(1u, count_annotated_markers(content))
        << "expected no compaction marker beyond the file's own entry "
           "marker; output:\n" << content;
    EXPECT_NE(std::string::npos, content.find(std::string(20, '\n')))
        << "expected the 20-line blank run to survive verbatim; output:\n" << content;
}

TEST_F(JieppCommandTest, MaxBlankLinesCliOverridesDirective) {
    // F6: a CLI --max-blank-lines value locks the parameter (fix_), so a
    // later {#max_blank_lines} directive attempting to raise it back up is a
    // silent no-op -- the CLI-supplied threshold keeps governing.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "max_blank_lines_cli_overrides.iec";
    {
        std::ofstream f(src);
        f << "{#max_blank_lines 100}\nA;" << std::string(4, '\n') << "B;\n";
    }
    fs::path output = tmpdir / "max_blank_lines_cli_overrides.piec";

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();
    opts.max_blank_lines = 2;

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_EQ(2u, count_annotated_markers(content))
        << "expected the CLI-locked threshold (2) to still govern despite "
           "the in-source directive requesting 100; output:\n" << content;
}

TEST_F(JieppCommandTest, MaxBlankLinesLastValueWins) {
    // F6: compact_blank_lines() runs exactly once, after the whole file has
    // been expanded, reading env.get_max_blank_lines() at that single
    // point -- so the LAST {#max_blank_lines} directive executed during
    // expansion governs the ENTIRE output, including blank runs that
    // occurred earlier in the source, before that directive was even seen.
    fs::current_path(jiepp_root_dir());
    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "max_blank_lines_last_value_wins.iec";
    {
        std::ofstream f(src);
        f << "A;\n{#max_blank_lines 100}\n" << std::string(3, '\n')
          << "{#max_blank_lines 1}\nB;\n";
    }
    fs::path output = tmpdir / "max_blank_lines_last_value_wins.piec";

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = output.generic_string();

    ASSERT_EQ(0, jiepp_command(opts));

    std::string content = read_file(output);
    EXPECT_EQ(2u, count_annotated_markers(content))
        << "expected the 3-line blank run (which occurred while 100 was in "
           "effect) to be compacted under the LAST effective value (1), "
           "confirming the whole-output post-pass semantics; output:\n" << content;
}

// ─── CLI limit options are passed to Env and locked (SPEC 11) ───────────────
//
// Like MaxBlankLinesCliOverridesDirective: each option is set together with
// an in-source directive that tries to raise (or change) it, and the CLI
// value must still govern. A test fails both when the option is not passed
// to Env and when the directive can override it.

TEST_F(JieppCommandTest, MaxIfNestingCliOverridesDirective) {
    JieppOptions opts;
    opts.max_if_nesting = 2;
    // Two levels are within the limit.
    JieppCommandResult r = run_jiepp_command_on(
        "{#max_if_nesting 100}\n{#if 1}\n{#if 1}\nx\n{#endif}\n{#endif}\n", opts,
        "cli_lock_if2.iec");
    EXPECT_EQ(0, r.rc);
    EXPECT_NE(std::string::npos, r.out.find("\nx\n")) << r.out;
    EXPECT_TRUE(empty()) << pending();
    // Three levels exceed it, despite {#max_if_nesting 100}.
    r = run_jiepp_command_on(
        "{#max_if_nesting 100}\n{#if 1}\n{#if 1}\n{#if 1}\nx\n{#endif}\n{#endif}\n{#endif}\n",
        opts, "cli_lock_if3.iec");
    EXPECT_EQ(1, r.rc);
    EXPECT_EQ("cli_lock_if3.iec:4.0: error: PP61: Maximum conditional nesting depth exceeded",
              message());
}

TEST_F(JieppCommandTest, MaxIncludeDepthCliOverridesDirective) {
    // main -> a -> b is three files deep; the CLI limit is two.
    const fs::path dir = fs::temp_directory_path();
    write_file(dir / "cli_lock_inc_b.iec", "b\n");
    write_file(dir / "cli_lock_inc_a.iec", "{#include 'cli_lock_inc_b.iec'}\na\n");
    JieppOptions opts;
    opts.max_include_depth = 2;
    JieppCommandResult r = run_jiepp_command_on(
        "{#max_include_depth 100}\n{#include 'cli_lock_inc_a.iec'}\nm\n", opts,
        "cli_lock_inc.iec");
    std::error_code ec;
    fs::remove(dir / "cli_lock_inc_a.iec", ec);
    fs::remove(dir / "cli_lock_inc_b.iec", ec);
    EXPECT_EQ(1, r.rc);
    EXPECT_EQ((std::vector<std::string>{
                  "In file included from cli_lock_inc.iec:2:",
                  "cli_lock_inc_a.iec:1.0: error: PP12: Maximum include depth exceeded; "
                  "'cli_lock_inc_b.iec'",
              }),
              messages());
}

TEST_F(JieppCommandTest, MaxExpansionDepthCliOverridesDirective) {
    // I(I(I(0))) needs an expansion depth of 4; the CLI limit is three.
    JieppOptions opts;
    opts.max_expansion_depth = 3;
    JieppCommandResult r = run_jiepp_command_on(
        "{#max_expansion_depth 100}\n{#define I(a) (a)+1}\nI(I(I(0)));\n", opts,
        "cli_lock_exp.iec");
    EXPECT_EQ(1, r.rc);
    EXPECT_EQ("cli_lock_exp.iec:3.0: error: PP60: Maximum expansion depth exceeded", message());
}

TEST_F(JieppCommandTest, MaxExpansionDepthCliLimitsWithoutDirective) {
    // No directive in the source: the value reaches the run only via the CLI.
    // I(I(I(0))) needs an expansion depth of 4, so 3 fails and 4 passes.
    const std::string input = "{#define I(a) (a)+1}\nI(I(I(0)));\n";
    JieppOptions opts;
    opts.max_expansion_depth = 3;
    JieppCommandResult r = run_jiepp_command_on(input, opts, "cli_depth_lo.iec");
    EXPECT_EQ(1, r.rc);
    EXPECT_EQ("cli_depth_lo.iec:2.0: error: PP60: Maximum expansion depth exceeded", message());

    opts.max_expansion_depth = 4;
    r = run_jiepp_command_on(input, opts, "cli_depth_hi.iec");
    EXPECT_EQ(0, r.rc);
    EXPECT_TRUE(empty());
    EXPECT_EQ("(*{#:0 'cli_depth_hi.iec'}*)\n\n(((0)+1)+1)+1;\n", r.out);
}

TEST_F(JieppCommandTest, PragmaStyleCliOverridesDirective) {
    // The line markers after the directive (around the include) keep the
    // CLI's standard style; without the lock they would be annotated.
    const fs::path dir = fs::temp_directory_path();
    write_file(dir / "cli_lock_style_b.iec", "b\n");
    JieppOptions opts;
    opts.pp_output_pragma_style = "standard";
    JieppCommandResult r = run_jiepp_command_on(
        "{#pp_output_pragma_style annotated}\nA;\n{#include 'cli_lock_style_b.iec'}\nB;\n", opts,
        "cli_lock_style.iec");
    std::error_code ec;
    fs::remove(dir / "cli_lock_style_b.iec", ec);
    EXPECT_EQ(0, r.rc);
    EXPECT_EQ("{#:0 'cli_lock_style.iec'}\n\nA;\n{#:0 'cli_lock_style_b.iec'}\nb\n"
              "{#:3 'cli_lock_style.iec'}\nB;\n",
              r.out);
}

// ─── -o - means stdout ─────────────────────────────────────────────────────

TEST_F(JieppCommandTest, OutputDashMeansStdout) {
    // gcc/clang convention: "-o -" writes the preprocessed output to stdout,
    // not to a literal file named "-". Captured in-process by swapping
    // std::cout's streambuf (jiepp_command() always writes through
    // &std::cout when opts.output_filepath is unset or "-").
    fs::current_path(jiepp_root_dir());
    fs::path dash_marker = fs::current_path() / "-";
    std::error_code rm_ec;
    fs::remove(dash_marker, rm_ec); // defensive: clear any stray "-" up front

    auto tmpdir = fs::temp_directory_path();
    fs::path src = tmpdir / "o_dash.iec";
    {
        std::ofstream f(src);
        f << "{#define Z 7}\nout := Z;\n";
    }

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = "-";

    std::ostringstream captured;
    int rc;
    {
        CoutRedirect cout_guard(captured);
        rc = jiepp_command(opts);
    }

    ASSERT_EQ(0, rc);
    EXPECT_NE(std::string::npos, captured.str().find("out := 7"))
        << "stdout: " << captured.str();
    EXPECT_FALSE(fs::exists(dash_marker))
        << "-o - must not create a file literally named '-'";
}

TEST_F(JieppCommandTest, MDFromStdinWithoutMFOrOutputStillRejected) {
    // G: jiepp intentionally keeps rejecting -MD/-MMD from stdin with
    // neither -MF nor -o (PP13) -- verified that GNU cpp 5.3.0 does NOT
    // error in this exact case: it applies its own "strip directory and
    // suffix from the input name" rule to the literal placeholder "-" and
    // silently writes a file named "-.d" to the current directory instead.
    // The coordinator's instruction was to keep this diagnostic unless gcc
    // clearly differs, and report the difference rather than chase it (an
    // unconditional, unnamed
    // "-.d" appearing in the user's CWD on every stdin+-MD invocation seems
    // more likely to surprise than to help).
    fs::current_path(jiepp_root_dir());
    JieppOptions opts;
    opts.input_filepaths = {"-"};
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    EXPECT_NE(0, jiepp_command(opts));
    EXPECT_EQ(Issue::Code::INVALID_COMMAND, code());
}

TEST_F(JieppCommandTest, MDWithoutOutputDerivesDepFileInCwdNotInputDirectory) {
    // G: without -o, gcc's own -MD rule strips the input's directory
    // component (not just its suffix) and resolves the result against the
    // *current* directory, not the input file's own directory -- verified
    // against GNU cpp 5.3.0: "cpp -MD subdir/in.c"
    // run from a different CWD writes "in.d" there, not "subdir/in.d". Run
    // with CWD pointed at a scratch directory (restored afterward) so
    // nothing lands in the repo.
    fs::path scratch_dir = fs::temp_directory_path() / "jiepp_md_subdir_test";
    std::error_code ec;
    fs::remove_all(scratch_dir, ec);
    fs::create_directories(scratch_dir / "subdir");

    fs::path src = scratch_dir / "subdir" / "in.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path dep_in_cwd = scratch_dir / "in.d";
    fs::path dep_in_subdir = scratch_dir / "subdir" / "in.d"; // must NOT be used

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    std::ostringstream captured;
    int rc;
    {
        CwdGuard cwd_guard(scratch_dir);
        CoutRedirect cout_guard(captured);
        rc = jiepp_command(opts);
    }

    ASSERT_EQ(0, rc);
    EXPECT_TRUE(fs::exists(dep_in_cwd))
        << "expected the auto-derived dep file in the current directory: " << dep_in_cwd.generic_string();
    EXPECT_FALSE(fs::exists(dep_in_subdir))
        << "the dep file must not be written next to the input file";

    fs::remove_all(scratch_dir, ec);
}

TEST_F(JieppCommandTest, MDWithOutputNoSuffixAppendsDotD) {
    // G: -o with no suffix at all (e.g. "-o out") still gets ".d" appended
    // wholesale rather than, say, being rejected or left as "out" -- matches
    // GNU cpp 5.3.0's plain "argument, with a suffix of .d" rule (verified
    // empirically).
    fs::path scratch_dir = fs::temp_directory_path() / "jiepp_md_nosuffix_test";
    std::error_code ec;
    fs::remove_all(scratch_dir, ec);
    fs::create_directories(scratch_dir);

    fs::path src = scratch_dir / "in.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path out_path = scratch_dir / "out"; // no suffix
    fs::path dep_out = scratch_dir / "out.d";

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    int rc;
    {
        CwdGuard cwd_guard(scratch_dir);
        rc = jiepp_command(opts);
    }

    ASSERT_EQ(0, rc);
    EXPECT_TRUE(fs::exists(out_path));
    EXPECT_TRUE(fs::exists(dep_out)) << "expected 'out.d': " << dep_out.generic_string();

    fs::remove_all(scratch_dir, ec);
}

TEST_F(JieppCommandTest, OutputDashWithMDDerivesDepFileFromLiteralDashArgument) {
    // G: -o - combined with -MD (no -MF) does NOT fall back to deriving the
    // dep name from the input, unlike a bare "no -o at all" -- gcc's own
    // rule ("if -o is given, use its argument [literally], with a suffix of
    // .d") does not special-case "-" here the way it does for the main
    // output. Empirically verified against GNU cpp 5.3.0: "cpp -MD in.c
    // -o -" creates a file literally named "-.d" in
    // the current directory. Run with CWD pointed at a scratch directory
    // (restored afterward), not the repo root, since that stray "-.d" is
    // exactly the kind of file this test must not leave behind.
    fs::path scratch_dir = fs::temp_directory_path() / "jiepp_dash_md_test";
    std::error_code ec;
    fs::remove_all(scratch_dir, ec);
    fs::create_directories(scratch_dir);

    fs::path src = scratch_dir / "o_dash_md.iec";
    {
        std::ofstream f(src);
        f << "VAR x: INT; END_VAR\n";
    }
    fs::path dash_marker = scratch_dir / "-";
    fs::path dash_dep_marker = scratch_dir / "-.d";
    fs::path input_derived_dep_marker = scratch_dir / "o_dash_md.d"; // must NOT be used

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = "-";
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    std::ostringstream captured;
    int rc;
    {
        CwdGuard cwd_guard(scratch_dir);
        CoutRedirect cout_guard(captured);
        rc = jiepp_command(opts);
    }

    ASSERT_EQ(0, rc);
    EXPECT_TRUE(fs::exists(dash_dep_marker))
        << "-o - -MD (no -MF) should create '-.d' in the current directory, matching GNU cpp 5.3.0";
    EXPECT_FALSE(fs::exists(input_derived_dep_marker))
        << "-o - must not fall back to deriving the dep name from the input";
    EXPECT_FALSE(fs::exists(dash_marker))
        << "-o - must still never create a file literally named '-' for the main output";

    fs::remove_all(scratch_dir, ec);
}

// ─── Unit E: continue-after-error mode (U2) ───────────────────────────────
//
// Shared helpers below: jiepp_command() only ever writes the preprocessed
// result through &std::cout when opts.output_filepath is unset or "-", so
// capturing it in-process just means swapping std::cout's streambuf for the
// call's duration (same technique as OutputDashMeansStdout above).

namespace {

fs::path write_temp_iec(const std::string& stem, const std::string& content) {
    fs::path p = fs::temp_directory_path() / (stem + ".iec");
    std::ofstream f(p, std::ios::binary);
    f << content;
    return p;
}

std::string run_capturing_stdout(const JieppOptions& opts, int& rc) {
    std::ostringstream captured;
    {
        CoutRedirect cout_guard(captured);
        rc = jiepp_command(opts);
    }
    return captured.str();
}

} // namespace

// E5: a jiepp equivalent of gcc's e2.c torture test (BEFORE;/#error/
// #if 1/0/#warning/redefinition/AFTER;). Continuing past every non-abort
// ERROR reaches the end of the file without crashing, still emitting
// AFTER; -- exit code is 1 either way (U2), and since no -o was given, the
// destination table's stdout row for the plain preprocessed result (E3)
// says the full compacted output is still printed despite the errors.
TEST_F(JieppCommandTest, ContinueModeGccE2Equivalent) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_e2", R"IEC(BEFORE;
{#error stop}
{#if 1/0}
SKIPPED;
{#endif}
{#warning careful}
{#define FOO 1}
{#define FOO 2}
AFTER;
)IEC");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("BEFORE")) << out;
    EXPECT_NE(std::string::npos, out.find("AFTER"))   << out;
    // {#if 1/0}: division by zero makes the condition false (SPEC 6.3), so
    // this behaves like any other false {#if} -- its body is skipped, not
    // emitted.
    EXPECT_EQ(std::string::npos, out.find("SKIPPED")) << out;
    EXPECT_GE(Issue::error_count_, 2) << "expected #error and 1/0 to both count";
    // One diagnostic for each of the four problems of the input, in order.
    EXPECT_EQ((std::vector<std::string>{"PP91: 'stop'",
                                        "PP52: Invalid expression; 'division by zero'",
                                        "PP92: 'careful'",
                                        "PP35: Macro redefined; 'FOO'"}),
              diags());
}

// E3 destination table, row 1 vs row 2: the same continuable error, once
// with no -o (stdout row, prints in full) and once with -o FILE (silently
// nothing, and -o is never created).
TEST_F(JieppCommandTest, ContinueModeErrorCountWithOutputFileWritesNothing) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_e3_file", "{#error stop}\nAFTER;\n");
    fs::path out_path = fs::temp_directory_path() / "continue_e3_file.piec";
    std::error_code ec;
    fs::remove(out_path, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();

    EXPECT_EQ(1, jiepp_command(opts));
    EXPECT_EQ(std::vector<std::string>{"PP91: 'stop'"}, diags());
    EXPECT_FALSE(fs::exists(out_path)) << "-o must not be created when error_count_ >= 1";
}

TEST_F(JieppCommandTest, ContinueModeErrorCountLeavesExistingOutputFileUntouched) {
    // E5: an existing -o/.d file must stay byte-for-byte identical, not
    // just "still exist" -- a stale-but-untouched file is exactly what a
    // Make-based build needs to correctly decide to reprocess it later.
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_e3_existing", "{#error stop}\nAFTER;\n");
    fs::path out_path = fs::temp_directory_path() / "continue_e3_existing.piec";
    const std::string sentinel = "PRE-EXISTING CONTENT, MUST NOT CHANGE";
    {
        std::ofstream f(out_path, std::ios::binary);
        f << sentinel;
    }

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();

    EXPECT_EQ(1, jiepp_command(opts));
    EXPECT_EQ(std::vector<std::string>{"PP91: 'stop'"}, diags());
    std::string actual = read_file(out_path);
    EXPECT_EQ(sentinel, actual);
}

// E3 destination table, row 3 vs row 4: -dM differs from the plain
// preprocessed result specifically for the stdout case (it is not
// suppressed by error_count_ >= 1, since the macro table is already
// complete by the time processing reaches the end) -- but -o FILE is still
// silently nothing, same as the plain result.
TEST_F(JieppCommandTest, ContinueModeDMPrintsFullMacroListOnStdoutDespiteError) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_dm_stdout", "{#define FOO 42}\n{#error stop}\n{#define BAR 7}\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.dM = true;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_EQ(std::vector<std::string>{"PP91: 'stop'"}, diags());
    EXPECT_NE(std::string::npos, out.find("{#define FOO 42}")) << out;
    EXPECT_NE(std::string::npos, out.find("{#define BAR 7}"))  << out;
}

// R2: a {#define} rejected for a duplicate parameter name never reaches
// env.define(), so -dM's macro table must not list it either.
TEST_F(JieppCommandTest, ContinueModeDuplicateMacroParameterNotInDM) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_dup_param",
        "{#define F(x) [x]}\n{#define F(y,y) <y>}\n{#define G(a,a) a}\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.dM = true;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("{#define F(x) [x]}")) << out;
    EXPECT_EQ(std::string::npos, out.find("F(y,y)")) << out;
    EXPECT_EQ(std::string::npos, out.find("{#define G(")) << out;
    EXPECT_EQ(2, Issue::error_count_);
    EXPECT_EQ((std::vector<std::string>{"PP36: Duplicate macro parameter name; 'y'",
                                        "PP36: Duplicate macro parameter name; 'a'"}),
              diags());
}

TEST_F(JieppCommandTest, ContinueModeDMWithOutputFileWritesNothing) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_dm_file", "{#define FOO 42}\n{#error stop}\n");
    fs::path out_path = fs::temp_directory_path() / "continue_dm_file.piec";
    std::error_code ec;
    fs::remove(out_path, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();
    opts.dM = true;

    EXPECT_EQ(1, jiepp_command(opts));
    EXPECT_EQ(std::vector<std::string>{"PP91: 'stop'"}, diags());
    EXPECT_FALSE(fs::exists(out_path));
}

// E3 destination table, row 5: -M/-MM without -MF never prints a partial
// dependency list on error, even to stdout -- unlike the plain preprocessed
// result and -dM, a half-built dependency list could make a Make-based
// build think it already has every prerequisite when it does not.
TEST_F(JieppCommandTest, ContinueModeMWithoutMFPrintsNothingOnStdoutDespiteError) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_m_stdout", "{#error stop}\nAFTER;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.dep_mode = DepMode::ALL;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_EQ(std::vector<std::string>{"PP91: 'stop'"}, diags());
    EXPECT_TRUE(out.empty()) << out;
}

// E3 destination table, row 7: -MD behaves like the plain preprocessed
// result for the main output (full print on the stdout row), but the
// separate dependency file must not be written when error_count_ >= 1.
TEST_F(JieppCommandTest, ContinueModeMDPrintsOutputButSkipsDepFile) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_md_stdout", "BEFORE;\n{#error stop}\nAFTER;\n");
    fs::path dep_out = fs::temp_directory_path() / "continue_md_stdout.d";
    std::error_code ec;
    fs::remove(dep_out, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_EQ(std::vector<std::string>{"PP91: 'stop'"}, diags());
    EXPECT_NE(std::string::npos, out.find("BEFORE")) << out;
    EXPECT_NE(std::string::npos, out.find("AFTER"))  << out;
    EXPECT_FALSE(fs::exists(dep_out)) << "-MD's dep file must not be written when error_count_ >= 1";
}

// E4: a code in the continue-mode abort set (here PP11, a missing
// #include) still stops processing outright, like a gcc fatal error --
// but (destination table's stdout row) whatever of the output had already
// been produced before the abort is still flushed to stdout, unlike the
// ordinary trailing-error case above where the *whole* file's compacted
// output is available. -o FILE instead gets nothing, and no file is
// created.
TEST_F(JieppCommandTest, AbortedMidExpandPrintsPartialOutputToStdout) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("abort_partial_stdout",
        "BEFORE;\n{#include 'definitely_does_not_exist.iec'}\nAFTER;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_EQ(std::vector<std::string>{"PP11: No such file or directory; 'definitely_does_not_exist.iec'"},
              diags());
    EXPECT_NE(std::string::npos, out.find("BEFORE")) << out;
    // Processing stopped at the failed #include: AFTER; was never reached.
    EXPECT_EQ(std::string::npos, out.find("AFTER")) << out;
}

TEST_F(JieppCommandTest, AbortedMidExpandWithOutputFileWritesNothing) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("abort_partial_file",
        "BEFORE;\n{#include 'definitely_does_not_exist.iec'}\nAFTER;\n");
    fs::path out_path = fs::temp_directory_path() / "abort_partial_file.piec";
    std::error_code ec;
    fs::remove(out_path, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();

    EXPECT_EQ(1, jiepp_command(opts));
    EXPECT_EQ(std::vector<std::string>{"PP11: No such file or directory; 'definitely_does_not_exist.iec'"},
              diags());
    EXPECT_FALSE(fs::exists(out_path));
}

// E4b: a PP10 raised *after* the preprocessed output was already fully
// built -- opening the auto-named -MD dependency file, or opening -o --
// gets the same partial-output treatment as E4/E4a (gcc has already
// flushed its own output before either of those can fail).
TEST_F(JieppCommandTest, DepFileOpenFailureAfterBuildPrintsFullOutputToStdout) {
    // G: without -o, the auto-derived dep path is the input's stem (no
    // directory) with ".d", resolved against the *current directory* --
    // not the input file's own directory (verified against GNU cpp 5.3.0)
    // -- so this test runs with CWD pointed at a
    // scratch directory (restored afterward) rather than assuming the dep
    // file lands next to the input under temp_directory_path().
    fs::path scratch_dir = fs::temp_directory_path() / "jiepp_e4b_dep_stdout_test";
    std::error_code ec;
    fs::remove_all(scratch_dir, ec);
    fs::create_directories(scratch_dir);

    fs::path src = scratch_dir / "e4b_dep_stdout.iec";
    {
        std::ofstream f(src);
        f << "BEFORE;\nAFTER;\n";
    }
    // Occupy the auto-derived dep path (CWD/"e4b_dep_stdout.d") with a
    // directory of the same name so opening it as a file fails (PP10).
    fs::path dep_out = scratch_dir / "e4b_dep_stdout.d";
    fs::create_directory(dep_out, ec);
    ASSERT_TRUE(fs::is_directory(dep_out));

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    int rc = 0;
    std::string out;
    {
        CwdGuard cwd_guard(scratch_dir);
        out = run_capturing_stdout(opts, rc);
    }

    EXPECT_EQ(1, rc);
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; 'e4b_dep_stdout.d'", message());
    EXPECT_NE(std::string::npos, out.find("BEFORE")) << out;
    EXPECT_NE(std::string::npos, out.find("AFTER"))  << out;
    EXPECT_TRUE(fs::is_directory(dep_out)) << "the blocking directory must be left alone, not removed";

    fs::remove_all(scratch_dir, ec);
}

TEST_F(JieppCommandTest, DepFileOpenFailureAfterBuildWithOutputFileWritesNothing) {
    // Same obstruction as above, but with an explicit -o FILE: stdout must
    // stay empty and -o must never be created (destination table: -o FILE
    // always prints nothing, dependency-file failure or not).
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("e4b_dep_file", "BEFORE;\nAFTER;\n");
    fs::path dep_out = fs::temp_directory_path() / "e4b_dep_file.d";
    std::error_code ec;
    fs::remove_all(dep_out, ec);
    fs::create_directory(dep_out, ec);
    ASSERT_TRUE(fs::is_directory(dep_out));
    fs::path out_path = fs::temp_directory_path() / "e4b_dep_file.piec";
    fs::remove(out_path, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    // The dep file is named after -o (an absolute temp path).
    EXPECT_EQ(std::vector<std::string>{"PP10: An error occurred with the file; '" + dep_out.generic_string() + "'"},
              diags());
    EXPECT_TRUE(out.empty()) << out;
    EXPECT_FALSE(fs::exists(out_path));
    EXPECT_TRUE(fs::is_directory(dep_out));

    fs::remove_all(dep_out, ec);
}

// E4b, -o open failure specifically (as opposed to the dep-file open
// failure above): an -o FILE that cannot be
// opened can *never* coincide with a stdout destination (pp_output_to_stdout
// requires -o to be omitted, or explicitly "-", neither of which ever fails
// to open) -- so unlike the dep-file-open-failure case above, this always
// falls into E4b's "else" branch: stdout stays empty, matching plain -o
// FILE's ordinary error/abort behavior (ErrorFormatFileError et al. above
// already cover the file-not-created side of this; this test adds the
// "and stdout printed nothing either" side that only exists post-unit-E).
TEST_F(JieppCommandTest, OutputOpenFailureAfterBuildPrintsNothingToStdout) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("e4b_o_file", "BEFORE;\nAFTER;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = "/nonexistent/dir/e4b_o.piec";

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; '/nonexistent/dir/e4b_o.piec'",
              message());
    EXPECT_TRUE(out.empty()) << out;
}

// E2: --silent suppresses the printed diagnostics but not the error count
// (still exit 1); -w suppresses only unpromoted-warning *output*, not the
// count either (there is nothing to count here, since no -Werror is set,
// but the run must still succeed/continue exactly the same).
TEST_F(JieppCommandTest, SilentStillCountsErrorsAndExitsNonZero) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("continue_silent", "BEFORE;\n{#error stop}\nAFTER;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.silent = true;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("BEFORE")) << out;
    EXPECT_NE(std::string::npos, out.find("AFTER"))  << out;
}

// C: PP45 (UNKNOWN_DIRECTIVE) is now ERROR, like gcc's "invalid
// preprocessing directive": it is not in the abort set (Issue::aborts()),
// so it is counted and processing keeps going, exiting 1 with the rest of the
// file still emitted.
TEST_F(JieppCommandTest, UnknownDirectiveIsErrorAndContinues) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("unknown_directive_error", "x;\n{#foo}\ny;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("x;")) << out;
    EXPECT_NE(std::string::npos, out.find("y;")) << out;
    EXPECT_NE(std::string::npos, message().find("error: PP45")) << message();
}

// C3: -w only suppresses WARNING-severity output (Issue::suppress_warnings_
// checks is_warning(code)); it must not hide PP45 now that it is ERROR.
TEST_F(JieppCommandTest, UnknownDirectiveNotHiddenByDashW) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("unknown_directive_dash_w", "x;\n{#foo}\ny;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.suppress_warnings = true;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("x;")) << out;
    EXPECT_NE(std::string::npos, out.find("y;")) << out;
    EXPECT_NE(std::string::npos, message().find("error: PP45")) << message();
}

// C4: {#ignore PP45} suppresses the diagnostic entirely -- no error is
// counted, so the run exits 0.
TEST_F(JieppCommandTest, UnknownDirectiveIgnoredExitsZero) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("unknown_directive_ignored", "{#ignore PP45}\nx;\n{#foo}\ny;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("x;")) << out;
    EXPECT_NE(std::string::npos, out.find("y;")) << out;
}

// ─── R1: built-in function macros __error / __assert (SPEC 12.9) ─────────

// E21: -dM lists neither built-in function macro (like __COUNTER__ and
// gcc/clang -dM), while user macros are still listed.
TEST_F(JieppCommandTest, DMExcludesBuiltinFunctionMacros) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("r1_dm_builtins", "{#define USER 1}\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.dM = true;

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("{#define USER 1}")) << out;
    EXPECT_EQ(std::string::npos, out.find("__error")) << out;
    EXPECT_EQ(std::string::npos, out.find("__assert")) << out;
    EXPECT_EQ(std::string::npos, out.find("__counter")) << out;
    EXPECT_EQ(std::string::npos, out.find("__counter_peek")) << out;
    EXPECT_EQ(std::string::npos, out.find("__counter_set")) << out;
    EXPECT_EQ(std::string::npos, out.find("__nosplit")) << out;
}

// R2 (N14): the named counters live as long as the Env of one run, so an
// -include file and the main input share them.
TEST_F(JieppCommandTest, CountersSharedAcrossIncludeOption) {
    fs::current_path(jiepp_root_dir());
    fs::path inc = write_temp_iec("r2_counter_inc", "INC __counter(k);\n");
    fs::path src = write_temp_iec("r2_counter_main", "MAIN __counter(k) __counter_peek(k);\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.include_filepaths = {inc.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("INC 0;")) << out;
    EXPECT_NE(std::string::npos, out.find("MAIN 1 2;")) << out;
}

// E23: like {#error}, a PP91 from __error/__assert is counted and processing
// continues (later text and later diagnostics are still processed), the exit
// code is 1, and -o is not written.
TEST_F(JieppCommandTest, BuiltinErrorContinuesAndFailsLikeHashError) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("r1_builtin_continue",
                                  "BEFORE;\n__error(first)\nMIDDLE;\n__assert(0, second)\nAFTER;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("BEFORE;")) << out;
    EXPECT_NE(std::string::npos, out.find("MIDDLE;")) << out;
    EXPECT_NE(std::string::npos, out.find("AFTER;")) << out;
    auto ms = messages();
    ASSERT_EQ(2u, ms.size());
    EXPECT_NE(std::string::npos, ms[0].find(":2.0: error: PP91: 'first'")) << ms[0];
    EXPECT_NE(std::string::npos, ms[1].find(":4.0: error: PP91: 'second'")) << ms[1];

    fs::path out_path = fs::temp_directory_path() / "r1_builtin_continue.piec";
    std::error_code ec;
    fs::remove(out_path, ec);
    opts.output_filepath = out_path.generic_string();
    EXPECT_EQ(1, jiepp_command(opts));
    // The second run reports the same two diagnostics.
    EXPECT_EQ((std::vector<std::string>{"PP91: 'first'", "PP91: 'second'"}), diags());
    EXPECT_FALSE(fs::exists(out_path)) << "-o must not be created when error_count_ >= 1";
}

// M5/L4: -U __assert warns PP35 at the CLI location (clang "undefining
// builtin macro"), exits 0, and __assert(...) is then plain text; with
// -Werror the warning makes the run fail.
TEST_F(JieppCommandTest, UOptionOnBuiltinWarns) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("r1_u_builtin", "__assert(0, m);\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.add_undefs({"__assert"});

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);

    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("__assert(0, m);")) << out;
    EXPECT_EQ("jiepp: warning: PP35: Macro redefined; '__assert: undefining built-in macro'",
              message());

    opts.werror = true;
    out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(1, rc);
    EXPECT_EQ("jiepp: error: PP35: Macro redefined; '__assert: undefining built-in macro'",
              message());
}

// __has_builtin lets a header detect that -D __assert= disabled __assert:
// PP35 for the -D, then the guard raises PP91 (exit 1). The input goes to the
// temp directory; nothing under the repository is touched.
TEST_F(JieppCommandTest, HasBuiltinDetectsDisabledAssertCli) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("has_builtin_guard",
        "{#if \\not\\ __has_builtin(__assert)}{#error assert disabled}{#endif}\nBODY;\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.add_defines({"__assert="});

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos, out.find("BODY")) << out;

    auto msgs = messages();
    ASSERT_EQ(2u, msgs.size());
    EXPECT_NE(std::string::npos, msgs[0].find("warning: PP35")) << msgs[0];
    EXPECT_NE(std::string::npos, msgs[0].find("__assert: redefining built-in macro")) << msgs[0];
    EXPECT_NE(std::string::npos, msgs[1].find("error: PP91")) << msgs[1];
    EXPECT_NE(std::string::npos, msgs[1].find("'assert disabled'")) << msgs[1];

    std::error_code ec;
    fs::remove(src, ec);
}

// The function form -D '__assert(...)=' removes the whole __assert call; the
// object form -D __assert= leaves the argument text "(0, m)" in the output.
TEST_F(JieppCommandTest, DisableAssertFunctionFormRemovesCallCli) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("assert_disable_form", "__assert(0, m);\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    opts.add_defines({"__assert(...)="});
    std::string out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(0, rc);
    EXPECT_EQ(std::string::npos, out.find("(0, m)")) << out;
    EXPECT_EQ(std::string::npos, out.find("__assert")) << out;
    EXPECT_NE(std::string::npos, out.find(";")) << out;
    EXPECT_EQ("jiepp: warning: PP35: Macro redefined; '__assert: redefining built-in macro'",
              message());

    opts.macro_options.clear();
    opts.add_defines({"__assert="});
    out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("(0, m);")) << out;
    EXPECT_EQ("jiepp: warning: PP35: Macro redefined; '__assert: redefining built-in macro'",
              message());

    std::error_code ec;
    fs::remove(src, ec);
}

// -U __has_builtin warns PP35 (the operator keeps working) and exits 0.
TEST_F(JieppCommandTest, UOptionOnHasBuiltinWarns) {
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("has_builtin_u",
        "{#if __has_builtin(__LINE__)}OPERATOR_WORKS{#endif}\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.add_undefs({"__has_builtin"});

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("OPERATOR_WORKS")) << out;
    EXPECT_EQ("jiepp: warning: PP35: Macro redefined; '__has_builtin: undefining built-in macro'",
              message());

    std::error_code ec;
    fs::remove(src, ec);
}

// -Wundef switches PP54 on: a warning on stderr in clang's wording, exit 0.
// Without the option nothing is printed. The input goes to the temp
// directory; the Issue state is reset when the test ends.
TEST_F(JieppCommandTest, WundefPrintsWarningExitZero) {
    IssueStateReset reset;
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("wundef_cli", "{#if FOO}A{#else}B{#endif}\n");

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = 0;
    std::string out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("B")) << out;
    EXPECT_TRUE(empty());

    opts.warnings = {{WarningAction::ENABLE, Issue::Code::UNDEFINED_IDENTIFIER}};   // -Wundef
    out = run_capturing_stdout(opts, rc);
    EXPECT_EQ(0, rc);
    EXPECT_NE(std::string::npos, out.find("B")) << out;
    std::string msg = message();
    EXPECT_NE(std::string::npos,
              msg.find(":1.0: warning: PP54: 'FOO' is not defined, evaluates to 0")) << msg;

    std::error_code ec;
    fs::remove(src, ec);
}

// -Werror=undef: PP54 is an error (exit 1, -o not written). -w still shows
// it, --silent hides it (still exit 1), -Werror alone does not switch PP54 on.
TEST_F(JieppCommandTest, WerrorUndefCli) {
    IssueStateReset reset;
    fs::current_path(jiepp_root_dir());
    fs::path src = write_temp_iec("werror_undef_cli", "{#if FOO}A{#else}B{#endif}\n");
    fs::path out_path = fs::temp_directory_path() / "werror_undef_cli.piec";
    std::error_code ec;
    fs::remove(out_path, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.output_filepath = out_path.generic_string();
    opts.warnings = {{WarningAction::PROMOTE, Issue::Code::UNDEFINED_IDENTIFIER}};  // -Werror=undef
    Issue::initialize(output());
    EXPECT_EQ(1, jiepp_command(opts));
    std::string msg = message();
    EXPECT_NE(std::string::npos,
              msg.find(":1.0: error: PP54: 'FOO' is not defined, evaluates to 0")) << msg;
    EXPECT_FALSE(fs::exists(out_path));

    Issue::initialize(output());
    opts.suppress_warnings = true;
    EXPECT_EQ(1, jiepp_command(opts));
    msg = message();
    EXPECT_NE(std::string::npos, msg.find("error: PP54: 'FOO'")) << msg;

    Issue::initialize(output());
    opts.suppress_warnings = false;
    opts.silent = true;
    EXPECT_EQ(1, jiepp_command(opts));
    EXPECT_TRUE(empty());
    EXPECT_FALSE(fs::exists(out_path));

    // -Wundef and -Werror combined with -Werror=undef: still an error, exit 1.
    Issue::initialize(output());
    opts.silent = false;
    opts.warnings.push_back({WarningAction::ENABLE, Issue::Code::UNDEFINED_IDENTIFIER});  // -Wundef
    EXPECT_EQ(1, jiepp_command(opts));
    msg = message();
    EXPECT_NE(std::string::npos, msg.find("error: PP54: 'FOO'")) << msg;
    EXPECT_FALSE(fs::exists(out_path));

    Issue::initialize(output());
    opts.warnings.pop_back();  // -Werror=undef only
    opts.werror = true;
    EXPECT_EQ(1, jiepp_command(opts));
    msg = message();
    EXPECT_NE(std::string::npos, msg.find("error: PP54: 'FOO'")) << msg;
    EXPECT_FALSE(fs::exists(out_path));

    // On error the -MD dependency file is not created either.
    fs::path dep_path = fs::temp_directory_path() / "werror_undef_cli.d";
    fs::remove(dep_path, ec);
    Issue::initialize(output());
    opts.werror = false;
    opts.MD = true;
    opts.dep_file = dep_path.generic_string();
    EXPECT_EQ(1, jiepp_command(opts));
    msg = message();
    EXPECT_NE(std::string::npos, msg.find("error: PP54: 'FOO'")) << msg;
    EXPECT_FALSE(fs::exists(out_path));
    EXPECT_FALSE(fs::exists(dep_path));
    opts.MD = false;
    opts.dep_file.reset();

    // -Werror alone: PP54 stays off, nothing printed, exit 0.
    Issue::initialize(output());
    opts.warnings.clear();
    opts.werror = true;
    EXPECT_EQ(0, jiepp_command(opts));
    EXPECT_TRUE(empty());
    EXPECT_TRUE(fs::exists(out_path));

    fs::remove(src, ec);
    fs::remove(out_path, ec);
}

// ---- -W<name> / -Wno-<name> / -Werror=<name> / -Wno-error=<name> (SPEC 13) ----
//
// Each run goes through parse_args() and jiepp_command() like main(): an
// Issue::Exception out of parse_args() is exit 1 (main() returns 1 after the
// diagnostic is printed). Input and output live in the temp directory under
// the test's own name, so concurrent ctest processes do not share them.

class WarningOptionCliTest : public JieppCommandTest {
protected:
    // {#define A 1}{#define A 2}: one PP35. {#if X}{#endif}: one PP54 when on.
    static constexpr const char* REDEFINE = "{#define A 1}{#define A 2}\n";
    static constexpr const char* UNDEF_IF = "{#if X}{#endif}\n";

    struct Result {
        int rc;
        std::vector<std::string> msgs;
        bool output_written;
    };

    Result run(std::vector<std::string> args, const std::string& input) {
        const std::string stem =
            std::string("wopt_") + ::testing::UnitTest::GetInstance()->current_test_info()->name();
        src_ = fs::temp_directory_path() / (stem + ".iec");
        out_ = fs::temp_directory_path() / (stem + ".piec");
        {
            std::ofstream f(src_, std::ios::binary);
            f << input;
        }
        std::error_code ec;
        fs::remove(out_, ec);

        args.insert(args.begin(), "jiepp");
        args.push_back(src_.generic_string());
        args.push_back("-o");
        args.push_back(out_.generic_string());
        std::vector<char*> argv;
        for (auto& a : args)
            argv.push_back(a.data());

        Issue::initialize(output());
        Result r{0, {}, false};
        try {
            JieppOptions opts = parse_args(static_cast<int>(argv.size()), argv.data());
            r.rc = jiepp_command(opts);
        } catch (const Issue::Exception&) {
            r.rc = 1;
        }
        r.msgs = messages();
        r.output_written = fs::exists(out_);
        return r;
    }

    static bool has(const Result& r, const std::string& needle) {
        for (const auto& m : r.msgs)
            if (m.find(needle) != std::string::npos)
                return true;
        return false;
    }

    void TearDown() override {
        Issue::initialize(std::cerr);
        std::error_code ec;
        if (!src_.empty())
            fs::remove(src_, ec);
        if (!out_.empty())
            fs::remove(out_, ec);
        JieppCommandTest::TearDown();
    }

private:
    fs::path src_;
    fs::path out_;
};

// Baseline for the tests below: PP35 is a warning, exit 0.
TEST_F(WarningOptionCliTest, RedefinitionWarnsByDefault) {
    auto r = run({}, REDEFINE);
    EXPECT_EQ(0, r.rc);
    ASSERT_EQ(1u, r.msgs.size());
    EXPECT_TRUE(has(r, "warning: PP35")) << r.msgs[0];
}

// -Wno-PP35 hides PP35, exit 0; the code is case-insensitive.
TEST_F(WarningOptionCliTest, WnoCodeSuppresses) {
    for (const char* opt : {"-Wno-PP35", "-Wno-pp35"}) {
        auto r = run({opt}, REDEFINE);
        EXPECT_EQ(0, r.rc) << opt;
        EXPECT_TRUE(r.msgs.empty()) << opt;
        EXPECT_TRUE(r.output_written) << opt;
    }
}

// -Werror=PP35: PP35 is an error, exit 1, -o is not written.
TEST_F(WarningOptionCliTest, WerrorCodePromotes) {
    auto r = run({"-Werror=PP35"}, REDEFINE);
    EXPECT_EQ(1, r.rc);
    ASSERT_EQ(1u, r.msgs.size());
    EXPECT_TRUE(has(r, "error: PP35")) << r.msgs[0];
    EXPECT_FALSE(r.output_written);
}

// -Wno-error=PP35 exempts PP35 from -Werror, and undoes an earlier
// -Werror=PP35 (the later option wins): a warning, exit 0.
TEST_F(WarningOptionCliTest, WnoErrorCodeDemotes) {
    for (const auto& args : std::vector<std::vector<std::string>>{
             {"-Werror", "-Wno-error=PP35"},
             {"-Wno-error=PP35", "-Werror"},
             {"-Werror=PP35", "-Wno-error=PP35"}}) {
        auto r = run(args, REDEFINE);
        EXPECT_EQ(0, r.rc) << args[0] << ' ' << args[1];
        ASSERT_EQ(1u, r.msgs.size()) << args[0] << ' ' << args[1];
        EXPECT_TRUE(has(r, "warning: PP35")) << r.msgs[0];
        EXPECT_TRUE(r.output_written);
    }
    // The reverse order promotes again.
    auto r = run({"-Wno-error=PP35", "-Werror=PP35"}, REDEFINE);
    EXPECT_EQ(1, r.rc);
    EXPECT_TRUE(has(r, "error: PP35"));
}

// -Wundef -Wno-undef: no PP54. -Wno-undef -Wundef: PP54 (the later wins).
TEST_F(WarningOptionCliTest, WundefWnoUndefLastWins) {
    auto off = run({"-Wundef", "-Wno-undef"}, UNDEF_IF);
    EXPECT_EQ(0, off.rc);
    EXPECT_TRUE(off.msgs.empty());

    auto on = run({"-Wno-undef", "-Wundef"}, UNDEF_IF);
    EXPECT_EQ(0, on.rc);
    ASSERT_EQ(1u, on.msgs.size());
    EXPECT_TRUE(has(on, "warning: PP54")) << on.msgs[0];
}

// -Werror=undef -Wno-undef: no PP54 (suppression beats promotion), exit 0.
// The reverse order is an error.
TEST_F(WarningOptionCliTest, WnoUndefBeatsEarlierWerrorUndef) {
    auto r = run({"-Werror=undef", "-Wno-undef"}, UNDEF_IF);
    EXPECT_EQ(0, r.rc);
    EXPECT_TRUE(r.msgs.empty());
    EXPECT_TRUE(r.output_written);

    auto r2 = run({"-Wno-undef", "-Werror=undef"}, UNDEF_IF);
    EXPECT_EQ(1, r2.rc);
    EXPECT_TRUE(has(r2, "error: PP54"));
}

// -Wno-error=undef alone does not switch PP54 on: no diagnostic, exit 0.
// -Werror -Wundef -Wno-error=undef: PP54 stays a warning while PP35 is an
// error (exit 1).
TEST_F(WarningOptionCliTest, WnoErrorUndefAlone) {
    auto r = run({"-Wno-error=undef"}, UNDEF_IF);
    EXPECT_EQ(0, r.rc);
    EXPECT_TRUE(r.msgs.empty());

    auto r2 = run({"-Werror", "-Wundef", "-Wno-error=undef"},
                  std::string(UNDEF_IF) + REDEFINE);
    EXPECT_EQ(1, r2.rc);
    EXPECT_TRUE(has(r2, "warning: PP54"));
    EXPECT_TRUE(has(r2, "error: PP35"));
}

// -Wno-error cancels an earlier -Werror (the later wins): warnings stay
// warnings, exit 0. -Wno-error alone does nothing.
TEST_F(WarningOptionCliTest, WnoErrorCancelsWerror) {
    for (const auto& args : std::vector<std::vector<std::string>>{
             {"-Wno-error"}, {"-Werror", "-Wno-error"}}) {
        auto r = run(args, REDEFINE);
        EXPECT_EQ(0, r.rc) << args.size();
        ASSERT_EQ(1u, r.msgs.size());
        EXPECT_TRUE(has(r, "warning: PP35")) << r.msgs[0];
    }
    // -Wno-error leaves -Werror=PP35 in force (gcc/clang).
    auto r = run({"-Werror=PP35", "-Wno-error"}, REDEFINE);
    EXPECT_EQ(1, r.rc);
    EXPECT_TRUE(has(r, "error: PP35"));
}

// A name that is not a warning code or undef is PP71 with the option as
// typed, exit 1, before any input is read.
TEST_F(WarningOptionCliTest, InvalidNameIsPP71) {
    for (const char* opt : {"-Wno-PP11", "-Wno-PP99", "-Wno-35", "-Wno-foo"}) {
        auto r = run({opt}, REDEFINE);
        EXPECT_EQ(1, r.rc) << opt;
        ASSERT_EQ(1u, r.msgs.size()) << opt;
        EXPECT_EQ(0u, r.msgs[0].find("jiepp: error: PP71: ")) << r.msgs[0];
        EXPECT_NE(std::string::npos, r.msgs[0].find(std::string("'") + opt + ":")) << r.msgs[0];
        EXPECT_FALSE(r.output_written) << opt;
    }
}

// -w hides plain warnings but not one promoted by -Werror=<name>.
TEST_F(WarningOptionCliTest, WDoesNotHidePromotedWarning) {
    auto r = run({"-w", "-Werror=PP35"}, REDEFINE);
    EXPECT_EQ(1, r.rc);
    ASSERT_EQ(1u, r.msgs.size());
    EXPECT_TRUE(has(r, "error: PP35")) << r.msgs[0];

    auto r2 = run({"-w"}, REDEFINE);
    EXPECT_EQ(0, r2.rc);
    EXPECT_TRUE(r2.msgs.empty());
}

// -Wall, -Wextra and clang-only names are still unknown options (PP70).
TEST_F(WarningOptionCliTest, OtherWNamesStayPP70) {
    for (const char* opt : {"-Wall", "-Wextra", "-Wmacro-redefined"}) {
        auto r = run({opt}, REDEFINE);
        EXPECT_EQ(1, r.rc) << opt;
        ASSERT_EQ(1u, r.msgs.size()) << opt;
        EXPECT_EQ(0u, r.msgs[0].find("jiepp: error: PP70: ")) << r.msgs[0];
    }
}

// ---- A8: output write failures are PP10 '<stdout>' ----
//
// The fixture name starts with RobustnessTest, so the sandbox ctest runs
// these too (they need no {#include}). The failure is injected through
// std::cout's streambuf (CoutRedirect), so these tests exercise only the
// std::cout-state branch of the stdout check; the fflush(stdout) /
// ferror(stdout) branch is exercised by the Linux /dev/full tests and the
// Windows closed-pipe test in test_smoke.cpp. Every test ends with std::cout
// good again (CoutRedirect's rdbuf() swap clears the stream state).

namespace {

// Rejects every byte: overflow() returns eof, xsputn() returns 0 and sync()
// returns -1, so the first write already sets badbit on std::cout.
class RejectingStreambuf : public std::streambuf {
protected:
    int_type overflow(int_type) override { return traits_type::eof(); }
    std::streamsize xsputn(const char*, std::streamsize) override { return 0; }
    int sync() override { return -1; }
};

// Accepts and records every byte; only the flush (sync()) fails.
class FlushFailingStreambuf : public std::streambuf {
public:
    std::string data;
protected:
    int_type overflow(int_type c) override {
        if (traits_type::eq_int_type(c, traits_type::eof()))
            return traits_type::not_eof(c);
        data.push_back(traits_type::to_char_type(c));
        return c;
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        data.append(s, static_cast<std::size_t>(n));
        return n;
    }
    int sync() override { return -1; }
};

// Runs jiepp_command() with std::cout writing into `buf`.
int run_with_cout_buf(const JieppOptions& opts, std::streambuf& buf) {
    std::ostream sink(&buf);
    CoutRedirect cout_guard(sink);
    return jiepp_command(opts);
}

const std::string STDOUT_PP10 = "jiepp: error: PP10: An error occurred with the file; '<stdout>'";

} // namespace

class RobustnessTestOutputFailure : public JieppTest {};

TEST_F(RobustnessTestOutputFailure, StdoutWriteFailureReportsPP10) {
    fs::path src = write_temp_iec("rtof_write", "x := 1;\n");
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    RejectingStreambuf buf;
    EXPECT_EQ(1, run_with_cout_buf(opts, buf));
    EXPECT_EQ(STDOUT_PP10, message());
    EXPECT_TRUE(std::cout.good());
}

TEST_F(RobustnessTestOutputFailure, StdoutFlushFailureDoesNotDuplicateOutput) {
    fs::path src = write_temp_iec("rtof_flush", "{#define X 42}\nr := X;\n");
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    int rc = -1;
    const std::string expected = run_capturing_stdout(opts, rc);
    ASSERT_EQ(0, rc);
    ASSERT_TRUE(empty());
    ASSERT_FALSE(expected.empty());

    Issue::initialize(output());
    FlushFailingStreambuf buf;
    EXPECT_EQ(1, run_with_cout_buf(opts, buf));
    EXPECT_EQ(STDOUT_PP10, message());
    // The error path must not write the output a second time.
    EXPECT_EQ(expected, buf.data);
    EXPECT_TRUE(std::cout.good());
}

TEST_F(RobustnessTestOutputFailure, StdoutFailureWithDumpMacrosAndDepRules) {
    fs::path src = write_temp_iec("rtof_dm_m", "{#define X 42}\nr := X;\n");

    // (a) -dM
    {
        JieppOptions opts;
        opts.input_filepaths = {src.generic_string()};
        opts.dM = true;
        RejectingStreambuf buf;
        EXPECT_EQ(1, run_with_cout_buf(opts, buf)) << "-dM";
        EXPECT_EQ(STDOUT_PP10, message()) << "-dM";
    }
    // (b) -M without -MF: the rules go to stdout.
    {
        Issue::initialize(output());
        JieppOptions opts;
        opts.input_filepaths = {src.generic_string()};
        opts.dep_mode = DepMode::ALL;
        RejectingStreambuf buf;
        EXPECT_EQ(1, run_with_cout_buf(opts, buf)) << "-M";
        EXPECT_EQ(STDOUT_PP10, message()) << "-M";
    }
    EXPECT_TRUE(std::cout.good());
}

TEST_F(RobustnessTestOutputFailure, StdoutFailureRemovesDepFileWrittenThisRun) {
    fs::path src = write_temp_iec("rtof_dep", "x := 1;\n");
    fs::path dep = fs::temp_directory_path() / "rtof_dep.d";
    std::error_code ec;
    fs::remove(dep, ec);

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;
    opts.dep_file = dep.generic_string();

    FlushFailingStreambuf buf;
    EXPECT_EQ(1, run_with_cout_buf(opts, buf));
    EXPECT_EQ(STDOUT_PP10, message());
    EXPECT_FALSE(fs::exists(dep)) << "the dep file written by this failed run must be removed";
    EXPECT_TRUE(std::cout.good());
    fs::remove(dep, ec);
}

TEST_F(RobustnessTestOutputFailure, StdoutFailureAfterErrorsAddsPP10) {
    fs::path src = write_temp_iec("rtof_e3", "BEFORE;\n{#error x}\nAFTER;\n");

    for (bool dump : {false, true}) {
        Issue::initialize(output());
        JieppOptions opts;
        opts.input_filepaths = {src.generic_string()};
        opts.dM = dump;
        RejectingStreambuf buf;
        EXPECT_EQ(1, run_with_cout_buf(opts, buf)) << "dM=" << dump;
        auto lines = messages();
        ASSERT_EQ(2u, lines.size()) << "dM=" << dump;
        EXPECT_NE(std::string::npos, lines[0].find("PP91")) << lines[0];
        EXPECT_EQ(STDOUT_PP10, lines[1]);
    }
    EXPECT_TRUE(std::cout.good());
}

TEST_F(RobustnessTestOutputFailure, StdoutFailureAfterAbortAddsPP10) {
    fs::path src = write_temp_iec("rtof_e4", "BEFORE;\n{#severe x}\nAFTER;\n");
    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};

    RejectingStreambuf buf;
    EXPECT_EQ(1, run_with_cout_buf(opts, buf));
    auto lines = messages();
    ASSERT_EQ(2u, lines.size());
    EXPECT_NE(std::string::npos, lines[0].find("PP90")) << lines[0];
    EXPECT_EQ(STDOUT_PP10, lines[1]);
    EXPECT_TRUE(std::cout.good());
}

TEST_F(RobustnessTestOutputFailure, DepOpenFailureThenStdoutFailureReportsBoth) {
    // As DepFileOpenFailureAfterBuildPrintsFullOutputToStdout: the
    // auto-named dep file (CWD/rtof_e4b.d) is blocked by a directory, so the
    // E4b path prints the built output to stdout, which fails here as well.
    fs::path scratch_dir = fs::temp_directory_path() / "jiepp_rtof_e4b";
    std::error_code ec;
    fs::remove_all(scratch_dir, ec);
    fs::create_directories(scratch_dir);
    fs::path src = scratch_dir / "rtof_e4b.iec";
    {
        std::ofstream f(src, std::ios::binary);
        f << "BEFORE;\nAFTER;\n";
    }
    fs::path dep_out = scratch_dir / "rtof_e4b.d";
    fs::create_directory(dep_out, ec);
    ASSERT_TRUE(fs::is_directory(dep_out));

    JieppOptions opts;
    opts.input_filepaths = {src.generic_string()};
    opts.MD = true;
    opts.dep_mode = DepMode::ALL;

    RejectingStreambuf buf;
    int rc = 0;
    {
        CwdGuard cwd_guard(scratch_dir);
        rc = run_with_cout_buf(opts, buf);
    }
    EXPECT_EQ(1, rc);
    auto lines = messages();
    ASSERT_EQ(2u, lines.size());
    EXPECT_EQ("jiepp: error: PP10: An error occurred with the file; 'rtof_e4b.d'", lines[0]);
    EXPECT_EQ(STDOUT_PP10, lines[1]);
    EXPECT_TRUE(fs::is_directory(dep_out)) << "the blocking directory must be left alone";
    EXPECT_TRUE(std::cout.good());

    fs::remove_all(scratch_dir, ec);
}
