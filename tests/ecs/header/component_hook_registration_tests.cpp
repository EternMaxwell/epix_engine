#include <gtest/gtest.h>

#include <epix/ecs/component/hooks.hpp>

#include <array>
#include <string>

namespace {
using namespace epix::ecs;

// Keep the callback bodies distinct even when the linker folds identical code.
volatile unsigned hook_marker = 0;
void first_hook(World&, HookContext) { hook_marker = 1; }
void second_hook(World&, HookContext) { hook_marker = 2; }

struct ComponentWithHooks {
    static void on_add(World&, HookContext) {}
    static void on_insert(World&, HookContext) {}
    static void on_replace(World&, HookContext) {}
    static void on_remove(World&, HookContext) {}
    static void on_despawn(World&, HookContext) {}
};

struct HookSlot {
    const char* name;
    ComponentHooks::HookFunc ComponentHooks::*value;
    bool (ComponentHooks::*register_hook)(ComponentHooks::HookFunc) noexcept;
};

constexpr std::array slots{
    HookSlot{"Add", &ComponentHooks::on_add, &ComponentHooks::try_on_add},
    HookSlot{"Insert", &ComponentHooks::on_insert, &ComponentHooks::try_on_insert},
    HookSlot{"Replace", &ComponentHooks::on_replace, &ComponentHooks::try_on_replace},
    HookSlot{"Remove", &ComponentHooks::on_remove, &ComponentHooks::try_on_remove},
    HookSlot{"Despawn", &ComponentHooks::on_despawn, &ComponentHooks::try_on_despawn},
};

class ComponentHookRegistration : public testing::TestWithParam<HookSlot> {};

TEST_P(ComponentHookRegistration, AcceptsAnEmptySlotWithoutChangingOtherSlots) {
    ComponentHooks hooks;
    const auto slot = GetParam();
    ASSERT_TRUE((hooks.*slot.register_hook)(first_hook));
    EXPECT_EQ(hooks.*slot.value, first_hook);
    for (const auto other : slots) {
        if (other.value != slot.value) EXPECT_EQ(hooks.*other.value, nullptr);
    }
}

TEST_P(ComponentHookRegistration, RejectsAnotherHookWithoutReplacingTheOriginal) {
    ComponentHooks hooks;
    const auto slot = GetParam();
    hooks.*slot.value = first_hook;
    EXPECT_FALSE((hooks.*slot.register_hook)(second_hook));
    EXPECT_EQ(hooks.*slot.value, first_hook);
}

TEST_P(ComponentHookRegistration, RejectsDuplicateRegistrationOfTheSameHook) {
    ComponentHooks hooks;
    const auto slot = GetParam();
    hooks.*slot.value = first_hook;
    EXPECT_FALSE((hooks.*slot.register_hook)(first_hook));
    EXPECT_EQ(hooks.*slot.value, first_hook);
}

TEST_P(ComponentHookRegistration, PreservesHooksProvidedByTheComponent) {
    ComponentHooks hooks;
    hooks.update_from_component<ComponentWithHooks>();
    const auto slot = GetParam();
    const auto original = hooks.*slot.value;
    ASSERT_NE(original, nullptr);
    EXPECT_FALSE((hooks.*slot.register_hook)(second_hook));
    EXPECT_EQ(hooks.*slot.value, original);
}

INSTANTIATE_TEST_SUITE_P(Lifecycle, ComponentHookRegistration, testing::ValuesIn(slots),
                        [](const testing::TestParamInfo<HookSlot>& info) { return std::string(info.param.name); });

TEST(ComponentHookRegistrationSlots, RegisteringAllPhasesKeepsTheirCallbacksIndependent) {
    ComponentHooks hooks;
    for (const auto slot : slots) {
        SCOPED_TRACE(slot.name);
        EXPECT_TRUE((hooks.*slot.register_hook)(first_hook));
    }
    for (const auto slot : slots) {
        SCOPED_TRACE(slot.name);
        EXPECT_FALSE((hooks.*slot.register_hook)(second_hook));
        EXPECT_EQ(hooks.*slot.value, first_hook);
    }
}
}  // namespace
