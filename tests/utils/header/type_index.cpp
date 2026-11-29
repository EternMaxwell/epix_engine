#include <gtest/gtest.h>

#include <epix/meta.hpp>
#include <unordered_set>

namespace {
using namespace epix::meta;

template <int N>
auto make_callable(int& value) {
    return [&value] { value += N; };
}

TEST(TypeIndex, distinguishes_callables_with_the_same_signature) {
    int first = 0;
    int second = 0;
    using First = decltype(make_callable<1>(first));
    using Second = decltype(make_callable<2>(first));
    using AnotherFirst = decltype(make_callable<1>(second));
    static_assert(!std::same_as<First, Second>);
    static_assert(std::same_as<First, AnotherFirst>);

    const type_index first_index{type_id<First>{}};
    const type_index second_index{type_id<Second>{}};
    const type_index another_first_index{type_id<AnotherFirst>{}};
    EXPECT_NE(first_index, second_index);
    EXPECT_NE(first_index.type_info(), second_index.type_info());
    EXPECT_EQ(first_index, another_first_index);
    EXPECT_EQ(first_index.hash_code(), another_first_index.hash_code());
    EXPECT_EQ((std::unordered_set{first_index, second_index, another_first_index}).size(), 2);
}

TEST(TypeIndex, preserves_qualification_for_incomplete_types) {
    struct Incomplete;
    const type_index plain{type_id<Incomplete>{}};
    const type_index qualified{type_id<const Incomplete>{}};
    const type_index reference{type_id<Incomplete&>{}};
    EXPECT_EQ((std::unordered_set{plain, qualified, reference}).size(), 3);
    EXPECT_EQ(plain.type_info().size, 0);
}
}  // namespace
