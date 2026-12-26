#include "option.hpp"
#include "../env/issue.hpp"
#include "../env/param_constants.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

bool flush_stdout() {
    std::cout.flush();
    bool ok = !std::cout.fail();
    if (std::fflush(stdout) != 0)
        ok = false;
    if (std::ferror(stdout))
        ok = false;
    return ok;
}

namespace {

// Both helpers below keep the actual conversion (std::stoi) as the *only*
// statement inside the try block. INVALID_OPTION_VALUE (PP71) is in the
// abort set (Issue::aborts()), so it throws; if the range check were inside
// the same try (as it used to be), the resulting Issue::Exception would be
// re-caught by this function's own catch clause and re-issued as a second,
// contradictory diagnostic ("must be a non-negative integer" immediately
// followed by "requires a valid integer" for input that in fact parsed fine). Moving the
// range check outside the try means it throws straight to the caller, so
// exactly one diagnostic is ever printed per invocation. `pos` additionally
// guards against trailing garbage (e.g. "3abc"), which std::stoi alone
// silently accepts by parsing only the leading numeric prefix.
//
// `cap` is the largest accepted value of the depth-like limits
// (MAX_PARAMETER_VALUE, 2^24). Checking it here reports a value above it as
// PP71 with the option name as written, like every other bad value of the
// option; without it, Param's own check would report PP04 with the internal
// parameter name (which is right for the directive forms, {#max_*}, where
// that name is what was written). A run of digits too long for an int is
// above the cap as well.

void report_above_cap(const std::string& opt_name, int cap) {
    ISSUE(INVALID_OPTION_VALUE, opt_name + ": must be at most " + std::to_string(cap));
}

// std::stoi threw out_of_range: a plain run of digits is above any cap.
// Returns true when that was reported.
bool check_cap_out_of_int_range(const std::string& arg, const std::string& opt_name,
                                std::optional<int> cap) {
    const bool all_digits = !arg.empty() && std::all_of(arg.begin(), arg.end(),
        [](unsigned char c) { return std::isdigit(c) != 0; });
    if (!cap || !all_digits)
        return false;
    report_above_cap(opt_name, *cap);
    return true;
}

void check_cap(int val, const std::string& opt_name, std::optional<int> cap) {
    if (cap && val > *cap)
        report_above_cap(opt_name, *cap);
}

int parse_positive_int(const std::string& arg, const std::string& opt_name,
                       std::optional<int> cap = std::nullopt) {
    int val;
    std::size_t pos = 0;
    try {
        val = std::stoi(arg, &pos);
    } catch (const std::out_of_range&) {
        check_cap_out_of_int_range(arg, opt_name, cap);
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": requires a valid integer");
        return -1;
    } catch (const std::exception&) {
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": requires a valid integer");
        return -1;
    }
    if (pos != arg.size())
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": requires a valid integer");
    if (val <= 0)
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": must be a positive integer");
    check_cap(val, opt_name, cap);
    return val;
}

int parse_nonnegative_int(const std::string& arg, const std::string& opt_name,
                          std::optional<int> cap = std::nullopt) {
    int val;
    std::size_t pos = 0;
    try {
        val = std::stoi(arg, &pos);
    } catch (const std::out_of_range&) {
        check_cap_out_of_int_range(arg, opt_name, cap);
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": requires a valid integer");
        return -1;
    } catch (const std::exception&) {
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": requires a valid integer");
        return -1;
    }
    if (pos != arg.size())
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": requires a valid integer");
    if (val < 0)
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": must be a non-negative integer");
    check_cap(val, opt_name, cap);
    return val;
}

std::string parse_pragma_style(const std::string& arg, const std::string& opt_name) {
    if (arg != VAL_PRAGMA_STANDARD && arg != VAL_PRAGMA_ANNOTATED)
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": must be annotated or standard");
    return arg;
}

