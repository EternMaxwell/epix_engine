#include <gtest/gtest.h>

#include <epix/render.hpp>

namespace {
namespace graph = epix::render::graph;
struct LifetimeLabel {};

struct OwnedNode : graph::Node {
    int* dropped;
    explicit OwnedNode(int& count) : dropped(&count) {}
    ~OwnedNode() override { ++*dropped; }
    std::expected<void, graph::NodeRunError> run(graph::GraphContext&,
                                                 graph::RenderContext&,
                                                 const epix::ecs::World&) override {
        return {};
    }
};

TEST(GraphNodeLifetime, GraphDestructionDropsTheConcreteNode) {
    int dropped = 0;
    {
        graph::RenderGraph graph;
        graph.add_node<OwnedNode>(LifetimeLabel{}, dropped);
        EXPECT_EQ(dropped, 0);
    }
    EXPECT_EQ(dropped, 1);
}

TEST(GraphNodeLifetime, RemovingANodeDropsItsConcreteStateImmediately) {
    int dropped = 0;
    graph::RenderGraph graph;
    graph.add_node<OwnedNode>(LifetimeLabel{}, dropped);
    ASSERT_TRUE(graph.remove_node(LifetimeLabel{}));
    EXPECT_EQ(dropped, 1);
}

TEST(GraphNodeLifetime, ReplacingANodeDropsTheOldConcreteStateExactlyOnce) {
    int old_dropped = 0;
    int new_dropped = 0;
    {
        graph::RenderGraph graph;
        graph.add_node<OwnedNode>(LifetimeLabel{}, old_dropped);
        graph.add_node<OwnedNode>(LifetimeLabel{}, new_dropped);
        EXPECT_EQ(old_dropped, 1);
        EXPECT_EQ(new_dropped, 0);
    }
    EXPECT_EQ(old_dropped, 1);
    EXPECT_EQ(new_dropped, 1);
}
}  // namespace
