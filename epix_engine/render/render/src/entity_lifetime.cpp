#include "entity_lifetime.hpp"

#include <cstdint>
#include <epix/ecs.hpp>
#include <epix/extract.hpp>
#include <epix/render/retained_render_entity.hpp>
#include <epix/render/schedule.hpp>
#include <vector>

namespace epix::render::detail {
namespace {
using namespace ecs;

struct RetainedFrame {
    std::uint64_t number = 0;
};

struct RetainedLayout {
    std::uint64_t frame = 0;
    ArchetypeId archetype{0};
};

using Unmarked = Without<RetainedRenderEntity, IsResource>;
using Marked   = Filter<With<RetainedRenderEntity>, Without<IsResource>>;

void mark_extracted_peers(Commands commands, Query<Item<Entity, extract::SourceEntity>, Unmarked> peers) {
    for (auto [id, source] : peers.iter()) commands.entity(id).insert_if_new(RetainedRenderEntity{});
}

void capture_retained(ResMut<RetainedFrame> frame, Query<Item<const Archetype&, Mut<RetainedLayout>>, Marked> rows) {
    const auto number = ++frame->number;
    for (auto [archetype, layout] : rows.iter()) layout.bypass_change_detection() = {number, archetype.id()};
}

using RetainedRows = Item<Entity, const Archetype&, const RetainedLayout&>;

struct CleanupScratch {
    explicit CleanupScratch(World& world)
        : temporary(world.query_filtered<Entity, Unmarked>()),
          retained(world.query_filtered<RetainedRows, Marked>()),
          marker(world.components().get_id<RetainedRenderEntity>().value()),
          layout(world.components().get_id<RetainedLayout>().value()),
          resource(world.components().get_id<IsResource>().value()) {}

    QueryState<Entity, Unmarked> temporary;
    QueryState<RetainedRows, Marked> retained;
    TypeId marker;
    TypeId layout;
    TypeId resource;
    std::vector<Entity> entities;
    std::vector<TypeId> extra_types;
};

void despawn_temporary(World& world, CleanupScratch& scratch) {
    bool found;
    do {
        found = false;
        scratch.temporary.update_archetypes(world);
        for (auto id : scratch.temporary.matched_archetype_ids()) {
            for (;;) {
                // Read a fresh row after each structural edit; hooks can move or delete other rows.
                const auto rows = world.archetypes().get(id)->get().entities();
                if (rows.empty()) break;
                found = true;
                auto row = world.entity_mut(rows.back().entity);
                // Detach before despawning so retained children and resource rows can survive.
                if (row.contains<Children>()) {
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

void clean_render_rows(World& world, Local<CleanupScratch> scratch) {
    const auto frame = world.resource<RetainedFrame>().number;
    despawn_temporary(world, *scratch);

    scratch->entities.clear();
    for (auto [id, archetype, layout] : scratch->retained.iter(world))
        if (layout.frame != frame || layout.archetype != archetype.id()) scratch->entities.push_back(id);

    bool removed_types = false;
    for (auto id : scratch->entities) {
        auto row = world.get_entity_mut(id);
        if (!row) continue;
        const auto& current = row->archetype();
        if (!current.contains(scratch->marker) || current.contains(scratch->resource)) continue;
        const auto& layout = row->get<RetainedLayout>()->get();
        const auto* captured = layout.frame == frame ? &world.archetypes().get(layout.archetype)->get() : nullptr;
        if (captured == &current) continue;

        auto& extra = scratch->extra_types;
        extra.clear();
        for (auto type : current.components()) {
            // A first mark after capture only retains the marker and its required layout.
            const bool keep = captured ? captured->contains(type) : type == scratch->marker || type == scratch->layout;
            if (!keep) extra.push_back(type);
        }
        if (extra.empty()) continue;
        if (extra.size() == 1)
            row->remove_by_id(extra.front());
        else
            row->remove_by_ids(extra);
        removed_types = true;
    }

    // Trimming components can also withdraw another row's marker.
    if (removed_types) despawn_temporary(world, *scratch);
}
}  // namespace

void install_entity_lifetime(app::App& target) {
    auto& world = target.world_mut();
    world.register_required_components<RetainedRenderEntity, RetainedLayout>();
    world.init_resource<RetainedFrame>();

    target.add_systems(Render, into(mark_extracted_peers).in_set(RenderSystems::Begin))
        .add_systems(Render, into(capture_retained).after(RenderSystems::Gather).before(RenderSystems::Queue))
        .add_systems(Render, into(clean_render_rows).after(RenderSystems::Cleanup));
}
}  // namespace epix::render::detail
