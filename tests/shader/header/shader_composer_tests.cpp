#include <gtest/gtest.h>

#include <epix/shader.hpp>

using namespace epix::shader;

TEST(ShaderComposerWgsl, IfdefElseSelectsBranchFromDefinitions) {
    ShaderComposer composer;
    const std::array fast_defs = {ShaderDefVal::from_bool("USE_FAST")};
    const char* source =
        "#ifdef USE_FAST\n"
        "fn selected() -> i32 { return 1; }\n"
        "#else\n"
        "fn selected() -> i32 { return 2; }\n"
        "#endif\n";

    auto fast = composer.compose(source, "main.wgsl", fast_defs);
    ASSERT_TRUE(fast.has_value());
    EXPECT_NE(fast->find("return 1;"), std::string::npos);
    EXPECT_EQ(fast->find("return 2;"), std::string::npos);

    auto slow = composer.compose(source, "main.wgsl", {});
    ASSERT_TRUE(slow.has_value());
    EXPECT_NE(slow->find("return 2;"), std::string::npos);
    EXPECT_EQ(slow->find("return 1;"), std::string::npos);
}

TEST(ShaderComposerWgsl, ImportsInsideActiveConditionalAreInlined) {
    ShaderComposer composer;
    const std::array optional_defs = {ShaderDefVal::from_bool("USE_OPTIONAL")};
    ASSERT_TRUE(composer.add_module("math::optional", "fn optional_value() -> i32 { return 7; }\n", {}).has_value());

    const char* source =
        "#ifdef USE_OPTIONAL\n"
        "#import math::optional\n"
        "#endif\n"
        "fn main_value() -> i32 {\n"
        "#ifdef USE_OPTIONAL\n"
        "    return math::optional::optional_value();\n"
        "#else\n"
        "    return 0;\n"
        "#endif\n"
        "}\n";

    auto with_import = composer.compose(source, "main.wgsl", optional_defs);
    ASSERT_TRUE(with_import.has_value());
    EXPECT_NE(with_import->find("fn optional_value"), std::string::npos);
    EXPECT_EQ(with_import->find("math::optional::optional_value"), std::string::npos);
    EXPECT_NE(with_import->find("return optional_value"), std::string::npos);

    auto without_import = composer.compose(source, "main.wgsl", {});
    ASSERT_TRUE(without_import.has_value());
    EXPECT_EQ(without_import->find("fn optional_value()"), std::string::npos);
    EXPECT_NE(without_import->find("return 0;"), std::string::npos);
}

TEST(ShaderComposerWgsl, GroupedImportsAndAliasesRewriteProviderNames) {
    ShaderComposer composer;
    ASSERT_TRUE(composer.add_module("math::values",
                                    "fn helper() -> i32 { return 1; }\n"
                                    "fn first() -> i32 { return helper(); }\n"
                                    "fn second() -> i32 { return 2; }\n"
                                    "fn third() -> i32 { return 3; }\n",
                                    {})
                    .has_value());
    const auto whole = composer.compose("#import math::values\n", "whole.wgsl", {});
    ASSERT_TRUE(whole.has_value());
    EXPECT_NE(whole->find("fn first"), std::string::npos);
    EXPECT_NE(whole->find("fn second"), std::string::npos);
    EXPECT_NE(whole->find("__epix_import_"), std::string::npos);
    const char* source =
        "#import math::values::{\n"
        "    first,\n"
        "    second as chosen,\n"
        "}\n"
        "fn result() -> i32 { return first() + chosen(); }\n";
    const auto result = composer.compose(source, "grouped.wgsl", {});
    ASSERT_TRUE(result.has_value());
    EXPECT_NE(result->find("fn first"), std::string::npos);
    EXPECT_NE(result->find("fn second"), std::string::npos);
    EXPECT_NE(result->find("fn helper"), std::string::npos);
    EXPECT_EQ(result->find("fn third"), std::string::npos);
    EXPECT_EQ(result->find("math::values::"), std::string::npos);
    EXPECT_EQ(result->find("first()"), std::string::npos);
    EXPECT_EQ(result->find("chosen()"), std::string::npos);
    EXPECT_NE(result->find("return"), std::string::npos);
}

TEST(ShaderComposerWgsl, ModuleAliasesUseTheQualifiedNamespace) {
    ShaderComposer composer;
    ASSERT_TRUE(composer.add_module("math::values", "fn first() -> i32 { return 1; }\n", {}).has_value());
    const char* source =
        "#import math::values as values\n"
        "fn result() -> i32 { return values::first(); }\n";
    const auto result = composer.compose(source, "alias.wgsl", {});
    ASSERT_TRUE(result.has_value());
    EXPECT_NE(result->find("fn first"), std::string::npos);
    EXPECT_EQ(result->find("values::first"), std::string::npos);
    EXPECT_NE(result->find("return first"), std::string::npos);
}
