export module vrento:resource_registry.graphics;
import rstd;
import :resource;
import :texture.core;
import :vulkan.api;
export import :vulkan.driver_cache;

import :resource_registry.descriptor;
import :resource_registry.graphics_probe;
import :resource_registry.resource_key;

using rstd::collections::HashMap;
using rstd::sync::Arc;
using rstd::sync::Weak;
using namespace rstd::prelude;
using namespace vrento::vulkan;

export namespace vrento::resource_registry
{

struct PipelineLayoutRequest {
    Vec<DescriptorSetInfo>   descriptor_sets;
    Vec<VkPushConstantRange> push_constants;

    auto clone() const -> PipelineLayoutRequest {
        auto cloned_sets = Vec<DescriptorSetInfo>::with_capacity(descriptor_sets.len());
        for (const auto& descriptor_set : descriptor_sets) {
            cloned_sets.push(descriptor_set.clone());
        }
        auto cloned_ranges = Vec<VkPushConstantRange>::with_capacity(push_constants.len());
        for (const auto& range : push_constants) {
            auto copied = range;
            cloned_ranges.push(rstd::move(copied));
        }
        return PipelineLayoutRequest {
            .descriptor_sets = rstd::move(cloned_sets),
            .push_constants  = rstd::move(cloned_ranges),
        };
    }
};

struct PipelinePushConstantSchema {
    rstd::uint32_t stage_flags {};
    rstd::uint32_t offset {};
    rstd::uint32_t size {};

    friend bool operator==(const PipelinePushConstantSchema&,
                           const PipelinePushConstantSchema&) = default;
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<Copy, vrento::resource_registry::PipelinePushConstantSchema> {};

} // namespace rstd

export namespace vrento::resource_registry
{

struct PipelineLayoutSchema {
    Vec<resource::DescriptorLayoutHandle> descriptor_layouts;
    Vec<PipelinePushConstantSchema>       push_constants;

    auto clone() const -> PipelineLayoutSchema {
        return PipelineLayoutSchema {
            .descriptor_layouts = descriptor_layouts.clone(),
            .push_constants     = push_constants.clone(),
        };
    }

    friend bool operator==(const PipelineLayoutSchema&, const PipelineLayoutSchema&) = default;
};

struct PipelineLayoutResourceEntry {
    resource::PipelineLayoutHandle        handle;
    Vec<resource::DescriptorLayoutHandle> descriptor_layouts;
    Vec<PipelinePushConstantSchema>       push_constants;
    rstd::uint64_t                        push_constant_identity {};
    vvk::PipelineLayout                   layout;
};

struct PipelineLayoutResult {
    resource::PipelineLayoutHandle   handle;
    Arc<PipelineLayoutResourceEntry> physical;
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::resource_registry::PipelineLayoutSchema>
    : ImplBase<vrento::resource_registry::PipelineLayoutSchema> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& schema = this->self();
        hash::hash_into(schema.descriptor_layouts.len(), state);
        for (const auto& layout : schema.descriptor_layouts) hash::hash_into(layout, state);
        hash::hash_into(schema.push_constants.len(), state);
        for (const auto& range : schema.push_constants) {
            hash::hash_into(range.stage_flags, state);
            hash::hash_into(range.offset, state);
            hash::hash_into(range.size, state);
        }
    }
};

} // namespace rstd

export namespace vrento::resource_registry
{

class PipelineLayoutRegistry {
public:
    auto Ensure(const Device& device, const PipelineLayoutRequest& request,
                DescriptorLayoutRegistry& descriptor_layouts)
        -> Result<PipelineLayoutResult, resource::ResourceError> {
        auto vk_layouts = Vec<VkDescriptorSetLayout>::with_capacity(request.descriptor_sets.len());
        auto layout_handles =
            Vec<resource::DescriptorLayoutHandle>::with_capacity(request.descriptor_sets.len());
        for (const auto& descriptor_set : request.descriptor_sets) {
            auto ensured = descriptor_layouts.Ensure(device, descriptor_set);
            if (ensured.is_err()) return Err(rstd::move(ensured).unwrap_err_unchecked());
            auto handle   = rstd::move(ensured).unwrap_unchecked();
            auto resolved = descriptor_layouts.Resolve(handle);
            if (resolved.is_none()) {
                return Err(resource::ResourceError {
                    .kind    = resource::ResourceErrorKind::MissingDefinition,
                    .message = rstd::format("descriptor layout unavailable"),
                });
            }
            layout_handles.push(resource::DescriptorLayoutHandle {
                .index      = handle.index,
                .generation = handle.generation,
            });
            auto vk_layout = *(**resolved).layout;
            vk_layouts.push(rstd::move(vk_layout));
        }

        auto push_constants =
            Vec<PipelinePushConstantSchema>::with_capacity(request.push_constants.len());
        for (const auto& range : request.push_constants) {
            if (range.stageFlags == 0 || range.size == 0) {
                return Err(resource::ResourceError {
                    .kind    = resource::ResourceErrorKind::Invalid,
                    .message = rstd::format("invalid pipeline push constant range"),
                });
            }
            push_constants.push(PipelinePushConstantSchema {
                .stage_flags = range.stageFlags,
                .offset      = range.offset,
                .size        = range.size,
            });
        }
        rstd::slice_::sort_unstable_by(push_constants.as_mut_slice().as_mut_ref(),
                                       [](const auto& lhs, const auto& rhs) {
                                           if (lhs.offset != rhs.offset)
                                               return lhs.offset < rhs.offset;
                                           if (lhs.size != rhs.size) return lhs.size < rhs.size;
                                           return lhs.stage_flags < rhs.stage_flags;
                                       });

        PipelineLayoutSchema schema {
            .descriptor_layouts = rstd::move(layout_handles),
            .push_constants     = rstd::move(push_constants),
        };
        if (auto existing = m_handles.get(schema); existing.is_some()) {
            auto physical = m_entries.get(**existing);
            if (physical.is_some()) {
                return Ok(PipelineLayoutResult {
                    .handle   = **existing,
                    .physical = (**physical).clone(),
                });
            }
        }

        auto vk_push_constants =
            Vec<VkPushConstantRange>::with_capacity(schema.push_constants.len());
        for (const auto& range : schema.push_constants) {
            vk_push_constants.push(VkPushConstantRange {
                .stageFlags = range.stage_flags,
                .offset     = range.offset,
                .size       = range.size,
            });
        }
        VkPipelineLayoutCreateInfo create_info {
            .sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext          = nullptr,
            .flags          = {},
            .setLayoutCount = static_cast<rstd::uint32_t>(vk_layouts.len().to_primitive()),
            .pSetLayouts    = vk_layouts.data(),
            .pushConstantRangeCount =
                static_cast<rstd::uint32_t>(vk_push_constants.len().to_primitive()),
            .pPushConstantRanges = vk_push_constants.data(),
        };
        vvk::PipelineLayout layout;
        auto                created = device.handle().CreatePipelineLayout(create_info, layout);
        if (created != VK_SUCCESS) {
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::BackendFailure,
                .message = rstd::format("create pipeline layout failed"),
                .source  = Some(
                    resource::ResourceErrorSource::Native(static_cast<rstd::int32_t>(created))),
            });
        }

        auto handle                 = NextHandle();
        auto push_constant_identity = PushConstantIdentity(schema.push_constants.as_slice());
        auto entry = Arc<PipelineLayoutResourceEntry>::make(PipelineLayoutResourceEntry {
            .handle                 = handle,
            .descriptor_layouts     = schema.descriptor_layouts.clone(),
            .push_constants         = schema.push_constants.clone(),
            .push_constant_identity = push_constant_identity,
            .layout                 = rstd::move(layout),
        });
        (void)m_handles.insert(schema.clone(), handle);
        (void)m_entries.insert(handle, entry.clone());
        return Ok(PipelineLayoutResult {
            .handle   = handle,
            .physical = rstd::move(entry),
        });
    }

    auto Resolve(resource::PipelineLayoutHandle handle) const
        -> Option<Arc<PipelineLayoutResourceEntry>> {
        auto entry = m_entries.get(handle);
        if (entry.is_none()) return None();
        return Some((**entry).clone());
    }

    void PruneExpired() {
        m_entries.retain(
            [&](const resource::PipelineLayoutHandle&, Arc<PipelineLayoutResourceEntry>& entry) {
                if (entry.strong_count() > usize(1)) return true;
                auto schema = PipelineLayoutSchema {
                    .descriptor_layouts = entry->descriptor_layouts.clone(),
                    .push_constants     = entry->push_constants.clone(),
                };
                (void)m_handles.remove(schema);
                return false;
            });
    }

    void Reset() {
        m_handles.clear();
        m_entries.clear();
        m_next_index = u64();
        ++m_generation;
        if (m_generation == u64()) ++m_generation;
    }

    auto Size() const noexcept -> usize { return m_entries.len(); }

