#pragma once

#ifndef EPIX_CXX_MODULE
#include <spdlog/spdlog.h>
#include <zpp_bits.h>

#include <array>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <epix/common.hpp>
#include <epix/meta.hpp>
#include <expected>
#include <functional>
#include <istream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexec/execution.hpp>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif
#include <epix/assets/io/reader.hpp>
#include <epix/assets/path.hpp>

namespace epix::assets {

EPIX_EXPORT struct EPIX_API AssetServer;

/** @brief Version string for the meta format. */
EPIX_EXPORT inline constexpr std::string_view META_FORMAT_VERSION = "2.0";

/** @brief Controls when and how asset metadata files are checked.
 *  Matches bevy_asset's AssetMetaCheck. */
EPIX_EXPORT namespace asset_meta_check {
    /** @brief Always check for .meta files alongside assets (default). */
    struct Always {};
    /** @brief Never check for .meta files. */
    struct Never {};
    /** @brief Only check for .meta files at the specified asset paths.
     *  Matches bevy_asset's AssetMetaCheck::Paths(HashSet<AssetPath>). */
    struct Paths {
        std::unordered_set<AssetPath> paths;
    };
}  // namespace asset_meta_check
EPIX_EXPORT using AssetMetaCheck =
    std::variant<asset_meta_check::Always, asset_meta_check::Never, asset_meta_check::Paths>;

/** @brief Controls how unapproved asset paths are handled.
 *  Matches bevy_asset's UnapprovedPathMode. */
EPIX_EXPORT enum class UnapprovedPathMode {
    Allow,  /**< Allow loading from any path. */
    Deny,   /**< Deny unless override method is used. */
    Forbid, /**< Always forbid unapproved paths (default). */
};

/** @brief Hash type used by the asset processing pipeline.
 *  Matches bevy_asset's AssetHash = [u8; 32] (BLAKE3 hash). */
EPIX_EXPORT using AssetHash = std::array<uint8_t, 32>;

/** @brief Information about a processed asset's dependency on another asset. */
EPIX_EXPORT struct ProcessDependencyInfo {
   private:
    friend zpp::bits::access;
    using serialize = zpp::bits::members<2>;

   public:
    /** @brief Full hash of the dependency. */
    AssetHash full_hash = {};
    /** @brief Path of the dependency asset. */
    std::string path;
};

/** @brief Information produced by the asset processor about a processed asset. */
EPIX_EXPORT struct ProcessedInfo {
   private:
    friend zpp::bits::access;
    using serialize = zpp::bits::members<4>;

   public:
    /** @brief Hash of the asset bytes combined with its meta. */
    AssetHash hash = {};
    /** @brief Hash including all transitive process dependencies. */
    AssetHash full_hash = {};
    /** @brief Optional persisted source-file last-modified timestamp in nanoseconds.
     *  Used as a cross-session fast-path to skip hashing when the source file timestamp matches. */
    std::optional<std::int64_t> source_mtime_ns;
    /** @brief Dependencies that contributed to processing. */
    std::vector<ProcessDependencyInfo> process_dependencies;
};

/** @brief Discriminator for what action to take on an asset. */
EPIX_EXPORT enum class AssetActionType {
    Load,    /**< Load the asset using a loader with settings. */
    Process, /**< Process the asset using a processor with settings. */
    Ignore,  /**< Do nothing with this asset. */
};

/** @brief Action to take on an asset, with associated loader/processor settings.
 *  Matches bevy_asset's AssetAction<LS,PS>. */
EPIX_EXPORT template <typename LoaderSettings, typename ProcessSettings>
struct AssetAction {
    struct Load {
        LoaderSettings settings{};
    };
    struct Process {
        ProcessSettings settings{};
        std::string processor;
    };
    struct Ignore {};

    std::variant<Load, Process, Ignore> inner = Load{};

