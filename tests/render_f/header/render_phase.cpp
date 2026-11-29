#include <gtest/gtest.h>

#include <concepts>
#include <epix/render.hpp>
#include <future>
#include <latch>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace {
using namespace epix;
using namespace epix::ecs;
using namespace epix::render;
using namespace epix::render::phase;

struct Color {};
struct Depth {};
enum class DrawerLabel { First, Second, Missing };

static_assert(std::same_as<decltype(std::declval<const DrawFunctions&>().get(DrawId{})),
                           std::optional<DrawRef>>);

template <typename T>
concept CanPrepare = requires(T& draw, World& world) { draw.prepare(world); };

static_assert(!CanPrepare<DrawRef>);
static_assert(!CanPrepare<DrawFunctions>);

struct ProbeDraw final : DrawFunction {
    enum class Outcome { Draw, Skip, Fail };
    ProbeDraw(std::vector<int>& calls, int key, Outcome outcome = Outcome::Draw)
        : calls(calls), key(key), outcome(outcome) {}

    std::expected<void, DrawError> draw(const DrawCall&) const override {
        calls.push_back(key);
        if (outcome == Outcome::Skip) return std::unexpected(DrawError{DrawError::Skip{}});
        if (outcome == Outcome::Fail) {
            return std::unexpected(
                DrawError{DrawError::Custom{std::make_error_code(std::errc::invalid_argument), "probe failure"}});
        }
        return {};
    }

    std::vector<int>& calls;
    int key;
    Outcome outcome;
};

TEST(RenderPhase, clears_each_installed_phase_at_frame_start) {
    auto target = app::App::create();
    target.configure_sets(Render, sets(RenderSystems::Begin));
    target.add_plugins(RenderPhasePlugin<Color>{}, RenderPhasePlugin<Depth>{});

    auto& world     = target.world_mut();
    const auto view = world.spawn(RenderPhase<Color>{{PhaseItem{}}}, RenderPhase<Depth>{{PhaseItem{}}}).id();
    ASSERT_TRUE(target.run_schedule(Render));

    const auto entity = world.entity(view);
    const auto color  = entity.get<RenderPhase<Color>>();
    const auto depth  = entity.get<RenderPhase<Depth>>();
    ASSERT_TRUE(color);
    ASSERT_TRUE(depth);
    EXPECT_TRUE(color->get().items.empty());
    EXPECT_TRUE(depth->get().items.empty());
}

TEST(RenderPhase, labels_remap_without_invalidating_draw_ids_shared_across_phases) {
    World world;
    world.init_resource<DrawFunctions>();
    const auto& draws = std::as_const(world).resource<DrawFunctions>();
    std::vector<int> calls;
    const auto original = draws.add_with(DrawerLabel::First, ProbeDraw{calls, 1});
    const auto other    = draws.add_with<ProbeDraw>(DrawerLabel::Second, calls, 2);
    const auto replaced = draws.add_with<ProbeDraw>(DrawerLabel::First, ProbeDraw{calls, 3});
    const auto by_type  = draws.add<ProbeDraw>(calls, 4);
    EXPECT_EQ(draws.get_id(DrawerLabel::First), replaced);
    EXPECT_EQ(draws.get_id(DrawerLabel::Second), other);
    EXPECT_EQ(draws.get_id(Label::from_type<ProbeDraw>()), by_type);
    EXPECT_FALSE(draws.get_id(DrawerLabel::Missing));

    const auto view = world.spawn().id();
    const wgpu::RenderPassEncoder pass;
    RenderPhase<Color> color{{{replaced, view}, {other, view}, {original, view}, {by_type, view}}};
    ASSERT_TRUE(color.render(pass, world, view));
    const RenderPhase<Depth> depth_phase{{{original, view}}};
    ASSERT_TRUE(depth_phase.render(pass, world, view));
    EXPECT_EQ(calls, (std::vector{3, 2, 1, 4, 1}));

    const auto& read = std::as_const(draws);
    EXPECT_FALSE(read.get(DrawId{}));
    EXPECT_FALSE(read.get(DrawerLabel::Missing));
    const auto original_draw = read.get(original);
    const auto labeled_draw  = read.get(DrawerLabel::First);
    const auto typed_draw    = read.get<ProbeDraw>();
    ASSERT_TRUE(original_draw);
    ASSERT_TRUE(labeled_draw);
    ASSERT_TRUE(typed_draw);
    const DrawCall call{world, view, view, pass};
    calls.clear();
    ASSERT_TRUE(original_draw->draw(call));
    ASSERT_TRUE(labeled_draw->draw(call));
    ASSERT_TRUE(typed_draw->draw(call));
    EXPECT_EQ(calls, (std::vector{1, 3, 4}));
}

