#pragma once
#include "lineno.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <ostream>
#include <set>
#if __has_include(<source_location>)
#  include <source_location>
#endif
#ifndef __cpp_lib_source_location
// Minimal source_location substitute using compiler builtins
// (Clang < 15 with old libstdc++, or GCC < 10)
#  include <cstdint>
namespace std {
struct source_location {
    [[nodiscard]] static constexpr source_location current(
        const char* f  = __builtin_FILE(),
        uint_least32_t l = static_cast<uint_least32_t>(__builtin_LINE())) noexcept {
        source_location sl;
        sl.file_ = f;
        sl.line_ = l;
        return sl;
    }
    [[nodiscard]] constexpr const char* file_name() const noexcept { return file_; }
    [[nodiscard]] constexpr uint_least32_t line() const noexcept { return line_; }
private:
    const char* file_  = "";
    uint_least32_t line_ = 0;
};
} // namespace std
#endif
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class IssueMessage;

// Issue's state is static data (the location stack, the ignore, enable and
// -Werror sets, the error count and limit, ...): one per process, shared by
// every Env, and not thread-safe.
class Issue {
public:
    // ---- Severity ----
    enum class Severity { INFO, WARNING, ERROR, SEVERE };

    // ---- Issue codes ----
    enum class Code : unsigned int {
#define JIEPP_ISSUE_CODE(name, id, severity, message, description) name = (id),
#include "issue_codes.def"
#undef JIEPP_ISSUE_CODE
    };

    // ---- Code severity helpers ----
    static Severity severity_of(Code c);
    static bool is_severe (Code c) { return severity_of(c) == Severity::SEVERE; }
    static bool is_error  (Code c) { return severity_of(c) == Severity::ERROR; }
    static bool is_warning(Code c) { return severity_of(c) == Severity::WARNING; }
    static bool is_info   (Code c) { return severity_of(c) == Severity::INFO; }
    static bool is_fatal  (Code c) { return is_severe(c); }

    // ---- Code name lookup ----
    static std::string_view codename(Code code);

    // ---- Location type ----
    // item a: the line number is LineNo (64-bit storage, 32-bit unsigned
    // wrap, see lineno.hpp), matching FileContext's counter.
    using LocationEntry = std::pair<LineNo, std::string>;

    // Sentinel `file` value for diagnostics raised by CLI-level code
    // (jiepp_command()/main()/parse_args(), guarded by CliMode below) before
    // any source file has been pushed -- CLI option errors, -o/-MF open
    // failures, INVALID_COMMAND, the top-level input's FILE_NOT_FOUND, and
    // (C5/U2) a lexer diagnostic raised while tokenizing a -D/-U operand
    // (e.g. UNCLOSED_COMMENT). That operand is re-lexed with iec3_relex(),
    // which pushes no location of its own, so loc_stack_ is still exactly
    // the dummy; happen() also treats an entry that merely copies the
    // dummy's placeholder filename forward as CLI-level (see there).
    // PlainTextMessage::message() renders this exact value without a
    // trailing ":line.column", i.e. "jiepp: error: PPxx: message". This is
    // distinct from the
    // "<unknown location>" bottom-of-stack dummy pushed by initialize(): the
    // string-input preprocess()/preprocess_text() API keeps using that
    // dummy's "<unknown location>:N.0" form unchanged.
    static constexpr const char* CLI_LOCATION = "jiepp";

    // ---- Initialization ----
    static void initialize(std::ostream& stream);
    static void set_output(std::ostream& stream);

    // B1: library entry point (setup(), see preprocessor.cpp) calls this
    // before doing anything that can raise a diagnostic, so a caller that
    // links jiepp_lib directly and never calls initialize() still gets a
    // non-empty loc_stack_ (initialize()'s own dummy bottom entry). A no-op
    // whenever loc_stack_ already has an entry -- in particular, right after
    // main()'s own initialize() call, and on every setup() call after the
    // first -- so it never resets ignorings_/werror_/etc. the way
    // initialize() does, and never discards a LineGuard the caller may
    // already have pushed.
    static void ensure_location_stack();

    // ---- Location stack ----
    static void push(LocationEntry loc);
    static LocationEntry pop();
    static LocationEntry top();
    // C4: set the line number of the top-of-stack entry in place, keeping
    // its file path. Used by preprocess() so that each call starts
    // diagnostics at the Env's own current line instead of wherever a
    // previous preprocess()/preprocess_text() call on the same loc_stack_
    // last left it (loc_stack_ otherwise only moves via advance_lineno()).
    static void set_top_lineno(LineNo ln);
    static std::string base_filepath();
    static std::string filepath() { return top().second; }
    static LineNo lineno() { return top().first; }

