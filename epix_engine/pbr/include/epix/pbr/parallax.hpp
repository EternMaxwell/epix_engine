#pragma once

#ifndef EPIX_CXX_MODULE
#include <cstdint>
#include <epix/common.hpp>
#include <variant>
#endif

namespace epix::pbr {

/** Bevy's parallax choice, including a zero-step Relief that is not Occlusion. */
EPIX_EXPORT struct ParallaxMappingMethod {
    struct Occlusion {
        bool operator==(const Occlusion&) const = default;
    };
    struct Relief {
        std::uint32_t max_steps              = 0;
        bool operator==(const Relief&) const = default;
    };
    std::variant<Occlusion, Relief> value{Occlusion{}};
    static const ParallaxMappingMethod DEFAULT_RELIEF_MAPPING;

    constexpr std::uint32_t max_steps() const noexcept {
        const auto* relief = std::get_if<Relief>(&value);
        return relief ? relief->max_steps : 0;
    }
    constexpr bool is_relief() const noexcept { return std::holds_alternative<Relief>(value); }
    bool operator==(const ParallaxMappingMethod&) const = default;
};
inline constexpr ParallaxMappingMethod ParallaxMappingMethod::DEFAULT_RELIEF_MAPPING{ParallaxMappingMethod::Relief{5}};

}  // namespace epix::pbr
