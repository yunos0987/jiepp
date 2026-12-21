#include "lineno_test_helper.hpp"
#include <algorithm>

// ---- Include directives: file-level line number / diagnostic path tracking ----
namespace {
void normalize_diags(std::vector<std::string>& diags) {
    constexpr const char* kIncludePrefix = "tests/core/test_lineno/";
    // An "In file included from" line (SPEC 16) keeps its lead-in; only the
    // directory of its file name is dropped, as for a diagnostic.
    constexpr std::string_view kIncludedFrom = "In file included from ";
    for (auto& diag : diags) {
        std::replace(diag.begin(), diag.end(), '\\', '/');
        const std::size_t start = diag.starts_with(kIncludedFrom) ? kIncludedFrom.size() : 0;
        const auto prefix_pos = diag.find(kIncludePrefix, start);
        if (prefix_pos != std::string::npos) {
            diag.erase(start, prefix_pos - start + std::char_traits<char>::length(kIncludePrefix));
        }
        while (!diag.empty() && diag.back() == ' ') {
            diag.pop_back();
        }
    }
}
} // namespace

TEST_F(LinenoTest, Include) {
    const std::vector<FileErrorCase> cases = {
        {
            "a-b",
            "a-b.iec",
            {
                "a-b.iec:1.0: info: PP93: ''",
                "In file included from a-b.iec:2:",
                "b.error.iec:1.0: info: PP93: ''",
                "b.error.iec:2.0: error: PP91: 'error'",
                // Processing goes on after the error.
                "a-b.iec:3.0: info: PP93: ''",
            },
        },
        {
            "a-b-error",
            "a-b.error.iec",
            {
                "a-b.error.iec:1.0: info: PP93: ''",
                "In file included from a-b.error.iec:2:",
                "b.iec:1.0: info: PP93: ''",
                "b.iec:2.0: info: PP93: ''",
                "a-b.error.iec:3.0: info: PP93: ''",
                "In file included from a-b.error.iec:4:",
                "b.iec:1.0: info: PP93: ''",
                "b.iec:2.0: info: PP93: ''",
                "a-b.error.iec:5.0: info: PP93: ''",
                "a-b.error.iec:6.0: error: PP91: 'error'",
            },
        },
        {
            "a-b-c",
            "a-b-c.iec",
            {
                "a-b-c.iec:1.0: info: PP93: ''",
                "In file included from a-b-c.iec:2:",
                "b-c.error.iec:1.0: info: PP93: ''",
                "In file included from a-b-c.iec:2:",
                "In file included from b-c.error.iec:2:",
                "c.iec:1.0: info: PP93: ''",
                "c.iec:2.0: info: PP93: ''",
                "In file included from a-b-c.iec:2:",
                "b-c.error.iec:3.0: info: PP93: ''",
                "In file included from a-b-c.iec:2:",
                "In file included from b-c.error.iec:4:",
                "c.iec:1.0: info: PP93: ''",
                "c.iec:2.0: info: PP93: ''",
                "In file included from a-b-c.iec:2:",
                "b-c.error.iec:5.0: info: PP93: ''",
                "b-c.error.iec:6.0: error: PP91: 'error'",
                // Processing goes on after the error.
                "a-b-c.iec:3.0: info: PP93: ''",
            },
        },
        {
            "a-b-c-error",
            "a-b-c.error.iec",
            {
                "a-b-c.error.iec:1.0: info: PP93: ''",
                "In file included from a-b-c.error.iec:2:",
                "b-c.iec:1.0: info: PP93: ''",
                "In file included from a-b-c.error.iec:2:",
                "In file included from b-c.iec:2:",
                "c.error.iec:1.0: info: PP93: ''",
                "c.error.iec:2.0: error: PP91: 'error'",
                // Processing goes on after the error.
                "In file included from a-b-c.error.iec:2:",
                "b-c.iec:3.0: info: PP93: ''",
                "a-b-c.error.iec:3.0: info: PP93: ''",
                "In file included from a-b-c.error.iec:4:",
                "b-c.iec:1.0: info: PP93: ''",
                "In file included from a-b-c.error.iec:4:",
                "In file included from b-c.iec:2:",
                "c.error.iec:1.0: info: PP93: ''",
                "c.error.iec:2.0: error: PP91: 'error'",
                "In file included from a-b-c.error.iec:4:",
                "b-c.iec:3.0: info: PP93: ''",
                "a-b-c.error.iec:5.0: info: PP93: ''",
                "a-b-c.error.iec:6.0: error: PP91: 'error'",
            },
        },
    };

    for (const auto& test_case : cases) {
        SCOPED_TRACE(test_case.name);
        fs::path path = jiepp_test_dir() / "core" / "test_lineno" / test_case.relative_path; 
        Env env = setup();
        env.push_file(path.generic_string());
        Issue::push({1, path.generic_string()});
        std::ifstream ifs(path);
        std::stringstream buffer;
        buffer << ifs.rdbuf();
        (void)pp(buffer.str(), env);
        auto actual_diags = messages();
        normalize_diags(actual_diags);
        auto expected_diags = test_case.expected_diags;
        EXPECT_EQ(expected_diags, actual_diags);
    }
}
