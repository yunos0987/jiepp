#include "test_helper.hpp"
#include "env/env.hpp"

class ParamTest : public JieppTest {};

TEST_F(ParamTest, DefaultConstruct) {
    Env env;
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
    EXPECT_FALSE(env.is_standard_pragma_style());
    EXPECT_FALSE(env.get_remove_comments());
    EXPECT_EQ(nullptr, env.get_cache("key"));
}

TEST_F(ParamTest, MaxIncludeDepth) {
    Env env;
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
    EXPECT_TRUE(env.set_max_include_depth(10));
    EXPECT_EQ(10, env.get_max_include_depth());
}

TEST_F(ParamTest, FixMaxIncludeDepth) {
    Env env;
    EXPECT_TRUE(env.fix_max_include_depth(5));
    EXPECT_EQ(5, env.get_max_include_depth());
    // set_max_include_depth is a no-op after fix (returns true, but value unchanged)
    EXPECT_TRUE(env.set_max_include_depth(999));
    EXPECT_EQ(5, env.get_max_include_depth());
}

TEST_F(ParamTest, SetMaxIncludeDepthRejectsZero) {
    Env env;
    EXPECT_FALSE(env.set_max_include_depth(0));
    EXPECT_EQ(Issue::Code::INVALID_PARAMETER_VALUE, code());
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
}

TEST_F(ParamTest, SetMaxIncludeDepthRejectsNegative) {
    Env env;
    EXPECT_FALSE(env.set_max_include_depth(-1));
    EXPECT_EQ(Issue::Code::INVALID_PARAMETER_VALUE, code());
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
}

TEST_F(ParamTest, SetMaxIncludeDepthRejectsOverflow) {
    Env env;
    EXPECT_THROW(env.set_max_include_depth(MAX_PARAMETER_VALUE + 1),
                 Issue::Exception);
    EXPECT_EQ(Issue::Code::PARAMETER_VALUE_OVERFLOW, code());
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
}

TEST_F(ParamTest, FixMaxIncludeDepthRejectsZero) {
    Env env;
    EXPECT_FALSE(env.fix_max_include_depth(0));
    EXPECT_EQ(Issue::Code::INVALID_PARAMETER_VALUE, code());
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
}

TEST_F(ParamTest, FixMaxIncludeDepthRejectsOverflow) {
    Env env;
    EXPECT_THROW(env.fix_max_include_depth(MAX_PARAMETER_VALUE + 1),
                 Issue::Exception);
    EXPECT_EQ(Issue::Code::PARAMETER_VALUE_OVERFLOW, code());
    EXPECT_EQ(DEFAULT_MAX_INCLUDE_DEPTH, env.get_max_include_depth());
}

TEST_F(ParamTest, SetMaxExpansionDepthValidation) {
    Env env;
    EXPECT_TRUE(env.set_max_expansion_depth(100));
    EXPECT_EQ(100, env.get_max_expansion_depth());
    EXPECT_FALSE(env.set_max_expansion_depth(0));
    EXPECT_EQ(Issue::Code::INVALID_PARAMETER_VALUE, code());
    EXPECT_EQ(100, env.get_max_expansion_depth());
    EXPECT_THROW(env.set_max_expansion_depth(MAX_PARAMETER_VALUE + 1),
                 Issue::Exception);
    EXPECT_EQ(Issue::Code::PARAMETER_VALUE_OVERFLOW, code());
}

TEST_F(ParamTest, MaxExpansionStepsDefaultAndZero) {
    Env env;
    EXPECT_EQ(DEFAULT_MAX_EXPANSION_STEPS, env.get_max_expansion_steps());
    EXPECT_EQ(16777216u, env.get_max_expansion_steps());
    env.set_max_expansion_steps(5);
    EXPECT_EQ(5u, env.get_max_expansion_steps());
    env.set_max_expansion_steps(0); // 0 = no limit
    EXPECT_EQ(0u, env.get_max_expansion_steps());
    EXPECT_NO_THROW(env.charge_expansion_steps(1ull << 40));
}

