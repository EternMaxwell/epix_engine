#include "entity_lifetime.hpp"

#include <epix/ecs.hpp>
#include <epix/extract.hpp>
#include <epix/render/retained_render_entity.hpp>
#include <epix/render/schedule.hpp>

namespace epix::render::detail {
namespace {
using namespace ecs;

using Unmarked = Without<RetainedRenderEntity, IsResource>;

void mark_extracted_peers(Commands commands, Query<Item<Entity, extract::SourceEntity>, Unmarked> peers) {
    for (auto [id, source] : peers.iter()) commands.entity(id).insert_if_new(RetainedRenderEntity{});
}

struct CleanupScratch {
    explicit CleanupScratch(World& world)
        : temporary(world.query_filtered<Entity, Unmarked>()),
          marker(world.components().get_id<RetainedRenderEntity>().value()),
          resource(world.components().get_id<IsResource>().value()) {}

    QueryState<Entity, Unmarked> temporary;
    TypeId marker;
    TypeId resource;
};

void despawn_temporary(World& world, CleanupScratch& scratch) {
    const auto& archetypes = world.archetypes();
    bool found;
    do {
        found = false;
        scratch.temporary.update_archetypes(world);
        const auto children = world.components().get_id<Children>();
        for (auto id : scratch.temporary.matched_archetype_ids()) {
            const auto& archetype = archetypes.get(id)->get();
            if (archetype.empty()) continue;
            found = true;
            const bool has_children = children && archetype.contains(*children);
            // Re-read the rows after each edit; hooks can move or delete entities and grow the archetype list.
            for (auto rows = archetype.entities(); !rows.empty(); rows = archetypes.get(id)->get().entities()) {
                auto row = world.entity_mut(rows.back().entity);
                // Detach before despawning so retained children and resource rows can survive.
                if (has_children) {
                    row.remove<Children>();
                    if (row.location() == EntityLocation::invalid()) continue;
                    const auto& current = row.archetype();
                    if (current.contains(scratch.marker) || current.contains(scratch.resource)) continue;
                }
                row.despawn();
            }
        }
        // Hooks can move entities into an already visited or newly created archetype.
    } while (found);
}
}  // namespace

void RenderEntityLifetimePlugin::attach(app::App& main) const {
    auto& target = main.sub_app_mut(Render);
    target.add_systems(Render, into(mark_extracted_peers).in_set(RenderSystems::Begin))
        .add_systems(Render, into([](World& world, Local<CleanupScratch> scratch) {
                         despawn_temporary(world, *scratch);
                     }).after(RenderSystems::Cleanup));
}
}  // namespace epix::render::detail