private:
    static auto PushConstantIdentity(slice<PipelinePushConstantSchema> ranges) -> rstd::uint64_t {
        rstd::uint64_t identity = 1469598103934665603ULL;
        auto           mix      = [&](rstd::uint32_t value) {
            identity ^= value;
            identity *= 1099511628211ULL;
        };
        for (const auto& range : ranges) {
            mix(range.stage_flags);
            mix(range.offset);
            mix(range.size);
        }
        return identity;
    }

    auto NextHandle() -> resource::PipelineLayoutHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    HashMap<PipelineLayoutSchema, resource::PipelineLayoutHandle>             m_handles;
    HashMap<resource::PipelineLayoutHandle, Arc<PipelineLayoutResourceEntry>> m_entries;
    u64                                                                       m_generation { 1 };
    u64                                                                       m_next_index { 0 };
};

struct PipelineResourceEntry {
    u64                              creation_nanoseconds {};
    PipelineParameters               pipeline;
    Arc<PipelineLayoutResourceEntry> layout;
};

struct PipelineResourceResult {
    Arc<PipelineResourceEntry> pipeline;
    resource::PipelineHandle   handle;
    resource::RenderPassHandle render_pass;
    Arc<vvk::RenderPass>       render_pass_physical;
    PipelineVariantKey         cache_key;
    RenderPassCacheKey         render_pass_key;
    bool                       cache_hit { false };
    u64                        cache_observed_count { 0 };
    bool                       render_pass_cache_hit { false };
    u64                        render_pass_cache_observed_count { 0 };
};

struct FramebufferResourceResult {
    Arc<vvk::Framebuffer>       framebuffer;
    resource::FramebufferHandle handle;
    FramebufferCacheKey         cache_key;
    bool                        cache_hit { false };
    u64                         cache_observed_count { 0 };
};

class PipelineCacheDiagnostics {
public:
    PipelineCacheProbe Record(PipelineCacheKey key) {
        auto count = m_seen.get_mut(key);
        bool hit   = count.is_some();
        u64  observed_count { 1 };
        if (count.is_some()) {
            observed_count = ++**count;
        } else {
            (void)m_seen.insert(key.clone(), observed_count);
        }
        return PipelineCacheProbe {
            .key            = rstd::move(key),
            .hit            = hit,
            .observed_count = observed_count,
        };
    }

    void Reset() { m_seen.clear(); }

private:
    HashMap<PipelineCacheKey, u64, rstd::hash::RandomState, PipelineCacheKeyEqual> m_seen;
};

class FramebufferCacheDiagnostics {
public:
    struct Probe {
        FramebufferCacheKey key;
        bool                hit { false };
        u64                 observed_count { 0 };
    };

    Probe Record(FramebufferCacheKey key) {
        auto count = m_seen.get_mut(key);
        bool hit   = count.is_some();
        u64  observed_count { 1 };
        if (count.is_some()) {
            observed_count = ++**count;
        } else {
            (void)m_seen.insert(key.clone(), observed_count);
        }
        return Probe {
            .key            = rstd::move(key),
            .hit            = hit,
            .observed_count = observed_count,
        };
    }

    void Reset() { m_seen.clear(); }

private:
    HashMap<FramebufferCacheKey, u64, rstd::hash::RandomState, FramebufferCacheKeyEqual> m_seen;
};

class FramebufferRegistry {
    friend class GraphicsScopeRegistry;

    static auto CreateFramebuffer(const Device& device, VkRenderPass pass, VkExtent2D extent,
                                  rstd::uint32_t layers, slice<VkImageView> views,
                                  detail::GraphicsProbe* probe)
        -> Result<vvk::Framebuffer, resource::ResourceError> {
        auto creation = detail::GraphicsProbe::span(probe, detail::GraphicsWork::FramebufferCreate);
        VkFramebufferCreateInfo info {
            .sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .pNext           = nullptr,
            .renderPass      = pass,
            .attachmentCount = static_cast<rstd::uint32_t>(views.len().to_primitive()),
            .pAttachments    = views.as_raw_ptr(),
            .width           = extent.width,
            .height          = extent.height,
            .layers          = layers,
        };
        vvk::Framebuffer framebuffer;
        auto created = device.observe_result(device.handle().CreateFramebuffer(info, framebuffer));
        if (created != VK_SUCCESS)
            return Err(
                resource::ResourceError { .message = "create framebuffer failed"_Str,
                                          .source  = Some(resource::ResourceErrorSource::Native(
                                              static_cast<rstd::int32_t>(created))) });
        return Ok(rstd::move(framebuffer));
    }

public:
    auto TryEnsure(const Device& device, const FramebufferResourceRequest& request,
                   detail::GraphicsProbe* probe = nullptr)
        -> Result<FramebufferResourceResult, resource::ResourceError> {
        if (request.render_pass == VK_NULL_HANDLE || request.attachments.is_empty()) {
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::MissingDefinition,
                .message = "framebuffer render pass or attachments unavailable"_Str });
        }

        auto key_work = detail::GraphicsProbe::span(probe, detail::GraphicsWork::FramebufferKey);
        auto desc   = MakeFramebufferResourceDesc(request);
        auto key    = MakeFramebufferCacheKey(desc);
        (void)key_work.finish();
        auto lookup = detail::GraphicsProbe::span(probe, detail::GraphicsWork::FramebufferLookup);
        auto slot   = m_entries.get_mut(key);
        (void)lookup.finish();
        if (slot.is_some()) {
            ++(**slot).observed_count;
            return Ok(FramebufferResourceResult {
                .framebuffer          = (**slot).framebuffer.clone(),
                .handle               = (**slot).handle,
                .cache_key            = rstd::move(key),
                .cache_hit            = true,
                .cache_observed_count = (**slot).observed_count,
            });
        }

        Vec<VkImageView> attachment_views;
        attachment_views.reserve(desc.attachments.len());
        for (const auto& attachment : desc.attachments)
            attachment_views.push(VkImageView(attachment.view));

        auto created = CreateFramebuffer(device, desc.render_pass, desc.extent, desc.layers,
                                         attachment_views.as_slice(), probe);
        if (created.is_err()) return Err(rstd::move(created).unwrap_err());
        auto shared = Arc<vvk::Framebuffer>::make(rstd::move(created).unwrap());
        auto handle = NextHandle();
        (void)m_handles.insert(handle, shared.downgrade());
        (void)m_entries.insert(key.clone(),
                               Entry {
                                   .framebuffer    = shared.clone(),
                                   .handle         = handle,
                                   .observed_count = u64(1),
                               });
        return Ok(FramebufferResourceResult {
            .framebuffer          = rstd::move(shared),
            .handle               = handle,
            .cache_key            = rstd::move(key),
            .cache_hit            = false,
            .cache_observed_count = u64(1),
        });
    }

    auto Ensure(const Device& device, const FramebufferResourceRequest& request,
                detail::GraphicsProbe* probe = nullptr)
        -> Option<FramebufferResourceResult> {
        return TryEnsure(device, request, probe).ok();
    }
    void PruneExpired() {
        m_entries.retain([&](const FramebufferCacheKey&, Entry& entry) {
            if (entry.framebuffer.strong_count() > usize(1)) return true;
            (void)m_handles.remove(entry.handle);
            return false;
        });
    }

    void Reset() {
        m_entries.clear();
        m_handles.clear();
        m_next_index = u64();
        ++m_generation;
        if (m_generation == u64()) ++m_generation;
    }

    auto Resolve(resource::FramebufferHandle handle) const -> Option<Arc<vvk::Framebuffer>> {
        auto entry = m_handles.get(handle);
        if (entry.is_none()) return None();
        auto resource = (**entry).upgrade();
        if (! resource) return None();
        return Some(rstd::move(resource));
    }

    usize entryCount() const { return m_entries.len(); }

private:
    struct Entry {
        Arc<vvk::Framebuffer>       framebuffer;
        resource::FramebufferHandle handle;
        u64                         observed_count { 0 };
    };

    auto NextHandle() -> resource::FramebufferHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    using HandleMap = HashMap<resource::FramebufferHandle, Weak<vvk::Framebuffer>>;

    HashMap<FramebufferCacheKey, Entry, rstd::hash::RandomState, FramebufferCacheKeyEqual>
              m_entries;
    u64       m_generation { 1 };
    u64       m_next_index { 0 };
    HandleMap m_handles;
};