    AssetActionType type() const noexcept {
        return std::visit(
            [](auto&& v) -> AssetActionType {
                using V = std::decay_t<decltype(v)>;
                if constexpr (std::same_as<V, Load>)
                    return AssetActionType::Load;
                else if constexpr (std::same_as<V, Process>)
                    return AssetActionType::Process;
                else
                    return AssetActionType::Ignore;
            },
            inner);
    }
};

/** @brief Base class for loader/processor settings.
 *  Settings types are plain aggregates; the engine wraps them in SettingsImpl<T>. */
EPIX_EXPORT struct Settings {
    virtual ~Settings() = default;
    template <typename T>
    std::optional<std::reference_wrapper<const T>> try_cast() const noexcept;
    template <typename T>
    std::optional<std::reference_wrapper<T>> try_cast() noexcept;
    template <typename T>
    const T& cast() const;
    template <typename T>
    T& cast();
};

/** @brief Default empty settings used when no settings are needed.
 *  zpp::bits natively handles empty types via its `empty` concept (std::is_empty_v). */
EPIX_EXPORT struct EmptySettings {};

EPIX_EXPORT class MetaArchiveOut;
EPIX_EXPORT class MetaArchiveIn;

/** @brief Access helper allowing settings types to declare a private contextual
 *  `serialize(archive, value, asset_server)` hook without exposing internals. */
EPIX_EXPORT struct meta_access {
    template <typename T>
    static consteval bool has_contextual_serialize() {
        using U = std::remove_cvref_t<T>;
        return requires(MetaArchiveOut& out, MetaArchiveIn& in, const U& cref, U& ref, const AssetServer& server) {
            { U::serialize(out, cref, server) } -> std::convertible_to<zpp::bits::errc>;
            { U::serialize(in, ref, server) } -> std::convertible_to<zpp::bits::errc>;
        };
    }

    template <typename Archive, typename T>
    static zpp::bits::errc serialize(Archive& archive, T&& value, const AssetServer& server) {
        return std::remove_cvref_t<T>::serialize(archive, std::forward<T>(value), server);
    }
};

namespace detail {

struct EPIX_API MetaHandleRetentionScope {
    MetaHandleRetentionScope(const AssetServer& server, std::vector<std::shared_ptr<void>>& handles) noexcept;
    ~MetaHandleRetentionScope();
    MetaHandleRetentionScope(const MetaHandleRetentionScope&)            = delete;
    MetaHandleRetentionScope& operator=(const MetaHandleRetentionScope&) = delete;

    static void record(const void* server_data, std::shared_ptr<void> strong_handle);