void require_value(int i, int argc, const std::string& opt_name) {
    if (i + 1 >= argc)
        ISSUE(MISSING_OPTION_VALUE, opt_name);
}

// -o '' and -MF '' are PP71 at option parsing, like gcc ("output filename
// may not be empty"; gcc's -MF '' fails to open the file), instead of a
// context-less PP10 later (-o) or dependency rules silently written to
// stdout (-MF). clang writes both to stdout; jiepp follows gcc so an empty
// value (e.g. an unset make variable) does not fail silently. Only the
// separate-argument spelling can be empty: "-oX"/"-MFX" has a value by
// construction. `what` is "output" or "dependency".
void require_nonempty_filename(const std::string& value, const std::string& opt_name,
                               const char* what) {
    if (value.empty())
        ISSUE(INVALID_OPTION_VALUE, opt_name + ": " + what + " filename may not be empty");
}

// "PP" and two digits, "PP" in either case: the shape of a code name in
// -W<name> and friends. {#ignore}'s operand has the same shape but upper
// case only (handle_ignore(), directive_handlers.cpp).
bool has_code_shape(const std::string& name) {
    return name.size() == 4 &&
        (name[0] == 'P' || name[0] == 'p') && (name[1] == 'P' || name[1] == 'p') &&
        std::isdigit(static_cast<unsigned char>(name[2])) &&
        std::isdigit(static_cast<unsigned char>(name[3]));
}

// <name> of -W<name> / -Wno-<name> / -Werror=<name> / -Wno-error=<name>
// (SPEC 13): the alias "undef" (PP54), or a code name (has_code_shape())
// whose code has WARNING severity. Anything else -- an ERROR/SEVERE code,
// an unassigned number (severity_of() reports it as SEVERE), any other
// text -- is nullopt.
std::optional<Issue::Code> warning_code(const std::string& name) {
    if (name == "undef")
        return Issue::Code::UNDEFINED_IDENTIFIER;
    if (!has_code_shape(name))
        return std::nullopt;
    const auto code = static_cast<Issue::Code>(
        static_cast<unsigned int>((name[2] - '0') * 10 + (name[3] - '0')));
    if (!Issue::is_warning(code))
        return std::nullopt;
    return code;
}

// Appends {action, <name>'s code} to opts.warnings, where <name> is `arg`
// after its `prefix_len`-character prefix; an invalid <name> is PP71 with
// `arg` as typed.
void add_warning_option(JieppOptions& opts, const std::string& arg,
                        std::size_t prefix_len, WarningAction action) {
    if (auto code = warning_code(arg.substr(prefix_len))) {
        opts.warnings.push_back({action, *code});
        return;
    }
    ISSUE(INVALID_OPTION_VALUE, arg + ": must be a warning code (PPnn) or undef");
}

// A8: --help and --version exit with 0 only when their text got out
// (flush_stdout()). Otherwise exit 1 without a diagnostic (clang 22 also
// exits nonzero without a message).
[[noreturn]] void exit_after_stdout() {
    std::exit(flush_stdout() ? 0 : 1);
}