inline bool HasPipelineResources(const PipelineParameters& pipeline) {
    return static_cast<bool>(pipeline.handle) || pipeline.layout != VK_NULL_HANDLE;
}

inline bool HasPipelineResources(const PipelineResourceEntry& entry) {
    return HasPipelineResources(entry.pipeline);
}

struct RenderPassResourceResult {
    Arc<vvk::RenderPass>       render_pass;
    resource::RenderPassHandle handle;
    RenderPassCacheKey         cache_key;
    bool                       cache_hit { false };
    u64                        cache_observed_count { 0 };
};

class RenderPassRegistry {
    friend class GraphicsScopeRegistry;

    struct KeyMemo {
        RenderPassResourceDesc desc;
        RenderPassCacheKey     key;
    };
    Option<KeyMemo> m_last_key;
    u64             m_key_builds{};

    static bool LoadsUndefinedAttachment(const RenderPassResourceDesc& desc) {
        return (desc.has_color_attachment && desc.color_load_op == VK_ATTACHMENT_LOAD_OP_LOAD &&
                desc.color_initial_layout == VK_IMAGE_LAYOUT_UNDEFINED) ||
               (desc.has_depth_attachment && desc.depth_load_op == VK_ATTACHMENT_LOAD_OP_LOAD &&
                desc.depth_initial_layout == VK_IMAGE_LAYOUT_UNDEFINED);
    }
    static auto InvalidLoad() -> resource::ResourceError {
        return { .kind    = resource::ResourceErrorKind::InvalidUse,
                 .message = "render pass loads undefined attachment"_Str };
    }

public:
    auto key_builds() const -> u64 { return m_key_builds; }
    auto TryEnsure(const Device& device, const RenderPassResourceDesc& desc,
                   detail::GraphicsProbe* probe = nullptr)
        -> Result<RenderPassResourceResult, resource::ResourceError> {
        if (LoadsUndefinedAttachment(desc)) return Err(InvalidLoad());
        if (!m_last_key || m_last_key->desc != desc) {
            auto key_work = detail::GraphicsProbe::span(probe, detail::GraphicsWork::RenderPassKey);
            m_last_key = Some(KeyMemo { desc, MakeRenderPassCacheKey(desc) });
            ++m_key_builds;
        }
        const auto& key = m_last_key->key;
        auto lookup = detail::GraphicsProbe::span(probe, detail::GraphicsWork::RenderPassLookup);
        auto slot = m_entries.get_mut(key);
        (void)lookup.finish();
        if (slot.is_some()) {
            ++(**slot).observed_count;
            return Ok(RenderPassResourceResult {
                .render_pass          = (**slot).render_pass.clone(),
                .handle               = (**slot).handle,
                .cache_key            = key.clone(),
                .cache_hit            = true,
                .cache_observed_count = (**slot).observed_count,
            });
        }

        auto created = CreateRenderPass(device, desc, probe);
        if (created.is_err()) return Err(rstd::move(created).unwrap_err());
        auto shared = Arc<vvk::RenderPass>::make(rstd::move(*created));
        auto handle = NextHandle();
        (void)m_handles.insert(handle, shared.downgrade());
        (void)m_entries.insert(key.clone(),
                               Entry {
                                   .render_pass    = shared.clone(),
                                   .handle         = handle,
                                   .observed_count = u64(1),
                               });
        return Ok(RenderPassResourceResult {
            .render_pass          = rstd::move(shared),
            .handle               = handle,
            .cache_key            = key.clone(),
            .cache_hit            = false,
            .cache_observed_count = u64(1),
        });
    }

    auto Ensure(const Device& device, const RenderPassResourceDesc& desc,
                detail::GraphicsProbe* probe = nullptr)
        -> Option<RenderPassResourceResult> {
        return TryEnsure(device, desc, probe).ok();
    }
    auto Ensure(const Device& device, const PipelineResourceRequest& request)
        -> Option<RenderPassResourceResult> {
        return Ensure(device, MakeRenderPassResourceDesc(request));
    }

    void PruneExpired() {
        m_entries.retain([&](const RenderPassCacheKey&, Entry& entry) {
            if (entry.render_pass.strong_count() > usize(1)) return true;
            (void)m_handles.remove(entry.handle);
            return false;
        });
    }

    void Reset() {
        m_last_key = None();
        m_key_builds = u64();
        m_entries.clear();
        m_handles.clear();
        m_next_index = u64();
        ++m_generation;
        if (m_generation == u64()) ++m_generation;
    }

    auto Resolve(resource::RenderPassHandle handle) const -> Option<Arc<vvk::RenderPass>> {
        auto entry = m_handles.get(handle);
        if (entry.is_none()) return None();
        auto resource = (**entry).upgrade();
        if (! resource) return None();
        return Some(rstd::move(resource));
    }

    usize entryCount() const { return m_entries.len(); }

private:
    struct Entry {
        Arc<vvk::RenderPass>       render_pass;
        resource::RenderPassHandle handle;
        u64                        observed_count { 0 };
    };

    auto NextHandle() -> resource::RenderPassHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    using HandleMap = HashMap<resource::RenderPassHandle, Weak<vvk::RenderPass>>;

    static auto CreateRenderPass(const Device& device, const RenderPassResourceDesc& desc,
                                 detail::GraphicsProbe* probe)
        -> Result<vvk::RenderPass, resource::ResourceError> {
        auto creation = detail::GraphicsProbe::span(probe, detail::GraphicsWork::RenderPassCreate);
        const bool              has_color   = desc.has_color_attachment;
        const bool              has_resolve = has_color && desc.has_resolve_attachment;
        VkAttachmentDescription color {
            .format         = desc.color_format,
            .samples        = desc.samples,
            .loadOp         = desc.color_load_op,
            .storeOp        = desc.color_store_op,
            .stencilLoadOp  = desc.color_stencil_load_op,
            .stencilStoreOp = desc.color_stencil_store_op,
            .initialLayout  = desc.color_initial_layout,
            .finalLayout    = has_resolve ? desc.color_attachment_layout : desc.color_final_layout,
        };

        VkAttachmentDescription resolve {
            .format         = desc.color_format,
            .samples        = VK_SAMPLE_COUNT_1_BIT,
            .loadOp         = desc.resolve_load_op,
            .storeOp        = desc.resolve_store_op,
            .stencilLoadOp  = desc.resolve_stencil_load_op,
            .stencilStoreOp = desc.resolve_stencil_store_op,
            .initialLayout  = desc.resolve_initial_layout,
            .finalLayout    = desc.resolve_final_layout,
        };

        VkAttachmentDescription depth {
            .format         = desc.depth_format,
            .samples        = desc.samples,
            .loadOp         = desc.depth_load_op,
            .storeOp        = desc.depth_store_op,
            .stencilLoadOp  = desc.depth_stencil_load_op,
            .stencilStoreOp = desc.depth_stencil_store_op,
            .initialLayout  = desc.depth_initial_layout,
            .finalLayout    = desc.depth_final_layout,
        };

        VkAttachmentReference color_ref {
            .attachment = 0,
            .layout     = desc.color_attachment_layout,
        };
        VkAttachmentReference resolve_ref {
            .attachment = 1,
            .layout     = desc.resolve_attachment_layout,
        };
        VkAttachmentReference depth_ref {
            .attachment = has_color ? (has_resolve ? 2u : 1u) : 0u,
            .layout     = desc.depth_attachment_layout,
        };

        Vec<VkAttachmentDescription> attachments;
        attachments.reserve(usize(3));
        if (has_color) attachments.push(rstd::move(color));
        if (has_resolve) attachments.push(rstd::move(resolve));
        if (desc.has_depth_attachment) attachments.push(rstd::move(depth));

        VkSubpassDescription subpass {
            .pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount    = has_color ? 1u : 0u,
            .pColorAttachments       = has_color ? &color_ref : nullptr,
            .pResolveAttachments     = has_resolve ? &resolve_ref : nullptr,
            .pDepthStencilAttachment = desc.has_depth_attachment ? &depth_ref : nullptr,
        };

        VkSubpassDependency dependency {
            .srcSubpass   = VK_SUBPASS_EXTERNAL,
            .dstSubpass   = 0,
            .srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            .srcAccessMask =
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        };

        VkRenderPassCreateInfo create {
            .sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .attachmentCount = static_cast<rstd::uint32_t>(attachments.len().to_primitive()),
            .pAttachments    = attachments.data(),
            .subpassCount    = 1,
            .pSubpasses      = &subpass,
            .dependencyCount = 1,
            .pDependencies   = &dependency,
        };
        vvk::RenderPass pass;
        auto created = device.observe_result(device.handle().CreateRenderPass(create, pass));
        if (created != VK_SUCCESS)
            return Err(
                resource::ResourceError { .message = "create render pass failed"_Str,
                                          .source  = Some(resource::ResourceErrorSource::Native(
                                              static_cast<rstd::int32_t>(created))) });
        return Ok(rstd::move(pass));
    }

