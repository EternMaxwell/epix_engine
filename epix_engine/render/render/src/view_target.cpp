#include <array>
#include <epix/color.hpp>
#include <epix/render/schedule.hpp>
#include <epix/render/view_target.hpp>
#include <epix/render/window.hpp>
#include <epix/utils/variant_visitor.hpp>
#include <unordered_map>

#include "camera_systems.hpp"

namespace epix::render::view {
namespace {
using namespace ecs;
using render_resource::CachedTexture;
using render_resource::TextureCache;
using TargetId = ::epix::camera::RenderTargetId;

wgpu::RenderPassColorAttachment make_color_attachment(const wgpu::TextureView& view,
                                                      std::optional<glm::vec4> clear_color) {
    auto attachment = wgpu::RenderPassColorAttachment{}
                          .setView(view)
                          .setDepthSlice(~0u)
                          .setLoadOp(clear_color ? wgpu::LoadOp::eClear : wgpu::LoadOp::eLoad)
                          .setStoreOp(wgpu::StoreOp::eStore);
    if (clear_color)
        attachment.setClearValue(wgpu::Color(clear_color->r, clear_color->g, clear_color->b, clear_color->a));
    return attachment;
}
}  // namespace

struct OutputColorAttachment::State {
    State(wgpu::TextureView view, wgpu::TextureFormat format) : view(std::move(view)), format(format) {}

    wgpu::TextureView view;
    wgpu::TextureFormat format;
    std::atomic<bool> written{false};
};

OutputColorAttachment::OutputColorAttachment(wgpu::TextureView view, wgpu::TextureFormat format)
    : state_(std::make_shared<State>(std::move(view), format)) {}

const wgpu::TextureView& OutputColorAttachment::view() const noexcept { return state_->view; }
wgpu::TextureFormat OutputColorAttachment::format() const noexcept { return state_->format; }

wgpu::RenderPassColorAttachment OutputColorAttachment::color_attachment(std::optional<glm::vec4> clear_color) const {
    if (!clear_color) {
        mark_as_written();
    } else if (state_->written.exchange(true, std::memory_order_relaxed)) {
        clear_color.reset();
    }
    return make_color_attachment(state_->view, clear_color);
}

void OutputColorAttachment::mark_as_written() const noexcept { state_->written.store(true, std::memory_order_relaxed); }
bool OutputColorAttachment::was_written() const noexcept { return state_->written.load(std::memory_order_relaxed); }

// Share the intermediate textures and selector within one frame's camera group.
// Clear policy remains per camera, while the final output has a separate first-use state.
struct ViewTarget::MainTextures {
    MainTextures(const TextureCache& cache,
                 glm::uvec2 size,
                 wgpu::TextureFormat format,
                 wgpu::TextureUsage usage,
                 std::uint32_t sample_count)
        : format(format), sample_count(sample_count) {
        auto descriptor = wgpu::TextureDescriptor{}
                              .setSize({size.x, size.y, 1})
                              .setDimension(wgpu::TextureDimension::e2D)
                              .setMipLevelCount(1)
                              .setSampleCount(1)
                              .setFormat(format)
                              .setUsage(usage);
        images = {cache.get(descriptor.setLabel("main_texture_a")), cache.get(descriptor.setLabel("main_texture_b"))};
        // Both resolve targets share one multisampled attachment.
        if (sample_count > 1) {
            msaa = cache.get(descriptor.setLabel("main_texture_sampled")
                                 .setSampleCount(sample_count)
                                 .setUsage(wgpu::TextureUsage::eRenderAttachment));
        }
    }

