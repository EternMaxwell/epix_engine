#pragma once

#ifndef EPIX_CXX_MODULE
#include <bit>
#include <cstdint>
#include <epix/common.hpp>
#include <functional>
#endif

namespace epix::pbr {

EPIX_EXPORT enum class UvChannel : std::uint8_t { Uv0, Uv1 };

/** Bevy's u64 specialization data, not the shader-visible material flags. */
EPIX_EXPORT class StandardMaterialKey {
   public:
    static const StandardMaterialKey CULL_FRONT;
    static const StandardMaterialKey CULL_BACK;
    static const StandardMaterialKey NORMAL_MAP;
    static const StandardMaterialKey RELIEF_MAPPING;
    static const StandardMaterialKey DIFFUSE_TRANSMISSION;
    static const StandardMaterialKey SPECULAR_TRANSMISSION;
    static const StandardMaterialKey CLEARCOAT;
    static const StandardMaterialKey CLEARCOAT_NORMAL_MAP;
    static const StandardMaterialKey ANISOTROPY;
    static const StandardMaterialKey BASE_COLOR_UV;
    static const StandardMaterialKey EMISSIVE_UV;
    static const StandardMaterialKey METALLIC_ROUGHNESS_UV;
    static const StandardMaterialKey OCCLUSION_UV;
    static const StandardMaterialKey SPECULAR_TRANSMISSION_UV;
    static const StandardMaterialKey THICKNESS_UV;
    static const StandardMaterialKey DIFFUSE_TRANSMISSION_UV;
    static const StandardMaterialKey NORMAL_MAP_UV;
    static const StandardMaterialKey ANISOTROPY_UV;
    static const StandardMaterialKey CLEARCOAT_UV;
    static const StandardMaterialKey CLEARCOAT_ROUGHNESS_UV;
    static const StandardMaterialKey CLEARCOAT_NORMAL_UV;
    static const StandardMaterialKey SPECULAR_UV;
    static const StandardMaterialKey SPECULAR_TINT_UV;
    static const StandardMaterialKey DEPTH_BIAS;
    constexpr StandardMaterialKey() noexcept = default;
    static constexpr StandardMaterialKey from_bits_retain(std::uint64_t bits) noexcept {
        return StandardMaterialKey{bits};
    }
    constexpr std::uint64_t bits() const noexcept { return bits_; }
    constexpr bool contains(StandardMaterialKey other) const noexcept { return (bits_ & other.bits_) == other.bits_; }
    constexpr bool intersects(StandardMaterialKey other) const noexcept { return (bits_ & other.bits_) != 0; }
    constexpr void set(StandardMaterialKey flag, bool enabled) noexcept {
        bits_ = enabled ? bits_ | flag.bits_ : bits_ & ~flag.bits_;
    }
    constexpr StandardMaterialKey operator|(StandardMaterialKey other) const noexcept {
        return from_bits_retain(bits_ | other.bits_);
    }
    constexpr StandardMaterialKey& operator|=(StandardMaterialKey other) noexcept {
        bits_ |= other.bits_;
        return *this;
    }
    constexpr StandardMaterialKey operator&(StandardMaterialKey other) const noexcept {
        return from_bits_retain(bits_ & other.bits_);
    }
    constexpr std::int32_t depth_bias() const noexcept {
        return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(bits_ >> 32u));
    }
    bool operator==(const StandardMaterialKey&) const = default;

   private:
    std::uint64_t bits_ = 0;
    constexpr explicit StandardMaterialKey(std::uint64_t bits) noexcept : bits_(bits) {}
};
inline constexpr StandardMaterialKey StandardMaterialKey::CULL_FRONT =
    StandardMaterialKey::from_bits_retain(1ull << 0u);
inline constexpr StandardMaterialKey StandardMaterialKey::CULL_BACK = StandardMaterialKey::from_bits_retain(1ull << 1u);
inline constexpr StandardMaterialKey StandardMaterialKey::NORMAL_MAP =
    StandardMaterialKey::from_bits_retain(1ull << 2u);