   private:
    const void* m_server_data                     = nullptr;
    std::vector<std::shared_ptr<void>>* m_handles = nullptr;
    MetaHandleRetentionScope* m_prev              = nullptr;
};

}  // namespace detail

/** @brief Context-aware output archive used while encoding `.meta` settings. */
EPIX_EXPORT class MetaArchiveOut {
   public:
    explicit MetaArchiveOut(zpp::bits::out<std::vector<std::byte>>& out, const AssetServer& server) noexcept
        : m_out(&out), m_server(&server) {}

    static constexpr auto kind() noexcept { return zpp::bits::kind::out; }

    template <typename... Items>
    zpp::bits::errc operator()(Items&&... items);

   private:
    template <typename T>
    zpp::bits::errc write_one(const T& item);

    template <typename Tuple, std::size_t... Is>
    zpp::bits::errc write_tuple(const Tuple& tup, std::index_sequence<Is...>);

    zpp::bits::out<std::vector<std::byte>>* m_out = nullptr;
    const AssetServer* m_server                   = nullptr;
};

/** @brief Context-aware input archive used while decoding `.meta` settings. */
EPIX_EXPORT class MetaArchiveIn {
   public:
    explicit MetaArchiveIn(zpp::bits::in<std::span<const std::byte>>& in, const AssetServer& server) noexcept
        : m_in(&in), m_server(&server) {}

    static constexpr auto kind() noexcept { return zpp::bits::kind::in; }

    template <typename... Items>
    zpp::bits::errc operator()(Items&... items);

   private:
    template <typename T>
    zpp::bits::errc read_one(T& item);

    template <typename Tuple, std::size_t... Is>
    zpp::bits::errc read_tuple(Tuple& tup, std::index_sequence<Is...>);

    template <typename Variant, std::size_t... Is>
    zpp::bits::errc read_variant_alt(Variant& var, std::size_t index, std::index_sequence<Is...>);

    zpp::bits::in<std::span<const std::byte>>* m_in = nullptr;
    const AssetServer* m_server                     = nullptr;
};

namespace detail {

template <typename T>
consteval bool is_meta_serializable();

template <typename T>
consteval bool needs_meta_context();

template <typename Tuple, std::size_t... Is>
consteval bool tuple_is_meta_serializable(std::index_sequence<Is...>) {
    return (is_meta_serializable<std::tuple_element_t<Is, Tuple>>() && ...);
}

template <typename Tuple, std::size_t... Is>
consteval bool tuple_needs_meta_context(std::index_sequence<Is...>) {
    return (needs_meta_context<std::tuple_element_t<Is, Tuple>>() || ...);
}

template <typename T>
struct variant_meta_traits {
    static constexpr bool serializable  = false;
    static constexpr bool needs_context = false;
};

template <template <typename...> typename Variant, typename... Ts>
struct variant_meta_traits<Variant<Ts...>> {
    static constexpr bool serializable  = (is_meta_serializable<Ts>() && ...);
    static constexpr bool needs_context = (needs_meta_context<Ts>() || ...);
};

template <typename T>
consteval bool is_meta_serializable() {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_reference_v<T> || std::is_pointer_v<U> || std::is_member_pointer_v<U> ||
                  std::is_function_v<U> || std::is_void_v<U>) {
        return false;
    } else if constexpr (meta_access::has_contextual_serialize<U>()) {
        return true;
    } else if constexpr (zpp::bits::concepts::has_explicit_serialize<U> || zpp::bits::concepts::by_protocol<U>) {
        return true;
    } else if constexpr (zpp::bits::concepts::empty<U>) {
        return true;
    } else if constexpr (std::is_fundamental_v<U> || std::is_enum_v<U> || zpp::bits::concepts::byte_serializable<U>) {
        return true;
    } else if constexpr (zpp::bits::concepts::optional<U>) {
        using Value = std::remove_cvref_t<decltype(*std::declval<U&>())>;
        return is_meta_serializable<Value>();
    } else if constexpr (zpp::bits::concepts::associative_container<U>) {
        if constexpr (requires { typename U::mapped_type; }) {
            return is_meta_serializable<typename U::key_type>() && is_meta_serializable<typename U::mapped_type>();
        } else {
            return is_meta_serializable<typename U::value_type>();
        }
    } else if constexpr (zpp::bits::concepts::container<U>) {
        return is_meta_serializable<typename U::value_type>();
    } else if constexpr (zpp::bits::concepts::tuple<U>) {
        return tuple_is_meta_serializable<U>(std::make_index_sequence<std::tuple_size_v<U>>{});
    } else if constexpr (zpp::bits::concepts::variant<U>) {
        return variant_meta_traits<U>::serializable;
    } else if constexpr (zpp::bits::concepts::has_serialize<U> ||
                         (zpp::bits::concepts::unspecialized<U> && std::is_aggregate_v<U>)) {
        if constexpr (requires {
                          zpp::bits::access::visit_members_types<U>([]<typename... Ms>() {
                              return std::bool_constant<(is_meta_serializable<Ms>() && ...)>{};
                          });
                      }) {
            return decltype(zpp::bits::access::visit_members_types<U>([]<typename... Ms>() {
                return std::bool_constant<(is_meta_serializable<Ms>() && ...)>{};
            }))::value;
        } else {
            return zpp::bits::concepts::has_serialize<U>;
        }
    } else {
        return false;
    }
}

template <typename T>
consteval bool needs_meta_context() {
    using U = std::remove_cvref_t<T>;
    if constexpr (meta_access::has_contextual_serialize<U>()) {
        return true;
    } else if constexpr (zpp::bits::concepts::has_explicit_serialize<U> || zpp::bits::concepts::by_protocol<U> ||
                         zpp::bits::concepts::empty<U> || std::is_fundamental_v<U> || std::is_enum_v<U> ||
                         zpp::bits::concepts::byte_serializable<U>) {
        return false;
    } else if constexpr (zpp::bits::concepts::optional<U>) {
        using Value = std::remove_cvref_t<decltype(*std::declval<U&>())>;
        return needs_meta_context<Value>();
    } else if constexpr (zpp::bits::concepts::associative_container<U>) {
        if constexpr (requires { typename U::mapped_type; }) {
            return needs_meta_context<typename U::key_type>() || needs_meta_context<typename U::mapped_type>();
        } else {
            return needs_meta_context<typename U::value_type>();
        }
    } else if constexpr (zpp::bits::concepts::container<U>) {
        return needs_meta_context<typename U::value_type>();
    } else if constexpr (zpp::bits::concepts::tuple<U>) {
        return tuple_needs_meta_context<U>(std::make_index_sequence<std::tuple_size_v<U>>{});
    } else if constexpr (zpp::bits::concepts::variant<U>) {
        return variant_meta_traits<U>::needs_context;
    } else if constexpr (zpp::bits::concepts::has_serialize<U> ||
                         (zpp::bits::concepts::unspecialized<U> && std::is_aggregate_v<U>)) {
        if constexpr (requires {
                          zpp::bits::access::visit_members_types<U>([]<typename... Ms>() {
                              return std::bool_constant<(needs_meta_context<Ms>() || ...)>{};
                          });
                      }) {
            return decltype(zpp::bits::access::visit_members_types<U>([]<typename... Ms>() {
                return std::bool_constant<(needs_meta_context<Ms>() || ...)>{};
            }))::value;
        } else {
            return false;
        }
    } else {
        return false;
    }
}

}  // namespace detail

