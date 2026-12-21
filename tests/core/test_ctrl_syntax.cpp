#include "test_helper.hpp"
#include <algorithm>
#include <vector>

class CtrlSyntaxTest : public JieppTest {};

// Fact: if/elif/else/endif selects the first true branch
TEST_F(CtrlSyntaxTest, Simple) {
    // first branch taken
    EXPECT_EQ("1;e;", strip(pp("{#if true}1;{#endif}e;")));
    EXPECT_EQ("1;e;", strip(pp("{#if true}1;{#else}2;{#endif}e;")));
    EXPECT_EQ("1;e;", strip(pp("{#if true}1;{#elif false}2;{#endif}e;")));
    EXPECT_EQ("1;e;", strip(pp("{#if true}1;{#elif false}2;{#else}3;{#endif}e;")));
    EXPECT_EQ("1;e;", strip(pp("{#if true}1;{#elif false}2;{#elif false}3;{#else}4;{#endif}e;")));
    // second branch taken
    EXPECT_EQ("e;",   strip(pp("{#if false}1;{#endif}e;")));
    EXPECT_EQ("2;e;", strip(pp("{#if false}1;{#else}2;{#endif}e;")));
    EXPECT_EQ("2;e;", strip(pp("{#if false}1;{#elif true}2;{#endif}e;")));
    EXPECT_EQ("2;e;", strip(pp("{#if false}1;{#elif true}2;{#else}3;{#endif}e;")));
    EXPECT_EQ("2;e;", strip(pp("{#if false}1;{#elif true}2;{#elif false}3;{#else}4;{#endif}e;")));
    // no branch taken
    EXPECT_EQ("e;",   strip(pp("{#if false}1;{#endif}e;")));
    EXPECT_EQ("2;e;", strip(pp("{#if false}1;{#else}2;{#endif}e;")));
    EXPECT_EQ("e;",   strip(pp("{#if false}1;{#elif false}2;{#endif}e;")));
    EXPECT_EQ("3;e;", strip(pp("{#if false}1;{#elif false}2;{#else}3;{#endif}e;")));
    EXPECT_EQ("3;e;", strip(pp("{#if false}1;{#elif false}2;{#elif true}3;{#else}4;{#endif}e;")));
}

// Fact: consecutive independent if blocks each evaluate their own condition
TEST_F(CtrlSyntaxTest, Sequence) {
    // first block false, second block true
    EXPECT_EQ("2;3;e;",   strip(pp("{#if false}1;{#endif}2;{#if true}3;{#endif}e;")));
    EXPECT_EQ("2;3;4;e;", strip(pp("{#if false}1;{#else}2;{#endif}3;{#if true}4;{#endif}e;")));
    EXPECT_EQ("3;4;e;",   strip(pp("{#if false}1;{#elif false}2;{#endif}3;{#if true}4;{#endif}e;")));
    EXPECT_EQ("3;4;5;e;", strip(pp("{#if false}1;{#elif false}2;{#else}3;{#endif}4;{#if true}5;{#endif}e;")));
    EXPECT_EQ("4;5;6;e;", strip(pp("{#if false}1;{#elif false}2;{#elif false}3;{#else}4;{#endif}5;{#if true}6;{#endif}e;")));
    // first block true, second block true
    EXPECT_EQ("2;e;",   strip(pp("{#if false}1;{#endif}2;{#if false}3;{#endif}e;")));
    EXPECT_EQ("2;3;e;", strip(pp("{#if false}1;{#else}2;{#endif}3;{#if false}4;{#endif}e;")));
    EXPECT_EQ("3;e;",   strip(pp("{#if false}1;{#elif false}2;{#endif}3;{#if false}4;{#endif}e;")));
    EXPECT_EQ("3;4;e;", strip(pp("{#if false}1;{#elif false}2;{#else}3;{#endif}4;{#if false}5;{#endif}e;")));
    EXPECT_EQ("4;5;e;", strip(pp("{#if false}1;{#elif false}2;{#elif false}3;{#else}4;{#endif}5;{#if false}6;{#endif}e;")));
    // first block true, second block false
    EXPECT_EQ("1;2;e;", strip(pp("{#if true}1;{#endif}2;{#if false}3;{#endif}e;")));
    EXPECT_EQ("1;3;e;", strip(pp("{#if true}1;{#else}2;{#endif}3;{#if false}4;{#endif}e;")));
    EXPECT_EQ("1;3;e;", strip(pp("{#if true}1;{#elif true}2;{#endif}3;{#if false}4;{#endif}e;")));
    EXPECT_EQ("1;4;e;", strip(pp("{#if true}1;{#elif true}2;{#else}3;{#endif}4;{#if false}5;{#endif}e;")));
    EXPECT_EQ("1;5;e;", strip(pp("{#if true}1;{#elif true}2;{#elif true}3;{#else}4;{#endif}5;{#if false}6;{#endif}e;")));
}

