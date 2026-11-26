#include <algorithm>
#include <epix/render/views.hpp>
#include <iterator>
#include <type_traits>

namespace epix::render {
namespace {
void normalize(std::vector<ecs::Entity>& ids) {
    std::ranges::sort(ids);
    auto duplicates = std::ranges::unique(ids);
    ids.erase(duplicates.begin(), duplicates.end());
}
}  // namespace

InViews::InViews(std::vector<ecs::Entity> views) : ids_(std::move(views)) { normalize(ids_); }
bool InViews::contains(ecs::Entity view) const { return std::ranges::binary_search(ids_, view); }
ViewEntities::ViewEntities(std::vector<ecs::Entity> entities) : ids_(std::move(entities)) { normalize(ids_); }
bool ViewEntities::contains(ecs::Entity entity) const { return std::ranges::binary_search(ids_, entity); }

struct detail::RelationHooks {
    template <typename Side>
    using Other = std::conditional_t<std::same_as<Side, InViews>, ViewEntities, InViews>;

    template <typename Side>
    static void add(ecs::Mut<Side> side, ecs::Entity id) {
        const auto& ids = side.get().ids_;
        auto pos        = std::ranges::lower_bound(ids, id);
        if (pos == ids.end() || *pos != id) side.get_mut().ids_.insert(pos, id);
    }

    template <typename Side>
    static void reconcile(ecs::World& world, ecs::Entity owner, const std::vector<ecs::Entity>& previous) {
        std::vector<ecs::Entity> wanted;
        if (auto endpoint = world.get_entity_mut(owner)) {
            if (auto side = endpoint->template get_mut<Side>()) {
                wanted = side->get().ids_;
                std::erase_if(wanted, [&](ecs::Entity id) { return !world.get_entity(id); });
                if (wanted != side->get().ids_) side->get_mut().ids_ = wanted;
            }
        }
        // No borrowed component reference survives any structural insertion.
        for (auto id : previous) {
            if (std::ranges::binary_search(wanted, id)) continue;
            auto endpoint = world.get_entity_mut(id);
            if (!endpoint) continue;
            if (auto backlink = endpoint->template get_mut<Other<Side>>()) {
                const auto& ids = backlink->get().ids_;
                const auto pos  = std::ranges::lower_bound(ids, owner);
                if (pos != ids.end() && *pos == owner) backlink->get_mut().ids_.erase(pos);
            }
        }
        for (auto id : wanted) {
            auto endpoint = world.get_entity_mut(id);
            if (!endpoint) continue;
            if (auto backlink = endpoint->template get_mut<Other<Side>>()) {
                add(*backlink, owner);
            } else {
                // Structural inserts may run observers. Queue each missing side
                // separately so an interrupted insert cannot discard the tail.
                world.command_queue().push([owner, id](ecs::World& world) {
                    auto row = world.get_entity(owner);
                    if (!row) return;
                    auto side = row->template get<Side>();
                    if (!side || !side->get().contains(id)) return;
                    auto peer = world.get_entity_mut(id);
                    if (!peer) return;
                    if (auto link = peer->template get_mut<Other<Side>>()) {
                        add(*link, owner);
                    } else {
                        peer->insert(Other<Side>{{owner}});
                    }
                });
            }
        }
    }

    template <typename Side>
    static void schedule(ecs::World& world, ecs::HookContext ctx, bool replacing) {
        std::vector<ecs::Entity> previous;
        if (replacing) {
            if (auto side = world.entity(ctx.entity).template get<Side>()) previous = side->get().ids_;
        }
        // Hooks may run while an archetype is being changed. Do not mutate
        // structure or flush from inside the hook itself.
        world.command_queue().push([owner = ctx.entity, previous = std::move(previous)](ecs::World& world) {
            reconcile<Side>(world, owner, previous);
        });
    }
};

void InViews::on_replace(ecs::World& world, ecs::HookContext ctx) {
    detail::RelationHooks::schedule<InViews>(world, ctx, true);
}
void InViews::on_insert(ecs::World& world, ecs::HookContext ctx) {
    detail::RelationHooks::schedule<InViews>(world, ctx, false);
}
void ViewEntities::on_replace(ecs::World& world, ecs::HookContext ctx) {
    detail::RelationHooks::schedule<ViewEntities>(world, ctx, true);
}
void ViewEntities::on_insert(ecs::World& world, ecs::HookContext ctx) {
    detail::RelationHooks::schedule<ViewEntities>(world, ctx, false);
}
}  // namespace epix::render