template <typename... Items>
zpp::bits::errc MetaArchiveOut::operator()(Items&&... items) {
    zpp::bits::errc err{};
    (void)((zpp::bits::failure(err = write_one(items))) || ...);
    return err;
}

template <typename Tuple, std::size_t... Is>
zpp::bits::errc MetaArchiveOut::write_tuple(const Tuple& tup, std::index_sequence<Is...>) {
    return (*this)(std::get<Is>(tup)...);
}

template <typename T>
zpp::bits::errc MetaArchiveOut::write_one(const T& item) {
    using U = std::remove_cvref_t<T>;
    if constexpr (!detail::needs_meta_context<U>()) {
        return (*m_out)(item);
    } else if constexpr (meta_access::has_contextual_serialize<U>()) {
        return meta_access::serialize(*this, item, *m_server);
    } else if constexpr (zpp::bits::concepts::optional<U>) {
        if (!item.has_value()) return (*m_out)(std::byte{0});
        return (*this)(std::byte{1}, *item);
    } else if constexpr (zpp::bits::concepts::associative_container<U>) {
        if (item.size() > (std::numeric_limits<zpp::bits::default_size_type>::max)()) {
            return std::errc::value_too_large;
        }
        const auto count = static_cast<zpp::bits::default_size_type>(item.size());
        if (auto err = (*m_out)(count); zpp::bits::failure(err)) return err;
        for (const auto& entry : item) {
            if constexpr (requires { typename U::mapped_type; }) {
                if (auto err = (*this)(entry.first, entry.second); zpp::bits::failure(err)) return err;
            } else {
                if (auto err = (*this)(entry); zpp::bits::failure(err)) return err;
            }
        }
        return {};
    } else if constexpr (zpp::bits::concepts::container<U>) {
        if constexpr (requires(U c) { c.resize(1); }) {
            if (item.size() > (std::numeric_limits<zpp::bits::default_size_type>::max)()) {
                return std::errc::value_too_large;
            }
            const auto count = static_cast<zpp::bits::default_size_type>(item.size());
            if (auto err = (*m_out)(count); zpp::bits::failure(err)) return err;
        }
        for (const auto& elem : item) {
            if (auto err = (*this)(elem); zpp::bits::failure(err)) return err;
        }
        return {};
    } else if constexpr (zpp::bits::concepts::tuple<U>) {
        return write_tuple(item, std::make_index_sequence<std::tuple_size_v<U>>{});
    } else if constexpr (zpp::bits::concepts::variant<U>) {
        const auto index = item.index();
        if (index == std::variant_npos) return std::errc::invalid_argument;
        if (auto err = (*m_out)(zpp::bits::traits::variant<U>::id(index)); zpp::bits::failure(err)) return err;
        return std::visit([this](const auto& alt) { return (*this)(alt); }, item);
    } else {
        return zpp::bits::access::visit_members(
            item, [this](const auto&... members) { return (*this)(members...); });
    }
}

template <typename... Items>
zpp::bits::errc MetaArchiveIn::operator()(Items&... items) {
    zpp::bits::errc err{};
    (void)((zpp::bits::failure(err = read_one(items))) || ...);
    return err;
}

template <typename Tuple, std::size_t... Is>
zpp::bits::errc MetaArchiveIn::read_tuple(Tuple& tup, std::index_sequence<Is...>) {
    return (*this)(std::get<Is>(tup)...);
}

