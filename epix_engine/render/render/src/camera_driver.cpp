#include <spdlog/spdlog.h>

#include <epix/render/frame_graph.hpp>
#include <stdexcept>

#include "camera_systems.hpp"

namespace epix::render::detail {
namespace {
using namespace ecs;
using camera::CameraNode;
using camera::ExtractedCamera;
using camera::SortedCameras;

class CameraDriver final : public graph::Node {
    std::optional<QueryState<const ExtractedCamera&>> cameras_;

   public:
    void prepare(World& world) override {
        if (!cameras_)
            cameras_.emplace(world.query<const ExtractedCamera&>());
        else
            cameras_->update_archetypes(world);
    }

    STDEXEC::task<std::expected<void, graph::RunError>> run(graph::GraphContext& ctx,
                                                            graph::RenderContext&,
                                                            const World& world,
                                                            std::optional<Entity>) const override {
        const auto& root = world.resource<graph::FrameGraph>();
        for (const auto entity : world.resource<SortedCameras>().cameras) {
            const auto camera = cameras_->get_manual(world, entity);
            if (!camera || !camera->get().render_graph) continue;
            const auto label = *camera->get().render_graph;
            // The entry point must be local. A slot dependency may still resolve in an ancestor.
            const auto child = root.get_sub_graph(label);
            if (!child) {
                spdlog::warn("[render.camera] Camera {} has no subgraph {}.", entity.index, label.to_string());
                continue;
            }
            if (!child->get().contains_node(CameraNode::Output)) {
                spdlog::warn("[render.camera] Camera {} subgraph {} has no Output node.", entity.index,
                             label.to_string());
                continue;
            }
            if (auto result = co_await ctx.subgraph(label, entity).run_node(CameraNode::Output); !result)
                co_return std::unexpected(std::move(result.error()));
        }
        co_return std::expected<void, graph::RunError>{};
    }
};

}  // namespace

void install_camera_driver(app::App& target) {
    auto& graph = target.world_mut().resource_mut<graph::FrameGraph>();
    if (auto result = graph.add_node<CameraDriver>(CameraNode::Driver); !result)
        throw std::logic_error(graph::to_string(result.error()));
}
}  // namespace epix::render::detail