TEST_F(ParamTest, ChargeExpansionStepsBoundaryAndReset) {
    Env env;
    env.set_max_expansion_steps(10);
    EXPECT_NO_THROW(env.charge_expansion_steps(10)); // exactly the limit
    EXPECT_EQ(10u, env.expansion_steps());
    EXPECT_THROW(env.charge_expansion_steps(1), Issue::Exception);
    EXPECT_EQ(Issue::Code::MAX_EXPANSION_STEPS_EXCEEDED, code());
    // Stays over the limit: a swallowed exception cannot buy free work.
    EXPECT_THROW(env.charge_expansion_steps(0), Issue::Exception);
    EXPECT_EQ(Issue::Code::MAX_EXPANSION_STEPS_EXCEEDED, code());
    env.reset_expansion_steps();
    EXPECT_EQ(0u, env.expansion_steps());
    EXPECT_NO_THROW(env.charge_expansion_steps(10));
}

TEST_F(ParamTest, SetMaxIfNestingValidation) {
    Env env;
    EXPECT_TRUE(env.set_max_if_nesting(128));
    EXPECT_EQ(128, env.get_max_if_nesting());
    EXPECT_FALSE(env.set_max_if_nesting(0));
    EXPECT_EQ(Issue::Code::INVALID_PARAMETER_VALUE, code());
    EXPECT_EQ(128, env.get_max_if_nesting());
    EXPECT_THROW(env.set_max_if_nesting(MAX_PARAMETER_VALUE + 1),
                 Issue::Exception);
    EXPECT_EQ(Issue::Code::PARAMETER_VALUE_OVERFLOW, code());
}

TEST_F(ParamTest, MaxParameterValueBoundary) {
    Env env;
    EXPECT_TRUE(env.set_max_include_depth(MAX_PARAMETER_VALUE));
    EXPECT_EQ(MAX_PARAMETER_VALUE, env.get_max_include_depth());
}

TEST_F(ParamTest, PragmaStyle) {
    Env env;
    EXPECT_EQ(VAL_PRAGMA_ANNOTATED, env.get_pragma_style());
    EXPECT_FALSE(env.is_standard_pragma_style());
    env.set_pragma_style(VAL_PRAGMA_STANDARD);
    EXPECT_EQ(VAL_PRAGMA_STANDARD, env.get_pragma_style());
    EXPECT_TRUE(env.is_standard_pragma_style());
}

TEST_F(ParamTest, FixPragmaStyle) {
    Env env;
    env.fix_pragma_style(VAL_PRAGMA_STANDARD);
    EXPECT_TRUE(env.is_standard_pragma_style());
    // set_pragma_style is a no-op after fix
    env.set_pragma_style(VAL_PRAGMA_ANNOTATED);
    EXPECT_TRUE(env.is_standard_pragma_style());
}

TEST_F(ParamTest, RemoveComments) {
    Env env;
    EXPECT_FALSE(env.get_remove_comments());
    env.set_remove_comments(true);
    EXPECT_TRUE(env.get_remove_comments());
    env.set_remove_comments(false);
    EXPECT_FALSE(env.get_remove_comments());
}

TEST_F(ParamTest, Cache) {
    Env env;
    EXPECT_EQ(nullptr, env.get_cache("key"));
    std::vector<Token> tokens;
    env.set_cache("key", tokens);
    auto cached = env.get_cache("key");
    ASSERT_NE(nullptr, cached);
    EXPECT_TRUE(cached->empty());
}

// R2 named counters: counter_value() never inserts (it is const), a
// counter_slot() is inserted with 0 and stays the same slot, and a move
// keeps the map.
TEST_F(ParamTest, NamedCounterStorage) {
    Env env;
    const Param& cp = env;
    EXPECT_EQ(0u, cp.counter_value("a"));
    std::uint32_t& slot = env.counter_slot("a");
    EXPECT_EQ(0u, slot);
    slot = 7;
    EXPECT_EQ(7u, env.counter_value("a"));
    EXPECT_EQ(&slot, &env.counter_slot("a"));
    EXPECT_EQ(0u, env.counter_value("b"));
    env.counter_slot("b") = 2147483648u;
    Env moved(std::move(env));
    EXPECT_EQ(7u, moved.counter_value("a"));
    EXPECT_EQ(2147483648u, moved.counter_value("b"));
    EXPECT_TRUE(empty());
}
