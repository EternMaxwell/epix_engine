#include <gtest/gtest.h>
#include <epix/shader.hpp>
#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace epix::shader;
struct ConditionalCase {
    std::string_view name,source;
    ShaderSpecializations::Parameters definitions;
    std::string_view markers,error;
};
// All expected branch/error outcomes were executed against Bevy 0.18's
// naga_oil 0.20.0 Preprocessor. Whitespace formatting is not compared.
const std::vector<ConditionalCase>& cases() {
    static const std::vector<ConditionalCase> values{
        {"chain_0", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {}, "MARK_D", ""},
        {"chain_1", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"A", ShaderSpecialization::define(false)}}, "MARK_A", ""},
        {"chain_2", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"B", ShaderSpecialization::define(true)}}, "MARK_B", ""},
        {"chain_3", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"A", ShaderSpecialization::define(false)},{"B", ShaderSpecialization::define(true)}}, "MARK_A", ""},
        {"chain_4", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"C", ShaderSpecialization::define(0)}}, "MARK_C", ""},
        {"chain_5", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"A", ShaderSpecialization::define(false)},{"C", ShaderSpecialization::define(0)}}, "MARK_A", ""},
        {"chain_6", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"B", ShaderSpecialization::define(true)},{"C", ShaderSpecialization::define(0)}}, "MARK_B", ""},
        {"chain_7", R"wgsl(#ifdef A
MARK_A
#else ifdef B
MARK_B
#else ifdef C
MARK_C
#else
MARK_D
#endif
)wgsl", {{"A", ShaderSpecialization::define(false)},{"B", ShaderSpecialization::define(true)},{"C", ShaderSpecialization::define(0)}}, "MARK_A", ""},
        {"ifndef_chain_0", R"wgsl(#ifndef A
MARK_A
#else ifndef B
MARK_B
#else
MARK_C
#endif
)wgsl", {}, "MARK_A", ""},
        {"ifndef_chain_1", R"wgsl(#ifndef A
MARK_A
#else ifndef B
MARK_B
#else
MARK_C
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)}}, "MARK_B", ""},
        {"ifndef_chain_2", R"wgsl(#ifndef A
MARK_A
#else ifndef B
MARK_B
#else
MARK_C
#endif
)wgsl", {{"B", ShaderSpecialization::define(false)}}, "MARK_A", ""},
        {"ifndef_chain_3", R"wgsl(#ifndef A
MARK_A
#else ifndef B
MARK_B
#else
MARK_C
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)},{"B", ShaderSpecialization::define(false)}}, "MARK_C", ""},
        {"typed_i_eq", R"wgsl(#if N==-2
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(-3)}}, "MARK_N", ""},
        {"typed_i_ne", R"wgsl(#if N!=-2
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(-3)}}, "MARK_Y", ""},
        {"typed_i_lt", R"wgsl(#if N<-2
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(-3)}}, "MARK_Y", ""},
        {"typed_i_le", R"wgsl(#if N<=-2
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(-3)}}, "MARK_Y", ""},
        {"typed_i_gt", R"wgsl(#if N>-2
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(-3)}}, "MARK_N", ""},
        {"typed_i_ge", R"wgsl(#if N>=-2
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(-3)}}, "MARK_N", ""},
        {"typed_u_eq", R"wgsl(#if N==4294967294
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(4294967295u)}}, "MARK_N", ""},
        {"typed_u_ne", R"wgsl(#if N!=4294967294
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(4294967295u)}}, "MARK_Y", ""},
        {"typed_u_lt", R"wgsl(#if N<4294967294
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(4294967295u)}}, "MARK_N", ""},
        {"typed_u_le", R"wgsl(#if N<=4294967294
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(4294967295u)}}, "MARK_N", ""},
        {"typed_u_gt", R"wgsl(#if N>4294967294
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(4294967295u)}}, "MARK_Y", ""},
        {"typed_u_ge", R"wgsl(#if N>=4294967294
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(4294967295u)}}, "MARK_Y", ""},
        {"typed_b_eq", R"wgsl(#if N==true
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(false)}}, "MARK_N", ""},
        {"typed_b_ne", R"wgsl(#if N!=true
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(false)}}, "MARK_Y", ""},
        {"typed_b_lt", R"wgsl(#if N<true
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(false)}}, "MARK_Y", ""},
        {"typed_b_le", R"wgsl(#if N<=true
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(false)}}, "MARK_Y", ""},
        {"typed_b_gt", R"wgsl(#if N>true
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(false)}}, "MARK_N", ""},
        {"typed_b_ge", R"wgsl(#if N>=true
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(false)}}, "MARK_N", ""},
        {"comparison_chain_0", R"wgsl(#if N < 0
MARK_NEG
#else if N == 0
MARK_ZERO
#else
MARK_POS
#endif
)wgsl", {{"N", ShaderSpecialization::define(-1)}}, "MARK_NEG", ""},
        {"comparison_chain_1", R"wgsl(#if N < 0
MARK_NEG
#else if N == 0
MARK_ZERO
#else
MARK_POS
#endif
)wgsl", {{"N", ShaderSpecialization::define(0)}}, "MARK_ZERO", ""},
        {"comparison_chain_2", R"wgsl(#if N < 0
MARK_NEG
#else if N == 0
MARK_ZERO
#else
MARK_POS
#endif
)wgsl", {{"N", ShaderSpecialization::define(1)}}, "MARK_POS", ""},
        {"nested_0", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {}, "MARK_OUT", ""},
        {"nested_1", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"OUT", ShaderSpecialization::define(true)}}, "MARK_C", ""},
        {"nested_2", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)}}, "MARK_OUT", ""},
        {"nested_3", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"OUT", ShaderSpecialization::define(true)},{"A", ShaderSpecialization::define(true)}}, "MARK_A", ""},
        {"nested_4", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"B", ShaderSpecialization::define(true)}}, "MARK_OUT", ""},
        {"nested_5", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"OUT", ShaderSpecialization::define(true)},{"B", ShaderSpecialization::define(true)}}, "MARK_B", ""},
        {"nested_6", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)},{"B", ShaderSpecialization::define(true)}}, "MARK_OUT", ""},
        {"nested_7", R"wgsl(#ifdef OUT
#ifdef A
MARK_A
#else ifdef B
MARK_B
#else
MARK_C
#endif
#else
MARK_OUT
#endif
)wgsl", {{"OUT", ShaderSpecialization::define(true)},{"A", ShaderSpecialization::define(true)},{"B", ShaderSpecialization::define(true)}}, "MARK_A", ""},
        {"spaced_directives", R"wgsl( 	# 	ifdef A
MARK_A
# else ifndef B
MARK_B
# else
MARK_C
# endif
)wgsl", {{"A", ShaderSpecialization::define(true)}}, "MARK_A", ""},
        {"false_presence_comment", R"wgsl(#ifdef FLAG // false values still count as defined
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"FLAG", ShaderSpecialization::define(false)}}, "MARK_Y", ""},
        {"if_comment", R"wgsl(#if N == 2 /* comment */
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(2)}}, "MARK_Y", ""},
        {"nested_block_comments", R"wgsl(/* outer
/* nested */
#if MISSING == 1
#endif
*/
MARK_OK
)wgsl", {}, "MARK_OK", ""},
        {"comment_before_directive", R"wgsl(/* closed */ #ifdef A
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)}}, "MARK_Y", ""},
        {"quoted_uri", R"wgsl(const s="file://literal";
MARK_OK // #endif
)wgsl", {}, "MARK_OK", ""},
        {"repeated_else", R"wgsl(#ifdef A
MARK_A
#else
MARK_B
#else
MARK_C
#endif
)wgsl", {}, "MARK_B", ""},
        {"else_condition_after_else", R"wgsl(#ifdef A
MARK_A
#else
MARK_B
#else ifdef B
MARK_C
#endif
)wgsl", {{"B", ShaderSpecialization::define(true)}}, "MARK_B", ""},
        {"stray_else", R"wgsl(#else
MARK_BAD
)wgsl", {}, "", "else without condition"},
        {"stray_else_ifdef", R"wgsl(#else ifdef A
MARK_BAD
)wgsl", {}, "", "else without condition"},
        {"stray_else_if", R"wgsl(#else if N == 1
MARK_BAD
)wgsl", {{"N", ShaderSpecialization::define(1)}}, "", "else without condition"},
        {"stray_endif", R"wgsl(#endif
MARK_BAD
)wgsl", {}, "", "too many #endif"},
        {"missing_endif", R"wgsl(#ifdef A
MARK_BAD
)wgsl", {}, "", "not enough #endif"},
        {"nested_missing_endif", R"wgsl(#ifdef A
#ifdef A
MARK_BAD
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)}}, "", "not enough #endif"},
        {"extra_endif", R"wgsl(#ifdef A
#endif
#endif
)wgsl", {}, "", "too many #endif"},
        {"missing_eq", R"wgsl(#if MISSING == 1
MARK_BAD
#endif
)wgsl", {}, "", "unknown shader definition"},
        {"missing_ne", R"wgsl(#if MISSING != 1
MARK_BAD
#endif
)wgsl", {}, "", "unknown shader definition"},
        {"missing_inactive", R"wgsl(#ifdef OFF
#if MISSING == 1
MARK_BAD
#endif
#endif
)wgsl", {}, "", "unknown shader definition"},
        {"missing_previously_active", R"wgsl(#ifdef A
MARK_A
#else if MISSING == 1
MARK_BAD
#endif
)wgsl", {{"A", ShaderSpecialization::define(true)}}, "", "unknown shader definition"},
        {"invalid_inactive", R"wgsl(#ifdef OFF
#if N == junk
MARK_BAD
#endif
#endif
)wgsl", {{"N", ShaderSpecialization::define(1)}}, "", "invalid shader definition value"},
        {"bad_int", R"wgsl(#if N == 2147483648
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(1)}}, "", "invalid shader definition value"},
        {"bad_uint", R"wgsl(#if N == -1
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(1u)}}, "", "invalid shader definition value"},
        {"uint_overflow", R"wgsl(#if N == 4294967296
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(1u)}}, "", "invalid shader definition value"},
        {"bad_bool", R"wgsl(#if N == 1
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(true)}}, "", "invalid shader definition value"},
        {"bool_case", R"wgsl(#if N == True
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(true)}}, "", "invalid shader definition value"},
        {"partial_number", R"wgsl(#if N == 1junk
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(1)}}, "", "invalid shader definition value"},
        {"bad_operator", R"wgsl(#if N !! 1
MARK_BAD
#endif
)wgsl", {{"N", ShaderSpecialization::define(1)}}, "", "unknown shader definition operator"},
        {"min_int", R"wgsl(#if N <= -2147483648
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(static_cast<std::int32_t>(-2147483647 - 1))}}, "MARK_Y", ""},
        {"zero_uint", R"wgsl(#if N >= 0
MARK_Y
#else
MARK_N
#endif
)wgsl", {{"N", ShaderSpecialization::define(0u)}}, "MARK_Y", ""},
    };
    return values;
}
std::string markers(std::string_view source) {
    std::istringstream lines{std::string(source)};
    std::string line,result;
    while(std::getline(lines,line)) {
        std::istringstream words{line};std::string first;words>>first;
        if(first.starts_with("MARK_")) {if(!result.empty())result+=',';result+=first;}
    }
    return result;
}
class WgslConditionalContracts : public testing::TestWithParam<std::size_t> {};
TEST_P(WgslConditionalContracts, MatchesPinnedNativePreprocessor) {
    const auto& input=cases()[GetParam()];
    SCOPED_TRACE(input.name);
    ShaderComposer composer;
    const auto result=composer.compose(input.source,"conditions.wgsl",input.definitions);
    if(input.error.empty()) {
        ASSERT_TRUE(result);
        EXPECT_EQ(markers(*result),input.markers);
    } else {
        ASSERT_FALSE(result);
        ASSERT_TRUE(std::holds_alternative<ComposeError::ParseError>(result.error().data));
        const auto& error=std::get<ComposeError::ParseError>(result.error().data);
        EXPECT_EQ(error.module_name,"conditions.wgsl");
        EXPECT_NE(error.details.find(input.error),std::string::npos)<<error.details;
    }
}
INSTANTIATE_TEST_SUITE_P(NativeReference,WgslConditionalContracts,
    testing::Range(std::size_t{0},cases().size()),
    [](const testing::TestParamInfo<std::size_t>& info){return std::string(cases()[info.param].name);});