[[noreturn]] void display_help_and_exit() {
    std::cout <<
        "Usage: jiepp [filepath] [options]\n"
        "Options:\n"
        "  -o PATH                  Output file (- = stdout)\n"
        "  -D NAME[=VALUE]          Define macro\n"
        "  -U NAME                  Undefine macro (-D and -U apply in the order written)\n"
        "  -I PATH                  Add syspath\n"
        "  -isystem PATH            Add a system directory (searched after -I; -MM/-MMD leave out\n"
        "                           what is found there or included from there)\n"
        "  -include FILE            Force-include file before input\n"
        "                           (-oPATH, -DNAME, -UNAME, -IPATH, -isystemPATH, -includeFILE,\n"
        "                           -MFFILE, -MTTARGET and -MQTARGET also take the value glued on)\n"
        "  -w                       Suppress warnings\n"
        "  -Werror                  Promote warnings to errors (-Wno-error: cancel)\n"
        "  -W<name>                 Enable warning <name> (only PP54 is off by default)\n"
        "  -Wno-<name>              Do not report warning <name>\n"
        "  -Werror=<name>           Enable warning <name> and report it as an error\n"
        "  -Wno-error=<name>        Keep warning <name> a warning under -Werror / -Werror=<name>\n"
        "                           <name>: a warning code (PP35, pp35, ...) or undef (= PP54);\n"
        "                           for the same <name> the last option wins\n"
        "  -Wundef                  Warn when an undefined identifier in a condition evaluates to 0\n"
        "  -M                       Output Makefile dependency rules\n"
        "  -MM                      Like -M but exclude system headers (-isystem)\n"
        "  -MD                      Write dependency rules to .d file (keep normal output)\n"
        "  -MMD                     Like -MD but exclude system headers (-isystem)\n"
        "  -MF FILE                 Write dependency rules to file (- = stdout)\n"
        "  -MT TARGET               Set dependency target name (may be repeated)\n"
        "  -MQ TARGET               Like -MT, but Make-escape TARGET\n"
        "  -MP                      Add an empty rule for each header (with -M/-MM/-MD/-MMD)\n"
        // The defaults below come from param_constants.hpp, so the help
        // cannot drift from the values the options actually start with
        // (DEFAULT_ERROR_LIMIT already differs in a sandbox build).
        "  --max-include-depth N    Maximum include depth (default: "
            << DEFAULT_MAX_INCLUDE_DEPTH << ")\n"
        "  --max-expansion-depth N  Maximum expansion depth (default: "
            << DEFAULT_MAX_EXPANSION_DEPTH << ")\n"
        "  --max-expansion-steps N  Maximum macro expansion work in steps (default: "
            << DEFAULT_MAX_EXPANSION_STEPS << "; 0 = no limit)\n"
        "  --max-include-count N    Maximum number of executed {#include} directives (default: "
            << DEFAULT_MAX_INCLUDE_COUNT << "; 0 = no limit)\n"
        "  --max-input-bytes N      Maximum total input size in bytes (default: 0 = no limit)\n"
        "  --error-limit N          Stop at the first error beyond N (default: "
            << DEFAULT_ERROR_LIMIT << "; 0 = no limit)\n"
        "  --max-if-nesting N       Maximum if/elif nesting depth (default: "
            << DEFAULT_MAX_IF_NESTING << ")\n"
        "  --max-blank-lines N      Max consecutive blank lines before compaction (default: "
            << DEFAULT_MAX_BLANK_LINES << "; 0 disables)\n"
        "  --recursion-limit N      Stack size: N x 8 KiB, at least 1 MiB (default: 8 MiB)\n"
        "  --pp-output-pragma-style STYLE\n"
        "                           Pragma output style: annotated or standard (default: annotated)\n"
        "  -P                       Suppress line markers in output\n"
        "  --remove-comments / -nC  Remove comments\n"
        "  -dM                      Dump macro definitions\n"
        "  -dD                      Emit {#define}/{#undef} lines inline\n"
        "  --silent                 Suppress all diagnostic output\n"
        "  --no-include-stack       Do not print the \"In file included from\" lines before a\n"
        "                           diagnostic in an included file (one line per diagnostic)\n"
        "  --                       End of options\n"
        "  --help / -h              Show this help\n"
        "  --version                Show version\n"
        "Every --long-name option also accepts --long_name (for example --max_include_depth).\n";
    exit_after_stdout();
}