template <typename Variant, std::size_t... Is>
zpp::bits::errc MetaArchiveIn::read_variant_alt(Variant& var, std::size_t index, std::index_sequence<Is...>) {
    zpp::bits::errc err{};
    auto try_alt = [&]<std::size_t I>() {
        if (index != I) return false;
        using Alt = std::variant_alternative_t<I, Variant>;
        if (var.index() != I) var.template emplace<Alt>();
        err = (*this)(*std::get_if<I>(&var));
        return true;
    };
    (void)(try_alt.template operator()<Is>() || ...);
    return err;
}

template <typename T>
zpp::bits::errc MetaArchiveIn::read_one(T& item) {
    using U = std::remove_cvref_t<T>;
    if constexpr (!detail::needs_meta_context<U>()) {
        return (*m_in)(item);
    } else if constexpr (meta_access::has_contextual_serialize<U>()) {
        return meta_access::serialize(*this, item, *m_server);
    } else if constexpr (zpp::bits::concepts::optional<U>) {
        using Value = std::remove_reference_t<decltype(*item)>;
        std::byte has_value{};
        if (auto err = (*m_in)(has_value); zpp::bits::failure(err)) return err;
        if (!bool(has_value)) {
            item = std::nullopt;
            return {};
        }
        if constexpr (std::is_default_constructible_v<Value>) {
            if (!item) item.emplace();
            return (*this)(*item);
        } else {
            alignas(Value) std::byte storage[sizeof(Value)];
            auto obj = zpp::bits::access::placement_new<Value>(std::addressof(storage));
            zpp::bits::destructor_guard guard{*obj};
            if (auto err = (*this)(*obj); zpp::bits::failure(err)) return err;
            item = std::move(*obj);
            return {};
        }
    } else if constexpr (zpp::bits::concepts::associative_container<U>) {
        zpp::bits::default_size_type count = 0;
        if (auto err = (*m_in)(count); zpp::bits::failure(err)) return err;
        item.clear();
        for (std::size_t i = 0; i < count; ++i) {
            if constexpr (requires { typename U::mapped_type; }) {
                std::pair<typename U::key_type, typename U::mapped_type> entry{};
                if (auto err = (*this)(entry); zpp::bits::failure(err)) return err;
                item.insert(std::move(entry));
            } else {
                typename U::value_type entry{};
                if (auto err = (*this)(entry); zpp::bits::failure(err)) return err;
                item.insert(std::move(entry));
            }
        }
        return {};
    } else if constexpr (zpp::bits::concepts::container<U>) {
        if constexpr (requires(U c) { c.resize(1); }) {
            zpp::bits::default_size_type count = 0;
            if (auto err = (*m_in)(count); zpp::bits::failure(err)) return err;
            item.clear();
            for (std::size_t i = 0; i < count; ++i) {
                typename U::value_type elem{};
                if (auto err = (*this)(elem); zpp::bits::failure(err)) return err;
                item.push_back(std::move(elem));
            }
            return {};
        } else {
            for (auto& elem : item) {
                if (auto err = (*this)(elem); zpp::bits::failure(err)) return err;
            }
            return {};
        }
    } else if constexpr (zpp::bits::concepts::tuple<U>) {
        return read_tuple(item, std::make_index_sequence<std::tuple_size_v<U>>{});
    } else if constexpr (zpp::bits::concepts::variant<U>) {
        typename zpp::bits::traits::variant<U>::id_type id{};
        if (auto err = (*m_in)(id); zpp::bits::failure(err)) return err;
        const auto index = zpp::bits::traits::variant<U>::index(id);
        if (index >= std::variant_size_v<U>) return std::errc::bad_message;
        return read_variant_alt(item, index, std::make_index_sequence<std::variant_size_v<U>>{});
    } else {
        return zpp::bits::access::visit_members(item, [this](auto&... members) { return (*this)(members...); });
    }
}

/** @brief Concept satisfied by any type serializable into `.meta` bytes (either
 *  directly via `zpp::bits` or contextually with `const AssetServer&` via `meta_access`):
 *  - types with a contextual or `zpp::bits` serialize hook
 *  - containers, tuple-like types, `std::variant`, `std::optional`, fixed arrays
 *  - empty types (`std::is_empty_v`, including `EmptySettings`)
 *  - byte-serializable fundamentals/enums
 *  - unspecialized aggregates / `members<N>` structs whose fields satisfy `is_settings`
 *  All must also be default-constructible. */
EPIX_EXPORT template <typename T>
concept is_settings = std::is_default_constructible_v<T> && detail::is_meta_serializable<T>();

