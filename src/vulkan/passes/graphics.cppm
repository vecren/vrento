export module vrento:vulkan.passes.graphics;
export import :vulkan.renderer;
export import :vulkan.pipeline_layout;
import :resource_registry.system;
import :pass.resources;
import rstd;

using namespace rstd::literals;

export namespace vrento::vulkan
{
inline constexpr GraphSerial graphics_draw_kind  = 0x7672742e64726177ULL;
inline constexpr GraphSerial graphics_clear_kind = 0x7672742e636c6561ULL;

struct GraphicsTextureRead {
    pass::ContentRef content;
    GraphRange       range;
    PassStages       stages { PassStages::Fragment };
    auto clone() const -> GraphicsTextureRead { return { content.clone(), range, stages }; }
};
struct GraphicsBufferRead {
    pass::ContentRef content;
    GraphRange       range;
    PassUsage        usage { PassUsage::Uniform };
    PassStages       stages { PassStages::Vertex | PassStages::Fragment };
    auto clone() const -> GraphicsBufferRead { return { content.clone(), range, usage, stages }; }
};
struct GraphicsAttachment {
    pass::ContentRef         target;
    Option<pass::ContentRef> previous;
    AttachmentLoad           load { AttachmentLoad::Clear };
    AttachmentStore          store { AttachmentStore::Store };
    array<float, 4>          clear {};
    GraphIndex               stencil {};
    Option<AttachmentLoad>   stencil_load;
    Option<AttachmentStore>  stencil_store;
    Option<texture::Aspect>   aspect;
    auto depth_aspects() const -> GraphIndex {
        if (aspect) return texture::aspect_mask(*aspect);
        const auto resource = target.texture();
        if (resource && resource->definition().definition)
            return texture::aspect_mask(
                texture::format_aspect(resource->definition().definition->format));
        return texture::aspect_mask(texture::Aspect::Depth);
    }
    auto                     clone() const -> GraphicsAttachment {
        return { target.clone(), previous.clone(), load, store, clear,
                 stencil, stencil_load, stencil_store, aspect };
    }
    auto execution() const -> GraphAttachment {
        auto version = target.version();
        return { version.resource, version.version, load, store, clear, stencil, {},
                 stencil_load, stencil_store };
    }
};
struct GraphicsAttachments {
    Option<GraphicsAttachment> color, depth, resolve;
    GraphIndex                 x {}, y {}, width {}, height {};
    bool                       full_target { true };
    auto                       clone() const -> GraphicsAttachments {
        return { color ? Some(color->clone()) : None(),
                 depth ? Some(depth->clone()) : None(),
                 resolve ? Some(resolve->clone()) : None(),
                 x,
                 y,
                 width,
                 height,
                 full_target };
    }
    auto execution() const -> GraphicsDescription {
        return { color ? Some(color->execution()) : None(),
                 depth ? Some(depth->execution()) : None(),
                 resolve ? Some(resolve->execution()) : None(),
                 x,
                 y,
                 width,
                 height,
                 full_target };
    }
};
struct GraphicsPassResources {
    Vec<GraphicsTextureRead> textures;
    Vec<GraphicsBufferRead>  buffers;
    GraphicsAttachments      attachments;
    auto                     clone() const -> GraphicsPassResources {
        return { textures.clone(), buffers.clone(), attachments.clone() };
    }
};
auto graphics_buffer_read(const fg::FrameGraphBuilder& graph,
                                 const pass::GraphResources&  resources,
                                 resource::BufferUseHandle    use)
    -> Result<GraphicsBufferRead, GraphError>;

auto graphics_buffer_reads(const fg::FrameGraphBuilder&     graph,
                                  const pass::GraphResources&      resources,
                                  slice<resource::BufferUseHandle> uses)
    -> Result<Vec<GraphicsBufferRead>, GraphError>;
auto graphics_io(const GraphicsPassResources& resources, GraphSerial kind) -> VulkanPassIO;
auto resolve_graphics_inputs(const fg::FrameGraphBuilder& graph, PassId id,
                                    GraphicsPassResources resources)
    -> Result<GraphicsPassResources, GraphError>;
auto validate_graphics(const GraphicsPassResources& resources) -> Result<empty, GraphError>;
struct GraphicsDrawDesc {
    using PassDescriptor = pass::PassDesc;
    GraphicsPassResources             resources;
    resource::PipelineUseHandle       pipeline;
    resource::RenderPassUseHandle     render_pass;
    PipelineResourceRequest           request;
    Option<PipelineLayoutRequirement> layout;
    // With a shared state, request supplies only the current render pass.
    Option<Arc<PipelineStateRecipe>> state;
    auto                             pipeline_state() const -> const PipelineResourceRequest& {
        return state ? (**state).state() : request;
    }
    auto vulkan_io() const -> VulkanPassIO { return graphics_io(resources, graphics_draw_kind); }
    auto validate() const -> Result<empty, GraphError> { return validate_graphics(resources); }
    auto clone() const -> GraphicsDrawDesc {
        return { resources.clone(),
                 pipeline,
                 render_pass,
                 request.clone(),
                 layout ? Some(layout->clone()) : None(),
                 state.clone() };
    }
};
struct GraphicsClearDesc {
    using PassDescriptor = pass::PassDesc;
    GraphicsPassResources resources;
    auto vulkan_io() const -> VulkanPassIO { return graphics_io(resources, graphics_clear_kind); }
    auto validate() const -> Result<empty, GraphError> {
        auto valid = validate_graphics(resources);
        if (valid.is_err()) return valid;
        if (! resources.textures.is_empty() || ! resources.buffers.is_empty())
            return Err(GraphError { GraphErrorKind::Conflict });
        return Ok(empty {});
    }
};
auto declare_graphics_clear(fg::FrameGraphBuilder& graph, PassId id, pass::ContentRef target,
                                   array<float, 4> clear, GraphSerial revision = 1,
                                   String name = {}) -> Result<DeclaredContentPass, GraphError>;
auto declare_graphics_clear(fg::FrameGraphBuilder& graph, PassId id,
                                   fg::ResourceVersion target, array<float, 4> clear,
                                   GraphSerial revision = 1, String name = {})
    -> Result<PassInput, GraphError>;
struct GraphicsDrawRange {
    rstd::uint32_t count {}, first {};
};
class GraphicsDrawBindings {
public:
    struct Data {
        Vec<BufferAllocation>    vertices, buffers;
        Option<BufferAllocation> indices;
        Vec<VkViewport>          viewports;
        Vec<VkRect2D>            scissors;
    };

