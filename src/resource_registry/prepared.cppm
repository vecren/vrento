export module vrento:resource_registry.prepared;
import rstd;
import :resource;
import :vulkan.api;
import :texture.image;
import :texture.video_playback;

import :resource_registry.texture_registry;
import :resource_registry.buffer_registry;
import :resource_registry.shader_registry;
import :resource_registry.descriptor;
import :resource_registry.graphics;
import :resource_registry.external;
import :resource_registry.physical_bindings;

using rstd::collections::HashMap;
using rstd::sync::Arc;
using namespace rstd::prelude;
using namespace rstd::literals;

export namespace vrento::resource_registry
{

struct PreparedTexture {
    resource::TextureUseHandle   use;
    resource::TextureHandle      resource;
    resource::TextureResourceRef definition;
    auto request() const -> const resource::TextureRequest& { return definition.definition(); }
    Arc<TextureAllocation>   physical;
    vulkan::ImageSlotsRef    image;
    u64                      physical_generation { 0 };
    texture::SubmissionToken completion;
    Vec<usize>               physical_bindings;
    auto                     PhysicalBinding(usize slot) const -> Option<usize>;
    auto                     TextureAt(usize slot) const -> Result<TextureSlot, texture::Error>;
    auto                     ActiveTexture() const -> Result<TextureSlot, texture::Error>;
};

struct PreparedTextureLease {
    resource::TextureHandle resource;
    Arc<TextureAllocation>  physical;
    u64                     physical_generation { 0 };
};

struct PreparedBufferUse {
    resource::BufferUseHandle use;
    PreparedBuffer            buffer;
    Option<usize>             physical_binding;
};

struct PreparedShaderUse {
    resource::ShaderUseHandle use;
    PreparedShader            shader;
};

struct PreparedPipeline {
    resource::PipelineUseHandle use;
    resource::PipelineHandle    resource;
    resource::RenderPassHandle  render_pass;
    Arc<PipelineResourceEntry>  physical;
};

struct PreparedRenderPass {
    resource::RenderPassUseHandle use;
    resource::RenderPassHandle    resource;
    vulkan::RenderPassCacheKey    cache_key;
    Arc<vvk::RenderPass>          physical;
};

struct PreparedFramebuffer {
    resource::FramebufferUseHandle use;
    resource::FramebufferHandle    resource;
    Arc<vvk::Framebuffer>          physical;
};

struct PreparedExternalUse {
    resource::ExternalUseHandle use;
    PreparedExternalFrame       frame;
};

struct PreparedBufferLease {
    resource::BufferHandle resource;
    Arc<BufferPhysical>    physical;
};

struct PreparedShaderLease {
    resource::ShaderHandle resource;
    Arc<ShaderPhysical>    physical;
};

struct PreparedPipelineLease {
    resource::PipelineHandle   resource;
    Arc<PipelineResourceEntry> physical;
};

struct PreparedRenderPassLease {
    resource::RenderPassHandle resource;
    Arc<vvk::RenderPass>       physical;
};

struct PreparedFramebufferLease {
    resource::FramebufferHandle resource;
    Arc<vvk::Framebuffer>       physical;
};

struct PreparedExternalLease {
    resource::ExternalUseHandle use;
    FrameSurfaceLease           lease;
};

struct PreparedResourceLeases {
    Vec<PreparedTextureLease>     textures;
    Vec<PreparedBufferLease>      buffers;
    Vec<PreparedShaderLease>      shaders;
    Vec<PreparedPipelineLease>    pipelines;
    Vec<PreparedRenderPassLease>  render_passes;
    Vec<PreparedFramebufferLease> framebuffers;
    Vec<DescriptorBindingVersion> descriptors;
    Vec<PreparedExternalLease>    externals;
};

class PreparedResourceTable {
public:
    explicit PreparedResourceTable(u64 generation = u64());
    PreparedResourceTable(PreparedResourceTable&&) noexcept;
    auto operator=(PreparedResourceTable&&) noexcept -> PreparedResourceTable&;
    ~PreparedResourceTable();

    void IndexPhysicalBindings();

    auto PhysicalBindings() const -> Option<PhysicalBindingLayout>;