/** @brief Engine-internal wrapper that makes any plain aggregate T a Settings subclass.
 *  Users define settings as plain aggregates (no inheritance required).
 *  The engine wraps them via this type for polymorphic storage. */
template <typename T>
struct SettingsImpl : Settings {
    T value{};
};

template <typename T>
std::optional<std::reference_wrapper<const T>> Settings::try_cast() const noexcept {
    if (auto* derived = dynamic_cast<const SettingsImpl<T>*>(this)) {
        return std::cref(derived->value);
    }
    return std::nullopt;
}
template <typename T>
std::optional<std::reference_wrapper<T>> Settings::try_cast() noexcept {
    if (auto* derived = dynamic_cast<SettingsImpl<T>*>(this)) {
        return std::ref(derived->value);
    }
    return std::nullopt;
}
template <typename T>
const T& Settings::cast() const {
    auto result = try_cast<T>();
    if (!result.has_value()) throw std::bad_cast();
    return result->get();
}
template <typename T>
T& Settings::cast() {
    auto result = try_cast<T>();
    if (!result.has_value()) throw std::bad_cast();
    return result->get();
}

EPIX_EXPORT template <typename LoaderSettings, typename ProcessSettings = EmptySettings>
struct AssetMeta;

EPIX_EXPORT template <typename LS, typename PS>
std::expected<AssetMeta<LS, PS>, std::errc> deserialize_asset_meta(std::span<const std::byte> bytes,
                                                                   const AssetServer& asset_server);

/** @brief Abstract base for type-erased asset metadata, analogous to bevy's AssetMetaDyn. */
EPIX_EXPORT struct AssetMetaDyn {
   protected:
    std::vector<std::shared_ptr<void>> m_retained_handles;

    template <typename LS, typename PS>
    friend std::expected<AssetMeta<LS, PS>, std::errc> deserialize_asset_meta(std::span<const std::byte> bytes,
                                                                              const AssetServer& asset_server);

   public:
    AssetMetaDyn()                                   = default;
    AssetMetaDyn(const AssetMetaDyn&)                = default;
    AssetMetaDyn(AssetMetaDyn&&) noexcept            = default;
    AssetMetaDyn& operator=(const AssetMetaDyn&)     = default;
    AssetMetaDyn& operator=(AssetMetaDyn&&) noexcept = default;
    virtual ~AssetMetaDyn()                          = default;
    /** @brief Get the loader name, if this meta specifies a Load action. */
    virtual std::optional<std::string_view> loader_name() const noexcept = 0;
    /** @brief Get the processor name, if this meta specifies a Process action. */
    virtual std::optional<std::string_view> processor_name() const noexcept = 0;
    /** @brief Get the action type. */
    virtual AssetActionType action_type() const noexcept = 0;
    /** @brief Get processed info (const), if available. */
    virtual const ProcessedInfo* processed_info() const noexcept = 0;
    /** @brief Get mutable reference to the stored ProcessedInfo optional.
     *  Matches bevy_asset's AssetMetaDyn::processed_info_mut. */
    virtual std::optional<ProcessedInfo>& processed_info_mut() noexcept = 0;
    /** @brief Get the loader settings, if this meta specifies a Load action. */
    virtual Settings* loader_settings() noexcept = 0;
    /** @brief Get the loader settings (const), if this meta specifies a Load action. */
    virtual const Settings* loader_settings() const noexcept = 0;
    /** @brief Get the processor settings, if this meta specifies a Process action.
     *  Matches bevy_asset's AssetMetaDyn::process_settings. */
    virtual Settings* process_settings() noexcept = 0;
    /** @brief Get the processor settings (const), if this meta specifies a Process action. */
    virtual const Settings* process_settings() const noexcept = 0;
    /** @brief Serialize this meta using the server that owns its asset references. */
    virtual std::expected<std::vector<std::byte>, std::errc> serialize_bytes(const AssetServer& asset_server) const = 0;
};

/** @brief Type alias for a function that mutates an AssetMetaDyn in place.
 *  Used to override loader/processor settings at handle creation time. */
EPIX_EXPORT using MetaTransform = std::function<void(AssetMetaDyn&)>;

/** @brief Concrete metadata for an asset, parameterised on loader and processor settings types.
 *  @tparam LoaderSettings  The aggregate settings type for the asset loader.
 *  @tparam ProcessSettings The aggregate settings type for the asset processor. */