    // ---- Ignore list ----
    // Suppression has no effect for SEVERE codes and PP10-PP14 (SPEC 10).
    static void add_ignoring(Code code);
    static bool is_ignored(Code code);

    // ---- Abort set ----
    // The codes for which happen() throws Issue::Exception after printing
    // the diagnostic: every SEVERE code, PP10-PP14 (File/IO), PP60-PP61
    // (expansion depth, conditional nesting) and PP70-PP76 (CLI/Option).
    // Every other ERROR -- including a WARNING promoted by -Werror, judged
    // by its own code -- is counted in error_count_ and processing goes on.
    // The set itself is fixed: no API adds or removes a code. But happen()
    // asks is_ignored() before aborts(), so an ignored code does nothing at
    // all -- no output, no count, and no abort either. Of the set, PP60/PP61
    // can be ignored ({#ignore}, add_ignoring()) and PP70-PP76 through
    // add_ignoring(); SEVERE and PP10-PP14 cannot, so they always abort.
    static bool aborts(Code code);

    // ---- Off-by-default codes ----
    // A default-off code (today only UNDEFINED_IDENTIFIER, PP54, -Wundef)
    // is dropped by happen() -- no output, no count, no throw -- until
    // enable() is called. initialize() clears the enabled set. is_enabled()
    // asks whether happen() reports the code.
    static bool is_default_off(Code c) { return c == Code::UNDEFINED_IDENTIFIER; }
    static void enable(Code c) { enabled_.insert(c); }
    static bool is_enabled(Code c) { return !is_default_off(c) || enabled_.count(c) != 0; }

    // ---- Per-code promotion (-Werror=<name>) ----
    // Like -Werror, but only for this code: happen() reports it as an ERROR
    // (counted, and processing goes on; see aborts()). Also
    // enables the code, so a default-off code needs no separate enable(),
    // and takes it out of the -Wno-error= exemptions.
    // initialize() clears the set.
    static void add_werror(Code c) { werror_codes_.insert(c); werror_exempt_.erase(c); enabled_.insert(c); }
    // ---- Per-code demotion (-Wno-error=<name>) ----
    // Undoes add_werror() for this code and exempts it from -Werror
    // (werror_), so happen() reports it as a WARNING. Does not enable a
    // default-off code. initialize() clears the set.
    static void remove_werror(Code c) { werror_codes_.erase(c); werror_exempt_.insert(c); }

    // ---- Issue a diagnostic ----
    static void happen(Code code, std::string context = "", std::source_location loc = std::source_location::current());
    [[noreturn]] static void fatal(std::string context = "", std::source_location loc = std::source_location::current());

    static std::ostream* stream_;
    static std::vector<Issue::LocationEntry> loc_stack_;
    static std::set<Code> ignorings_;
    static std::set<Code> enabled_;  // default-off codes switched on by enable()
    static std::set<Code> werror_codes_;  // codes promoted to ERROR by add_werror()
    static std::set<Code> werror_exempt_;  // codes kept as WARNING under werror_ by remove_werror()
    static bool silent_;
    static bool suppress_warnings_;
    static bool werror_;
    static bool cli_mode_;