// Fact: every misplaced {#elif}/{#else}/{#endif} reports its own
// diagnostic where it stands, processing goes on, and at the end of the
// input every group still open reports PP24 (SPEC 5.1). A stray
// {#elif}/{#else}/{#endif} opens or closes no group; an {#elif}/{#else}
// after {#else} is reported even in a group that is not taken.
TEST_F(CtrlSyntaxTest, Error) {
    constexpr Issue::Code PP24 = Issue::Code::UNTERMINATED_CONDITIONAL;
    constexpr Issue::Code PP25 = Issue::Code::ELIF_ERROR;
    constexpr Issue::Code PP26 = Issue::Code::ELSE_ERROR;
    constexpr Issue::Code PP27 = Issue::Code::ENDIF_ERROR;
    struct Case {
        const char* input;
        std::vector<Issue::Code> codes;  // in the order they are reported
    };
    const Case cases[] = {
        {"{#if  true  };",                             {PP24}},
        {"{#elif true };",                             {PP25}},
        {"{#else      };",                             {PP26}},
        {"{#endif     };",                             {PP27}},
        {"{#if  true  };{#if  true  };",               {PP24, PP24}},
        {"{#elif true };{#if  true  };",               {PP25, PP24}},
        {"{#else      };{#if  true  };",               {PP26, PP24}},
        {"{#endif     };{#if  true  };",               {PP27, PP24}},
        {"{#if  true  };{#elif true };",               {PP24}},
        {"{#elif true };{#elif true };",               {PP25, PP25}},
        {"{#else      };{#elif true };",               {PP26, PP25}},
        {"{#endif     };{#elif true };",               {PP27, PP25}},
        {"{#if  true  };{#else      };",               {PP24}},
        {"{#elif true };{#else      };",               {PP25, PP26}},
        {"{#else      };{#else      };",               {PP26, PP26}},
        {"{#endif     };{#else      };",               {PP27, PP26}},
        {"{#elif true };{#endif     };",               {PP25, PP27}},
        {"{#else      };{#endif     };",               {PP26, PP27}},
        {"{#endif     };{#endif     };",               {PP27, PP27}},
        {"{#if  true  };{#if  true  };{#if  true  };", {PP24, PP24, PP24}},
        {"{#elif true };{#if  true  };{#if  true  };", {PP25, PP24, PP24}},
        {"{#else      };{#if  true  };{#if  true  };", {PP26, PP24, PP24}},
        {"{#endif     };{#if  true  };{#if  true  };", {PP27, PP24, PP24}},
        {"{#if  true  };{#elif true };{#if  true  };", {PP24, PP24}},
        {"{#elif true };{#elif true };{#if  true  };", {PP25, PP25, PP24}},
        {"{#else      };{#elif true };{#if  true  };", {PP26, PP25, PP24}},
        {"{#endif     };{#elif true };{#if  true  };", {PP27, PP25, PP24}},
        {"{#if  true  };{#else      };{#if  true  };", {PP24, PP24}},
        {"{#elif true };{#else      };{#if  true  };", {PP25, PP26, PP24}},
        {"{#else      };{#else      };{#if  true  };", {PP26, PP26, PP24}},
        {"{#endif     };{#else      };{#if  true  };", {PP27, PP26, PP24}},
        {"{#if  true  };{#endif     };{#if  true  };", {PP24}},
        {"{#elif true };{#endif     };{#if  true  };", {PP25, PP27, PP24}},
        {"{#else      };{#endif     };{#if  true  };", {PP26, PP27, PP24}},
        {"{#endif     };{#endif     };{#if  true  };", {PP27, PP27, PP24}},
        {"{#if  true  };{#if  true  };{#elif true };", {PP24, PP24}},
        {"{#elif true };{#if  true  };{#elif true };", {PP25, PP24}},
        {"{#else      };{#if  true  };{#elif true };", {PP26, PP24}},
        {"{#endif     };{#if  true  };{#elif true };", {PP27, PP24}},
        {"{#if  true  };{#elif true };{#elif true };", {PP24}},
        {"{#elif true };{#elif true };{#elif true };", {PP25, PP25, PP25}},
        {"{#else      };{#elif true };{#elif true };", {PP26, PP25, PP25}},
        {"{#endif     };{#elif true };{#elif true };", {PP27, PP25, PP25}},
        {"{#if  true  };{#else      };{#elif true };", {PP25, PP24}},
        {"{#elif true };{#else      };{#elif true };", {PP25, PP26, PP25}},
        {"{#else      };{#else      };{#elif true };", {PP26, PP26, PP25}},
        {"{#endif     };{#else      };{#elif true };", {PP27, PP26, PP25}},
        {"{#if  true  };{#endif     };{#elif true };", {PP25}},
        {"{#elif true };{#endif     };{#elif true };", {PP25, PP27, PP25}},
        {"{#else      };{#endif     };{#elif true };", {PP26, PP27, PP25}},
        {"{#endif     };{#endif     };{#elif true };", {PP27, PP27, PP25}},
        {"{#if  true  };{#if  true  };{#else      };", {PP24, PP24}},
        {"{#elif true };{#if  true  };{#else      };", {PP25, PP24}},
        {"{#else      };{#if  true  };{#else      };", {PP26, PP24}},
        {"{#endif     };{#if  true  };{#else      };", {PP27, PP24}},
        {"{#if  true  };{#elif true };{#else      };", {PP24}},
        {"{#elif true };{#elif true };{#else      };", {PP25, PP25, PP26}},
        {"{#else      };{#elif true };{#else      };", {PP26, PP25, PP26}},
        {"{#endif     };{#elif true };{#else      };", {PP27, PP25, PP26}},
        {"{#if  true  };{#else      };{#else      };", {PP26, PP24}},
        {"{#elif true };{#else      };{#else      };", {PP25, PP26, PP26}},
        {"{#else      };{#else      };{#else      };", {PP26, PP26, PP26}},
        {"{#endif     };{#else      };{#else      };", {PP27, PP26, PP26}},
        {"{#if  true  };{#endif     };{#else      };", {PP26}},
        {"{#elif true };{#endif     };{#else      };", {PP25, PP27, PP26}},
        {"{#else      };{#endif     };{#else      };", {PP26, PP27, PP26}},
        {"{#endif     };{#endif     };{#else      };", {PP27, PP27, PP26}},
        {"{#if  true  };{#if  true  };{#endif     };", {PP24}},
        {"{#elif true };{#if  true  };{#endif     };", {PP25}},
        {"{#else      };{#if  true  };{#endif     };", {PP26}},
        {"{#endif     };{#if  true  };{#endif     };", {PP27}},
        {"{#elif true };{#elif true };{#endif     };", {PP25, PP25, PP27}},
        {"{#else      };{#elif true };{#endif     };", {PP26, PP25, PP27}},
        {"{#endif     };{#elif true };{#endif     };", {PP27, PP25, PP27}},
        {"{#elif true };{#else      };{#endif     };", {PP25, PP26, PP27}},
        {"{#else      };{#else      };{#endif     };", {PP26, PP26, PP27}},
        {"{#endif     };{#else      };{#endif     };", {PP27, PP26, PP27}},
        {"{#if  true  };{#endif     };{#endif     };", {PP27}},
        {"{#elif true };{#endif     };{#endif     };", {PP25, PP27, PP27}},
        {"{#else      };{#endif     };{#endif     };", {PP26, PP27, PP27}},
        {"{#endif     };{#endif     };{#endif     };", {PP27, PP27, PP27}},
    };

    for (const auto& [input, expected] : cases) {
        (void)pp(input);
        EXPECT_EQ(expected, codes()) << "input: " << input;
    }
}