EPIX_EXPORT template <typename LoaderSettings, typename ProcessSettings>
struct AssetMeta : AssetMetaDyn {
    /** @brief Meta format version string. */
    std::string meta_format_version = std::string(META_FORMAT_VERSION);
    /** @brief Optional information about prior processing. */
    std::optional<ProcessedInfo> processed;
    /** @brief The action to perform and its associated settings. */
    AssetActionType action = AssetActionType::Load;
    /** @brief Name of the loader (when action == Load). */
    std::string loader;
    /** @brief Loader-specific settings (wrapped in SettingsImpl for polymorphism). */
    SettingsImpl<LoaderSettings> loader_settings_storage{};
    /** @brief Name of the processor (when action == Process). */
    std::string processor;
    /** @brief Processor-specific settings (wrapped in SettingsImpl for polymorphism). */
    SettingsImpl<ProcessSettings> processor_settings_storage{};

    std::optional<std::string_view> loader_name() const noexcept override {
        if (action == AssetActionType::Load) return loader;
        return std::nullopt;
    }
    std::optional<std::string_view> processor_name() const noexcept override {
        if (action == AssetActionType::Process) return processor;
        return std::nullopt;
    }
    AssetActionType action_type() const noexcept override { return action; }
    const ProcessedInfo* processed_info() const noexcept override {
        return processed.has_value() ? &processed.value() : nullptr;
    }
    std::optional<ProcessedInfo>& processed_info_mut() noexcept override { return processed; }
    Settings* loader_settings() noexcept override {
        if (action == AssetActionType::Load) return &loader_settings_storage;
        return nullptr;
    }
    const Settings* loader_settings() const noexcept override {
        if (action == AssetActionType::Load) return &loader_settings_storage;
        return nullptr;
    }
    Settings* process_settings() noexcept override {
        if (action == AssetActionType::Process) return &processor_settings_storage;
        return nullptr;
    }
    const Settings* process_settings() const noexcept override {
        if (action == AssetActionType::Process) return &processor_settings_storage;
        return nullptr;
    }
    std::expected<std::vector<std::byte>, std::errc> serialize_bytes(const AssetServer& asset_server) const override {
        return serialize_asset_meta(*this, asset_server);
    }
};

/** @brief Creates a MetaTransform that downcasts the loader settings to SettingsImpl<S>
 *  and applies the given mutator function to the wrapped value.
 *  Matches bevy_asset's loader_settings_meta_transform. */
template <typename S>
MetaTransform loader_settings_meta_transform(std::function<void(S&)> settings_fn) {
    return [settings_fn = std::move(settings_fn)](AssetMetaDyn& meta) {
        if (auto* s = meta.loader_settings()) {
            if (auto* concrete = dynamic_cast<SettingsImpl<S>*>(s)) {
                settings_fn(concrete->value);
            } else {
                spdlog::error("Configured settings type does not match AssetLoader settings type");
            }
        }
    };
}

/** @brief Minimal action descriptor parsed from a bare .meta file.
 *  Only contains the discriminant (load/process/ignore) and the loader/processor name.
 *  Matches bevy_asset's AssetActionMinimal. */
EPIX_EXPORT struct AssetActionMinimal {
    /** @brief The kind of action this meta record specifies. */
    AssetActionType action = AssetActionType::Load;
    /** @brief The loader type name when action == Load; empty otherwise. */
    std::string loader;
    /** @brief The processor type name when action == Process; empty otherwise. */
    std::string processor;
};

/** @brief Minimal meta record sufficient to identify the loader or processor for an asset path.
 *  Used when deserializing .meta files before full settings are needed.
 *  Matches bevy_asset's AssetMetaMinimal. */
EPIX_EXPORT struct AssetMetaMinimal {
    /** @brief Meta format version string as stored in the .meta file. */
    std::string meta_format_version;
    /** @brief The minimal action information. */
    AssetActionMinimal asset;
};

// ---------------------------------------------------------------------------
// Binary serialize/deserialize helpers
// ---------------------------------------------------------------------------

/** @brief Serialize an AssetMetaMinimal to a byte vector using zpp::bits. */
EPIX_EXPORT EPIX_API std::expected<std::vector<std::byte>, std::errc> serialize_meta_minimal(
    const AssetMetaMinimal& minimal);