    bool Insert(PreparedTexture texture);

    auto Resolve(resource::TextureUseHandle use) const -> Option<ref<PreparedTexture>>;

    auto ChangedTextureBindings(const PreparedResourceTable& previous) const
        -> Vec<resource::TextureUseHandle>;

    auto DescriptorTextures(resource::DescriptorBindingHandle handle) const
        -> slice<DescriptorTextureBinding>;
    void ForgetDescriptorTextures(resource::DescriptorBindingHandle handle);
    auto TrackDescriptorTextures(resource::DescriptorBindingHandle handle,
                                 slice<DescriptorTextureBinding>   sources) -> bool;
    auto AffectedTextureDescriptors(slice<resource::TextureUseHandle> textures) const
        -> Vec<resource::DescriptorBindingHandle>;

    auto TextureUses(texture::TextureViewRef view) const -> Vec<resource::TextureUseHandle>;
    auto BufferUses(const vulkan::BufferAllocation& allocation) const
        -> Vec<resource::BufferUseHandle>;
    bool Insert(PreparedBufferUse buffer);
    auto Resolve(resource::BufferUseHandle use) const -> Option<ref<PreparedBufferUse>>;

    bool Insert(PreparedShaderUse shader);
    auto Resolve(resource::ShaderUseHandle use) const -> Option<ref<PreparedShaderUse>>;

    bool Insert(PreparedPipeline pipeline);
    auto Resolve(resource::PipelineUseHandle use) const -> Option<ref<PreparedPipeline>>;

    void PublishPipeline(PreparedPipeline pipeline, PreparedRenderPass render_pass);

    bool Insert(PreparedRenderPass render_pass);
    auto Resolve(resource::RenderPassUseHandle use) const -> Option<ref<PreparedRenderPass>>;

    bool Insert(PreparedFramebuffer framebuffer);
    auto Resolve(resource::FramebufferUseHandle use) const -> Option<ref<PreparedFramebuffer>>;

    bool Insert(PreparedDescriptorBinding binding);

    bool Insert(DescriptorBindingVersion version);
    auto Resolve(resource::DescriptorBindingHandle handle) const
        -> Option<ref<DescriptorBindingVersion>>;

    void Insert(PreparedExternalUse external);
    auto Resolve(resource::ExternalUseHandle use) const -> Option<ref<PreparedExternalUse>>;

    auto Generation() const noexcept -> u64 { return m_generation; }
    auto TextureCount() const noexcept -> usize;
    auto BufferCount() const noexcept -> usize;
    auto ShaderCount() const noexcept -> usize;
    auto PipelineCount() const noexcept -> usize;
    auto RenderPassCount() const noexcept -> usize;
    auto FramebufferCount() const noexcept -> usize;
    auto DescriptorCount() const noexcept -> usize;
    auto ExternalCount() const noexcept -> usize;

    auto TextureResources() const -> Vec<resource::TextureHandle>;

    auto Leases() const -> PreparedResourceLeases;

    void CarryForward(PreparedResourceTable&&        previous,
                      resource::ResourcePlanSections prepared_sections);

    auto clone() const -> PreparedResourceTable;

    void ClearPreparedState();

    void Remove(resource::PipelineUseHandle use);
    void Remove(resource::RenderPassUseHandle use);
    void Remove(resource::FramebufferUseHandle use);
    void Remove(resource::DescriptorBindingHandle use);
    void Remove(resource::ExternalUseHandle use);

private:
    using TextureMap     = HashMap<resource::TextureUseHandle, PreparedTexture>;
    using DescriptorMap  = HashMap<resource::DescriptorBindingHandle, DescriptorBindingVersion>;
    using BufferMap      = HashMap<resource::BufferUseHandle, PreparedBufferUse>;
    using ShaderMap      = HashMap<resource::ShaderUseHandle, PreparedShaderUse>;
    using PipelineMap    = HashMap<resource::PipelineUseHandle, PreparedPipeline>;
    using RenderPassMap  = HashMap<resource::RenderPassUseHandle, PreparedRenderPass>;
    using FramebufferMap = HashMap<resource::FramebufferUseHandle, PreparedFramebuffer>;
    using ExternalMap    = HashMap<resource::ExternalUseHandle, PreparedExternalUse>;