    explicit GraphicsDrawBindings(Data data): data_(Arc<Data>::make(rstd::move(data))) {}
    auto clone() const -> GraphicsDrawBindings { return GraphicsDrawBindings(data_.clone()); }
    auto view() const -> ref<Data> { return data_.deref(); }

private:
    explicit GraphicsDrawBindings(Arc<Data> data): data_(rstd::move(data)) {}
    Arc<Data> data_;
};
struct GraphicsFrameData {
    Vec<resource_registry::DescriptorBindingVersion> descriptors;
    Option<GraphicsDrawBindings>                     bindings;
    Vec<texture::TextureViewRef>                     textures;
    Vec<texture::SamplerRef>                         samplers;
    Vec<GraphicsDrawRange>                           draws;
    rstd::uint32_t                                   instances { 1 };
    bool                                             visible { true };
};
struct PreparedGraphicsLayouts {
    PipelineLayoutPlan        plan;
    PipelineLayoutAssignments assignments;
};
auto prepare_graphics_layouts(resource_registry::RenderResourceSystem& resources,
                                     const Device& device, slice<PassInput> descriptions,
                                     Vec<PipelineLayoutRequirement> requirements = {},
                                     PipelineLayoutPolicy           policy       = {})
    -> Result<PreparedGraphicsLayouts, resource::ResourceError>;

struct GraphicsDrawCommands {
    DeviceSession                                 session;
    Arc<resource_registry::PipelineResourceEntry> pipeline;
    Arc<GraphicsFrameData>                        frame;
    auto Record(GraphRecordContext& context) const -> Result<empty, GraphExecutionError>;
};
struct GraphicsDrawPass {
    using FrameData = GraphicsFrameData;
    DeviceSession                                 session;
    Arc<resource_registry::PipelineResourceEntry> pipeline;
    auto Instantiate(const GraphPrepareContext&, Arc<GraphicsFrameData>) const
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
struct GraphicsClearCommands {
    auto Record(GraphRecordContext&) const -> Result<empty, GraphExecutionError> {
        return Ok(empty {});
    }
};
struct GraphicsClearPass {
    auto Instantiate(const GraphPrepareContext&) const
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
struct GraphicsDrawFactory {
    using Pass = GraphicsDrawPass;
    auto Compile(const GraphicsDrawDesc&, const PassExecutionInfo&, const PassCompileContext&)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
struct GraphicsClearFactory {
    using Pass = GraphicsClearPass;
    auto Compile(const GraphicsClearDesc&, const PassExecutionInfo&, const PassCompileContext&)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
} // namespace vrento::vulkan

export namespace rstd
{

} // namespace rstd

export namespace vrento::vulkan
{
auto register_graphics_factories(Renderer& renderer) -> Result<empty, GraphExecutionError>;
} // namespace vrento::vulkan