inline constexpr StandardMaterialKey StandardMaterialKey::RELIEF_MAPPING =
    StandardMaterialKey::from_bits_retain(1ull << 3u);
inline constexpr StandardMaterialKey StandardMaterialKey::DIFFUSE_TRANSMISSION =
    StandardMaterialKey::from_bits_retain(1ull << 4u);
inline constexpr StandardMaterialKey StandardMaterialKey::SPECULAR_TRANSMISSION =
    StandardMaterialKey::from_bits_retain(1ull << 5u);
inline constexpr StandardMaterialKey StandardMaterialKey::CLEARCOAT = StandardMaterialKey::from_bits_retain(1ull << 6u);
inline constexpr StandardMaterialKey StandardMaterialKey::CLEARCOAT_NORMAL_MAP =
    StandardMaterialKey::from_bits_retain(1ull << 7u);
inline constexpr StandardMaterialKey StandardMaterialKey::ANISOTROPY =
    StandardMaterialKey::from_bits_retain(1ull << 8u);
inline constexpr StandardMaterialKey StandardMaterialKey::BASE_COLOR_UV =
    StandardMaterialKey::from_bits_retain(1ull << 9u);
inline constexpr StandardMaterialKey StandardMaterialKey::EMISSIVE_UV =
    StandardMaterialKey::from_bits_retain(1ull << 10u);
inline constexpr StandardMaterialKey StandardMaterialKey::METALLIC_ROUGHNESS_UV =
    StandardMaterialKey::from_bits_retain(1ull << 11u);
inline constexpr StandardMaterialKey StandardMaterialKey::OCCLUSION_UV =
    StandardMaterialKey::from_bits_retain(1ull << 12u);
inline constexpr StandardMaterialKey StandardMaterialKey::SPECULAR_TRANSMISSION_UV =
    StandardMaterialKey::from_bits_retain(1ull << 13u);
inline constexpr StandardMaterialKey StandardMaterialKey::THICKNESS_UV =
    StandardMaterialKey::from_bits_retain(1ull << 14u);
inline constexpr StandardMaterialKey StandardMaterialKey::DIFFUSE_TRANSMISSION_UV =
    StandardMaterialKey::from_bits_retain(1ull << 15u);
inline constexpr StandardMaterialKey StandardMaterialKey::NORMAL_MAP_UV =
    StandardMaterialKey::from_bits_retain(1ull << 16u);
inline constexpr StandardMaterialKey StandardMaterialKey::ANISOTROPY_UV =
    StandardMaterialKey::from_bits_retain(1ull << 17u);
inline constexpr StandardMaterialKey StandardMaterialKey::CLEARCOAT_UV =
    StandardMaterialKey::from_bits_retain(1ull << 18u);
inline constexpr StandardMaterialKey StandardMaterialKey::CLEARCOAT_ROUGHNESS_UV =
    StandardMaterialKey::from_bits_retain(1ull << 19u);
inline constexpr StandardMaterialKey StandardMaterialKey::CLEARCOAT_NORMAL_UV =
    StandardMaterialKey::from_bits_retain(1ull << 20u);
inline constexpr StandardMaterialKey StandardMaterialKey::SPECULAR_UV =
    StandardMaterialKey::from_bits_retain(1ull << 21u);
inline constexpr StandardMaterialKey StandardMaterialKey::SPECULAR_TINT_UV =
    StandardMaterialKey::from_bits_retain(1ull << 22u);
inline constexpr StandardMaterialKey StandardMaterialKey::DEPTH_BIAS =
    StandardMaterialKey::from_bits_retain(0xffffffff00000000ull);

}  // namespace epix::pbr

template <>
struct std::hash<epix::pbr::StandardMaterialKey> {
    std::size_t operator()(epix::pbr::StandardMaterialKey key) const noexcept {
        return std::hash<std::uint64_t>{}(key.bits());
    }
};