/** @brief Deserialize an AssetMetaMinimal from a byte span using zpp::bits. */
EPIX_EXPORT EPIX_API std::expected<AssetMetaMinimal, std::errc> deserialize_meta_minimal(
    std::span<const std::byte> bytes);

/** @brief Overload accepting a std::vector<std::byte>. */
EPIX_EXPORT inline std::expected<AssetMetaMinimal, std::errc> deserialize_meta_minimal(
    const std::vector<std::byte>& bytes) {
    return deserialize_meta_minimal(std::span<const std::byte>(bytes.data(), bytes.size()));
}

/** @brief Serialize a full AssetMeta<LS,PS> to a byte vector.
 *  Pass the AssetServer that owns any asset references in the settings. */
EPIX_EXPORT template <typename LS, typename PS>
std::expected<std::vector<std::byte>, std::errc> serialize_asset_meta(const AssetMeta<LS, PS>& meta,
                                                                     const AssetServer& asset_server) {
    std::vector<std::byte> data;
    zpp::bits::out<std::vector<std::byte>> raw_out{data};
    MetaArchiveOut out{raw_out, asset_server};
    auto result = out(meta.meta_format_version, meta.processed, meta.action, meta.loader,
                      meta.loader_settings_storage.value, meta.processor, meta.processor_settings_storage.value);
    if (zpp::bits::failure(result)) return std::unexpected(static_cast<std::errc>(result));
    data.resize(raw_out.position());
    return data;
}

/** @brief Deserialize a full AssetMeta<LS,PS> from a byte span.
 *  Pass the AssetServer used to resolve persisted asset references in the settings. */
EPIX_EXPORT template <typename LS, typename PS>
std::expected<AssetMeta<LS, PS>, std::errc> deserialize_asset_meta(std::span<const std::byte> bytes,
                                                                   const AssetServer& asset_server) {
    AssetMeta<LS, PS> meta;
    detail::MetaHandleRetentionScope retention_scope(asset_server, meta.m_retained_handles);
    zpp::bits::in<std::span<const std::byte>> raw_in(bytes);
    MetaArchiveIn in{raw_in, asset_server};
    auto result = in(meta.meta_format_version, meta.processed, meta.action, meta.loader,
                     meta.loader_settings_storage.value, meta.processor, meta.processor_settings_storage.value);
    if (zpp::bits::failure(result)) return std::unexpected(static_cast<std::errc>(result));
    return meta;
}

/** @brief Extract only the ProcessedInfo from serialized AssetMeta bytes.
 *  Reads just the first two fields (version + processed) and stops, which is
 *  valid with zpp::bits sequential deserialization.  Used during processor
 *  start-up to restore the stored hash without needing to know the settings types.
 *  Matches bevy_asset's ProcessedInfoMinimal concept. */
EPIX_EXPORT EPIX_API std::expected<std::optional<ProcessedInfo>, std::errc> deserialize_processed_info(
    std::span<const std::byte> bytes);

/** @brief Overload accepting std::vector<std::byte>. */
EPIX_EXPORT inline std::expected<std::optional<ProcessedInfo>, std::errc> deserialize_processed_info(
    const std::vector<std::byte>& bytes) {
    return deserialize_processed_info(std::span<const std::byte>(bytes.data(), bytes.size()));
}

// ---------------------------------------------------------------------------
// Asset hashing utilities
// Matches bevy_asset's get_asset_hash / get_full_asset_hash.
// Uses a simple streaming 32-byte hash (4 x 64-bit lanes, FNV-inspired) since
// BLAKE3 is not available as a standalone dependency.  The format is internal
// to epix_engine and does not need to interoperate with bevy's binary format.
// ---------------------------------------------------------------------------

/** @brief Compute a 32-byte asset hash from meta bytes + asset reader contents.
 *  NOTE: changing the hashing algorithm requires a META_FORMAT_VERSION bump.
 *  Matches bevy_asset's get_asset_hash. */
EPIX_API STDEXEC::task<AssetHash> get_asset_hash(std::span<const std::byte> meta_bytes, Reader& reader);

/** @brief Compute the full_hash by chaining an asset hash with all dependency full_hashes.
 *  Matches bevy_asset's get_full_asset_hash. */
EPIX_API AssetHash get_full_asset_hash(AssetHash asset_hash, const std::vector<AssetHash>& dependency_hashes);

}  // namespace epix::assets