// Lookup key for a "--" option: a name that has no '-' after the leading
// "--" has every '_' mapped to '-', so "--max_include_depth" finds the
// "--max-include-depth" branch. Mixed spellings ("--max_include-depth") are
// left unchanged and stay unknown options (PP70), as do single-dash options.
// Only the option name is passed here, never its value; callers keep the
// original spelling for diagnostics.
std::string long_option_key(const std::string& arg) {
    std::string key = arg;
    if (key.size() > 2 && key.compare(0, 2, "--") == 0 &&
        key.find('-', 2) == std::string::npos)
        std::replace(key.begin() + 2, key.end(), '_', '-');
    return key;
}

} // namespace

// Splits -D ARG at its first '=' into {name, value} (value "1" if none).
// `name` is not validated here -- it may be a function-like head such as
// "F(x)"; setup() (C4) processes {name, value} as "{#define name value}",
// which validates it the same as any {#define} name.
std::pair<std::string, std::string> define_macro_option(const std::string& arg) {
    // Not tied to a source file; see Issue::CLI_LOCATION. Guarded here too
    // (not only by jiepp_command(), its only non-test caller) so this
    // function is independently correct when called directly, e.g. by tests.
    Issue::CliMode cli_mode_guard;

    auto eq = arg.find('=');
    if (eq != std::string::npos) {
        std::string name = arg.substr(0, eq);
        if (name.empty())
            ISSUE(INVALID_MACRO_DEF, "-D requires a non-empty macro name");
        return {name, arg.substr(eq + 1)};
    }
    if (arg.empty())
        ISSUE(INVALID_MACRO_DEF, "-D requires a non-empty macro name");
    return {arg, "1"};
}

