#pragma once

#ifndef EPIX_CXX_MODULE
#include <cassert>
#include <compare>
#include <concepts>
#include <epix/async_channel.hpp>
#include <epix/common.hpp>
#include <epix/utils.hpp>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#endif

#include <epix/assets/id.hpp>
#include <epix/assets/meta.hpp>
#include <epix/assets/path.hpp>

namespace epix::assets {
struct DestructionEvent {
    InternalAssetId id;
    bool asset_server_managed;
};
struct NonCopyNonMove {
    NonCopyNonMove()                                 = default;
    NonCopyNonMove(const NonCopyNonMove&)            = delete;
    NonCopyNonMove(NonCopyNonMove&&)                 = delete;
    NonCopyNonMove& operator=(const NonCopyNonMove&) = delete;
    NonCopyNonMove& operator=(NonCopyNonMove&&)      = delete;
};
struct StrongHandle : NonCopyNonMove {
    UntypedAssetId id;
    epix::async_channel::Sender<DestructionEvent> event_sender;
    std::optional<AssetPath> path;
    bool asset_server_managed;
    /// Modifies asset meta. Stored on the handle because it is:
    /// 1. configuration tied to the lifetime of a specific asset load
    /// 2. configuration that must be repeatable when the asset is hot-reloaded
    std::optional<MetaTransform> meta_transform;

    StrongHandle(const UntypedAssetId& id,
                 const epix::async_channel::Sender<DestructionEvent>& event_sender,
                 bool asset_server_managed                   = false,
                 const std::optional<AssetPath>& path        = std::nullopt,
                 std::optional<MetaTransform> meta_transform = std::nullopt);
    ~StrongHandle();
};
/** @brief Forward declaration. */
EPIX_EXPORT struct EPIX_API UntypedHandle;
/** @brief Forward declaration for make_strong. */
EPIX_EXPORT template <Asset T>
struct Assets;

/** @brief Error returned when converting an UntypedHandle to a typed Handle<T> of the wrong type.
 *  Matches bevy_asset's UntypedAssetConversionError. */
EPIX_EXPORT struct UntypedAssetConversionError {
    meta::type_index expected; /**< The TypeId that was requested. */
    meta::type_index found;    /**< The TypeId actually stored in this handle. */
};
/** @brief Typed handle to a loaded asset.
 *  A Handle is either *strong* (shared_ptr to StrongHandle, keeps the asset
 *  alive) or *weak* (holds only an AssetId, does not prevent unloading).
 *  @tparam T The concrete asset type. */
EPIX_EXPORT template <typename T>
struct Handle {
   private:
    std::variant<std::shared_ptr<StrongHandle>, AssetId<T>> ref;

    friend struct UntypedHandle;

   public:
    /** @brief Construct a strong handle from a shared StrongHandle pointer. */
    Handle(const std::shared_ptr<StrongHandle>& handle) noexcept : ref(handle) {}
    /** @brief Construct a weak handle from an AssetId. */
    Handle(const AssetId<T>& id) noexcept : ref(id) {}
    /** @brief Construct a weak handle from a UUID. */
    Handle(const uuids::uuid& id) noexcept(noexcept(AssetId<T>(id))) : ref(AssetId<T>(id)) {}
    /** @brief Construct from an UntypedHandle (throws on type mismatch). */
    Handle(const UntypedHandle& handle);
    /** @brief Move-construct from an UntypedHandle (throws on type mismatch). */
    Handle(UntypedHandle&& handle);

    /** @brief Non-owning handle to this type's assignable default asset. */
    Handle() noexcept : ref(AssetId<T>{}) {}
    Handle(const Handle& other)            = default;
    Handle(Handle&& other)                 = default;
    Handle& operator=(const Handle& other) = default;
    Handle& operator=(Handle&& other)      = default;