TEST(WgslConditionalImports, OnlySelectedModulesAreResolved) {
    for(unsigned mask=0;mask<4;++mask) {
        SCOPED_TRACE(mask);
        ShaderComposer composer;
        // Unselected imports intentionally do not exist.
        const auto name=(mask&1)?"first":(mask&2)?"second":"last";
        ASSERT_TRUE(composer.add_module(name,"MARK_SELECTED\n",{}));
        ShaderSpecializations::Parameters defs;
        if(mask&1)defs.emplace("FIRST", ShaderSpecialization::define());
        if(mask&2)defs.emplace("SECOND", ShaderSpecialization::define());
        const auto result=composer.compose(
            "#ifdef FIRST\n#import first\n#else ifdef SECOND\n#import second\n#else\n#import last\n#endif\n",
            "imports.wgsl",defs);
        ASSERT_TRUE(result);
        EXPECT_EQ(markers(*result),"MARK_SELECTED");
    }
}
TEST(WgslConditionalImports, ModuleDefaultsAndRootDefinitionsSelectBranches) {
    ShaderComposer composer;
    const ShaderSpecializations::Parameters defaults{{"N", ShaderSpecialization::define(2u)}};
    constexpr auto source="#if N==1\nMARK_ONE\n#else if N==2\nMARK_TWO\n#else\nMARK_OTHER\n#endif\n";
    ASSERT_TRUE(composer.add_module("choice",source,defaults));
    const auto defaults_result=composer.compose("#import choice\n","root.wgsl",{});
    ASSERT_TRUE(defaults_result);EXPECT_EQ(markers(*defaults_result),"MARK_TWO");
    // Explicit module defaults remain consistent; shader-cache conflict
    // validation is a separate contract from this conditional evaluator.
    const auto equal_result=composer.compose("#import choice\n","root.wgsl",defaults);
    ASSERT_TRUE(equal_result);EXPECT_EQ(markers(*equal_result),"MARK_TWO");
    ASSERT_TRUE(composer.add_module("root_choice",source,{}));
    const ShaderSpecializations::Parameters root_defs{{"N", ShaderSpecialization::define(1u)}};
    const auto root_result=composer.compose("#import root_choice\n","root.wgsl",root_defs);
    ASSERT_TRUE(root_result);EXPECT_EQ(markers(*root_result),"MARK_ONE");
}
TEST(WgslConditionalImports, ScopeErrorsRetainImportedContext) {
    ShaderComposer composer;
    ASSERT_TRUE(composer.add_module("bad","#ifdef MISSING\nMARK_BAD\n",{}));
    const auto result=composer.compose("#import bad\n","root.wgsl",{});
    ASSERT_FALSE(result);
    ASSERT_TRUE(std::holds_alternative<ComposeError::ParseError>(result.error().data));
    EXPECT_EQ(std::get<ComposeError::ParseError>(result.error().data).module_name,"bad");
}
TEST(WgslConditionalImports, QuotedSourceNamesPreserveCommentMarkers) {
    ShaderComposer composer;
    ASSERT_TRUE(composer.add_module("\"embedded://choice/module.wgsl\"","MARK_IMPORTED\n",{}));
    const auto result=composer.compose("# import \"embedded://choice/module.wgsl\" // trailing comment\n","root.wgsl",{});
    ASSERT_TRUE(result);
    EXPECT_EQ(markers(*result),"MARK_IMPORTED");
}
TEST(WgslConditionalImports, SuffixLiteralsAndVerbatimMacroSubstitution) {
    ShaderComposer composer;
    const ShaderSpecializations::Parameters uint_defs{{"COUNT", ShaderSpecialization::define(8u)}};
    const auto uint_ok = composer.compose(
        "#if COUNT == 8u\nconst N: u32 = #COUNT + #{COUNT}u;\n#else\nMARK_BAD\n#endif\n",
        "suffix.wgsl", uint_defs);
    ASSERT_TRUE(uint_ok) << "unexpected compose failure";
    EXPECT_EQ(markers(*uint_ok), "");
    EXPECT_NE(uint_ok->find("const N: u32 = 8u + 8uu;"), std::string::npos) << *uint_ok;

    const ShaderSpecializations::Parameters int_defs{{"BIAS", ShaderSpecialization::define(-2)}};
    const auto int_ok = composer.compose(
        "#if BIAS == -2i\nconst B: i32 = #{BIAS} + #BIAS;\n#endif\n",
        "suffix_int.wgsl", int_defs);
    ASSERT_TRUE(int_ok);
    EXPECT_NE(int_ok->find("const B: i32 = -2 + -2;"), std::string::npos) << *int_ok;

    const auto bad_suffix = composer.compose("#if COUNT == 8x\nMARK_BAD\n#endif\n", "bad_suffix.wgsl", uint_defs);
    EXPECT_FALSE(bad_suffix);
    const auto non_define = composer.add_module("bad_kind", "fn f() {}", {{"X", ShaderSpecialization::type("Foo")}});
    EXPECT_FALSE(non_define);

    const ShaderSpecializations::Parameters bad_k{{"N", ShaderSpecialization::type("Foo")}};
    EXPECT_FALSE(composer.compose("#if N == 1\nMARK_BAD\n#endif\n", "bad_kind.wgsl", bad_k));
    EXPECT_FALSE(composer.add_module("", "fn e() {}", {}));
    ASSERT_TRUE(composer.add_module("temp/mod", "fn t() {}", {}));
    EXPECT_TRUE(composer.contains_module("temp/mod"));
    composer.remove_module("temp/mod");
    EXPECT_FALSE(composer.contains_module("temp/mod"));
}
} // namespace