    HashMap<RenderPassCacheKey, Entry, rstd::hash::RandomState, RenderPassCacheKeyEqual> m_entries;
    u64       m_generation { 1 };
    u64       m_next_index { 0 };
    HandleMap m_handles;
};

namespace detail
{
struct GraphicsSlot {
    unsigned index;
    u64      generation;
};

// Clock eviction keeps hits cheap and leaves every slot available to a stable working set.
template<class Key, class Value, unsigned Capacity, GraphicsEvent Evicted>
class GraphicsWorkingSet {
public:
    struct Entry {
        Key   key;
        Value value;
    };

private:
    struct Slot {
        Option<Entry> entry;
        u64           generation { 1 };
        bool          recent {};

        void release() {
            entry = None();
            if (++generation == u64()) ++generation;
        }
    };

    HashMap<Key, unsigned> indices_;
    Slot                   slots_[Capacity];
    unsigned               next_ {};

    void advance() { next_ = (next_ + 1) % Capacity; }

public:
    struct Found {
        GraphicsSlot handle {};
        const Value* value {};
        explicit     operator bool() const { return value != nullptr; }
    };

    auto get(const Key& key) -> Found {
        auto found = indices_.get(key);
        if (! found) return {};
        const auto index = **found;
        auto&      slot  = slots_[index];
        slot.recent      = true;
        return { { index, slot.generation }, &slot.entry->value };
    }

    auto resolve(GraphicsSlot handle) const -> const Entry* {
        if (handle.index >= Capacity) return nullptr;
        const auto& slot = slots_[handle.index];
        if (! slot.entry || slot.generation != handle.generation) return nullptr;
        return &*slot.entry;
    }

    void touch(GraphicsSlot handle) { slots_[handle.index].recent = true; }

    auto insert(Key key, Value value, GraphicsProbe* probe) -> Found {
        if (indices_.len() == usize(Capacity)) {
            while (slots_[next_].recent) {
                slots_[next_].recent = false;
                advance();
            }
            auto& oldest = slots_[next_];
            (void)indices_.remove(oldest.entry->key);
            oldest.release();
            GraphicsProbe::record(probe, Evicted);
        } else {
            while (slots_[next_].entry) advance();
        }
        auto& slot = slots_[next_];
        (void)indices_.insert(Key(key), unsigned(next_));
        slot.entry  = Some(Entry { rstd::move(key), rstd::move(value) });
        slot.recent = true;
        auto found  = Found { { next_, slot.generation }, &slot.entry->value };
        advance();
        return found;
    }

    auto retain(auto keep) -> usize {
        const auto before = indices_.len();
        indices_.retain([&](const Key&, unsigned& index) {
            auto& slot = slots_[index];
            if (keep(slot.entry->value)) return true;
            slot.release();
            return false;
        });
        return before - indices_.len();
    }

    auto clear() -> usize {
        const auto removed = indices_.len();
        indices_.clear();
        for (auto& slot : slots_)
            if (slot.entry) slot.release();
        next_ = 0;
        return removed;
    }
};
} // namespace detail

class GraphicsScopeRegistry {
    struct PassEntry {
        Arc<vvk::RenderPass>   render_pass;
        RenderPassResourceDesc desc;
    };

    struct FramebufferEntry {
        Arc<vvk::Framebuffer>    framebuffer;
        Weak<texture::ViewState> views[3] { Weak<texture::ViewState>::make(),
                                            Weak<texture::ViewState>::make(),
                                            Weak<texture::ViewState>::make() };
        unsigned                 count {};
    };

    struct AttachmentMatch {
        VkExtent2D      extent;
        rstd::uintptr_t views[3] {};
        VkImageView     native_views[3] {};
        unsigned        count;

        bool matches(const ScopeFramebufferKey& key, unsigned key_count) const {
            if (count != key_count || extent.width != key.width || extent.height != key.height)
                return false;
            for (unsigned i {}; i < count; ++i)
                if (views[i] != key.views[i] || native_views[i] != key.native_views[i])
                    return false;
            return true;
        }
    };

    struct SlotHint {
        rstd::uintptr_t      first_view;
        detail::GraphicsSlot render_pass;
        detail::GraphicsSlot framebuffer;
    };

    struct HintBucket {
        static constexpr unsigned capacity = 4;
        SlotHint                  entries[capacity] {};
        unsigned                  next {};

        void remember(SlotHint hint) {
            entries[next] = hint;
            next          = (next + 1) % capacity;
        }
    };

    struct SlotMatch {
        const PassEntry*        pass {};
        const FramebufferEntry* framebuffer {};
        explicit                operator bool() const { return pass != nullptr; }
    };

    using Passes       = detail::GraphicsWorkingSet<RenderPassRuntimeKey, PassEntry, 16,
                                                    detail::GraphicsEvent::RenderPassEvicted>;
    using Framebuffers = detail::GraphicsWorkingSet<ScopeFramebufferKey, FramebufferEntry, 64,
                                                    detail::GraphicsEvent::FramebufferEvicted>;
    // Keep several rotating attachment sets without scanning the whole working set.
    static constexpr unsigned hint_bucket_bits = 5;

    Passes       passes_;
    Framebuffers framebuffers_;
    HintBucket   hints_[1u << hint_bucket_bits];

    auto BucketFor(const AttachmentMatch& attachments, const RenderPassResourceDesc& desc)
        -> HintBucket& {
        constexpr rstd::uint64_t mix  = 0x9e3779b97f4a7c15ULL;
        auto                     hash = rstd::uint64_t(attachments.views[0]);
        if (attachments.count > 1) hash ^= rstd::uint64_t(attachments.views[1]) * mix;
        hash ^= rstd::uint64_t(desc.color_load_op) << 5;
        return hints_[((hash ^ (hash >> 4)) * mix) >> (64 - hint_bucket_bits)];
    }

    auto FindHint(const HintBucket& bucket, const AttachmentMatch& attachments,
                  const RenderPassResourceDesc& desc) -> SlotMatch {
        for (const auto& hint : bucket.entries) {
            if (hint.first_view != attachments.views[0]) continue;
            auto framebuffer = framebuffers_.resolve(hint.framebuffer);
            if (! framebuffer || ! attachments.matches(framebuffer->key, framebuffer->value.count))
                continue;
            auto pass = passes_.resolve(hint.render_pass);
            if (! pass || pass->value.desc != desc) continue;
            framebuffers_.touch(hint.framebuffer);
            passes_.touch(hint.render_pass);
            return { &pass->value, &framebuffer->value };
        }
        return {};
    }

public:
    enum class Lookup
    {
        Key,
        SlotHint
    };

    struct Resources {
        Arc<vvk::RenderPass>   render_pass;
        Arc<vvk::Framebuffer> framebuffer;
    };

    auto TryEnsure(const Device& device, const RenderPassResourceDesc& desc, VkExtent2D extent,
                   slice<texture::TextureViewRef> views, slice<VkImageView> native_views,
                   detail::GraphicsProbe* probe, Lookup lookup = Lookup::Key)
        -> Result<Resources, resource::ResourceError> {
        if (views.is_empty() || views.len() > usize(3) || views.len() != native_views.len())
            return Err(resource::ResourceError { .kind = resource::ResourceErrorKind::InvalidUse,
                                                  .message = "invalid scope attachments"_Str });

        AttachmentMatch attachments { .extent = extent,
                                      .count  = unsigned(views.len().to_primitive()) };
        for (unsigned i {}; i < attachments.count; ++i) {
            const auto& owner           = texture::BackendAccess::ViewStorage(views[usize(i)]);
            attachments.views[i]        = reinterpret_cast<rstd::uintptr_t>(&*owner);
            attachments.native_views[i] = native_views[usize(i)];
        }

        HintBucket* bucket {};
        if (lookup == Lookup::SlotHint) {
            auto span = detail::GraphicsProbe::span(probe, detail::GraphicsWork::ScopeSlotLookup);
            bucket    = &BucketFor(attachments, desc);
            auto hit  = FindHint(*bucket, attachments, desc);
            if (hit) {
                detail::GraphicsProbe::record(probe, detail::GraphicsEvent::ScopeSlotHit);
                return Ok(Resources { hit.pass->render_pass.clone(),
                                      hit.framebuffer->framebuffer.clone() });
            }
            detail::GraphicsProbe::record(probe, detail::GraphicsEvent::ScopeSlotMiss);
        }

        auto pass = TryEnsureRenderPass(device, desc, probe);
        if (pass.is_err()) return Err(rstd::move(pass).unwrap_err());
        auto framebuffer = TryEnsureFramebuffer(
            device, **pass->value->render_pass, desc, attachments, views, native_views, probe);
        if (framebuffer.is_err()) return Err(rstd::move(framebuffer).unwrap_err());
        if (bucket) bucket->remember({ attachments.views[0], pass->handle, framebuffer->handle });
        return Ok(Resources { pass->value->render_pass.clone(),
                              framebuffer->value->framebuffer.clone() });
    }