// Fact: {#ignore} of a structural conditional error (PP25/PP26/PP27) must
// suppress only the diagnostic, never destabilise the ctrl stack or the
// rest of the file's output.
TEST_F(CtrlSyntaxTest, IgnoredStrayEndifDoesNotCorruptStack) {
    // A second stray {#endif} after the first is ignored must not pop the
    // sentinel entry off an already-balanced stack (which used to crash /
    // hang the process); content after both stray directives must still be
    // emitted.
    EXPECT_NO_THROW({
        EXPECT_EQ("after;", pp("{#ignore PP27}{#endif}{#endif}after;"));
    });
}

TEST_F(CtrlSyntaxTest, IgnoredStrayElifDoesNotSuppressFile) {
    // A stray {#elif} at file scope must not silently mutate the sentinel
    // and suppress every token for the rest of the file.
    EXPECT_NO_THROW({
        EXPECT_EQ("after_stray_elif;", pp("{#ignore PP25}{#elif true}after_stray_elif;"));
    });
}

TEST_F(CtrlSyntaxTest, IgnoredStrayElseDoesNotSuppressFile) {
    EXPECT_NO_THROW({
        EXPECT_EQ("after_stray_else;", pp("{#ignore PP26}{#else}after_stray_else;"));
    });
}

TEST_F(CtrlSyntaxTest, ExactCases) {
    static const std::vector<std::pair<const char*, const char*>> cases = {
        {"{#if false}1;{#if true }2;{#endif}3;{#endif}e;", "e;"},
        {"{#if true }1;{#if false}2;{#endif}3;{#endif}e;", "1;3;e;"},
        {"{#if true }1;{#if true }2;{#endif}3;{#endif}e;", "1;2;3;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#endif}4;{#endif}e;", "2;3;4;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#endif}4;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#endif}4;{#endif}e;", "1;e;"},
        {"{#if false}1;{#elif false}2;{#if true }3;{#endif}4;{#endif}e;", "e;"},
        {"{#if false}1;{#elif true }2;{#if false}3;{#endif}4;{#endif}e;", "2;4;e;"},
        {"{#if false}1;{#elif true }2;{#if true }3;{#endif}4;{#endif}e;", "2;3;4;e;"},
        {"{#if true }1;{#elif false}2;{#if false}3;{#endif}4;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#if true }3;{#endif}4;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#if false}3;{#endif}4;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#if true }3;{#endif}4;{#endif}e;", "1;e;"},
        {"{#if false}1;{#elif false}2;{#elif false}3;{#if false}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if false}1;{#elif false}2;{#elif false}3;{#if true }4;{#endif}5;{#endif}e;", "e;"},
        {"{#if false}1;{#elif false}2;{#elif true }3;{#if false}4;{#endif}5;{#endif}e;", "3;5;e;"},
        {"{#if false}1;{#elif false}2;{#elif true }3;{#if true }4;{#endif}5;{#endif}e;", "3;4;5;e;"},
        {"{#if false}1;{#elif true }2;{#elif false}3;{#if false}4;{#endif}5;{#endif}e;", "2;e;"},
        {"{#if false}1;{#elif true }2;{#elif false}3;{#if true }4;{#endif}5;{#endif}e;", "2;e;"},
        {"{#if false}1;{#elif true }2;{#elif true }3;{#if false}4;{#endif}5;{#endif}e;", "2;e;"},
        {"{#if false}1;{#elif true }2;{#elif true }3;{#if true }4;{#endif}5;{#endif}e;", "2;e;"},
        {"{#if true }1;{#elif false}2;{#elif false}3;{#if false}4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#elif false}3;{#if true }4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#elif true }3;{#if false}4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#elif true }3;{#if true }4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#elif false}3;{#if false}4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#elif false}3;{#if true }4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#elif true }3;{#if false}4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#elif true }3;{#if true }4;{#endif}5;{#endif}e;", "1;e;"},
        {"{#if false}1;{#if false}2;{#elif true }3;{#else}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if false}1;{#if true }2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if false}1;{#if true }2;{#elif true }3;{#else}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if true }1;{#if false}2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;", "1;4;5;e;"},
        {"{#if true }1;{#if false}2;{#elif true }3;{#else}4;{#endif}5;{#endif}e;", "1;3;5;e;"},
        {"{#if true }1;{#if true }2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;", "1;2;5;e;"},
        {"{#if true }1;{#if true }2;{#elif true }3;{#else}4;{#endif}5;{#endif}e;", "1;2;5;e;"},
        {"{#if false}1;{#else}2;{#if false}3;{#elif true }4;{#else}5;{#endif}6;{#endif}e;", "2;4;6;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;", "2;3;6;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#elif true }4;{#else}5;{#endif}6;{#endif}e;", "2;3;6;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#elif true }4;{#else}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#elif true }4;{#else}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if false}1;{#if false}2;{#if true }3;{#endif}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if false}1;{#if true }2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if false}1;{#if true }2;{#if true }3;{#endif}4;{#endif}5;{#endif}e;", "e;"},
        {"{#if true }1;{#if false}2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;", "1;5;e;"},
        {"{#if true }1;{#if false}2;{#if true }3;{#endif}4;{#endif}5;{#endif}e;", "1;5;e;"},
        {"{#if true }1;{#if true }2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;", "1;2;4;5;e;"},
        {"{#if true }1;{#if true }2;{#if true }3;{#endif}4;{#endif}5;{#endif}e;", "1;2;3;4;5;e;"},
        {"{#if false}1;{#else}2;{#if false}3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "2;6;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "2;3;5;6;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "2;3;4;5;6;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if false}1;{#else}2;{#if false}3;{#else}4;{#if true }5;{#endif}6;{#endif}7;{#endif}e;", "2;4;5;6;7;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;", "2;3;7;e;"},
        {"{#if false}1;{#else}2;{#if true }3;{#else}4;{#if true }5;{#endif}6;{#endif}7;{#endif}e;", "2;3;7;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if false}3;{#else}4;{#if true }5;{#endif}6;{#endif}7;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;", "1;e;"},
        {"{#if true }1;{#else}2;{#if true }3;{#else}4;{#if true }5;{#endif}6;{#endif}7;{#endif}e;", "1;e;"},
        {"{#if false}1;{#elif false}2;{#if false}3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "e;"},
        {"{#if false}1;{#elif false}2;{#if true }3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "e;"},
        {"{#if false}1;{#elif false}2;{#if true }3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "e;"},
        {"{#if false}1;{#elif true }2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "2;6;e;"},
        {"{#if false}1;{#elif true }2;{#if false}3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "2;6;e;"},
        {"{#if false}1;{#elif true }2;{#if true }3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "2;3;5;6;e;"},
        {"{#if false}1;{#elif true }2;{#if true }3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "2;3;4;5;6;e;"},
        {"{#if true }1;{#elif false}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#if false}3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#if true }3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif false}2;{#if true }3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#if false}3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#if true }3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
        {"{#if true }1;{#elif true }2;{#if true }3;{#if true }4;{#endif}5;{#endif}6;{#endif}e;", "1;e;"},
    };

    for (const auto& [input, expected] : cases) {
        EXPECT_EQ(expected, strip(pp(input))) << "input: " << input;
    }
}

// ---- Nested if/elif/else depth 1 and 2: control flow tests ----

// Fact: inner if nested inside depth-1 if/else evaluates correctly
TEST_F(CtrlSyntaxTest, Depth1IfElse) {
    // inner if is in the 'if' branch
    EXPECT_EQ("e;",       pp("{#if false}1;{#if false}2;{#endif}3;{#endif}e;"));
    EXPECT_EQ("e;",       pp("{#if false}1;{#if true}2;{#endif}3;{#endif}e;"));
    EXPECT_EQ("1;3;e;",   pp("{#if true}1;{#if false}2;{#endif}3;{#endif}e;"));
    EXPECT_EQ("1;2;3;e;", pp("{#if true}1;{#if true}2;{#endif}3;{#endif}e;"));
    // inner if is in the 'else' branch
    EXPECT_EQ("2;4;e;",   pp("{#if false}1;{#else}2;{#if false}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("2;3;4;e;", pp("{#if false}1;{#else}2;{#if true}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("1;e;",     pp("{#if true}1;{#else}2;{#if false}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("1;e;",     pp("{#if true}1;{#else}2;{#if true}3;{#endif}4;{#endif}e;"));
    // inner if is in the first 'elif' branch
    EXPECT_EQ("e;",     pp("{#if false}1;{#elif false}2;{#if false}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("e;",     pp("{#if false}1;{#elif false}2;{#if true}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("2;4;e;", pp("{#if false}1;{#elif true}2;{#if false}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("2;3;4;e;", pp("{#if false}1;{#elif true}2;{#if true}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("1;e;",   pp("{#if true}1;{#elif false}2;{#if false}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("1;e;",   pp("{#if true}1;{#elif false}2;{#if true}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("1;e;",   pp("{#if true}1;{#elif true}2;{#if false}3;{#endif}4;{#endif}e;"));
    EXPECT_EQ("1;e;",   pp("{#if true}1;{#elif true}2;{#if true}3;{#endif}4;{#endif}e;"));
}

// Fact: once a group has seen {#else}, every subsequent {#elif} or {#else}
// in that same group must keep reporting "after else" (ELIF_ERROR/
// ELSE_ERROR) -- like gcc/clang's "#elif after #else"/"#else after #else"
// for `#if 0 / #else / #elif 1 / #else / #endif` -- even though the first
// ELIF_ERROR does not itself abort processing (it is not in the abort set,
// Issue::aborts()). A prior bug
// reset the whole CtrlState (losing seen_else) in the {#elif} handler's
// "condition was already true" branch, so this second {#else} went
// unreported.
TEST_F(CtrlSyntaxTest, ElifAfterElseKeepsSeenElseForLaterElse) {
    EXPECT_NO_THROW(pp("{#if false}{#else}{#elif true}{#else}{#endif}"));
    auto cs = codes();
    ASSERT_EQ(2u, cs.size());
    EXPECT_EQ(Issue::Code::ELIF_ERROR, cs[0]);
    EXPECT_EQ(Issue::Code::ELSE_ERROR, cs[1]);
}

// Fact: nested if/elif/else inside depth-1 block evaluates only when the outer branch is taken
TEST_F(CtrlSyntaxTest, Depth1IfElifElse) {
    // inner if/elif/else is in the 'if' branch
    EXPECT_EQ("e;",       pp("{#if false}1;{#if false}2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("e;",       pp("{#if false}1;{#if false}2;{#elif true}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("e;",       pp("{#if false}1;{#if true}2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("e;",       pp("{#if false}1;{#if true}2;{#elif true}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;4;5;e;", pp("{#if true}1;{#if false}2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;3;5;e;", pp("{#if true}1;{#if false}2;{#elif true}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;2;5;e;", pp("{#if true}1;{#if true}2;{#elif false}3;{#else}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;2;5;e;", pp("{#if true}1;{#if true}2;{#elif true}3;{#else}4;{#endif}5;{#endif}e;"));
    // inner if/elif/else is in the 'else' branch
    EXPECT_EQ("2;5;6;e;", pp("{#if false}1;{#else}2;{#if false}3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;4;6;e;", pp("{#if false}1;{#else}2;{#if false}3;{#elif true}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;3;6;e;", pp("{#if false}1;{#else}2;{#if true}3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;3;6;e;", pp("{#if false}1;{#else}2;{#if true}3;{#elif true}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if false}3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if false}3;{#elif true}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if true}3;{#elif false}4;{#else}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if true}3;{#elif true}4;{#else}5;{#endif}6;{#endif}e;"));
}

// Fact: doubly-nested if/else evaluates correctly; inactive outer blocks skip inner blocks entirely
TEST_F(CtrlSyntaxTest, Depth2IfElse) {
    // inner-most in 'if'
    EXPECT_EQ("e;",         pp("{#if false}1;{#if false}2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("e;",         pp("{#if false}1;{#if false}2;{#if true}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("e;",         pp("{#if false}1;{#if true}2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("e;",         pp("{#if false}1;{#if true}2;{#if true}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;5;e;",     pp("{#if true}1;{#if false}2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;5;e;",     pp("{#if true}1;{#if false}2;{#if true}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;2;4;5;e;", pp("{#if true}1;{#if true}2;{#if false}3;{#endif}4;{#endif}5;{#endif}e;"));
    EXPECT_EQ("1;2;3;4;5;e;", pp("{#if true}1;{#if true}2;{#if true}3;{#endif}4;{#endif}5;{#endif}e;"));
    // inner-most in nested else-1
    EXPECT_EQ("2;6;e;",       pp("{#if false}1;{#else}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;6;e;",       pp("{#if false}1;{#else}2;{#if false}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;3;5;6;e;",   pp("{#if false}1;{#else}2;{#if true}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;3;4;5;6;e;", pp("{#if false}1;{#else}2;{#if true}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if false}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if true}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if true}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
    // inner-most in nested else-2
    EXPECT_EQ("2;4;6;7;e;",   pp("{#if false}1;{#else}2;{#if false}3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("2;4;5;6;7;e;", pp("{#if false}1;{#else}2;{#if false}3;{#else}4;{#if true}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("2;3;7;e;",     pp("{#if false}1;{#else}2;{#if true}3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("2;3;7;e;",     pp("{#if false}1;{#else}2;{#if true}3;{#else}4;{#if true}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if false}3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if false}3;{#else}4;{#if true}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if true}3;{#else}4;{#if false}5;{#endif}6;{#endif}7;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#else}2;{#if true}3;{#else}4;{#if true}5;{#endif}6;{#endif}7;{#endif}e;"));
    // inner-most in 1st elif branch
    EXPECT_EQ("e;",         pp("{#if false}1;{#elif false}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("e;",         pp("{#if false}1;{#elif false}2;{#if true}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;6;e;",     pp("{#if false}1;{#elif true}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;3;5;6;e;", pp("{#if false}1;{#elif true}2;{#if true}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("2;3;4;5;6;e;", pp("{#if false}1;{#elif true}2;{#if true}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#elif false}2;{#if false}3;{#if false}4;{#endif}5;{#endif}6;{#endif}e;"));
    EXPECT_EQ("1;e;", pp("{#if true}1;{#elif true}2;{#if true}3;{#if true}4;{#endif}5;{#endif}6;{#endif}e;"));
}
