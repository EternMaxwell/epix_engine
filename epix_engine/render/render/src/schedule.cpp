#include <epix/render/schedule.hpp>

namespace epix::render {
ecs::Schedule RenderT::render_schedule() {
    auto schedule = ecs::Schedule(Render);
    schedule.configure_sets(ecs::sets(RenderSystems::Begin, RenderSystems::PrepareAssets, RenderSystems::Create,
                                      RenderSystems::Gather, RenderSystems::Queue, RenderSystems::Prepare,
                                      RenderSystems::Encode, RenderSystems::Cleanup)
                                .chain());
    return schedule;
}
}  // namespace epix::render