    void PruneExpired(detail::GraphicsProbe* probe) {
        auto removed = framebuffers_.retain([](const FramebufferEntry& entry) {
            for (unsigned i {}; i < entry.count; ++i)
                if (entry.views[i].expired()) return false;
            return true;
        });
        detail::GraphicsProbe::record(probe, detail::GraphicsEvent::FramebufferExpired, removed);
    }

    void Reset(detail::GraphicsProbe* probe) {
        detail::GraphicsProbe::record(probe, detail::GraphicsEvent::FramebufferReset,
                                      framebuffers_.clear());
        detail::GraphicsProbe::record(probe, detail::GraphicsEvent::RenderPassReset, passes_.clear());
    }

private:
    auto TryEnsureRenderPass(const Device& device, const RenderPassResourceDesc& desc,
                             detail::GraphicsProbe* probe)
        -> Result<Passes::Found, resource::ResourceError> {
        using enum detail::GraphicsEvent;
        if (RenderPassRegistry::LoadsUndefinedAttachment(desc))
            return Err(RenderPassRegistry::InvalidLoad());
        auto key_work = detail::GraphicsProbe::span(probe, detail::GraphicsWork::RenderPassKey);
        auto key      = RenderPassRuntimeKey(desc);
        (void)key_work.finish();
        auto lookup = detail::GraphicsProbe::span(probe, detail::GraphicsWork::RenderPassLookup);
        auto found  = passes_.get(key);
        (void)lookup.finish();
        detail::GraphicsProbe::record(probe, found ? RenderPassHit : RenderPassMiss);
        if (found) return Ok(rstd::move(found));
        auto created = RenderPassRegistry::CreateRenderPass(device, desc, probe);
        if (created.is_err()) return Err(rstd::move(created).unwrap_err());
        auto store = detail::GraphicsProbe::span(probe, detail::GraphicsWork::RenderPassStore);
        auto entry = PassEntry { Arc<vvk::RenderPass>::make(rstd::move(created).unwrap()), desc };
        return Ok(passes_.insert(key, rstd::move(entry), probe));
    }

    auto TryEnsureFramebuffer(const Device& device, VkRenderPass pass,
                              const RenderPassResourceDesc&  desc,
                              const AttachmentMatch&         attachments,
                              slice<texture::TextureViewRef> views, slice<VkImageView> native_views,
                              detail::GraphicsProbe* probe)
        -> Result<Framebuffers::Found, resource::ResourceError> {
        using enum detail::GraphicsEvent;
        auto key_work = detail::GraphicsProbe::span(probe, detail::GraphicsWork::FramebufferKey);
        // The single subpass and its dependency are fixed; layouts and load/store may differ.
        auto key = ScopeFramebufferKey { MakePipelinePassSignature(desc),
                                         attachments.extent.width,
                                         attachments.extent.height };
        for (unsigned i {}; i < attachments.count; ++i) {
            key.views[i]        = attachments.views[i];
            key.native_views[i] = attachments.native_views[i];
        }
        (void)key_work.finish();
        auto lookup = detail::GraphicsProbe::span(probe, detail::GraphicsWork::FramebufferLookup);
        auto found  = framebuffers_.get(key);
        (void)lookup.finish();
        detail::GraphicsProbe::record(probe, found ? FramebufferHit : FramebufferMiss);
        if (found) return Ok(rstd::move(found));
        auto created = FramebufferRegistry::CreateFramebuffer(
            device, pass, attachments.extent, 1, native_views, probe);
        if (created.is_err()) return Err(rstd::move(created).unwrap_err());
        auto store = detail::GraphicsProbe::span(probe, detail::GraphicsWork::FramebufferStore);
        auto entry = FramebufferEntry {
            .framebuffer = Arc<vvk::Framebuffer>::make(rstd::move(created).unwrap()),
            .count       = attachments.count,
        };
        // Weak references keep the keyed allocations distinct without pinning views or leases.
        for (usize i {}; i < views.len(); ++i)
            entry.views[i.to_primitive()] = texture::BackendAccess::ViewStorage(views[i]).downgrade();
        return Ok(framebuffers_.insert(key, rstd::move(entry), probe));
    }
};

inline auto
create_pipeline_resource(const Device& device, const PipelineResourceDesc& desc,
                         const RenderPassResourceDesc& signature, const vvk::RenderPass& pass,
                         const Arc<PipelineLayoutResourceEntry>& layout, VkPipelineCache cache)
    -> Result<Arc<PipelineResourceEntry>, resource::ResourceError> {
    auto               started = rstd::time::Instant::now();
    GraphicsPipeline   pipeline;
    PipelineParameters pipeline_parameters;
    pipeline.toDefault();
    pipeline.depth          = desc.depth;
    pipeline.raster         = desc.raster;
    pipeline.depth_clip     = desc.depth_clip;
    pipeline.multisample    = desc.multisample;
    const auto color_blends = signature.has_color_attachment
                                  ? slice<VkPipelineColorBlendAttachmentState>::from_raw_parts(
                                        &desc.color_blend, usize(1))
                                  : slice<VkPipelineColorBlendAttachmentState> {};
    pipeline.setColorBlendStates(color_blends)
        .setCreateInfoOptions(desc.create_flags, desc.subpass)
        .setColorBlendOptions(desc.color_blend_flags, desc.blend_constants)
        .setLogicOp(desc.logic_op_enable, desc.logic_op)
        .setTopology(desc.topology)
        .setPrimitiveRestartEnable(desc.primitive_restart_enable)
        .setViewportScissorCount(desc.viewport_count, desc.scissor_count)
        .setDynamicStates(desc.dynamic_states.as_slice())
        .addInputBindingDescription(desc.vertex_bindings.as_slice())
        .addInputAttributeDescription(desc.vertex_attrs.as_slice());
    for (const auto& spv : desc.shader_stages) {
        pipeline.addStage(Box<ShaderSpv>::make(spv.clone()));
    }
    auto created = pipeline.tryCreate(device, *pass, *layout->layout, pipeline_parameters, cache);
    if (created.is_err()) return Err(rstd::move(created).unwrap_err());
    return Ok(Arc<PipelineResourceEntry>::make(PipelineResourceEntry {
        .creation_nanoseconds = u64(rstd::uint64_t(started.elapsed().as_nanos().to_primitive())),
        .pipeline             = rstd::move(pipeline_parameters),
        .layout               = layout.clone(),
    }));
}