    std::array<CachedTexture, 2> images;
    std::optional<CachedTexture> msaa;
    wgpu::TextureFormat format;
    std::uint32_t sample_count;
    std::atomic<std::uint32_t> index{0};
};

ViewTarget::ViewTarget(std::shared_ptr<MainTextures> main,
                       OutputColorAttachment output,
                       std::optional<glm::vec4> clear_color)
    : main_(std::move(main)), output_(std::move(output)), clear_color_(clear_color) {}

ViewTarget::ViewTarget(ViewTarget&& other) noexcept
    : main_(std::move(other.main_)),
      output_(std::move(other.output_)),
      clear_color_(other.clear_color_),
      used_main_(other.used_main_.load(std::memory_order_relaxed)) {}

ViewTarget& ViewTarget::operator=(ViewTarget&& other) noexcept {
    main_        = std::move(other.main_);
    output_      = std::move(other.output_);
    clear_color_ = other.clear_color_;
    used_main_.store(other.used_main_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return *this;
}

const wgpu::Texture& ViewTarget::main_texture() const noexcept {
    return main_->images[main_->index.load(std::memory_order_relaxed)].texture;
}
const wgpu::TextureView& ViewTarget::main_texture_view() const noexcept {
    return main_->images[main_->index.load(std::memory_order_relaxed)].default_view;
}
wgpu::TextureFormat ViewTarget::main_texture_format() const noexcept { return main_->format; }
std::uint32_t ViewTarget::color_attachment_sample_count() const noexcept { return main_->sample_count; }

wgpu::RenderPassColorAttachment ViewTarget::main_attachment(bool multisampled) const {
    const auto i         = main_->index.load(std::memory_order_relaxed);
    const auto bit       = 1u << i;
    const auto& resolved = main_->images[i].default_view;
    auto clear           = clear_color_;
    if (clear && (used_main_.fetch_or(bit, std::memory_order_relaxed) & bit)) clear.reset();
    if (multisampled && main_->msaa)
        return make_color_attachment(main_->msaa->default_view, clear).setResolveTarget(resolved);
    return make_color_attachment(resolved, clear);
}

wgpu::RenderPassColorAttachment ViewTarget::get_color_attachment() const { return main_attachment(true); }
wgpu::RenderPassColorAttachment ViewTarget::get_unsampled_color_attachment() const { return main_attachment(false); }

ViewTarget::PostProcessWrite ViewTarget::post_process_write() const {
    const auto source      = main_->index.fetch_xor(1, std::memory_order_relaxed);
    const auto destination = source ^ 1u;
    if (clear_color_) used_main_.fetch_or(1u << destination, std::memory_order_relaxed);
    return {main_->images[source], main_->images[destination]};
}

// Prepare one output per normalized target: cameras share first-write and present state.
// Extension systems may replace an entry in Create, before Gather.
void detail::prepare_view_attachments(Res<window::ExtractedWindows> windows,
                                      Res<texture::ManualTextureViews> manual,
                                      Query<const camera::ExtractedCamera&, With<ExtractedView>> cameras,
                                      ResMut<ViewTargetAttachments> outputs) {
    for (const auto& cam : cameras.iter()) {
        if (!cam.target) continue;
        const auto id = cam.target->identity();
        if (outputs->attachments.contains(id)) continue;
        wgpu::TextureView view;
        wgpu::TextureFormat format = wgpu::TextureFormat::eUndefined;
        std::visit(utils::visitor{[&](const ::epix::window::NormalizedWindowRef& window) {
                                      if (auto it = windows->windows.find(window.entity());
                                          it != windows->windows.end()) {
                                          view   = it->second.swapchain_texture_view;
                                          format = it->second.swapchain_texture_view_format;
                                      }
                                  },
                                  [&](const ::epix::camera::ImageRenderTarget& image) {
                                      if (image.texture) {
                                          view   = image.texture.createView();
                                          format = image.texture.getFormat();
                                      }
                                  },
                                  [&](const ::epix::camera::ManualTextureViewHandle& handle) {
                                      if (auto it = manual->find(handle); it != manual->end()) {
                                          view   = it->second.texture_view;
                                          format = it->second.view_format;
                                      }
                                  },
                                  [](const ::epix::camera::NoColorTarget&) {}},
                   *cam.target);
        if (view) outputs->attachments.try_emplace(id, std::move(view), format);
    }
}

namespace {
// Group compatible cameras for this frame using the full target size, not the viewport.
struct MainTextureKey {
    TargetId target;
    glm::uvec2 size;
    wgpu::TextureFormat format;
    wgpu::TextureUsage usage;
    std::uint32_t sample_count;

    bool operator==(const MainTextureKey&) const = default;
};

struct MainTextureKeyHash {
    std::size_t operator()(const MainTextureKey& key) const noexcept {
        auto hash = ::epix::camera::RenderTargetIdHash{}(key.target);
        const auto combine = [&hash](std::size_t value) {
            hash ^= value + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        };
        combine(key.size.x);
        combine(key.size.y);
        combine(static_cast<std::size_t>(key.format));
        combine(static_cast<std::size_t>(key.usage));
        combine(key.sample_count);
        return hash;
    }
};

auto find_camera_output(const camera::ExtractedCamera& cam,
                        glm::uvec2 size,
                        const window::ExtractedWindows& windows,
                        const ViewTargetAttachments& outputs) {
    const auto end = outputs.attachments.end();
    if (!cam.target || !size.x || !size.y) return end;

    const auto output = outputs.attachments.find(cam.target->identity());
    if (output == end) return end;

    // Check the declared window's extent even if Create redirected the output.
    if (const auto* ref = std::get_if<::epix::window::NormalizedWindowRef>(&*cam.target)) {
        const auto window = windows.windows.find(ref->entity());
        if (window != windows.windows.end() &&
            size != glm::uvec2(window->second.physical_width, window->second.physical_height))
            return end;
    }
    return output;
}
}  // namespace

struct detail::ViewTargetSystems {
    using MainTextureUsages = ::epix::camera::CameraMainTextureUsages;
    using Cameras =
        Query<Item<Entity, const camera::ExtractedCamera&, const MainTextureUsages&, const Msaa&, Has<ViewTarget>>,
              With<ExtractedView>>;
    // Extraction can withdraw camera components while keeping the routed peer alive.
    using MissingCameraInputs =
        Or<Without<camera::ExtractedCamera>, Without<ExtractedView>, Without<MainTextureUsages>, Without<Msaa>>;
    using OrphanedTargets = Query<Entity, Filter<With<ViewTarget>, MissingCameraInputs>>;

    static void prepare(Commands commands,
                        Cameras cameras,
                        OrphanedTargets orphaned,
                        Res<::epix::camera::ClearColor> global_clear_color,
                        Res<TextureCache> cache,
                        Res<window::ExtractedWindows> windows,
                        Res<ViewTargetAttachments> outputs) {
        std::unordered_map<MainTextureKey, std::shared_ptr<ViewTarget::MainTextures>, MainTextureKeyHash> groups;
        for (auto entity : orphaned.iter()) commands.entity(entity).remove<ViewTarget>();
        for (auto&& [entity, cam, usage, msaa, has_target] : cameras.iter()) {
            const auto size   = cam.physical_target_size.value_or(glm::uvec2{0, 0});
            const auto output = find_camera_output(cam, size, *windows, *outputs);
            if (output == outputs->attachments.end()) {
                // An unavailable output invalidates this frame's ViewTarget; never render into last frame's window.
                if (has_target) commands.entity(entity).remove<ViewTarget>();
                continue;
            }
            const auto format = cam.hdr ? ViewTarget::TEXTURE_FORMAT_HDR : wgpu::TextureFormat::eRGBA8UnormSrgb;
            const auto count  = samples(msaa);
            auto [it, fresh]  = groups.try_emplace(MainTextureKey{output->first, size, format, usage.usage, count});
            if (fresh) it->second = std::make_shared<ViewTarget::MainTextures>(*cache, size, format, usage.usage, count);
            const auto clear = [&]() -> std::optional<glm::vec4> {
                if (std::holds_alternative<::epix::camera::ClearColorConfig::None>(cam.clear_color))
                    return std::nullopt;
                if (auto* custom = std::get_if<::epix::camera::ClearColorConfig::Custom>(&cam.clear_color))
                    return ::epix::color::LinearRgba(custom->color).vec4();
                return global_clear_color->to_linear_vec4();
            }();
            commands.entity(entity).insert(ViewTarget{it->second, output->second, clear});
        }
    }
};

void detail::install_view_targets(app::App& target) {
    target.add_systems(Render, into(detail::ViewTargetSystems::prepare).in_set(RenderSystems::Gather));
}
}  // namespace epix::render::view