    u64                                                                       m_generation { 0 };
    Option<PhysicalBindingLayout>                                             m_physical_bindings;
    TextureMap                                                                m_textures;
    BufferMap                                                                 m_buffers;
    ShaderMap                                                                 m_shaders;
    PipelineMap                                                               m_pipelines;
    RenderPassMap                                                             m_render_passes;
    FramebufferMap                                                            m_framebuffers;
    DescriptorMap                                                             m_descriptors;
    HashMap<resource::DescriptorBindingHandle, Vec<DescriptorTextureBinding>> m_descriptor_textures;
    HashMap<resource::TextureUseHandle, Vec<resource::DescriptorBindingHandle>>
                m_texture_descriptors;
    ExternalMap m_externals;
};

class ResourcePrepareService;

class TexturePrepareTrace {
public:
    enum class Kind
    {
        Plan,
        Decode,
        Upload,
    };

    TexturePrepareTrace(Option<mut_ref<dyn<resource::TexturePrepareObserver>>> observer, Kind kind);

    ~TexturePrepareTrace();

    TexturePrepareTrace(const TexturePrepareTrace&)                    = delete;
    TexturePrepareTrace(TexturePrepareTrace&&)                         = delete;
    auto operator=(const TexturePrepareTrace&) -> TexturePrepareTrace& = delete;
    auto operator=(TexturePrepareTrace&&) -> TexturePrepareTrace&      = delete;

    void Finish();

private:
    Option<mut_ref<dyn<resource::TexturePrepareObserver>>> m_observer;
    Kind                                                   m_kind;
};

struct ResourceContentProviders {
    Option<mut_ref<dyn<resource::TextureContentProvider>>> texture;
    Option<mut_ref<dyn<resource::BufferContentProvider>>>  buffer;
    Option<mut_ref<dyn<resource::ShaderArtifactProvider>>> shader;
};

enum class ResourcePrepareProgress
{
    BatchReady,
    Complete,
};

class ResourcePrepareSession {
public:
    ResourcePrepareSession(const ResourcePrepareSession&)                    = delete;
    auto operator=(const ResourcePrepareSession&) -> ResourcePrepareSession& = delete;
    ResourcePrepareSession(ResourcePrepareSession&&) noexcept;
    auto operator=(ResourcePrepareSession&&) noexcept -> ResourcePrepareSession& = delete;
    ~ResourcePrepareSession();

    auto Plan() const noexcept -> const resource::ResourcePlan& { return m_plan; }
    auto Sections() const noexcept -> resource::ResourcePlanSections { return m_sections; }
    auto TakeTable() && -> PreparedResourceTable;

private:
    friend class ResourcePrepareService;

    struct PendingUse {
        resource::TextureUseHandle   use;
        resource::TextureHandle      resource;
        resource::TextureResourceRef definition;
    };

    struct PendingContent {
        String                                key;
        Option<Arc<rstd::dyn<VideoPlayback>>> playback;
        Vec<PendingUse>                       uses;
    };

    struct DecodedContent {
        usize                                       index;
        Result<Arc<Image>, resource::ResourceError> image;
    };

    ResourcePrepareSession(const resource::ResourcePlan&  plan,
                           resource::ResourcePlanSections sections);

    resource::ResourcePlan                                m_plan;
    resource::ResourcePlanSections                        m_sections;
    PreparedResourceTable                                 m_table;
    Vec<PendingContent>                                   m_pending { Vec<PendingContent>::make() };
    usize                                                 m_next_submit {};
    usize                                                 m_completed {};
    Option<Arc<dyn<resource::TextureLoader>>>             m_loader;
    Option<rstd::thread::ThreadPool>                      m_pool;
    Option<rstd::thread::BlockingTaskSet<DecodedContent>> m_tasks;
};

class ResourcePlanPrepareVisitor {
public:
    ResourcePlanPrepareVisitor(ResourcePrepareService& service, PreparedResourceTable& table,
                               ResourceContentProviders providers);