enum class PipelineReadiness
{
    Pending,
    Ready,
    Failed
};
class PipelineBuild {
    struct Outcome {
        PipelineReadiness                       status { PipelineReadiness::Pending };
        Option<Arc<PipelineResourceEntry>>      result;
        bool                                    started {};
        Option<resource::ResourceError>         error;
        Option<resource::ResourceErrorSnapshot> diagnostic;
    };
    Option<PipelineResourceDesc>             desc_;
    Option<Arc<vvk::RenderPass>>             pass_;
    Option<Arc<PipelineLayoutResourceEntry>> layout_;
    Option<Arc<vvk::PipelineCache>>          cache_;
    rstd::sync::Mutex<Outcome>               outcome_;

public:
    PipelineBuild(PipelineResourceDesc desc, Arc<vvk::RenderPass> pass,
                  Arc<PipelineLayoutResourceEntry> layout, Arc<vvk::PipelineCache> cache)
        : desc_(Some(rstd::move(desc))),
          pass_(Some(rstd::move(pass))),
          layout_(Some(rstd::move(layout))),
          cache_(Some(rstd::move(cache))),
          outcome_(Outcome {}) {}
    explicit PipelineBuild(Arc<PipelineResourceEntry> result)
        : outcome_(Outcome { PipelineReadiness::Ready, Some(rstd::move(result)), true }) {}
    auto status() const -> PipelineReadiness { return outcome_.lock().unwrap()->status; }
    auto result() const -> Option<Arc<PipelineResourceEntry>> {
        auto state = outcome_.lock().unwrap();
        return state->status == PipelineReadiness::Ready ? Some(state->result->clone()) : None();
    }
    auto error() const -> Option<resource::ResourceErrorSnapshot> {
        auto state = outcome_.lock().unwrap();
        return state->diagnostic.clone();
    }
    auto take_error() const -> Option<resource::ResourceError> {
        auto state = outcome_.lock().unwrap();
        return state->error.take();
    }
    void fail(resource::ResourceError error) const {
        auto state = outcome_.lock().unwrap();
        if (state->started || state->status != PipelineReadiness::Pending) return;
        state->status     = PipelineReadiness::Failed;
        state->diagnostic = Some(resource::ResourceErrorSnapshot::capture(error));
        state->error      = Some(rstd::move(error));
    }
    void cancel() const {
        auto state = outcome_.lock().unwrap();
        if (! state->started && state->status == PipelineReadiness::Pending) {
            state->status     = PipelineReadiness::Failed;
            state->error      = Some(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::Cancelled,
                .message = "pipeline build cancelled before execution"_Str });
            state->diagnostic = Some(resource::ResourceErrorSnapshot::capture(*state->error));
        }
    }
    void execute(const Device& device) const {
        {
            auto state = outcome_.lock().unwrap();
            if (state->started || state->status != PipelineReadiness::Pending) return;
            state->started = true;
        }
        auto created = [&]() -> Result<Arc<PipelineResourceEntry>, resource::ResourceError> {
            if (device.lost())
                return Err(resource::ResourceError {
                    .message = "pipeline device lost"_Str,
                    .source  = Some(resource::ResourceErrorSource::Native(
                        static_cast<rstd::int32_t>(VK_ERROR_DEVICE_LOST))) });
            return create_pipeline_resource(
                device, *desc_, desc_->render_pass, **pass_, *layout_, ***cache_);
        }();
        auto state = outcome_.lock().unwrap();
        if (created.is_err()) {
            state->status     = PipelineReadiness::Failed;
            state->error      = Some(rstd::move(created).unwrap_err());
            state->diagnostic = Some(resource::ResourceErrorSnapshot::capture(*state->error));
        } else if (device.lost()) {
            state->status = PipelineReadiness::Failed;
            state->error  = Some(
                resource::ResourceError { .message = "pipeline device lost"_Str,
                                          .source  = Some(resource::ResourceErrorSource::Native(
                                              static_cast<rstd::int32_t>(VK_ERROR_DEVICE_LOST))) });
            state->diagnostic = Some(resource::ResourceErrorSnapshot::capture(*state->error));
        } else {
            state->status = PipelineReadiness::Ready;
            state->result = Some(rstd::move(created).unwrap());
        }
    }
};
struct PipelineBuildRequest {
    Arc<PipelineBuild> build;
    bool               dispatch {};
};
struct PipelineCacheLimits {
    usize max_entries { 512 };
    u64   unused_collections { 120 };
    usize max_states { 4096 };
};
struct PipelineCacheStats {
    u64   hits {}, misses {}, creations {}, evictions {};
    usize entries {};
    usize peak_entries {};
    u64   creation_nanoseconds {};
};

class PipelineRegistry {
    struct Entry;
    struct Recipe;

public:
    auto generation() const -> u64 { return m_generation; }
    auto driver_cache() -> DriverPipelineCache& { return m_driver; }
    auto RequestRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                       const RenderPassResourceDesc& render_pass, RenderPassRegistry& passes,
                       bool retry = false)
        -> Result<PipelineBuildRequest, resource::ResourceError> {
        if (! BindDevice(device))
            return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Device,
                                                 .message = "pipeline device mismatch"_Str });
        auto found = CompatibleRecipe(recipe, render_pass);
        if (!found)
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::MissingDefinition,
                .message = "pipeline recipe missing or incompatible"_Str });
        auto key    = MakePipelineVariantKey(found->state, m_generation, render_pass);
        auto cached = m_entries.get(key);
        if (cached)
            return Ok(PipelineBuildRequest { Arc<PipelineBuild>::make((**cached).pipeline.clone()),
                                             false });
        auto pending = m_pending.get(key);
        if (pending) {
            if (! retry || (**pending)->status() != PipelineReadiness::Failed)
                return Ok(PipelineBuildRequest { (**pending).clone(), false });
            (void)m_pending.remove(key);
        }
        if (m_pending.len() >= m_limits.max_entries || device.lost())
            return Err(
                resource::ResourceError { .message = "pipeline queue limit or device lost"_Str });
        auto pass = passes.TryEnsure(device, render_pass);
        if (pass.is_err()) return Err(rstd::move(pass).unwrap_err());
        auto layout = found->layout.upgrade();
        if (! layout)
            return Err(
                resource::ResourceError { .kind    = resource::ResourceErrorKind::MissingDefinition,
                                          .message = "pipeline layout unavailable"_Str });
        if (! m_driver.handle(device)) {
            auto initialized = m_driver.initialize(device);
            if (initialized.is_err())
                return Err(resource::ResourceError {
                    .message = rstd::format("initialize pipeline cache stage={}",
                                            int(initialized.unwrap_err().stage)),
                    .source  = Some(resource::ResourceErrorSource::Native(
                        static_cast<rstd::int32_t>(initialized.unwrap_err().native))) });
        }
        auto desc        = found->desc.clone();
        desc.render_pass = render_pass;
        auto work        = Arc<PipelineBuild>::make(rstd::move(desc),
                                                    pass->render_pass.clone(),
                                                    rstd::move(layout),
                                                    m_driver.lease(device));
        ++m_stats.misses;
        (void)m_pending.insert(rstd::move(key), work.clone());
        return Ok(PipelineBuildRequest { rstd::move(work), true });
    }
    auto TryEnsure(const Device& device, PipelineResourceRequest request,
                   RenderPassRegistry& render_pass_cache, PipelineLayoutRegistry& pipeline_layouts)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError> {
        auto desc  = MakePipelineResourceDesc(request);
        auto state = InternState(MakePipelineStateKey(desc));
        if (state.is_none())
            return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Capacity,
                                                 .message = "pipeline state limit reached"_Str });
        auto key = MakePipelineVariantKey(*state, m_generation, desc.render_pass);
        return EnsureDescription(
            device, desc, desc.render_pass, rstd::move(key), render_pass_cache, pipeline_layouts);
    }
    auto Ensure(const Device& device, PipelineResourceRequest request, RenderPassRegistry& passes,
                PipelineLayoutRegistry& layouts) -> Option<PipelineResourceResult> {
        auto result = TryEnsure(device, rstd::move(request), passes, layouts);
        if (result.is_err() || ! result->ready()) return None();
        return Some(result->take_ready());
    }
    auto RegisterRecipe(PipelineResourceRequest request, const PipelineLayoutRegistry& layouts)
        -> Option<resource::PipelineRecipeHandle> {
        auto layout = layouts.Resolve(request.pipeline_layout);
        if (layout.is_none()) return None();
        auto desc  = MakePipelineResourceDesc(request);
        auto state = InternState(MakePipelineStateKey(desc));
        if (state.is_none()) return None();
        return Some(InsertRecipe(rstd::move(desc), *state, layout.unwrap(), true));
    }
    auto RegisterStateRecipe(const Device& device, const Arc<PipelineStateRecipe>& source,
                             resource::PipelineLayoutHandle layout_handle,
                             const PipelineLayoutRegistry&  layouts)
        -> Result<resource::PipelineRecipeHandle, resource::ResourceError> {
        if (! BindDevice(device))
            return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Device,
                                                 .message = "pipeline device mismatch"_Str });
        const auto* identity = source.as_ptr().as_raw_ptr();
        auto        bucket   = m_state_recipes.get(identity);
        if (bucket)
            for (const auto& binding : (**bucket).layouts)
                if (binding.layout == layout_handle) return Ok(binding.recipe);

        auto layout = layouts.Resolve(layout_handle);
        if (! layout)
            return Err(
                resource::ResourceError { .kind    = resource::ResourceErrorKind::MissingDefinition,
                                          .message = "pipeline layout unavailable"_Str });
        auto desc            = MakePipelineResourceDesc(source->state());
        desc.pipeline_layout = layout_handle;
        desc.raster.depthClampEnable &= device.capabilities().depth_clamp;
        auto state = InternState(MakePipelineStateKey(desc));
        if (! state)
            return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Capacity,
                                                 .message = "pipeline state limit reached"_Str });
        auto handle = InsertRecipe(rstd::move(desc), *state, layout.unwrap(), false);
        if (auto existing = m_state_recipes.get_mut(identity)) {
            (**existing).layouts.push({ layout_handle, handle });
        } else {
            StateRecipes entry { source.downgrade(), {} };
            entry.layouts.push({ layout_handle, handle });
            (void)m_state_recipes.insert(identity, rstd::move(entry));
        }
        return Ok(handle);
    }
    auto TryEnsureRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                         const RenderPassResourceDesc& render_pass, RenderPassRegistry& passes,
                         PipelineLayoutRegistry& layouts)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError> {
        auto found = CompatibleRecipe(recipe, render_pass);
        if (!found)
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::MissingDefinition,
                .message = "pipeline recipe missing or incompatible"_Str });
        auto key = MakePipelineVariantKey(found->state, m_generation, render_pass);
        return EnsureDescription(device, found->desc, render_pass, rstd::move(key), passes, layouts);
    }
    auto FindReadyRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                         const RenderPassResourceDesc& signature, RenderPassRegistry& passes)
        -> Result<Option<PipelineResourceResult>, resource::ResourceError> {
        if (!BindDevice(device))
            return Err(resource::ResourceError { .kind = resource::ResourceErrorKind::Device,
                                                 .message = "pipeline device mismatch"_Str });
        auto found = CompatibleRecipe(recipe, signature);
        if (!found) return Ok(None<PipelineResourceResult>());
        auto key = MakePipelineVariantKey(found->state, m_generation, signature);
        auto slot = m_entries.get_mut(key);
        if (!slot) return Ok(None<PipelineResourceResult>());
        auto pass = passes.TryEnsure(device, signature);
        if (!pass) return Err(pass.unwrap_err());
        return Ok(Some(RecordHit(**slot, key, pass.unwrap())));
    }
    auto EnsureRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                      const RenderPassResourceDesc& render_pass, RenderPassRegistry& passes,
                      PipelineLayoutRegistry& layouts) -> Option<PipelineResourceResult> {
        auto result = TryEnsureRecipe(device, recipe, render_pass, passes, layouts);
        if (result.is_err() || ! result->ready()) return None();
        return Some(result->take_ready());
    }
    auto MatchesRecipe(resource::PipelineRecipeHandle recipe,
                       const PipelineResourceRequest& request) const -> bool {
        auto found = m_recipes.get(recipe);
        if (! found) return false;
        auto desc = MakePipelineResourceDesc(request);
        return SamePipelineCacheKey(MakePipelineCacheKey((**found).desc),
                                    MakePipelineCacheKey(desc)) &&
               SameRenderPassCacheKey(MakeRenderPassCacheKey((**found).desc.render_pass),
                                      MakeRenderPassCacheKey(desc.render_pass));
    }
    auto ReleaseRecipe(resource::PipelineRecipeHandle recipe) -> bool {
        auto found = m_recipes.get(recipe);
        if (! found || ! (**found).retained_layout) return false;
        return m_recipes.remove(recipe).is_some();
    }

