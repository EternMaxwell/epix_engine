#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <cstddef>
#include <epix/common.hpp>
#include <epix/utils.hpp>
#include <format>
#include <ranges>
#include <string>
#include <utility>
#include <vector>
#endif

#include <epix/ecs/core/type_id.hpp>

namespace epix::ecs {
/** @brief Tracks which component/resource accesses conflict between systems. */
EPIX_EXPORT struct AccessConflicts {
    /** @brief Whether all accesses conflict. */
    bool all = false;
    /** @brief Bit set of conflicting type ids. */
    utils::bit_vector ids;

    /** @brief Merge another AccessConflicts into this one. */
    void add(const AccessConflicts& other) {
        all = all || other.all;
        ids.union_with(other.ids);
    }
    /** @brief Check whether there are no conflicts. */
    bool empty() const noexcept { return !all && ids.is_clear(); }
    /** @brief Get a human-readable string of the conflict set. */
    std::string to_string() const {
        if (all) return "[<all>]";
        return std::format("{}", ids.iter_ones());
    }
};
/** @brief Tracks read and write access to components and resources for conflict detection. */
EPIX_EXPORT struct EPIX_API Access {
   public:
    Access() = default;

    /** @brief Record a component read access. */
    void add_component_read(TypeId type_id) {
        if (!component_read_writes_inverted) {
            component_read_writes.set(type_id.get());
        } else {
            component_read_writes.reset(type_id.get());
        }
    }
    /** @brief Record a component write access (implicitly also a read). */
    void add_component_write(TypeId type_id) {
        if (!component_writes_inverted) {
            component_writes.set(type_id.get());
        } else {
            component_writes.reset(type_id.get());
        }
        // writes are also reads
        add_component_read(type_id);
    }
    /** @brief Record a resource read access. */
    void add_resource_read(TypeId type_id) { resource_read_writes.set(type_id.get()); }
    /** @brief Record a resource write access (implicitly also a read). */
    void add_resource_write(TypeId type_id) {
        resource_writes.set(type_id.get());
        // writes are also reads
        add_resource_read(type_id);
    }

    /** @brief Remove a component write access. */
    void remove_component_write(TypeId type_id) {
        if (!component_writes_inverted) {
            component_writes.reset(type_id.get());
        } else {
            component_writes.set(type_id.get());
        }
    }
    /** @brief Remove a component read access (also removes write). */
    void remove_component_read(TypeId type_id) {
        if (!component_read_writes_inverted) {
            component_read_writes.reset(type_id.get());
        } else {
            component_read_writes.set(type_id.get());
        }
        remove_component_write(type_id);
    }
    /** @brief Mark a component as used only for archetype filtering (not data access). */
    void add_archetypal(TypeId type_id) { archetypal.set(type_id.get()); }

    /** @brief Check if a specific component has read access. */
    bool has_component_read(TypeId type_id) const noexcept {
        return component_read_writes_inverted ^ component_read_writes.contains(type_id.get());
    }
    /** @brief Check if any component has read access. */
    bool has_any_component_read() const noexcept {
        return component_read_writes_inverted || !component_read_writes.is_clear();
    }
    /** @brief Check if a specific component has write access. */
    bool has_component_write(TypeId type_id) const noexcept {
        return component_writes_inverted ^ component_writes.contains(type_id.get());
    }
    /** @brief Check if any component has write access. */
    bool has_any_component_write() const noexcept { return component_writes_inverted || !component_writes.is_clear(); }
    /** @brief Check if a specific resource has read access. */
    bool has_resource_read(TypeId type_id) const noexcept {
        return reads_all_resources || resource_read_writes.contains(type_id.get());
    }
    /** @brief Check if any resource has read access. */
    bool has_any_resource_read() const noexcept { return reads_all_resources || !resource_read_writes.is_clear(); }
    /** @brief Check if a specific resource has write access. */
    bool has_resource_write(TypeId type_id) const noexcept {
        return writes_all_resources || resource_writes.contains(type_id.get());
    }
    /** @brief Check if any resource has write access. */
    bool has_any_resource_write() const noexcept { return writes_all_resources || !resource_writes.is_clear(); }

    /** @brief Check if any read access (component, resource, or entity/archetype storage) is recorded. */
    bool has_any_read() const noexcept {
        return has_any_component_read() || has_any_resource_read() || reads_entities;
    }
    /** @brief Check if any write access (component, resource, or entity/archetype storage) is recorded. */
    bool has_any_write() const noexcept {
        return has_any_component_write() || has_any_resource_write() || writes_entities;
    }

    /** @brief Record read access to entity/archetype storage. */
    void read_entities() noexcept { reads_entities = true; }
    /** @brief Record write access to entity/archetype storage (implicitly also a read). */
    void write_entities() noexcept {
        writes_entities = true;
        reads_entities  = true;
    }
    /** @brief Check if entity/archetype storage is read-accessed. */
    bool has_entities_read() const noexcept { return reads_entities; }
    /** @brief Check if entity/archetype storage is write-accessed. */
    bool has_entities_write() const noexcept { return writes_entities; }
    /** @brief Check if entity/archetype storage accesses are compatible with another Access. */
    bool is_entities_compatible(const Access& other) const noexcept;

    /** @brief Check if a component is used for archetype filtering. */
    bool has_archetypal(TypeId type_id) const noexcept { return archetypal.contains(type_id.get()); }

    /** @brief Mark all components as read-accessed. */
    void read_all_components() noexcept {
        component_read_writes_inverted = true;
        component_read_writes.clear();
    }
    /** @brief Mark all components as write-accessed. */
    void write_all_components() noexcept {
        component_writes_inverted = true;
        component_writes.clear();
        read_all_components();
    }
    /** @brief Mark all resources as read-accessed. */
    void read_all_resources() noexcept { reads_all_resources = true; }
    /** @brief Mark all resources as write-accessed. */
    void write_all_resources() noexcept {
        writes_all_resources = true;
        read_all_resources();
    }

    /** @brief Mark all components, resources, and entities as read-accessed. */
    void read_all() noexcept {
        read_all_components();
        read_all_resources();
        read_entities();
    }
    /** @brief Mark all components, resources, and entities as write-accessed. */
    void write_all() noexcept {
        write_all_components();
        write_all_resources();
        write_entities();
    }

    /** @brief Check if all components are read-accessed. */
    bool is_read_all_components() const noexcept {
        return component_read_writes_inverted && component_read_writes.is_clear();
    }
    /** @brief Check if all components are write-accessed. */
    bool is_write_all_components() const noexcept { return component_writes_inverted && component_writes.is_clear(); }
    /** @brief Check if all resources are read-accessed. */
    bool is_read_all_resources() const noexcept { return reads_all_resources; }
    /** @brief Check if all resources are write-accessed. */
    bool is_write_all_resources() const noexcept { return writes_all_resources; }
    /** @brief Check if all components and resources are read-accessed. */
    bool is_read_all() const noexcept { return is_read_all_components() && is_read_all_resources(); }
    /** @brief Check if all components and resources are write-accessed. */
    bool is_write_all() const noexcept { return is_write_all_components() && is_write_all_resources(); }

    /** @brief Clear all write access records. */
    void clear_writes() noexcept {
        component_writes_inverted = false;
        component_writes.clear();
        writes_all_resources = false;
        resource_writes.clear();
        writes_entities = false;
    }
    /** @brief Clear all access records. */
    void clear() noexcept {
        component_read_writes_inverted = false;
        component_read_writes.clear();
        component_writes_inverted = false;
        component_writes.clear();
        reads_all_resources = false;
        resource_read_writes.clear();
        writes_all_resources = false;
        resource_writes.clear();
        reads_entities  = false;
        writes_entities = false;
        archetypal.clear();
    }

    /** @brief Merge another Access into this one. */
    void merge(const Access& other);
    /** @brief Check if component accesses are compatible (non-conflicting) with another Access. */
    bool is_component_compatible(const Access& other) const;
    /** @brief Check if resource accesses are compatible with another Access. */
    bool is_resource_compatible(const Access& other) const;
    /** @brief Check if all accesses are compatible with another Access. */
    bool is_compatible(const Access& other) const;
    /** @brief Get component-level conflicts with another Access. */
    AccessConflicts get_component_conflicts(const Access& other) const;
    /** @brief Get all conflicts (component and resource) with another Access. */
    AccessConflicts get_conflicts(const Access& other) const;

   private:
    utils::bit_vector component_read_writes;
    utils::bit_vector component_writes;
    utils::bit_vector resource_read_writes;
    utils::bit_vector resource_writes;

    bool component_read_writes_inverted = false;
    bool component_writes_inverted      = false;

    bool reads_all_resources  = false;
    bool writes_all_resources = false;
    bool reads_entities       = false;
    bool writes_entities      = false;

    utils::bit_vector archetypal;
};
/** @brief Pair of with/without bit masks used for archetype-level filtering. */
EPIX_EXPORT struct AccessFilters {
    /** @brief Bit mask of required ("with") component types. */
    utils::bit_vector with;
    /** @brief Bit mask of excluded ("without") component types. */
    utils::bit_vector without;

    /** @brief Check if this filter's with/without masks are mutually exclusive with another. */
    bool ruled_out(const AccessFilters& other) const noexcept {
        return !with.is_disjoint(other.without) || !without.is_disjoint(other.with);
    }
};
/** @brief Access descriptor with archetype filters, combining Access with with/without masks.
 *  Used to determine which archetypes a query matches and detect access conflicts. */
EPIX_EXPORT struct EPIX_API FilteredAccess {
    /** @brief Create a FilteredAccess that matches all archetypes. */
    static FilteredAccess matches_everything() {
        FilteredAccess fa;
        fa._filters.emplace_back();
        return fa;
    }
    /** @brief Create a FilteredAccess that matches nothing. */
    static FilteredAccess matches_nothing() { return FilteredAccess(); }

    /** @brief Get the underlying Access. */
    const Access& access() const noexcept { return _access; }
    /** @brief Get a mutable reference to the underlying Access. */
    Access& access_mut() noexcept { return _access; }
    /** @brief Get the set of required component type ids. */
    const utils::bit_vector& required() const noexcept { return _required; }
    /** @brief Get a mutable reference to the required component set. */
    utils::bit_vector& required_mut() noexcept { return _required; }
    /** @brief Get a const view of the filter masks. */
    auto filters() const noexcept { return std::views::all(_filters); }
    /** @brief Get a mutable view of the filter masks. */
    auto filters_mut() noexcept { return std::views::all(_filters); }

    /** @brief Add a required component id. */
    void add_required(TypeId type_id) { _required.set(type_id.get()); }
    /** @brief Add a with-filter for the given component. */
    void add_with(TypeId type_id) {
        for (auto& f : _filters) f.with.set(type_id.get());
    }
    /** @brief Add a without-filter for the given component. */
    void add_without(TypeId type_id) {
        for (auto& f : _filters) f.without.set(type_id.get());
    }
    /** @brief Record a component read: adds access, required, and with-filter. */
    void add_component_read(TypeId type_id) {
        _access.add_component_read(type_id);
        add_required(type_id);
        add_with(type_id);
    }
    /** @brief Record a component write: adds access, required, and with-filter. */
    void add_component_write(TypeId type_id) {
        _access.add_component_write(type_id);
        add_required(type_id);
        add_with(type_id);
    }
    /** @brief Record a resource read. */
    void add_resource_read(TypeId type_id) { _access.add_resource_read(type_id); }
    /** @brief Record a resource write. */
    void add_resource_write(TypeId type_id) { _access.add_resource_write(type_id); }

    /** @brief Append another FilteredAccess's filters as alternative (OR) match paths. */
    void append_or(const FilteredAccess& other) { _filters.insert_range(_filters.end(), other._filters); }
    /** @brief Merge another FilteredAccess's underlying Access into this one. */
    void merge_access(const FilteredAccess& other) { _access.merge(other._access); }

    /** @brief Check if this filtered access is compatible with another. */
    bool is_compatible(const FilteredAccess& other) const;
    /** @brief Merge another FilteredAccess fully into this one. */
    void merge(const FilteredAccess& other);
    /** @brief Check if this filtered access references the given component. */
    bool contains(TypeId type_id) const noexcept {
        return _access.has_component_read(type_id) || _access.has_archetypal(type_id) ||
               std::ranges::any_of(_filters, [&](const AccessFilters& f) {
                   return f.with.contains(type_id) || f.without.contains(type_id);
               });
    }

    AccessConflicts get_conflicts(const FilteredAccess& other) const;

   private:
    Access _access;
    utils::bit_vector _required;
    std::vector<AccessFilters> _filters;
};

/** @brief Collection of FilteredAccess entries with a combined Access for conflict detection.
 *  Each system builds a FilteredAccessSet describing all its component/resource accesses. */
EPIX_EXPORT struct FilteredAccessSet {
   public:
    EPIX_API FilteredAccessSet();
    EPIX_API FilteredAccessSet(const FilteredAccessSet&);
    EPIX_API FilteredAccessSet(FilteredAccessSet&&) noexcept;
    EPIX_API FilteredAccessSet& operator=(const FilteredAccessSet&);
    EPIX_API FilteredAccessSet& operator=(FilteredAccessSet&&) noexcept;
    EPIX_API ~FilteredAccessSet();

    /** @brief Get the combined Access of all entries. */
    const Access& combined_access() const noexcept { return _combined_access; }
    /** @brief Look up the access set associated with an external index, if present. */
    EPIX_API const FilteredAccessSet* external(std::size_t index) const noexcept;
    /** @brief Get or create the access set associated with an external index. */
    EPIX_API FilteredAccessSet& external_mut(std::size_t index);
    /** @brief Check if this set is compatible with another set. */
    EPIX_API bool is_compatible(const FilteredAccessSet& other) const;
    /** @brief Get conflicts between this set and another set. */
    EPIX_API AccessConflicts get_conflicts(const FilteredAccessSet& other) const;
    /** @brief Get conflicts between this set and a single FilteredAccess. */
    EPIX_API AccessConflicts get_conflicts(const FilteredAccess& other) const;
    /** @brief Add a FilteredAccess entry to this set. */
    void add(FilteredAccess fa) {
        _combined_access.merge(fa.access());
        _filtered_access.emplace_back(std::move(fa));
    }
    /** @brief Merge all entries from another set into this one. */
    EPIX_API void extend(FilteredAccessSet other);

    /** @brief Add an unfiltered resource read entry. */
    void add_unfiltered_resource_read(TypeId type_id) {
        FilteredAccess fa;
        fa.add_resource_read(type_id);
        add(std::move(fa));
    }
    /** @brief Add an unfiltered resource write entry. */
    void add_unfiltered_resource_write(TypeId type_id) {
        FilteredAccess fa;
        fa.add_resource_write(type_id);
        add(std::move(fa));
    }
    /** Add an unfiltered component read, used by entity-backed resources. */
    void add_unfiltered_component_read(TypeId type_id) {
        FilteredAccess fa = FilteredAccess::matches_everything();
        fa.access_mut().add_component_read(type_id);
        add(std::move(fa));
    }
    /** Add an unfiltered component write, used by entity-backed resources. */
    void add_unfiltered_component_write(TypeId type_id) {
        FilteredAccess fa = FilteredAccess::matches_everything();
        fa.access_mut().add_component_write(type_id);
        add(std::move(fa));
    }
    /** @brief Add an entry that reads all resources. */
    void add_unfiltered_read_all_resources() {
        FilteredAccess fa;
        fa.access_mut().read_all_resources();
        add(std::move(fa));
    }
    /** @brief Add an entry that writes all resources. */
    void add_unfiltered_write_all_resources() {
        FilteredAccess fa;
        fa.access_mut().write_all_resources();
        add(std::move(fa));
    }

    /** @brief Add a single entry that reads everything. */
    void read_all() {
        FilteredAccess fa = FilteredAccess::matches_everything();
        fa.access_mut().read_all();
        add(std::move(fa));
    }
    /** @brief Add a single entry that writes everything. */
    void write_all() {
        FilteredAccess fa = FilteredAccess::matches_everything();
        fa.access_mut().write_all();
        add(std::move(fa));
    }

    /** @brief Remove all entries and combined access. */
    EPIX_API void clear() noexcept;

   private:
    struct ExternalAccess;

    Access _combined_access;
    std::vector<FilteredAccess> _filtered_access;
    std::vector<ExternalAccess> _external;
};
}  // namespace epix::ecs