    auto VisitTexture(const resource::TexturePlanEntry&) -> Result<empty, resource::ResourceError>;
    auto VisitBuffer(const resource::BufferPlanEntry&) -> Result<empty, resource::ResourceError>;
    auto VisitShader(const resource::ShaderPlanEntry&) -> Result<empty, resource::ResourceError>;

private:
    ResourcePrepareService&  m_service;
    PreparedResourceTable&   m_table;
    ResourceContentProviders m_providers;
};

class ResourcePrepareService {
public:
    ResourcePrepareService(resource::TextureRegistry&                  textures,
                           Option<mut_ref<dyn<TexturePrepareBackend>>> textures_backend,
                           BufferRegistry&                             buffers,
                           mut_ref<dyn<vulkan::BufferBackend>>         buffer_backend,
                           ShaderRegistry&                             shaders);

    auto Begin(const resource::ResourcePlan& plan, ResourceContentProviders providers = {},
               resource::ResourcePlanSections sections = resource::ResourcePlanAll,
               Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer = None())
        -> Result<ResourcePrepareSession, resource::ResourceError>;

    auto Prepare(const resource::ResourcePlan& plan, ResourceContentProviders providers = {},
                 resource::ResourcePlanSections sections = resource::ResourcePlanAll,
                 Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer = None())
        -> Result<PreparedResourceTable, resource::ResourceError>;

    auto PrepareBuffer(const resource::BufferPlanEntry& entry, PreparedResourceTable& table,
                       Option<mut_ref<dyn<resource::BufferContentProvider>>> content)
        -> Result<empty, resource::ResourceError>;

    auto PrepareShader(const resource::ShaderPlanEntry& entry, PreparedResourceTable& table,
                       Option<mut_ref<dyn<resource::ShaderArtifactProvider>>> provider)
        -> Result<empty, resource::ResourceError>;

    static auto TextureFailure(resource::ResourceError             error,
                               const resource::TextureResourceRef& definition,
                               resource::TextureUseHandle          use) -> resource::ResourceError;
    auto BeginTextures(slice<resource::TexturePlanEntry> entries, ResourcePrepareSession& session,
                       Option<mut_ref<dyn<resource::TextureContentProvider>>> content,
                       Option<mut_ref<dyn<resource::TexturePrepareObserver>>> observer)
        -> Result<empty, resource::ResourceError>;

    auto Continue(ResourcePrepareSession&                                session,
                  Option<mut_ref<dyn<resource::TexturePrepareObserver>>> observer = None())
        -> Result<ResourcePrepareProgress, resource::ResourceError>;

private:
    static auto SubmitAvailable(ResourcePrepareSession& session)
        -> Result<empty, resource::ResourceError>;

    static void FinishTasks(ResourcePrepareSession& session);

    auto AllocateTexture(const resource::TextureRequest& request)
        -> Result<Arc<TextureAllocation>, resource::ResourceError>;

    auto AllocateTransparentTexture(const resource::TextureRequest& request)
        -> Result<PreparedImageAllocation, resource::ResourceError>;

    auto PublishPrepared(resource::TextureUseHandle use, resource::TextureHandle handle,
                         resource::TextureResourceRef definition, Arc<TextureAllocation> allocation,
                         Option<vulkan::ImageUploadTicket> upload, PreparedResourceTable& table)
        -> Result<empty, resource::ResourceError>;

    static auto InsertPrepared(resource::TextureUseHandle use, resource::TextureHandle handle,
                               resource::TextureResourceRef     definition,
                               const resource::TexturePhysical& physical,
                               PreparedResourceTable&           table)
        -> Result<empty, resource::ResourceError>;

    static auto InsertPrepared(resource::TextureUseHandle use, resource::TextureHandle handle,
                               resource::TextureResourceRef definition,
                               Arc<TextureAllocation> allocation, u64 physical_generation,
                               PreparedResourceTable& table)
        -> Result<empty, resource::ResourceError>;

    resource::TextureRegistry&                  m_textures;
    Option<mut_ref<dyn<TexturePrepareBackend>>> m_textures_backend;
    BufferRegistry&                             m_buffers;
    mut_ref<dyn<vulkan::BufferBackend>>         m_buffer_backend;
    ShaderRegistry&                             m_shaders;
};

} // namespace vrento::resource_registry
