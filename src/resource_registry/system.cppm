export module vrento:resource_registry.system;
import rstd;
import :resource;
import :vulkan.api;

import :resource_registry.owner;
import :resource_registry.prepared;
import :resource_registry.state;
import :resource_registry.lifetime;
import :resource_registry.local_output;
import :vulkan.texture;
import :vulkan.pipeline_prepare;
import :vulkan.graph;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace vrento::resource_registry
{

class PreparedResourceUploads {
    vulkan::DeviceSession                 session_;
    rstd::sync::Arc<FrameSubmissionLease> frame_;
    texture::Serial                       recording_;
    Vec<PreparedTextureUpdate>            updates_;
    vulkan::BufferUploadSnapshot          buffer_writes_;

public:
    PreparedResourceUploads(vulkan::DeviceSession                 session,
                            rstd::sync::Arc<FrameSubmissionLease> frame, texture::Serial recording,
                            Vec<PreparedTextureUpdate> updates);
    auto BufferWrites() const -> Vec<vulkan::BufferUploadWrite> {
        return frame_->uploads.lock().unwrap()->recorded_buffers.Writes();
    }
    auto BufferBinding(const vulkan::BufferAllocation& allocation) const
        -> rstd::sync::Arc<dyn<vulkan::GraphBinding>>;
    auto Writes() const -> Vec<texture::TextureAccess>;
    auto Add(PreparedTextureUpdate update) -> Result<empty, texture::Error>;
    auto Record(texture::Submission& work) -> Result<empty, resource::ResourceError>;
};

struct PipelinePreparation {
    resource::PipelineHandle               resource;
    resource::RenderPassHandle             render_pass;
    vulkan::PipelineVariantKey             cache_key;
    vulkan::RenderPassCacheKey             render_pass_key;
    bool                                   cache_hit { false };
    u64                                    cache_observed_count { 0 };
    bool                                   render_pass_cache_hit { false };
    u64                                    render_pass_cache_observed_count { 0 };
    rstd::sync::Arc<PipelineResourceEntry> physical;

    auto clone() const -> PipelinePreparation;
};

struct FramebufferPreparation {
    resource::FramebufferHandle resource;
    vulkan::FramebufferCacheKey cache_key;
    bool                        cache_hit { false };
    u64                         cache_observed_count { 0 };
};

struct RenderPassPreparation {
    resource::RenderPassHandle resource;
    vulkan::RenderPassCacheKey cache_key;
    bool                       cache_hit { false };
    u64                        cache_observed_count { 0 };
};

struct GraphicsResourcePreparer {
    using Trait                  = GraphicsResourcePreparer;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = GraphicsResourcePreparer;

        auto PreparePipeline(resource::PipelineUseHandle   pipeline_use,
                             resource::RenderPassUseHandle render_pass_use,
                             const vulkan::Device& device, vulkan::PipelineResourceRequest request)
            -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError> {
            return rstd::trait_call<0>(
                this, pipeline_use, render_pass_use, device, rstd::move(request));
        }

        auto PrepareFramebuffer(resource::FramebufferUseHandle         framebuffer_use,
                                resource::RenderPassUseHandle          render_pass_use,
                                const vulkan::Device&                  device,
                                Vec<vulkan::FramebufferAttachmentDesc> attachments,
                                VkExtent2D                             extent)
            -> Result<FramebufferPreparation, resource::ResourceError> {
            return rstd::trait_call<1>(
                this, framebuffer_use, render_pass_use, device, rstd::move(attachments), extent);
        }

        auto PrepareRenderPass(resource::RenderPassUseHandle use, const vulkan::Device& device,
                               const vulkan::RenderPassResourceDesc& desc)
            -> Result<RenderPassPreparation, resource::ResourceError> {
            return rstd::trait_call<2>(this, use, device, desc);
        }

        auto PrepareDescriptor(const vulkan::Device&          device,
                               resource::PipelineLayoutHandle pipeline_layout, u32 set_index,
                               slice<DescriptorImageBinding>  images,
                               slice<DescriptorBufferBinding> buffers, DescriptorBindingReuse reuse)
            -> Result<resource::DescriptorBindingHandle, resource::ResourceError> {
            return rstd::trait_call<3>(
                this, device, pipeline_layout, set_index, images, buffers, reuse);
        }

        auto UpdateDescriptorImages(resource::DescriptorBindingHandle handle,
                                    slice<DescriptorImageBinding>     images)
            -> Result<empty, resource::ResourceError> {
            return rstd::trait_call<4>(this, handle, images);
        }
        auto PrepareTextureDescriptor(const vulkan::Device&          device,
                                      resource::PipelineLayoutHandle layout, u32 set,
                                      slice<DescriptorTextureBinding> textures,
                                      slice<DescriptorBufferBinding>  buffers)
            -> Result<resource::DescriptorBindingHandle, resource::ResourceError> {
            return rstd::trait_call<5>(this, device, layout, set, textures, buffers);
        }
        auto UpdateDescriptorTextures(resource::DescriptorBindingHandle handle,
                                      slice<DescriptorTextureBinding>   textures)
            -> Result<empty, resource::ResourceError> {
            return rstd::trait_call<6>(this, handle, textures);
        }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::PreparePipeline, &T::PrepareFramebuffer, &T::PrepareRenderPass,
                             &T::PrepareDescriptor, &T::UpdateDescriptorImages,
                             &T::PrepareTextureDescriptor, &T::UpdateDescriptorTextures>;
};

struct ExternalResourcePreparer {
    using Trait                  = ExternalResourcePreparer;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = ExternalResourcePreparer;

        auto PrepareExternal(resource::ExternalUseHandle       external_use,
                             resource::TextureUseHandle        source_use,
                             const vulkan::DeviceCapabilities& capabilities,
                             FrameSurfaceLease lease, rstd::uint32_t graphics_queue_family)
            -> Result<empty, resource::ResourceError> {
            return rstd::trait_call<0>(this,
                                       external_use,
                                       source_use,
                                       capabilities,
                                       rstd::move(lease),
                                       graphics_queue_family);
        }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::PrepareExternal>;
};

enum class FontAtlasUploadStatus
{
    NotResident,
    Recorded,
    Failed
};

enum class ResourcePrepareState
{
    Idle,
    Preparing,
    Prepared,
    Committed,
    Failed,
    Cancelled
};
struct ResourcePrepareStatus {
    u64                                     id {};
    ResourcePrepareState                    state { ResourcePrepareState::Idle };
    resource::ResourcePlanSections          sections {};
    Option<resource::ResourceErrorSnapshot> error;
    auto clone() const -> ResourcePrepareStatus { return { id, state, sections, error.clone() }; }
};

struct ResourceStatistics {
    u64                            buffer_allocations {};
    vulkan::BufferUploadStatistics buffer_uploads;
    TexturePreparationStatistics   textures;
    vulkan::UploadCacheStatistics  upload_cache;
};
class RenderResourceSystem {
public:
    auto Statistics() const -> ResourceStatistics;
    ~RenderResourceSystem();
    auto SetPipelinePreparationMode(vulkan::PipelinePreparationMode mode)
        -> Result<empty, resource::ResourceError>;
    bool Initialize(vulkan::DeviceSession session) {
        return TryInitialize(rstd::move(session)).is_ok();
    }
    auto TryInitialize(vulkan::DeviceSession session) -> Result<empty, resource::ResourceError>;

    auto TryPrepareImage(rstd::sync::Arc<Image> image) -> Result<bool, resource::ResourceError>;
    auto TextureContext() -> vulkan::TextureContext& { return m_registries.Textures().Context(); }
    auto RenderedTarget(ref<str> name)
        -> Result<Preparation<texture::TextureViewRef>, resource::ResourceError>;
    auto RenderedTarget(const resource::TextureResourceRef& definition)
        -> Result<Preparation<texture::TextureViewRef>, resource::ResourceError> {
        return RenderedTarget(m_registries.TextureEntries().Find(definition));
    }

private:
    auto RenderedTarget(Option<resource::TextureHandle> handle)
        -> Result<Preparation<texture::TextureViewRef>, resource::ResourceError>;

public:
    auto Native() -> mut_ref<dyn<vulkan::NativeSubmission>> {
        return dyn<vulkan::NativeSubmission>::from_ref(TextureContext()).as_mut_ref();
    }
    bool AttachWait(texture::Submission& work, vulkan::NativeSemaphoreWait wait) {
        return Native()->AttachWait(work, rstd::move(wait)).is_ok();
    }
    bool AttachSignal(texture::Submission& work, vulkan::NativeSemaphoreSignal signal) {
        return Native()->AttachSignal(work, rstd::move(signal)).is_ok();
    }
    bool AttachFence(texture::Submission& work, vulkan::NativeFence fence) {
        return Native()->AttachFence(work, rstd::move(fence)).is_ok();
    }
    auto SetTextureProducerFactory(rstd::sync::Arc<dyn<TextureProducerFactory>> factory)
        -> Result<empty, resource::ResourceError>;

    void Reset();

    bool Ready() const noexcept { return m_registries.Ready(); }

    auto
    PreparePlan(const resource::ResourcePlan& plan, ResourceContentProviders providers,
                resource::ResourcePlanSections sections = resource::ResourcePlanAll,
                Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer = None())
        -> Result<empty, resource::ResourceError>;

    auto BeginPreparePlan(const resource::ResourcePlan& plan, ResourceContentProviders providers,
                          resource::ResourcePlanSections sections = resource::ResourcePlanAll,
                          Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer =
                              None()) -> Result<u64, resource::ResourceError>;

    auto ContinuePreparePlan(
        u64 id, Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer = None())
        -> Result<ResourcePrepareProgress, resource::ResourceError>;

    auto PrepareStatus() const -> const ResourcePrepareStatus& { return m_prepare_status; }
    auto PrepareActive() const -> bool;
    auto CancelPreparePlan(u64 id) -> bool;
    void AbortPreparePlan();

    auto CommitPreparePlan(u64 id) -> Result<empty, resource::ResourceError>;

    auto Prepared() const -> const PreparedResourceTable& { return m_prepared; }

    void RemovePreparedGraphics(slice<resource::PipelineUseHandle>       pipelines,
                                slice<resource::RenderPassUseHandle>     render_passes,
                                slice<resource::FramebufferUseHandle>    framebuffers,
                                slice<resource::DescriptorBindingHandle> descriptors,
                                slice<resource::ExternalUseHandle>       externals);

    void RemovePreparedDescriptor(resource::DescriptorBindingHandle descriptor) {
        m_prepared.Remove(descriptor);
    }

    auto PreparePipelineLayout(const vulkan::Device& device, const PipelineLayoutRequest& request)
        -> Result<resource::PipelineLayoutHandle, resource::ResourceError>;

    auto PreparePipeline(resource::PipelineUseHandle   pipeline_use,
                         resource::RenderPassUseHandle render_pass_use,
                         const vulkan::Device& device, vulkan::PipelineResourceRequest request)
        -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError>;

    auto PreparePipeline(resource::PipelineUseHandle                         pipeline_use,
                         resource::RenderPassUseHandle                       render_pass_use,
                         const vulkan::Device&                               device,
                         const rstd::sync::Arc<vulkan::PipelineStateRecipe>& source,
                         resource::PipelineLayoutHandle                      layout,
                         const vulkan::RenderPassResourceDesc&               signature)
        -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError>;

private:
    auto PublishPipeline(resource::PipelineUseHandle   pipeline_use,
                         resource::RenderPassUseHandle render_pass_use,
                         PipelineResourceResult        result)
        -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError>;

public:
    auto PrepareFramebuffer(resource::FramebufferUseHandle         framebuffer_use,
                            resource::RenderPassUseHandle          render_pass_use,
                            const vulkan::Device&                  device,
                            Vec<vulkan::FramebufferAttachmentDesc> attachments, VkExtent2D extent)
        -> Result<FramebufferPreparation, resource::ResourceError>;

    auto PrepareRenderPass(resource::RenderPassUseHandle use, const vulkan::Device& device,
                           const vulkan::RenderPassResourceDesc& desc)
        -> Result<RenderPassPreparation, resource::ResourceError>;

    auto PrepareDescriptor(const vulkan::Device&          device,
                           resource::PipelineLayoutHandle pipeline_layout, u32 set_index,
                           slice<DescriptorImageBinding>  images,
                           slice<DescriptorBufferBinding> buffers, DescriptorBindingReuse reuse)
        -> Result<resource::DescriptorBindingHandle, resource::ResourceError>;

    auto UpdateDescriptorImages(resource::DescriptorBindingHandle handle,
                                slice<DescriptorImageBinding>     images)
        -> Result<empty, resource::ResourceError>;
    auto PrepareTextureDescriptor(const vulkan::Device&          device,
                                  resource::PipelineLayoutHandle layout, u32 set,
                                  slice<DescriptorTextureBinding> textures,
                                  slice<DescriptorBufferBinding>  buffers)
        -> Result<resource::DescriptorBindingHandle, resource::ResourceError>;
    auto UpdateDescriptorTextures(resource::DescriptorBindingHandle handle,
                                  slice<DescriptorTextureBinding>   textures)
        -> Result<empty, resource::ResourceError>;
    auto RefreshTextureDescriptors(slice<resource::TextureUseHandle> changed)
        -> Result<empty, resource::ResourceError>;

    bool HasPendingUploads() const;

    auto BeginFrame() -> Result<texture::Submission, texture::Error>;

    auto PreparePendingUploads(texture::Submission& work)
        -> Result<PreparedResourceUploads, resource::ResourceError>;
    bool RecordPendingUploads(texture::Submission& work);

    auto SubmitFrame(texture::Submission work) -> Result<texture::SubmissionToken, texture::Error>;

    auto TryCommitUploads() -> Result<empty, texture::Error>;
    bool CommitUploads() { return TryCommitUploads().is_ok(); }

    auto TryWaitSubmission(const texture::SubmissionToken& token,
                           texture::Serial                 timeout = 5'000'000'000)
        -> Result<empty, texture::Error>;

    auto TryWaitForUploads(texture::Serial timeout = 5'000'000'000)
        -> Result<empty, texture::Error>;
    bool WaitForUploads(texture::Serial timeout = 5'000'000'000) {
        return TryWaitForUploads(timeout).is_ok();
    }

    bool UseTexture(texture::Submission& work, resource::TextureUseHandle use,
                    TextureStateKind target, TextureSubresourceRange range = {},
                    bool discard = false, usize slot = usize(),
                    texture::Stages stages = texture::Stages::None);

    bool GenerateMipmaps(texture::Submission& work, resource::TextureUseHandle use);

    auto UpdateBuffer(resource::BufferUseHandle use, slice<u8> content)
        -> Result<empty, resource::ResourceError>;

    auto PrepareExternal(resource::ExternalUseHandle       external_use,
                         resource::TextureUseHandle        source_use,
                         const vulkan::DeviceCapabilities& capabilities, FrameSurfaceLease lease,
                         rstd::uint32_t graphics_queue_family)
        -> Result<empty, resource::ResourceError>;

    bool Collect(mut_ref<dyn<vulkan::MemoryBudgetSource>> memory) {
        return Collect(memory.as_ref());
    }
    bool Collect(ref<dyn<vulkan::MemoryBudgetSource>> memory);

    auto TryPumpTextureProducers(double seconds) -> Result<empty, resource::ResourceError> {
        return m_registries.TextureEntries().Pump(TextureContext(), seconds);
    }
    bool PumpTextureProducers(double seconds) { return TryPumpTextureProducers(seconds).is_ok(); }
    auto PrepareRegion(ref<str> key, texture::TextureUpload upload, usize slot = usize())
        -> Result<Option<PreparedTextureUpdate>, resource::ResourceError>;
    auto PrepareRegion(const resource::TextureResourceRef& definition,
                       texture::TextureUpload upload, usize slot = usize())
        -> Result<Option<PreparedTextureUpdate>, resource::ResourceError>;

private:
    auto PrepareRegion(Option<resource::TextureHandle> handle, texture::TextureUpload upload,
                       usize slot)
        -> Result<Option<PreparedTextureUpdate>, resource::ResourceError>;

public:
    FontAtlasUploadStatus QueueRegion(texture::Submission& work, ref<str> key,
                                      texture::TextureUpload upload, usize slot = usize());
    auto TryCreateLocalSwapchain(const vulkan::Device& device, unsigned width, unsigned height,
                                 VkImageTiling tiling)
        -> Result<ExSwapchainOwner, resource::ResourceError>;
    auto CreateLocalSwapchain(const vulkan::Device& device, unsigned width, unsigned height,
                              VkImageTiling tiling) -> Option<ExSwapchainOwner> {
        return TryCreateLocalSwapchain(device, width, height, tiling).ok();
    }
    auto TryCreateHeadlessSurface(unsigned width, unsigned height)
        -> Result<ExSwapchainOwner, resource::ResourceError>;
    void ClearTextures();
    void ClearPreparedGraphics() { m_prepared.ClearPreparedState(); }
    void ClearTransientTextures() { m_registries.TextureEntries().ClearGraphResources(); }
    void EvictUnusedBuffers() { m_registries.Buffers().EvictUnused(); }

    auto PipelineDiagnostics() -> PipelineCacheDiagnostics& {
        return m_registries.PipelineDiagnostics();
    }
    auto FramebufferDiagnostics() -> FramebufferCacheDiagnostics& {
        return m_registries.FramebufferDiagnostics();
    }

private:
    auto ResolveDescriptorTextures(slice<DescriptorTextureBinding> textures) const
        -> Result<Vec<DescriptorImageBinding>, resource::ResourceError>;
    auto ReplaceDescriptorImages(resource::DescriptorBindingHandle handle,
                                 slice<DescriptorImageBinding>     images)
        -> Result<empty, resource::ResourceError>;
    void FailPreparePlan(const resource::ResourceError& error);
    struct PipelineRecipeEntry {
        resource::PipelineUseHandle    use;
        resource::PipelineRecipeHandle recipe;
        vulkan::RenderPassResourceDesc signature;
    };
    void ReleasePipelineRecipes();
    void ClosePipelinePreparation();
    struct PrepareRollback {
        PreparedResourceTable table;
    };

    ResourceRegistries                            m_registries;
    u64                                           m_next_prepare_id {};
    ResourcePrepareStatus                         m_prepare_status;
    Option<ResourcePrepareSession>                m_prepare_session;
    Vec<PipelineRecipeEntry>                      m_pipeline_recipes;
    HashSet<resource::PipelineUseHandle>          m_pending_pipeline_uses;
    Option<vulkan::PipelinePreparationQueue>      m_pipeline_preparation;
    PreparedResourceTable                         m_prepared;
    Option<PrepareRollback>                       m_prepare_rollback;
    Option<rstd::sync::Arc<FrameSubmissionLease>> m_frame;
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<vrento::resource_registry::GraphicsResourcePreparer,
            vrento::resource_registry::RenderResourceSystem>
    : ImplBase<vrento::resource_registry::RenderResourceSystem> {
    auto PreparePipeline(vrento::resource::PipelineUseHandle     pipeline_use,
                         vrento::resource::RenderPassUseHandle   render_pass_use,
                         const vrento::vulkan::Device&           device,
                         vrento::vulkan::PipelineResourceRequest request)
        -> Result<vrento::Preparation<vrento::resource_registry::PipelinePreparation>,
                  vrento::resource::ResourceError> {
        return this->self().PreparePipeline(
            pipeline_use, render_pass_use, device, rstd::move(request));
    }

    auto PrepareFramebuffer(vrento::resource::FramebufferUseHandle         framebuffer_use,
                            vrento::resource::RenderPassUseHandle          render_pass_use,
                            const vrento::vulkan::Device&                  device,
                            Vec<vrento::vulkan::FramebufferAttachmentDesc> attachments,
                            VkExtent2D                                     extent)
        -> Result<vrento::resource_registry::FramebufferPreparation,
                  vrento::resource::ResourceError> {
        return this->self().PrepareFramebuffer(
            framebuffer_use, render_pass_use, device, rstd::move(attachments), extent);
    }

    auto PrepareRenderPass(vrento::resource::RenderPassUseHandle         use,
                           const vrento::vulkan::Device&                 device,
                           const vrento::vulkan::RenderPassResourceDesc& desc)
        -> Result<vrento::resource_registry::RenderPassPreparation,
                  vrento::resource::ResourceError> {
        return this->self().PrepareRenderPass(use, device, desc);
    }

    auto PrepareDescriptor(const vrento::vulkan::Device&          device,
                           vrento::resource::PipelineLayoutHandle pipeline_layout, u32 set_index,
                           slice<vrento::resource_registry::DescriptorImageBinding>  images,
                           slice<vrento::resource_registry::DescriptorBufferBinding> buffers,
                           vrento::resource_registry::DescriptorBindingReuse         reuse)
        -> Result<vrento::resource::DescriptorBindingHandle, vrento::resource::ResourceError> {
        return this->self().PrepareDescriptor(
            device, pipeline_layout, set_index, images, buffers, reuse);
    }

    auto UpdateDescriptorImages(vrento::resource::DescriptorBindingHandle                handle,
                                slice<vrento::resource_registry::DescriptorImageBinding> images)
        -> Result<empty, vrento::resource::ResourceError> {
        return this->self().UpdateDescriptorImages(handle, images);
    }
    auto
    PrepareTextureDescriptor(const vrento::vulkan::Device&          device,
                             vrento::resource::PipelineLayoutHandle layout, u32 set,
                             slice<vrento::resource_registry::DescriptorTextureBinding> textures,
                             slice<vrento::resource_registry::DescriptorBufferBinding>  buffers)
        -> Result<vrento::resource::DescriptorBindingHandle, vrento::resource::ResourceError> {
        return this->self().PrepareTextureDescriptor(device, layout, set, textures, buffers);
    }
    auto
    UpdateDescriptorTextures(vrento::resource::DescriptorBindingHandle                  handle,
                             slice<vrento::resource_registry::DescriptorTextureBinding> textures)
        -> Result<empty, vrento::resource::ResourceError> {
        return this->self().UpdateDescriptorTextures(handle, textures);
    }
};

template<>
struct Impl<vrento::resource_registry::ExternalResourcePreparer,
            vrento::resource_registry::RenderResourceSystem>
    : ImplBase<vrento::resource_registry::RenderResourceSystem> {
    auto PrepareExternal(vrento::resource::ExternalUseHandle       external_use,
                         vrento::resource::TextureUseHandle        source_use,
                         const vrento::vulkan::DeviceCapabilities& capabilities,
                         vrento::FrameSurfaceLease lease, rstd::uint32_t graphics_queue_family)
        -> Result<empty, vrento::resource::ResourceError> {
        return this->self().PrepareExternal(
            external_use, source_use, capabilities, rstd::move(lease), graphics_queue_family);
    }
};

template<>
struct Impl<vrento::resource::BufferContentWriter, vrento::resource_registry::RenderResourceSystem>
    : ImplBase<vrento::resource_registry::RenderResourceSystem> {
    auto UpdateBuffer(vrento::resource::BufferUseHandle use, slice<u8> content)
        -> Result<empty, vrento::resource::ResourceError> {
        return this->self().UpdateBuffer(use, content);
    }
};

} // namespace rstd
