#pragma once

#if defined __clang__ || defined __GNUC__
#define EPIX_PRETTY_FUNCTION __PRETTY_FUNCTION__
#define EPIX_PRETTY_FUNCTION_PREFIX '='
#define EPIX_PRETTY_FUNCTION_SUFFIX ']'
#elif defined _MSC_VER
#define EPIX_PRETTY_FUNCTION __FUNCSIG__
#define EPIX_PRETTY_FUNCTION_PREFIX '<'
#define EPIX_PRETTY_FUNCTION_SUFFIX '>'
#endif

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <epix/common.hpp>
#include <functional>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#ifndef _MSC_VER
#include <typeinfo>
#endif
#include <utility>
#include <vector>
#endif

namespace epix::meta {
template <typename T>
constexpr const char* pretty_function() noexcept {
    return EPIX_PRETTY_FUNCTION;
}
template <typename T>
constexpr std::string_view type_name() noexcept {
    std::string_view full_name = pretty_function<T>();
    auto first = full_name.find_first_not_of(' ', full_name.find_first_of(EPIX_PRETTY_FUNCTION_PREFIX) + 1);
    auto last  = full_name.find_last_of(EPIX_PRETTY_FUNCTION_SUFFIX);
    auto value = full_name.substr(first, last - first);
    return value;
}
constexpr std::string shorten(std::string_view str) {
    std::string result = std::string(str);
    while (true) {
        auto last_colon = result.rfind("::");
        if (last_colon == std::string::npos) break;
        constexpr std::array left_chars = std::array{
            '<', '(', '[', ',', ' ',  // characters that can appear before a template argument
        };
        std::vector lefts = std::ranges::to<std::vector>(
            std::views::filter(std::views::transform(left_chars, [&](char c) { return result.rfind(c, last_colon); }),
                               [&](std::size_t pos) { return pos != std::string::npos; }));
        auto left_elem = std::ranges::max_element(lefts);
        auto left      = (left_elem != lefts.end()) ? *left_elem + 1 : 0;
        result         = result.substr(0, left) + result.substr(last_colon + 2);
    }
    // remove all spaces
    // result.erase(std::remove_if(result.begin(), result.end(), [](char c) { return c == ' '; }), result.end());
    return result;
}
template <typename T>
constexpr std::string_view short_name() {
    static std::string name = shorten(type_name<T>());
    return name;
}

using destruct_fn       = void (*)(void* ptr) noexcept;
using copy_construct_fn = void (*)(void* dest, const void* src) noexcept;
using move_construct_fn = void (*)(void* dest, void* src) noexcept;

namespace detail {
#ifndef _MSC_VER
// RTTI on the wrapper preserves references and cv-qualifiers and permits incomplete T.
template <typename T>
struct TypeIdentity {};
#endif

template <typename T>
std::string_view type_identity() noexcept {
#ifdef _MSC_VER
    return __FUNCDNAME__;
#else
    return typeid(TypeIdentity<T>).name();
#endif
}
}  // namespace detail

template <typename T>
void destruct_impl(void* p) noexcept {
    if constexpr (std::destructible<T>) {
        static_cast<T*>(p)->~T();
    } else {
        std::abort();
    }
}
template <typename T>
void copy_construct_impl(void* dest, const void* src) noexcept {
    if constexpr (std::copy_constructible<T>) {
        new (dest) T(*static_cast<const T*>(src));
    } else {
        std::abort();
    }
}
template <typename T>
void move_construct_impl(void* dest, void* src) noexcept {
    if constexpr (std::move_constructible<T>) {
        new (dest) T(std::move(*static_cast<T*>(src)));
    } else {
        std::abort();
    }
}

EPIX_EXPORT struct type_info {
    std::string_view name;
    std::string_view short_name;
    std::size_t hash;

    std::size_t size;
    std::size_t align;

    destruct_fn destruct             = nullptr;
    copy_construct_fn copy_construct = nullptr;
    move_construct_fn move_construct = nullptr;

    bool copy_constructible : 1;
    bool move_constructible : 1;
    bool trivially_copyable : 1;
    bool trivially_destructible : 1;
    bool noexcept_move_constructible : 1;
    bool noexcept_copy_constructible : 1;

    auto operator<=>(const type_info& other) const noexcept {
        if (const auto order = name <=> other.name; order != 0) return order;
        return identity_ <=> other.identity_;
    }
    bool operator==(const type_info& other) const noexcept { return name == other.name && identity_ == other.identity_; }

    template <typename T>
    static const type_info& of() {
        if constexpr (!std::is_object_v<T>) {
            static const type_info ti = of2<T>();
            return ti;
        } else if constexpr (requires { sizeof(T); }) {
            static const type_info ti = of1<T>();
            return ti;
        } else {
            static const type_info ti = of2<T>();
            return ti;
        }
    }

   private:
    std::string_view identity_;
    type_info() = default;

    template <typename T>
    static type_info describe() {
        type_info ti{};
        // Display names can omit the enclosing template arguments for lambdas.
        // Compare ABI spellings by content, so matching types can come from different libraries.
        ti.name       = type_name<T>();
        ti.short_name = meta::short_name<T>();
        ti.identity_  = detail::type_identity<T>();
        ti.hash       = std::hash<std::string_view>()(ti.identity_);
        return ti;
    }

    template <typename T>
    static type_info of1() {
        type_info ti                   = describe<T>();
        ti.size                        = sizeof(T);
        ti.align                       = alignof(T);
        ti.destruct                    = destruct_impl<T>;
        ti.copy_construct              = copy_construct_impl<T>;
        ti.move_construct              = move_construct_impl<T>;
        ti.copy_constructible          = std::copy_constructible<T>;
        ti.move_constructible          = std::move_constructible<T>;
        ti.trivially_copyable          = std::is_trivially_copyable_v<T>;
        ti.trivially_destructible      = std::is_trivially_destructible_v<T>;
        ti.noexcept_move_constructible = std::is_nothrow_move_constructible_v<T>;
        ti.noexcept_copy_constructible = std::is_nothrow_copy_constructible_v<T>;

        return ti;
    }
    template <typename T>
    static type_info of2() {
        return describe<T>();
    }
};

EPIX_EXPORT template <typename T>
struct type_id {
   public:
    static std::string_view name() { return type_info::of<T>().name; }
    static std::string_view short_name() { return type_info::of<T>().short_name; }
    static std::size_t hash_code() { return type_info::of<T>().hash; }
    static const meta::type_info& type_info() { return type_info::of<T>(); }
};
EPIX_EXPORT struct type_index {
   public:
    template <typename T>
    type_index(type_id<T> id) noexcept : inter(std::addressof(id.type_info())) {}
    type_index() noexcept : inter(std::addressof(type_info::of<void>())) {}

    auto operator<=>(const type_index& other) const noexcept {
        if (inter == other.inter) return std::strong_ordering::equal;
        if (!inter && !other.inter) return std::strong_ordering::equal;
        if (!inter) return std::strong_ordering::less;
        if (!other.inter) return std::strong_ordering::greater;
        return *inter <=> *other.inter;
    }
    bool operator==(const type_index& other) const noexcept { return (*this <=> other) == std::strong_ordering::equal; }
    std::string_view name() const noexcept { return inter->name; }
    std::string_view short_name() const noexcept { return inter->short_name; }
    std::size_t hash_code() const noexcept { return inter->hash; }
    const meta::type_info& type_info() const noexcept { return *inter; }
    bool valid() const noexcept { return inter != nullptr; }

   private:
    const meta::type_info* inter;

    template <typename T>
    static const meta::type_info& get_info() {
        return type_info::of<T>();
    }
};
}  // namespace epix::meta

template <>
struct std::hash<epix::meta::type_index> {
    std::size_t operator()(const epix::meta::type_index& ti) const noexcept { return ti.hash_code(); }
};