private:
    auto CompatibleRecipe(resource::PipelineRecipeHandle handle, const RenderPassResourceDesc& pass) const
        -> const Recipe* {
        auto recipe = m_recipes.get(handle);
        if (!recipe || (**recipe).desc.multisample.rasterizationSamples != pass.samples) return nullptr;
        return &**recipe;
    }
    auto RecordHit(Entry& slot, PipelineVariantKey key, RenderPassResourceResult pass)
        -> PipelineResourceResult {
        ++m_stats.hits;
        ++slot.observed_count;
        slot.last_used = m_collection;
        return { .pipeline = slot.pipeline.clone(), .handle = slot.handle,
                 .render_pass = pass.handle, .render_pass_physical = rstd::move(pass.render_pass),
                 .cache_key = key, .render_pass_key = rstd::move(pass.cache_key), .cache_hit = true,
                 .cache_observed_count = slot.observed_count, .render_pass_cache_hit = pass.cache_hit,
                 .render_pass_cache_observed_count = pass.cache_observed_count };
    }
    auto EnsureDescription(const Device& device, const PipelineResourceDesc& desc,
                           const RenderPassResourceDesc& render_pass_desc, PipelineVariantKey key,
                           RenderPassRegistry&     render_pass_cache,
                           PipelineLayoutRegistry& pipeline_layouts)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError> {
        if (! BindDevice(device))
            return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Device,
                                                 .message = "pipeline device mismatch"_Str });
        auto render_pass = render_pass_cache.TryEnsure(device, render_pass_desc);
        if (render_pass.is_err()) return Err(rstd::move(render_pass).unwrap_err());
        auto slot = m_entries.get_mut(key);
        if (slot) return Ok(RecordHit(**slot, key, render_pass.unwrap()));
        auto                               pending = m_pending.get(key);
        Option<Arc<PipelineResourceEntry>> created;
        if (pending) {
            created = (**pending)->result();
            if (created.is_none() || device.lost()) {
                auto error = (**pending)->take_error();
                if (error) return Err(rstd::move(*error));
                if ((**pending)->status() == PipelineReadiness::Failed)
                    return Err(resource::ResourceError {
                        .kind    = resource::ResourceErrorKind::Closed,
                        .message = "pipeline failure already taken"_Str });
                if (device.lost())
                    return Err(resource::ResourceError::backend(
                        { "pipeline build"_Str, BackendCause::Native(VK_ERROR_DEVICE_LOST) }));
                return Ok(PendingPreparation {});
            }
            (void)m_pending.remove(key);
        } else {
            ++m_stats.misses;
            auto pipeline_layout = pipeline_layouts.Resolve(desc.pipeline_layout);
            if (pipeline_layout.is_none())
                return Err(resource::ResourceError {
                    .kind    = resource::ResourceErrorKind::MissingDefinition,
                    .message = "pipeline layout unavailable"_Str });
            if (! m_driver.handle(device)) {
                auto initialized = m_driver.initialize(device);
                if (initialized.is_err())
                    return Err(resource::ResourceError {
                        .message = "initialize pipeline cache failed"_Str,
                        .source  = Some(resource::ResourceErrorSource::Native(
                            static_cast<rstd::int32_t>(initialized.unwrap_err().native))) });
            }

            auto compiled = create_pipeline_resource(device,
                                                     desc,
                                                     render_pass_desc,
                                                     *render_pass->render_pass,
                                                     *pipeline_layout,
                                                     m_driver.handle(device));
            if (compiled.is_err()) return Err(rstd::move(compiled).unwrap_err());
            created = Some(rstd::move(compiled).unwrap());
        }
        if (created.is_none())
            return Err(
                resource::ResourceError { .kind    = resource::ResourceErrorKind::MissingContent,
                                          .message = "pipeline result unavailable"_Str });
        auto entry = rstd::move(created).unwrap();
        ++m_stats.creations;
        m_stats.creation_nanoseconds += entry->creation_nanoseconds;
        auto handle = NextHandle();
        (void)m_handles.insert(handle, entry.downgrade());
        (void)m_entries.insert(PipelineVariantKey(key),
                               Entry {
                                   .pipeline             = entry.clone(),
                                   .handle               = handle,
                                   .render_pass          = render_pass->handle,
                                   .render_pass_physical = render_pass->render_pass.clone(),
                                   .render_pass_key      = render_pass->cache_key.clone(),
                                   .observed_count       = u64(1),
                                   .last_used            = m_collection,
                               });
        m_stats.peak_entries = rstd::cmp::max(m_stats.peak_entries, m_entries.len());
        return Ok(PipelineResourceResult {
            .pipeline                         = rstd::move(entry),
            .handle                           = handle,
            .render_pass                      = render_pass->handle,
            .render_pass_physical             = render_pass->render_pass.clone(),
            .cache_key                        = rstd::move(key),
            .render_pass_key                  = render_pass->cache_key.clone(),
            .cache_hit                        = false,
            .cache_observed_count             = u64(1),
            .render_pass_cache_hit            = render_pass->cache_hit,
            .render_pass_cache_observed_count = render_pass->cache_observed_count,
        });
    }

