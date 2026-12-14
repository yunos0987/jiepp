#include "jiepp_command_test_helper.hpp"

// jiepp command-line output for a macro whose body prints a newline ($n):
// line markers resync the printed lines to the source; -P prints no marker;
// --max-blank-lines 0 still resyncs (it only disables compaction).

namespace {
class OutputOnlyLinesCommandTest : public JieppTest {};

std::string run_jiepp_on(const std::string& content, JieppOptions opts,
                         const std::string& name = "u6_output_only.iec") {
    JieppCommandResult r = run_jiepp_command_on(content, std::move(opts), name);
    EXPECT_EQ(0, r.rc);
    return r.out;
}

const std::string kInput = "{#define Z a$nb}\nZ;\nL2 __LINE__;\n";
} // namespace

TEST_F(OutputOnlyLinesCommandTest, MarkersResync) {
    // before: "(*{#:0 'u6_output_only.iec'}*)\n\na\nb;\nL2 4;\n"
    EXPECT_EQ("(*{#:0 'u6_output_only.iec'}*)\n\na\nb;\n(*{#:2 'u6_output_only.iec'}*)\nL2 3;\n",
              run_jiepp_on(kInput, {}));
}

TEST_F(OutputOnlyLinesCommandTest, StandardStyle) {
    JieppOptions opts;
    opts.pp_output_pragma_style = "standard";
    EXPECT_EQ("{#:0 'u6_output_only.iec'}\n\na\nb;\n{#:2 'u6_output_only.iec'}\nL2 3;\n",
              run_jiepp_on(kInput, opts));
}

TEST_F(OutputOnlyLinesCommandTest, NoLineMarkers) {
    JieppOptions opts;
    opts.no_line_markers = true;
    EXPECT_EQ("a\nb;\nL2 3;\n", run_jiepp_on(kInput, opts));   // before: L2 4
    // Blank lines printed by the body are still removed under -P.
    EXPECT_EQ("a\nb;\nL2 3;\n",
              run_jiepp_on("{#define Z a$n$n$nb}\nZ;\nL2 __LINE__;\n", opts)); // before: L2 6
}

TEST_F(OutputOnlyLinesCommandTest, MaxBlankLinesZeroStillResyncs) {
    JieppOptions opts;
    opts.max_blank_lines = 0;
    EXPECT_EQ("(*{#:0 'u6_output_only.iec'}*)\n\na\n\n\nb;\n(*{#:2 'u6_output_only.iec'}*)\nL2 3;\n",
              run_jiepp_on("{#define Z a$n$n$nb}\nZ;\nL2 __LINE__;\n", opts));
}

TEST_F(OutputOnlyLinesCommandTest, CompactedRunInsideExpansion) {
    // before: (*{#:11 ...}*) and L2 13
    EXPECT_EQ("(*{#:0 'u6_output_only.iec'}*)\n\na\n(*{#:1 'u6_output_only.iec'}*)\nb;\nL2 3;\n",
              run_jiepp_on("{#define Z a$n$n$n$n$n$n$n$n$n$nb}\nZ;\nL2 __LINE__;\n", {}));
}

TEST_F(OutputOnlyLinesCommandTest, NoMarkerAtEndOfFile) {
    // The file's last line has no newline: the output ends with one (gcc/clang).
    EXPECT_EQ("(*{#:0 'u6_output_only.iec'}*)\n\nL1 a\nb\n",
              run_jiepp_on("{#define Z a$nb}\nL1 Z", {}));
}

// An ordinary pragma whose macro-expanded body begins with "#:" prints
// exactly like a line marker, and downstream tools read it as one, so jiepp
// treats it as one too (SPEC 9 "Pragmas Shaped Like Line Markers"): the
// compaction marker after it counts on from its N, -P drops it, and
// __LINE__ is not changed by it. Pins the current, intended output.
TEST_F(OutputOnlyLinesCommandTest, PragmaShapedLikeLineMarker) {
    const std::string input = "{#define X #:5}\na\n{X}\n\n\n\n\n\n\n\n\n\n\nb __LINE__\n";
    EXPECT_EQ("(*{#:0 'u6_marker_pragma.iec'}*)\n\na\n(*{#:5}*)\n"
              "(*{#:15 'u6_marker_pragma.iec'}*)\nb 14\n",
              run_jiepp_on(input, {}, "u6_marker_pragma.iec"));

    JieppOptions standard;
    standard.pp_output_pragma_style = "standard";
    EXPECT_EQ("{#:0 'u6_marker_pragma.iec'}\n\na\n{#:5}\n"
              "{#:15 'u6_marker_pragma.iec'}\nb 14\n",
              run_jiepp_on(input, standard, "u6_marker_pragma.iec"));

    JieppOptions no_markers;
    no_markers.no_line_markers = true;
    EXPECT_EQ("a\nb 14\n", run_jiepp_on(input, no_markers, "u6_marker_pragma.iec"));
}
