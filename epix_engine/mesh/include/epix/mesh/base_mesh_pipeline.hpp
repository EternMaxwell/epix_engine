#pragma once

#ifndef EPIX_CXX_MODULE
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <utility>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::mesh {

namespace detail {
template <typename Cursor>
constexpr Cursor& base_mesh_flag_cursor(Cursor& cursor) noexcept {
    return cursor;
}
template <typename Cursor>
constexpr Cursor& base_mesh_flag_cursor(std::reference_wrapper<Cursor>& cursor) noexcept {
    return cursor.get();
}

// Owning state for a key's IntoIterator equivalent; a reference-wrapper state
// consumes an existing cursor when that cursor is used as an input range.
template <typename State>
class BaseMeshFlagIterator {
    using Cursor = std::remove_reference_t<decltype(base_mesh_flag_cursor(std::declval<State&>()))>;

   public:
    using value_type       = typename Cursor::value_type;
    using difference_type  = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;

    constexpr explicit BaseMeshFlagIterator(State state) noexcept
        : state_(std::move(state)), current_(base_mesh_flag_cursor(state_).next()) {}
    constexpr value_type operator*() const noexcept { return *current_; }
    constexpr BaseMeshFlagIterator& operator++() noexcept {
        current_ = base_mesh_flag_cursor(state_).next();
        return *this;
    }
    constexpr void operator++(int) noexcept { ++*this; }
    constexpr bool operator==(std::default_sentinel_t) const noexcept { return !current_; }

   private:
    State state_;
    std::optional<value_type> current_;
};
}  // namespace detail

/** @brief Pipeline-key bits shared by mesh render pipelines.
 *
 * Matches Bevy 0.18 `bevy_mesh::BaseMeshPipelineKey`: base mesh bits are
 * allocated from the high end of a 64-bit key so downstream pipelines can use
 * the low bits without shifting.
 */
EPIX_EXPORT struct BaseMeshPipelineKey {
    using Bits = std::uint64_t;
    struct Flag;
    class IterNames;
    class Iter;
    class IterDefinedNames;
    class IterEqualNames;

    static const std::array<Flag, 1> FLAGS;
    static const BaseMeshPipelineKey MORPH_TARGETS;
    static constexpr std::uint64_t PRIMITIVE_TOPOLOGY_MASK_BITS  = 0b111;
    static constexpr std::uint64_t PRIMITIVE_TOPOLOGY_SHIFT_BITS = 60;

    constexpr BaseMeshPipelineKey() noexcept = default;

    static constexpr BaseMeshPipelineKey from_bits_retain(std::uint64_t bits) noexcept {
        return BaseMeshPipelineKey{bits};
    }

    static constexpr BaseMeshPipelineKey empty() noexcept { return from_bits_retain(0); }
    static constexpr BaseMeshPipelineKey all() noexcept;
    static constexpr BaseMeshPipelineKey all_named() noexcept;
    static constexpr BaseMeshPipelineKey from_bits_truncate(Bits bits) noexcept {
        return from_bits_retain(bits & all().bits());
    }
    static constexpr std::optional<BaseMeshPipelineKey> from_bits(Bits bits) noexcept {
        if (from_bits_truncate(bits).bits() != bits) return std::nullopt;
        return from_bits_retain(bits);
    }
    static constexpr std::optional<BaseMeshPipelineKey> from_name(std::string_view name) noexcept;

    constexpr Bits known_bits() const noexcept { return bits_ & all().bits(); }
    constexpr Bits unknown_bits() const noexcept { return bits_ & ~all().bits(); }
    constexpr bool contains_unknown_bits() const noexcept { return unknown_bits() != 0; }
    constexpr bool is_empty() const noexcept { return bits_ == 0; }
    constexpr bool is_all() const noexcept { return (all().bits() | bits_) == bits_; }
    constexpr bool intersects(BaseMeshPipelineKey other) const noexcept { return (bits_ & other.bits_) != 0; }

    constexpr void truncate() noexcept { *this = from_bits_truncate(bits_); }
    constexpr void clear() noexcept { *this = empty(); }
    constexpr void insert(BaseMeshPipelineKey other) noexcept { bits_ |= other.bits_; }
    constexpr void remove(BaseMeshPipelineKey other) noexcept { bits_ &= ~other.bits_; }
    constexpr void toggle(BaseMeshPipelineKey other) noexcept { bits_ ^= other.bits_; }
    constexpr void set(BaseMeshPipelineKey other, bool value) noexcept {
        if (value)
            insert(other);
        else
            remove(other);
    }

    constexpr BaseMeshPipelineKey intersection(BaseMeshPipelineKey other) const noexcept {
        return from_bits_retain(bits_ & other.bits_);
    }
    constexpr BaseMeshPipelineKey union_(BaseMeshPipelineKey other) const noexcept {
        return from_bits_retain(bits_ | other.bits_);
    }
    constexpr BaseMeshPipelineKey difference(BaseMeshPipelineKey other) const noexcept {
        return from_bits_retain(bits_ & ~other.bits_);
    }
    constexpr BaseMeshPipelineKey symmetric_difference(BaseMeshPipelineKey other) const noexcept {
        return from_bits_retain(bits_ ^ other.bits_);
    }
    constexpr BaseMeshPipelineKey complement() const noexcept { return from_bits_truncate(~bits_); }

    static constexpr BaseMeshPipelineKey from_primitive_topology(wgpu::PrimitiveTopology primitive_topology) noexcept {
        const auto topology_bits = (static_cast<std::uint64_t>(primitive_topology) & PRIMITIVE_TOPOLOGY_MASK_BITS)
                                   << PRIMITIVE_TOPOLOGY_SHIFT_BITS;
        return from_bits_retain(topology_bits);
    }

    constexpr wgpu::PrimitiveTopology primitive_topology() const noexcept {
        const auto topology_bits = (bits_ >> PRIMITIVE_TOPOLOGY_SHIFT_BITS) & PRIMITIVE_TOPOLOGY_MASK_BITS;
        switch (topology_bits) {
            case static_cast<std::uint64_t>(wgpu::PrimitiveTopology::ePointList):
                return wgpu::PrimitiveTopology::ePointList;
            case static_cast<std::uint64_t>(wgpu::PrimitiveTopology::eLineList):
                return wgpu::PrimitiveTopology::eLineList;
            case static_cast<std::uint64_t>(wgpu::PrimitiveTopology::eLineStrip):
                return wgpu::PrimitiveTopology::eLineStrip;
            case static_cast<std::uint64_t>(wgpu::PrimitiveTopology::eTriangleList):
                return wgpu::PrimitiveTopology::eTriangleList;
            case static_cast<std::uint64_t>(wgpu::PrimitiveTopology::eTriangleStrip):
                return wgpu::PrimitiveTopology::eTriangleStrip;
            default:
                return wgpu::PrimitiveTopology::eTriangleList;
        }
    }

    constexpr std::uint64_t bits() const noexcept { return bits_; }
    constexpr bool contains(BaseMeshPipelineKey other) const noexcept { return (bits_ & other.bits_) == other.bits_; }

    constexpr BaseMeshPipelineKey operator|(BaseMeshPipelineKey other) const noexcept {
        return from_bits_retain(bits_ | other.bits_);
    }

    constexpr BaseMeshPipelineKey& operator|=(BaseMeshPipelineKey other) noexcept {
        bits_ |= other.bits_;
        return *this;
    }

    constexpr bool operator==(const BaseMeshPipelineKey&) const noexcept = default;

    constexpr BaseMeshPipelineKey operator&(BaseMeshPipelineKey other) const noexcept { return intersection(other); }
    constexpr BaseMeshPipelineKey operator^(BaseMeshPipelineKey other) const noexcept {
        return symmetric_difference(other);
    }
    constexpr BaseMeshPipelineKey operator-(BaseMeshPipelineKey other) const noexcept { return difference(other); }
    constexpr BaseMeshPipelineKey operator~() const noexcept { return complement(); }
    constexpr BaseMeshPipelineKey& operator&=(BaseMeshPipelineKey other) noexcept {
        bits_ &= other.bits_;
        return *this;
    }
    constexpr BaseMeshPipelineKey& operator^=(BaseMeshPipelineKey other) noexcept {
        toggle(other);
        return *this;
    }
    constexpr BaseMeshPipelineKey& operator-=(BaseMeshPipelineKey other) noexcept {
        remove(other);
        return *this;
    }

    constexpr IterNames iter_names() const noexcept;
    constexpr Iter iter() const noexcept;
    static constexpr IterDefinedNames iter_defined_names() noexcept;
    constexpr IterEqualNames iter_equal_names() const noexcept;
    constexpr auto begin() const noexcept;
    constexpr std::default_sentinel_t end() const noexcept { return {}; }

    template <std::ranges::input_range Keys>
        requires std::same_as<std::ranges::range_value_t<Keys>, BaseMeshPipelineKey> &&
                 std::convertible_to<std::ranges::range_reference_t<Keys>, BaseMeshPipelineKey>
    constexpr void extend(Keys&& keys) {
        for (const BaseMeshPipelineKey key : keys) insert(key);
    }
    template <std::ranges::input_range Keys>
        requires std::same_as<std::ranges::range_value_t<Keys>, BaseMeshPipelineKey> &&
                 std::convertible_to<std::ranges::range_reference_t<Keys>, BaseMeshPipelineKey>
    static constexpr BaseMeshPipelineKey from_iter(Keys&& keys) {
        auto result = empty();
        result.extend(std::forward<Keys>(keys));
        return result;
    }

   private:
    std::uint64_t bits_ = 0;

    constexpr explicit BaseMeshPipelineKey(std::uint64_t bits) noexcept : bits_(bits) {}
};

inline constexpr BaseMeshPipelineKey BaseMeshPipelineKey::MORPH_TARGETS =
    BaseMeshPipelineKey::from_bits_retain(std::uint64_t{1} << 63);

struct BaseMeshPipelineKey::Flag {
    constexpr Flag(std::string_view name, BaseMeshPipelineKey value) noexcept : name_(name), value_(value) {}
    constexpr std::string_view name() const noexcept { return name_; }
    constexpr const BaseMeshPipelineKey& value() const noexcept { return value_; }
    constexpr bool is_named() const noexcept { return !name_.empty(); }
    constexpr bool is_unnamed() const noexcept { return name_.empty(); }

   private:
    std::string_view name_;
    BaseMeshPipelineKey value_;
};

inline constexpr std::array<BaseMeshPipelineKey::Flag, 1> BaseMeshPipelineKey::FLAGS{
    Flag{"MORPH_TARGETS", MORPH_TARGETS}};

constexpr BaseMeshPipelineKey BaseMeshPipelineKey::all() noexcept {
    Bits bits = 0;
    for (const auto& flag : FLAGS) bits |= flag.value().bits();
    return from_bits_retain(bits);
}
constexpr BaseMeshPipelineKey BaseMeshPipelineKey::all_named() noexcept {
    Bits bits = 0;
    for (const auto& flag : FLAGS)
        if (flag.is_named()) bits |= flag.value().bits();
    return from_bits_retain(bits);
}
constexpr std::optional<BaseMeshPipelineKey> BaseMeshPipelineKey::from_name(std::string_view name) noexcept {
    if (name.empty()) return std::nullopt;
    for (const auto& flag : FLAGS)
        if (flag.name() == name) return flag.value();
    return std::nullopt;
}

class BaseMeshPipelineKey::IterNames : public std::ranges::view_interface<IterNames> {
   public:
    using value_type = std::pair<std::string_view, BaseMeshPipelineKey>;
    constexpr explicit IterNames(BaseMeshPipelineKey source) noexcept : source_(source), remaining_(source) {}
    constexpr const BaseMeshPipelineKey& remaining() const noexcept { return remaining_; }
    constexpr std::optional<value_type> next() noexcept {
        while (index_ < FLAGS.size()) {
            if (remaining_.is_empty()) return std::nullopt;
            const auto& flag = FLAGS[index_++];
            if (flag.is_unnamed()) continue;
            if (source_.contains(flag.value()) && remaining_.intersects(flag.value())) {
                remaining_.remove(flag.value());
                return value_type{flag.name(), flag.value()};
            }
        }
        return std::nullopt;
    }
    constexpr auto begin() noexcept { return detail::BaseMeshFlagIterator{std::ref(*this)}; }
    constexpr std::default_sentinel_t end() const noexcept { return {}; }

   private:
    BaseMeshPipelineKey source_;
    BaseMeshPipelineKey remaining_;
    std::size_t index_ = 0;
};

class BaseMeshPipelineKey::Iter : public std::ranges::view_interface<Iter> {
   public:
    using value_type = BaseMeshPipelineKey;
    constexpr explicit Iter(BaseMeshPipelineKey source) noexcept : inner_(source) {}
    constexpr std::optional<value_type> next() noexcept {
        if (const auto named = inner_.next()) return named->second;
        if (done_) return std::nullopt;
        done_ = true;
        if (!inner_.remaining().is_empty()) return inner_.remaining();
        return std::nullopt;
    }
    constexpr auto begin() noexcept { return detail::BaseMeshFlagIterator{std::ref(*this)}; }
    constexpr std::default_sentinel_t end() const noexcept { return {}; }

   private:
    IterNames inner_;
    bool done_ = false;
};

class BaseMeshPipelineKey::IterDefinedNames : public std::ranges::view_interface<IterDefinedNames> {
   public:
    using value_type = std::pair<std::string_view, BaseMeshPipelineKey>;
    constexpr std::optional<value_type> next() noexcept {
        while (index_ < FLAGS.size()) {
            const auto& flag = FLAGS[index_++];
            if (flag.is_named()) return value_type{flag.name(), flag.value()};
        }
        return std::nullopt;
    }
    constexpr auto begin() noexcept { return detail::BaseMeshFlagIterator{std::ref(*this)}; }
    constexpr std::default_sentinel_t end() const noexcept { return {}; }

   private:
    std::size_t index_ = 0;
};

class BaseMeshPipelineKey::IterEqualNames : public std::ranges::view_interface<IterEqualNames> {
   public:
    using value_type = std::string_view;
    constexpr explicit IterEqualNames(BaseMeshPipelineKey source) noexcept : bits_(source.bits()) {}
    constexpr std::optional<value_type> next() noexcept {
        while (const auto named = inner_.next())
            if (named->second.bits() == bits_) return named->first;
        return std::nullopt;
    }
    constexpr auto begin() noexcept { return detail::BaseMeshFlagIterator{std::ref(*this)}; }
    constexpr std::default_sentinel_t end() const noexcept { return {}; }

   private:
    IterDefinedNames inner_;
    Bits bits_;
};

constexpr BaseMeshPipelineKey::IterNames BaseMeshPipelineKey::iter_names() const noexcept { return IterNames{*this}; }
constexpr BaseMeshPipelineKey::Iter BaseMeshPipelineKey::iter() const noexcept { return Iter{*this}; }
constexpr BaseMeshPipelineKey::IterDefinedNames BaseMeshPipelineKey::iter_defined_names() noexcept { return {}; }
constexpr BaseMeshPipelineKey::IterEqualNames BaseMeshPipelineKey::iter_equal_names() const noexcept {
    return IterEqualNames{*this};
}
constexpr auto BaseMeshPipelineKey::begin() const noexcept { return detail::BaseMeshFlagIterator{iter()}; }

}  // namespace epix::mesh