    // ---- Include stack ("In file included from", SPEC 16) ----
    // Where a file being read was included from, as the caller of
    // expand(filepath, ...) knows it: none (a top-level file -- the CLI's main
    // input, or a file a library caller reads directly), an {#include}/
    // {#sinclude} directive whose path is written at `line` of the current
    // location (the line of the path's first token, like clang; the
    // directive's own line when the path is on it), or the command line
    // (-include).
    struct IncludeOrigin {
        enum class Kind { none, directive, command_line };
        Kind kind = Kind::none;
        LineNo line = 0;  // Kind::directive only
    };
    // One frame per file read with an origin other than none, pushed by
    // IncludeScope right after the file's own loc_stack_ entry: loc_index is
    // that entry, so loc_stack_[loc_index - 1] is the location of the
    // includer (its name after {#line}; the line is the frame's own `line`).
    // serial numbers each inclusion (one file read twice gets two), like
    // clang's include location of the file. happen() prints the "In file
    // included from" lines before a diagnostic it prints when the innermost
    // frame's serial (0 when there is none) differs from that of the last
    // diagnostic it printed with a source location (clang's LastIncludeLoc);
    // a diagnostic printed as "jiepp:" leaves it as it is. Nothing here
    // builds text until a diagnostic is printed: the comparison is one integer
    // compare, and a run with no diagnostics only pushes and pops one frame
    // per inclusion. show_include_stack_
    // (default true, --no-include-stack) turns the lines off; initialize()
    // resets all of it.
    struct IncludeFrame {
        std::size_t loc_index;
        std::uint64_t serial;
        bool command_line;   // an -include file: "<command line>", no line
        LineNo line;         // otherwise the line of the include point
    };
    static std::vector<IncludeFrame> include_frames_;
    static std::uint64_t include_serial_;        // the last serial handed out
    static std::uint64_t last_include_serial_;   // see above; 0 = no frame
    static bool show_include_stack_;
    // Pushes a frame for the file whose loc_stack_ entry is on top (when the
    // origin is not none), pops it on scope exit. Declared after the file's
    // LineGuard.
    struct IncludeScope {
        explicit IncludeScope(const IncludeOrigin& origin);
        ~IncludeScope();
        IncludeScope(const IncludeScope&) = delete;
        IncludeScope& operator=(const IncludeScope&) = delete;
    private:
        bool active_;
    };
    // The text shown for a command-line include point (an -include file).
    static constexpr const char* COMMAND_LINE_LOCATION = "<command line>";
    // ---- Error count ----
    // The ERRORs counted (see aborts()) since initialize(), across every Env;
    // the jiepp command reads it for its exit code. Counted regardless of
    // --silent. initialize() resets it to 0.
    static int error_count_;
    // Where happen() also adds each counted ERROR, besides error_count_:
    // nullptr (none) or the counter of the Env being processed, installed
    // by CountInto below. One counter at a time, so an ERROR is added to it
    // once however deeply the entry points nest.
    static int* error_sink_;
    // --error-limit (PP65): 0 = unlimited. Once error_limit_ ERRORs have been
    // counted, the next one is PP65 (SEVERE) instead. initialize() resets it
    // to 0.
    static int error_limit_;
    static IssueMessage& message_;

    // ---- Exception ----
    class Exception : public std::exception {
    public:
        Code code;
        Exception(Code code): code(code) {}
        const char* what() const noexcept override { return Issue::codename(code).data(); }
    };

    // ---- RAII guards ----
    struct LineGuard {
        LineGuard(LineNo ln, std::optional<std::string> fp = std::nullopt);
        ~LineGuard();
        // item f review follow-up: a copy would push once but pop twice
        // (double-pop) when both the original and the copy go out of
        // scope. Non-copyable, like FileContext::FileScope.
        LineGuard(const LineGuard&) = delete;
        LineGuard& operator=(const LineGuard&) = delete;
    };

    // Execute f with fallback line context for error reporting.
    template <typename F>
    static void with_lineno(LineNo lineno, F&& f) {
        Issue::LineGuard guard(lineno);
        f();
    }

    // Suppression has no effect for SEVERE codes and PP10-PP14 (SPEC 10).
    struct Ignoring {
        Ignoring(std::set<Code> codes);
        ~Ignoring();
    private:
        std::set<Code> original_;
    };

    // RAII guard marking CLI-level code (jiepp_command()/main()/parse_args())
    // for the duration of its scope: diagnostics raised while cli_mode_ is
    // set and no source file has been pushed yet (loc_stack_ still holds
    // only the initialize()-time dummy) render as CLI_LOCATION, not the
    // dummy's "<unknown location>:N.0" form. Guards nest safely: an inner
    // guard just restores the (already-true) outer value on scope exit.
    struct CliMode {
        CliMode();
        ~CliMode();
    private:
        bool original_;
    };

    // RAII guard installing `counter` as error_sink_ for the duration of its
    // scope (the library entry points use it for Env's error count), and
    // restoring the previous sink on exit, also when an exception leaves the
    // scope. Guards nest: the innermost one receives the counts.
    struct CountInto {
        explicit CountInto(int& counter);
        ~CountInto();
        CountInto(const CountInto&) = delete;
        CountInto& operator=(const CountInto&) = delete;
    private:
        int* previous_;
    };
};

// ---- ISSUE macro ----
// Shorthand for Issue::happen with auto Issue::Code:: prefix.
// C++ source location is captured automatically via std::source_location default arg.
#define ISSUE(code, ...) \
    Issue::happen(Issue::Code::code __VA_OPT__(,) __VA_ARGS__)

#define FATAL(...) \
    Issue::fatal(__VA_ARGS__)