TEST(RenderPhase, constructs_immovable_drawers_from_forwarded_arguments) {
    struct ImmovableDraw final : DrawFunction {
        ImmovableDraw() = default;
        ImmovableDraw(std::unique_ptr<int> value, int& output) {
            output = *value;
        }
        ImmovableDraw(const ImmovableDraw&) = delete;
        ImmovableDraw(ImmovableDraw&&) = delete;

        std::expected<void, DrawError> draw(const DrawCall&) const override { return {}; }
    };

    const DrawFunctions draws;
    int output = 0;
    const auto labeled = draws.add_with<ImmovableDraw>(DrawerLabel::Second, std::make_unique<int>(42), output);
    EXPECT_FALSE(draws.get<ImmovableDraw>());
    const auto default_draw = draws.add<ImmovableDraw>();
    EXPECT_EQ(output, 42);
    EXPECT_EQ(draws.get_id(Label::from_type<ImmovableDraw>()), default_draw);
    EXPECT_EQ(draws.get_id(DrawerLabel::Second), labeled);
}

TEST(RenderPhase, range_preserves_order_and_distinguishes_skip_from_failure) {
    World world;
    const auto view = world.spawn().id();
    const wgpu::RenderPassEncoder pass;
    std::vector<int> calls;
    RenderPhase<Color> phase;
    EXPECT_TRUE(phase.render(pass, world, view));
    phase.items.push_back({{}, view});
    const auto missing = phase.render(pass, world, view);
    ASSERT_FALSE(missing);
    EXPECT_TRUE(std::holds_alternative<DrawError::MissingRegistry>(missing.error().data));

    world.init_resource<DrawFunctions>();
    auto& draws              = world.resource_mut<DrawFunctions>();
    const auto skip          = draws.add(ProbeDraw{calls, 1, ProbeDraw::Outcome::Skip});
    const auto draw          = draws.add(ProbeDraw{calls, 2});
    const auto fail          = draws.add(ProbeDraw{calls, 3, ProbeDraw::Outcome::Fail});
    phase.items              = {{{}, view}, {skip, view}, {draw, view}, {fail, view}, {draw, view}};
    const auto invalid_range = phase.render_range(pass, world, view, 1, 6);
    ASSERT_FALSE(invalid_range);
    EXPECT_TRUE(std::holds_alternative<DrawError::InvalidRange>(invalid_range.error().data));
    const auto inverted_range = phase.render_range(pass, world, view, 4, 3);
    ASSERT_FALSE(inverted_range);
    EXPECT_TRUE(std::holds_alternative<DrawError::InvalidRange>(inverted_range.error().data));
    const auto invalid_draw = phase.render(pass, world, view);
    ASSERT_FALSE(invalid_draw);
    const auto* bad_id = std::get_if<DrawError::InvalidDrawId>(&invalid_draw.error().data);
    ASSERT_NE(bad_id, nullptr);
    EXPECT_EQ(bad_id->entity, view);
    EXPECT_TRUE(calls.empty());

    ASSERT_TRUE(phase.render_range(pass, world, view, 1, 3));
    EXPECT_EQ(calls, (std::vector{1, 2}));
    calls.clear();
    const auto failed = phase.render_range(pass, world, view, 2, 5);
    ASSERT_FALSE(failed);
    EXPECT_EQ(epix::render::phase::to_string(failed.error()), "probe failure");
    EXPECT_EQ(calls, (std::vector{2, 3}));
}

struct PreparedValue {
    int value;
};
TEST(RenderPhase, workers_can_register_and_invoke_drawers_through_shared_access) {
    struct CheckView final : DrawFunction {
        std::expected<void, DrawError> draw(const DrawCall& call) const override {
            const auto view   = call.world.entity(call.view).get<PreparedValue>();
            const auto source = call.world.entity(call.entity).get<PreparedValue>();
            if (!view || !source || view->get().value != source->get().value) {
                return std::unexpected(DrawError{DrawError::Skip{}});
            }
            return {};
        }
    };

    World world;
    world.init_resource<DrawFunctions>();
    const auto& registry = std::as_const(world).resource<DrawFunctions>();
    const auto id = registry.add<CheckView>();
    const auto left = world.spawn(PreparedValue{1}).id();
    const auto right = world.spawn(PreparedValue{2}).id();
    const auto left_source = world.spawn(PreparedValue{1}).id();
    const auto right_source = world.spawn(PreparedValue{2}).id();

    std::latch started(2);
    auto record = [&](DrawerLabel label, Entity view, Entity source) {
        const wgpu::RenderPassEncoder pass;  // The probe does not call GPU APIs.
        const DrawCall call{world, view, source, pass};
        const auto shared = registry.get(id);
        started.arrive_and_wait();
        if (!shared) return false;
        for (int i = 0; i < 128; ++i) {
            const auto added = registry.add_with<CheckView>(label);
            const auto draw = registry.get(label);
            if (!draw || registry.get_id(label) != added || !draw->draw(call) || !shared->draw(call)) return false;
        }
        return true;
    };
    auto first  = std::async(std::launch::async, record, DrawerLabel::First, left, left_source);
    auto second = std::async(std::launch::async, record, DrawerLabel::Second, right, right_source);
    EXPECT_TRUE(first.get());
    EXPECT_TRUE(second.get());
}

}  // namespace