    /** @brief Assign from an UntypedHandle (throws on type mismatch). */
    Handle& operator=(const UntypedHandle& other);
    /** @brief Move-assign from an UntypedHandle (throws on type mismatch). */
    Handle& operator=(UntypedHandle&& other);

    /** @brief Assign from a bare AssetId, making this a weak handle. */
    Handle& operator=(const AssetId<T>& id) noexcept {
        ref = id;
        return *this;
    }
    /** @brief Assign from a StrongHandle pointer. */
    Handle& operator=(const std::shared_ptr<StrongHandle>& handle) {
        assert(handle != nullptr || handle->id.type == meta::type_id<T>{});
        if (!handle) {
            throw std::runtime_error("Cannot assign null StrongHandle to Handle.");
        }
        if (handle->id.type != meta::type_id<T>{}) {
            throw std::runtime_error(std::format("Cannot assign StrongHandle of type {} to Handle of type {}",
                                                 handle->id.type.short_name(), meta::type_id<T>::short_name()));
        }
        ref = handle;
        return *this;
    }

    /** @brief Compare asset identity, independently of ownership. */
    bool operator==(const Handle& other) const noexcept { return id() == other.id(); }
    /** @brief Order handles by their asset ids. */
    std::strong_ordering operator<=>(const Handle& other) const noexcept { return id() <=> other.id(); }
    /** @brief Compare typed/untyped identity without an implicit downcast.
     *  C++20 supplies the reversed operation; only an actual UntypedHandle matches. */
    template <std::same_as<UntypedHandle> U>
    bool operator==(const U& other) const noexcept;
    /** @brief Compare mixed handles by id; different asset types are unordered. */
    template <std::same_as<UntypedHandle> U>
    std::partial_ordering operator<=>(const U& other) const noexcept;
    /** @brief Check if this is a strong (reference-counted) handle. */
    bool is_strong() const noexcept { return std::holds_alternative<std::shared_ptr<StrongHandle>>(ref); }
    /** @brief Check if this is a weak (id-only) handle. */
    bool is_weak() const noexcept { return std::holds_alternative<AssetId<T>>(ref); }
    /** @brief Return a weak copy that holds only the id. */
    Handle<T> weak() const noexcept { return id(); }
    /** @brief Get the underlying asset id regardless of strong/weak status. */
    AssetId<T> id() const noexcept {
        return std::visit(
            utils::visitor{[](const std::shared_ptr<StrongHandle>& handle) { return handle->id.typed<T>(); },
                           [](const AssetId<T>& index) { return index; }},
            ref);
    }
    /** @brief Get the path associated with this asset, if available (only for strong handles). */
    std::optional<AssetPath> path() const {
        return std::visit(utils::visitor{[](const std::shared_ptr<StrongHandle>& handle) { return handle->path; },
                                         [](const AssetId<T>&) -> std::optional<AssetPath> { return std::nullopt; }},
                          ref);
    }
    /** @brief Convert this typed handle to an UntypedHandle. */
    UntypedHandle untyped() const noexcept;
    /** @brief Epix extension: upgrade an existing weak indexed handle.
     *  If already strong, does nothing. If weak and the asset is found in
     *  `assets`, upgrades to a strong reference-counted handle. UUID handles
     *  remain nonowning. Bevy 0.18 has no equivalent Handle::make_strong API. */
    void make_strong(Assets<T>& assets);
    /** @brief Implicit conversion to the underlying AssetId. */
    operator AssetId<T>() const noexcept { return id(); }
    /** @brief Visit this handle as an asset dependency.
     *  Matches bevy_asset's VisitAssetDependencies impl for Handle<A>. */
    void visit_dependencies(utils::function_ref<void(UntypedAssetId)> visit) const { visit(UntypedAssetId(id())); }
};

/** @brief Type-erased handle to an asset of any type.
 *  Works like Handle<T> but stores a type_index at runtime.
 *  Can be converted to Handle<T> via try_typed() / typed(). */
EPIX_EXPORT struct EPIX_API UntypedHandle {
   private:
    std::variant<std::shared_ptr<StrongHandle>, UntypedAssetId> ref;

    template <typename T>
    UntypedHandle(const std::variant<std::shared_ptr<StrongHandle>, AssetId<T>>& ref) {
        std::visit(utils::visitor{[this](const std::shared_ptr<StrongHandle>& handle) { this->ref = handle; },
                                  [this](const AssetId<T>& id) { this->ref = UntypedAssetId(id); }},
                   ref);
    }
    UntypedHandle(const std::variant<std::shared_ptr<StrongHandle>, UntypedAssetId>& ref) : ref(ref) {}

   public:
    /** @brief Construct a strong untyped handle from a StrongHandle pointer. */
    UntypedHandle(const std::shared_ptr<StrongHandle>& handle) noexcept : ref(handle) {}
    /** @brief Construct a weak untyped handle from an UntypedAssetId. */
    UntypedHandle(const UntypedAssetId& id) noexcept : ref(id) {}
    /** @brief Construct from a typed Handle, erasing the type. */
    template <typename T>
    UntypedHandle(const Handle<T>& handle) : UntypedHandle(handle.ref) {}

    UntypedHandle()                                = delete;
    UntypedHandle(const UntypedHandle&)            = default;
    UntypedHandle(UntypedHandle&&)                 = default;
    UntypedHandle& operator=(const UntypedHandle&) = default;
    UntypedHandle& operator=(UntypedHandle&&)      = default;

    /** @brief Assign from a StrongHandle pointer. */
    UntypedHandle& operator=(const std::shared_ptr<StrongHandle>& handle);
    /** @brief Assign from an UntypedAssetId, making this a weak handle. */
    UntypedHandle& operator=(const UntypedAssetId& id) noexcept {
        ref = id;
        return *this;
    }

    /** @brief Compare asset identity, including its type, independently of ownership. */
    bool operator==(const UntypedHandle& other) const noexcept { return id() == other.id(); }
    /** @brief Order ids within one asset type; different types are unordered. */
    std::partial_ordering operator<=>(const UntypedHandle& other) const noexcept {
        if (type_id() != other.type_id()) return std::partial_ordering::unordered;
        return id().id <=> other.id().id;
    }
    /** @brief Check if this is a strong (reference-counted) handle. */
    bool is_strong() const noexcept { return std::holds_alternative<std::shared_ptr<StrongHandle>>(ref); }
    /** @brief Check if this is a weak (id-only) handle. */
    bool is_weak() const noexcept { return std::holds_alternative<UntypedAssetId>(ref); }
    /** @brief Get the runtime type_index of the asset this handle refers to.
     *  Matches bevy_asset's UntypedHandle::type_id(). */
    meta::type_index type_id() const noexcept;
    /** @brief Alias for type_id(). */
    meta::type_index type() const noexcept { return type_id(); }
    /** @brief Get the type-erased id. */
    UntypedAssetId id() const noexcept;
    /** @brief Get the path associated with this asset, if available (only for strong handles). */
    std::optional<AssetPath> path() const;
    /** @brief Implicit conversion to UntypedAssetId. */
    operator UntypedAssetId() const noexcept { return id(); }
    /** @brief Return a weak copy holding only the id. */
    UntypedHandle weak() const noexcept { return id(); }
    /** @brief Visit this handle as an asset dependency.
     *  Matches bevy_asset's VisitAssetDependencies impl for UntypedHandle. */
    void visit_dependencies(utils::function_ref<void(UntypedAssetId)> visit) const { visit(id()); }
    /** @brief Get the meta transform associated with this handle, if any (strong handles only). */
    const MetaTransform* meta_transform() const noexcept;

    /** @brief Try to downcast to a typed Handle.
     *  @tparam T Expected asset type.
     *  @return The typed handle, or an UntypedAssetConversionError on type mismatch.
     *  Matches bevy_asset's UntypedHandle::try_typed. */
    template <typename T>
    std::expected<Handle<T>, UntypedAssetConversionError> try_typed() const {
        if (type() != meta::type_id<T>{}) {
            return std::unexpected(UntypedAssetConversionError{meta::type_id<T>{}, type()});
        }
        return std::visit(utils::visitor{[](const std::shared_ptr<StrongHandle>& handle) { return Handle<T>(handle); },
                                         [](const UntypedAssetId& id) { return Handle<T>(id.typed<T>()); }},
                          ref);
    }
    /** @brief Downcast to a typed Handle. Throws UntypedAssetConversionError on type mismatch.
     *  @tparam T Expected asset type. */
    template <typename T>
    Handle<T> typed() const {
        auto result = try_typed<T>();
        if (!result) throw result.error();
        return *result;
    }
    /** @brief Converts to a typed Handle without checking the type.
     *  Matches bevy_asset's UntypedHandle::typed_unchecked<A>(). */
    template <typename T>
    Handle<T> typed_unchecked() const noexcept {
        return std::visit(utils::visitor{[](const std::shared_ptr<StrongHandle>& handle) { return Handle<T>(handle); },
                                         [](const UntypedAssetId& id) { return Handle<T>(AssetId<T>(id.id)); }},
                          ref);
    }
    /** @brief Converts to a typed Handle. Asserts type match in debug builds only.
     *  Matches bevy_asset's UntypedHandle::typed_debug_checked<A>(). */
    template <typename T>
    Handle<T> typed_debug_checked() const noexcept {
        assert(type_id() == meta::type_id<T>{} && "UntypedHandle type does not match target Handle<T> type");
        return typed_unchecked<T>();
    }

    template <typename T>
    friend struct Handle;
};

template <typename T>
template <std::same_as<UntypedHandle> U>
bool Handle<T>::operator==(const U& other) const noexcept {
    return id() == other.id();
}

template <typename T>
template <std::same_as<UntypedHandle> U>
std::partial_ordering Handle<T>::operator<=>(const U& other) const noexcept {
    const auto other_id = other.id();
    if (other_id.type != meta::type_id<T>{}) return std::partial_ordering::unordered;
    return id() <=> AssetId<T>(other_id.id);
}

template <typename T>
Handle<T>::Handle(const UntypedHandle& handle) {
    if (handle.type() != meta::type_id<T>{}) {
        throw std::runtime_error(std::format("{} cannot be constructed from UntypedHandle of type {}",
                                             meta::type_id<T>::short_name(), handle.type().short_name()));
    }
    std::visit(utils::visitor{[this](const std::shared_ptr<StrongHandle>& strong_handle) { ref = strong_handle; },
                              [this](const UntypedAssetId& id) { ref = id.typed<T>(); }},
               handle.ref);
}
template <typename T>
UntypedHandle Handle<T>::untyped() const noexcept {
    return UntypedHandle(*this);
}
template <typename T>
Handle<T>::Handle(UntypedHandle&& handle) {
    if (handle.type() != meta::type_id<T>{}) {
        throw std::runtime_error(std::format("{} cannot be constructed from UntypedHandle of type {}",
                                             meta::type_id<T>::short_name(), handle.type().short_name()));
    }
    std::visit(utils::visitor{[this](std::shared_ptr<StrongHandle>&& strong_handle) { ref = std::move(strong_handle); },
                              [this](UntypedAssetId&& id) { ref = id.typed<T>(); }},
               std::move(handle.ref));
}
template <typename T>
Handle<T>& Handle<T>::operator=(const UntypedHandle& other) {
    if (other.type() != meta::type_id<T>{}) {
        throw std::runtime_error(std::format("{} cannot be constructed from UntypedHandle of type {}",
                                             meta::type_id<T>::short_name(), other.type().short_name()));
    }
    std::visit(utils::visitor{[this](const std::shared_ptr<StrongHandle>& strong_handle) { ref = strong_handle; },
                              [this](const UntypedAssetId& id) { ref = id.typed<T>(); }},
               other.ref);
    return *this;
}
template <typename T>
Handle<T>& Handle<T>::operator=(UntypedHandle&& other) {
    if (other.type() != meta::type_id<T>{}) {
        throw std::runtime_error(std::format("{} cannot be constructed from UntypedHandle of type {}",
                                             meta::type_id<T>::short_name(), other.type().short_name()));
    }
    std::visit(utils::visitor{[this](std::shared_ptr<StrongHandle>&& strong_handle) { ref = std::move(strong_handle); },
                              [this](UntypedAssetId&& id) { ref = id.typed<T>(); }},
               std::move(other.ref));
    return *this;
}

EPIX_EXPORT struct EPIX_API HandleProvider {
   private:
    AssetIndexAllocator index_allocator;
    epix::async_channel::Sender<DestructionEvent> event_sender;
    epix::async_channel::Receiver<DestructionEvent> event_receiver;
    meta::type_index type;

    friend struct AssetInfos;
    friend struct AssetServer;
    template <Asset T>
    friend struct Assets;

   public:
    HandleProvider(const meta::type_index& type);
    HandleProvider(const HandleProvider&)            = delete;
    HandleProvider(HandleProvider&&)                 = delete;
    HandleProvider& operator=(const HandleProvider&) = delete;
    HandleProvider& operator=(HandleProvider&&)      = delete;

    UntypedHandle reserve() const;
    std::shared_ptr<StrongHandle> get_handle(const InternalAssetId& id,
                                             bool asset_server_managed,
                                             const std::optional<AssetPath>& path,
                                             std::optional<MetaTransform> meta_transform = std::nullopt) const;
    std::shared_ptr<StrongHandle> reserve(bool asset_server_managed,
                                          const std::optional<AssetPath>& path,
                                          std::optional<MetaTransform> meta_transform = std::nullopt) const;
};

/** @brief Concept for asset types that can report their asset handle dependencies.
 *  Matches bevy_asset's VisitAssetDependencies trait.
 *  Types satisfying this concept must implement visit_dependencies(visitor). */
EPIX_EXPORT template <typename T>
concept VisitAssetDependencies = requires(const T& t, utils::function_ref<void(UntypedAssetId)> visit) {
    { t.visit_dependencies(visit) } -> std::same_as<void>;
};

/** @brief Construct a Handle<T> from a UUID string literal.
 *  Equivalent to Bevy's uuid_handle! macro.
 *  @tparam T  The asset type the handle is associated with.
 *  @param uuid_str  A UUID string in standard 8-4-4-4-12 hex format, e.g. "00000000-0000-0000-0000-000000000001".
 *  @return A weak Handle<T> identifying the asset by UUID. Throws std::invalid_argument on invalid format. */
EPIX_EXPORT template <typename T>
Handle<T> uuid_handle(std::string_view uuid_str) {
    auto parsed = uuids::uuid::from_string(uuid_str);
    if (!parsed) {
        throw std::invalid_argument(std::string("uuid_handle: invalid UUID string: ") + std::string(uuid_str));
    }
    return Handle<T>(*parsed);
}

}  // namespace epix::assets

EPIX_EXPORT namespace std {
    template <typename T>
    struct hash<epix::assets::Handle<T>> {
        std::size_t operator()(const epix::assets::Handle<T>& handle) const noexcept {
            return std::hash<epix::assets::AssetId<T>>{}(handle.id());
        }
    };

    template <>
    struct hash<epix::assets::UntypedHandle> {
        std::size_t operator()(const epix::assets::UntypedHandle& handle) const noexcept {
            return std::hash<epix::assets::UntypedAssetId>{}(handle.id());
        }
    };
}  // namespace std