public:
    void PruneExpired() {
        ++m_collection;
        m_state_recipes.retain([&](const PipelineStateRecipe* const&, StateRecipes& entry) {
            const bool expired = entry.source.expired();
            entry.layouts.retain([&](const StateRecipeBinding& binding) {
                auto recipe = m_recipes.get(binding.recipe);
                if (! expired && recipe && ! (**recipe).layout.expired()) return true;
                (void)m_recipes.remove(binding.recipe);
                return false;
            });
            return ! entry.layouts.is_empty();
        });
        m_entries.retain([&](const PipelineVariantKey&, Entry& entry) {
            if (entry.pipeline.strong_count() > usize(1) ||
                m_collection - entry.last_used <= m_limits.unused_collections)
                return true;
            (void)m_handles.remove(entry.handle);
            ++m_stats.evictions;
            return false;
        });
        while (m_entries.len() > m_limits.max_entries) {
            Option<PipelineVariantKey> oldest;
            u64                        last_used = u64::MAX;
            auto                       entries   = m_entries.iter();
            while (auto item = entries.next()) {
                auto key   = item->template get<0>();
                auto entry = item->template get<1>();
                if (entry->pipeline.strong_count() == usize(1) && entry->last_used <= last_used) {
                    oldest    = Some(PipelineVariantKey(*key));
                    last_used = entry->last_used;
                }
            }
            if (oldest.is_none()) break;
            auto entry = m_entries.get(*oldest);
            (void)m_handles.remove((**entry).handle);
            (void)m_entries.remove(*oldest);
            ++m_stats.evictions;
        }
    }
    void SetLimits(PipelineCacheLimits limits) {
        m_limits = limits;
        PruneExpired();
    }
    auto stats() const -> PipelineCacheStats {
        auto result    = m_stats;
        result.entries = m_entries.len();
        return result;
    }

    void Reset() {
        auto pending = m_pending.values();
        while (auto work = pending.next()) (**work)->cancel();
        m_pending.clear();
        m_entries.clear();
        m_handles.clear();
        m_next_index = u64();
        ++m_generation;
        if (m_generation == u64()) ++m_generation;
        m_collection = u64();
        m_stats      = {};
        m_recipes.clear();
        m_state_recipes.clear();
        m_next_recipe = u64();
        m_states.clear();
        m_next_state = u64();
        m_device     = VK_NULL_HANDLE;
    }

    auto Resolve(resource::PipelineHandle handle) const -> Option<Arc<PipelineResourceEntry>> {
        auto entry = m_handles.get(handle);
        if (entry.is_none()) return None();
        auto resource = (**entry).upgrade();
        if (! resource) return None();
        return Some(rstd::move(resource));
    }

    usize entryCount() const { return m_entries.len(); }

private:
    auto BindDevice(const Device& device) -> bool {
        if (! device.handle() || device.lost()) return false;
        auto native = *device.handle();
        if (m_device && m_device != native) return false;
        m_device = native;
        return true;
    }
    auto InternState(PipelineCacheKey key) -> Option<u64> {
        auto found = m_states.get(key);
        if (found.is_some()) return Some(u64(**found));
        if (m_states.len() >= m_limits.max_states) return None();
        auto id = m_next_state++;
        (void)m_states.insert(rstd::move(key), u64(id));
        return Some(id);
    }
    auto InsertRecipe(PipelineResourceDesc desc, u64 state, Arc<PipelineLayoutResourceEntry> layout,
                      bool retain_layout) -> resource::PipelineRecipeHandle {
        resource::PipelineRecipeHandle handle { m_next_recipe++, m_generation };
        auto                           weak = layout.downgrade();
        (void)m_recipes.insert(handle,
                               Recipe { rstd::move(desc),
                                        state,
                                        rstd::move(weak),
                                        retain_layout ? Some(rstd::move(layout)) : None() });
        return handle;
    }
    struct Recipe {
        PipelineResourceDesc                     desc;
        u64                                      state;
        Weak<PipelineLayoutResourceEntry>        layout;
        Option<Arc<PipelineLayoutResourceEntry>> retained_layout;
    };
    struct StateRecipeBinding {
        resource::PipelineLayoutHandle layout;
        resource::PipelineRecipeHandle recipe;
    };
    struct StateRecipes {
        Weak<PipelineStateRecipe> source;
        Vec<StateRecipeBinding>   layouts;
    };
    struct Entry {
        Arc<PipelineResourceEntry> pipeline;
        resource::PipelineHandle   handle;
        resource::RenderPassHandle render_pass;
        Arc<vvk::RenderPass>       render_pass_physical;
        RenderPassCacheKey         render_pass_key;
        u64                        observed_count { 0 };
        u64                        last_used { 0 };
    };

    auto NextHandle() -> resource::PipelineHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    using HandleMap = HashMap<resource::PipelineHandle, Weak<PipelineResourceEntry>>;

    HashMap<PipelineVariantKey, Entry>                m_entries;
    HashMap<PipelineVariantKey, Arc<PipelineBuild>>   m_pending;
    u64                                               m_generation { 1 };
    u64                                               m_next_index { 0 };
    HandleMap                                         m_handles;
    PipelineCacheLimits                               m_limits;
    PipelineCacheStats                                m_stats;
    DriverPipelineCache                               m_driver;
    VkDevice                                          m_device {};
    u64                                               m_collection {};
    HashMap<resource::PipelineRecipeHandle, Recipe>   m_recipes;
    HashMap<const PipelineStateRecipe*, StateRecipes> m_state_recipes;
    u64                                               m_next_recipe {};
    HashMap<PipelineCacheKey, u64, rstd::hash::RandomState, PipelineCacheKeyEqual> m_states;
    u64                                                                            m_next_state {};
};

using PipelineResourceCache    = PipelineRegistry;
using RenderPassResourceCache  = RenderPassRegistry;
using FramebufferResourceCache = FramebufferRegistry;

class FramebufferResourceSystem {
public:
    explicit FramebufferResourceSystem(const Device& device, FramebufferResourceCache& cache,
                                       FramebufferCacheDiagnostics& diagnostics)
        : m_device(ref<Device>::from_raw_parts(rstd::addressof(device))),
          m_cache(mut_ref<FramebufferResourceCache>::from_raw_parts(rstd::addressof(cache))),
          m_diagnostics(
              mut_ref<FramebufferCacheDiagnostics>::from_raw_parts(rstd::addressof(diagnostics))) {}

    auto TryCreateFramebuffer(const FramebufferResourceRequest& request)
        -> Result<FramebufferResourceResult, resource::ResourceError> {
        if (request.render_pass == VK_NULL_HANDLE || request.attachments.is_empty()) {
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::MissingDefinition,
                .message = "framebuffer render pass or attachments unavailable"_Str });
        }
        m_diagnostics->Record(MakeFramebufferCacheKey(request));
        return m_cache->TryEnsure(*m_device, request);
    }
    auto CreateFramebuffer(const FramebufferResourceRequest& request)
        -> Option<FramebufferResourceResult> {
        return TryCreateFramebuffer(request).ok();
    }

private:
    ref<Device>                          m_device;
    mut_ref<FramebufferResourceCache>    m_cache;
    mut_ref<FramebufferCacheDiagnostics> m_diagnostics;
};

class PipelineResourceSystem {
public:
    explicit PipelineResourceSystem(const Device& device, PipelineLayoutRegistry& pipeline_layouts,
                                    PipelineResourceCache&   pipeline_cache,
                                    RenderPassResourceCache& render_pass_cache)
        : m_device(ref<Device>::from_raw_parts(rstd::addressof(device))),
          m_pipeline_layouts(rstd::mut_ref<PipelineLayoutRegistry>::from_raw_parts(
              rstd::addressof(pipeline_layouts))),
          m_pipeline_cache(
              mut_ref<PipelineResourceCache>::from_raw_parts(rstd::addressof(pipeline_cache))),
          m_render_pass_cache(mut_ref<RenderPassResourceCache>::from_raw_parts(
              rstd::addressof(render_pass_cache))) {}

    auto TryCreateGraphicsPipeline(PipelineResourceRequest request)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError> {
        return m_pipeline_cache->TryEnsure(
            *m_device, rstd::move(request), *m_render_pass_cache, *m_pipeline_layouts);
    }
    auto CreateGraphicsPipeline(PipelineResourceRequest request) -> Option<PipelineResourceResult> {
        return m_pipeline_cache->Ensure(
            *m_device, rstd::move(request), *m_render_pass_cache, *m_pipeline_layouts);
    }

private:
    ref<Device>                           m_device;
    rstd::mut_ref<PipelineLayoutRegistry> m_pipeline_layouts;
    mut_ref<PipelineResourceCache>        m_pipeline_cache;
    mut_ref<RenderPassResourceCache>      m_render_pass_cache;
};

} // namespace vrento::resource_registry
