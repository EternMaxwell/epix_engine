#include <epix/render/schedule.hpp>

namespace epix::render {
ecs::Schedule RenderT::render_schedule() {
    auto schedule = ecs::Schedule(Render);
    schedule.configure_sets(ecs::sets(RenderSystems::ApplyExtractCommands, RenderSystems::Begin,
                                      RenderSystems::PrepareAssets, RenderSystems::Create, RenderSystems::Gather,
                                      RenderSystems::CaptureRetained, RenderSystems::Bake, RenderSystems::Edit,
                                      RenderSystems::Declare, RenderSystems::Allocate, RenderSystems::Prepare,
                                      RenderSystems::Encode, RenderSystems::Cleanup, RenderSystems::PostCleanup)
                                .chain());
    schedule.configure_sets(ecs::sets(DeclareSystems::InstallPipelines, DeclareSystems::KnownBindings,
                                      DeclareSystems::RefreshDrawers, DeclareSystems::VisitGraph)
                                .chain()
                                .in_set(RenderSystems::Declare));
    return schedule;
}
}  // namespace epix::render