JieppOptions parse_args(int argc, char* argv[]) {
#ifndef JIEPP_VERSION
#define JIEPP_VERSION "0.0.0"
#endif
    // Diagnostics raised in this function (UNKNOWN_OPTION, INVALID_OPTION_VALUE,
    // MISSING_OPTION_VALUE, ...) are not tied to a source file; see
    // Issue::CLI_LOCATION. Guarded here too (not only by main()) so
    // parse_args() is independently correct when called directly, e.g. by
    // tests.
    Issue::CliMode cli_mode_guard;

    JieppOptions opts;
    bool end_of_options = false;

    for (int i = 1; i < argc; ) {
        std::string arg = argv[i];
        const std::string key = long_option_key(arg);

        // After --, everything is an input filepath
        if (end_of_options) {
            opts.input_filepaths.push_back(arg);
            ++i; continue;
        }

        if (arg == "--") {
            end_of_options = true;
            ++i; continue;
        }

        if (arg == "--help" || arg == "-h")
            display_help_and_exit();

        if (arg == "--version") {
            std::cout << "jiepp " << JIEPP_VERSION << "\n";
            exit_after_stdout();
        }

        // Options with a value take it either as the next argument or glued
        // to the option (-o out, -oout; -MF d, -MFd; ...), like gcc/clang.
        // Every option that is matched exactly (-M, -MM, -MD, -MMD, -MP, -w,
        // ...) is tested before a glued form is, so none is taken for one.
        if (arg == "-o") {
            require_value(i, argc, "-o");
            opts.output_filepath = argv[++i];
            require_nonempty_filename(*opts.output_filepath, "-o", "output");
            ++i; continue;
        }

        if (arg == "-D" && i + 1 < argc) {
            std::string spec = argv[++i];
            if (spec.empty())
                ISSUE(MISSING_OPTION_VALUE, "-D");
            opts.add_define(std::move(spec));
            ++i; continue;
        }

        if (arg.size() >= 2 && arg.compare(0, 2, "-D") == 0) {
            std::string spec = arg.substr(2);
            if (spec.empty())
                ISSUE(MISSING_OPTION_VALUE, "-D");
            opts.add_define(std::move(spec));
            ++i; continue;
        }

        if (arg == "-U" && i + 1 < argc) {
            std::string name = argv[++i];
            if (name.empty())
                ISSUE(MISSING_OPTION_VALUE, "-U");
            opts.add_undef(std::move(name));
            ++i; continue;
        }

        if (arg.size() >= 2 && arg.compare(0, 2, "-U") == 0) {
            std::string name = arg.substr(2);
            if (name.empty())
                ISSUE(MISSING_OPTION_VALUE, "-U");
            opts.add_undef(std::move(name));
            ++i; continue;
        }

        if (arg == "-I") {
            require_value(i, argc, "-I");
            opts.syspaths.push_back(argv[++i]);
            ++i; continue;
        }

        if (arg.size() >= 2 && arg.compare(0, 2, "-I") == 0) {
            opts.syspaths.push_back(arg.substr(2));
            ++i; continue;
        }

        if (arg == "-isystem") {
            require_value(i, argc, "-isystem");
            opts.system_paths.push_back(argv[++i]);
            ++i; continue;
        }

        if (arg.size() > 8 && arg.starts_with("-isystem")) {
            opts.system_paths.push_back(arg.substr(8));
            ++i; continue;
        }

        if (arg == "-include") {
            require_value(i, argc, "-include");
            opts.include_filepaths.push_back(argv[++i]);
            ++i; continue;
        }

        if (arg.starts_with("-include")) {
            opts.include_filepaths.push_back(arg.substr(8));
            ++i; continue;
        }

        if (arg.size() > 2 && arg.starts_with("-o")) {
            opts.output_filepath = arg.substr(2);
            ++i; continue;
        }

        if (arg == "-w") {
            opts.suppress_warnings = true;
            ++i; continue;
        }

        if (arg == "-Werror") {
            opts.werror = true;
            ++i; continue;
        }

        if (arg == "-Wno-error") {
            opts.werror = false;
            ++i; continue;
        }

        // Per-code warning options (SPEC 13), kept in order in
        // opts.warnings. After -Wno-error=, -Werror= and -Wno- any <name>
        // that warning_code() rejects is PP71. -W<name> is taken only for
        // "undef" or a code-shaped <name>, so other -W... spellings (-Wall,
        // -Wmacro-redefined, ...) stay unknown options (PP70).
        if (arg.starts_with("-Wno-error=")) {
            add_warning_option(opts, arg, 11, WarningAction::DEMOTE);
            ++i; continue;
        }

        if (arg.starts_with("-Werror=")) {
            add_warning_option(opts, arg, 8, WarningAction::PROMOTE);
            ++i; continue;
        }

        if (arg.starts_with("-Wno-")) {
            add_warning_option(opts, arg, 5, WarningAction::DISABLE);
            ++i; continue;
        }

        if (arg.starts_with("-W") && (arg.substr(2) == "undef" || has_code_shape(arg.substr(2)))) {
            add_warning_option(opts, arg, 2, WarningAction::ENABLE);
            ++i; continue;
        }

        if (arg == "-MP") {
            opts.MP = true;
            ++i; continue;
        }

        if (arg == "-M") {
            opts.dep_mode = DepMode::ALL;
            ++i; continue;
        }

        if (arg == "-MM") {
            opts.dep_mode = DepMode::USER;
            ++i; continue;
        }

        if (arg == "-MD") {
            opts.MD = true;
            opts.dep_mode = DepMode::ALL;
            ++i; continue;
        }

        if (arg == "-MMD") {
            opts.MMD = true;
            opts.dep_mode = DepMode::USER;
            ++i; continue;
        }

        if (arg == "-MF") {
            require_value(i, argc, "-MF");
            opts.dep_file = argv[++i];
            require_nonempty_filename(*opts.dep_file, "-MF", "dependency");
            ++i; continue;
        }

        if (arg == "-MT" || arg == "-MQ") {
            require_value(i, argc, arg);
            opts.dep_targets.push_back({argv[++i], arg == "-MQ"});
            ++i; continue;
        }

        // Glued forms (-MFd.d, -MTtarget, -MQtarget); the exact spellings
        // above and -M/-MM/-MD/-MMD/-MP are already taken.
        if (arg.size() > 3 && arg.starts_with("-MF")) {
            opts.dep_file = arg.substr(3);
            ++i; continue;
        }

        if (arg.size() > 3 && (arg.starts_with("-MT") || arg.starts_with("-MQ"))) {
            opts.dep_targets.push_back({arg.substr(3), arg[2] == 'Q'});
            ++i; continue;
        }

        if (key == "--max-include-depth") {
            require_value(i, argc, arg);
            opts.max_include_depth = parse_positive_int(argv[++i], arg, MAX_PARAMETER_VALUE);
            ++i; continue;
        }

        if (key == "--max-expansion-depth") {
            require_value(i, argc, arg);
            opts.max_expansion_depth = parse_positive_int(argv[++i], arg, MAX_PARAMETER_VALUE);
            ++i; continue;
        }

        if (key == "--max-expansion-steps") {
            require_value(i, argc, arg);
            opts.max_expansion_steps = parse_nonnegative_int(argv[++i], arg);
            ++i; continue;
        }

        if (key == "--max-include-count") {
            require_value(i, argc, arg);
            opts.max_include_count = parse_nonnegative_int(argv[++i], arg);
            ++i; continue;
        }

        if (key == "--max-input-bytes") {
            require_value(i, argc, arg);
            opts.max_input_bytes = parse_nonnegative_int(argv[++i], arg);
            ++i; continue;
        }

        if (key == "--error-limit") {
            require_value(i, argc, arg);
            opts.error_limit = parse_nonnegative_int(argv[++i], arg);
            ++i; continue;
        }

        if (key == "--max-if-nesting") {
            require_value(i, argc, arg);
            opts.max_if_nesting = parse_positive_int(argv[++i], arg, MAX_PARAMETER_VALUE);
            ++i; continue;
        }

        if (key == "--max-blank-lines") {
            require_value(i, argc, arg);
            opts.max_blank_lines = parse_nonnegative_int(argv[++i], arg, MAX_PARAMETER_VALUE);
            ++i; continue;
        }

        if (key == "--pp-output-pragma-style") {
            require_value(i, argc, arg);
            opts.pp_output_pragma_style = parse_pragma_style(argv[++i], arg);
            ++i; continue;
        }

        if (key == "--recursion-limit") {
            require_value(i, argc, arg);
            opts.recursion_limit = parse_positive_int(argv[++i], arg);
            ++i; continue;
        }

        if (key == "--remove-comments" || arg == "-nC") {
            opts.remove_comments = true;
            ++i; continue;
        }

        if (arg == "-P") {
            opts.no_line_markers = true;
            ++i; continue;
        }

        if (arg == "-dM") {
            opts.dM = true;
            ++i; continue;
        }

        if (arg == "-dD") {
            opts.dD = true;
            ++i; continue;
        }

        if (arg == "--silent") {
            opts.silent = true;
            ++i; continue;
        }

        if (key == "--no-include-stack") {
            opts.no_include_stack = true;
            ++i; continue;
        }

        if (arg == "--disppath") {
            require_value(i, argc, arg);
            opts.disppath = argv[++i];
            ++i; continue;
        }

        if (!arg.empty() && arg[0] != '-') {
            opts.input_filepaths.push_back(arg);
            ++i; continue;
        }

        if (arg == "-") {
            opts.input_filepaths.push_back("-");
            ++i; continue;
        }

        // Unknown option: exactly one diagnostic line on stderr and exit 1
        // -- no usage dump (matches gcc/clang, e.g. clang's "unknown
        // argument" error, neither of which print --help on this path).
        // ISSUE() throws Issue::Exception; it is deliberately left
        // unhandled here so it propagates to main()'s
        // catch (const Issue::Exception&), which returns 1 without
        // re-printing anything (happen() already emitted the PP70 line).
        ISSUE(UNKNOWN_OPTION, arg);
    }
    return opts;
}
