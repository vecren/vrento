export module vrento:vulkan.texture_output;
import :vulkan.passes.graphics;
import :vulkan.passes.surface;
import :vulkan.frame;
import :vulkan.graph;
import :vulkan.renderer;
import :vulkan.shader_compile;
import rstd;

export namespace vrento::vulkan
{
auto texture_output_layout(resource::PipelineUseHandle pipeline) -> PipelineLayoutRequirement;
auto texture_output_recipe(ref<dyn<ShaderBackend>> backend, resource::PipelineUseHandle pipeline,
                           resource::RenderPassUseHandle  render_pass,
                           resource::PipelineLayoutHandle layout, VkFormat format, bool opaque)
    -> Result<GraphicsDrawDesc, resource::ResourceError>;
auto texture_output_frame(const resource_registry::DescriptorBindingVersion& descriptor,
                          VkExtent2D extent) -> GraphicsFrameData;
auto declare_graphics_surface_output(fg::FrameGraphBuilder& graph, PassId draw_id,
                                     PassId release_id, pass::ContentRef source,
                                     pass::ContentRef target, GraphicsDrawDesc draw)
    -> Result<DeclaredSurfaceOutput, GraphError>;
class TextureOutput {
    struct Prepared {
        Arc<rstd::sync::Mutex<resource_registry::RenderResourceSystem>> resources;
        resource::DescriptorBindingHandle                               descriptor;
        ~Prepared();
        Prepared(Arc<rstd::sync::Mutex<resource_registry::RenderResourceSystem>> owner,
                 resource::DescriptorBindingHandle                               binding);
    };
    Option<resource::TextureUseHandle>    source_;
    VkFormat                              format_ { VK_FORMAT_UNDEFINED };
    Option<resource::PipelineUseHandle>   pipeline_;
    Option<resource::RenderPassUseHandle> render_pass_;
    Option<Arc<rstd::sync::Mutex<resource_registry::RenderResourceSystem>>> resources_;
    Option<Arc<Prepared>>                                                   prepared_;

public:
    void configure(Option<resource::TextureUseHandle> source, VkFormat format);
    void graphics_resources(resource::PipelineUseHandle   pipeline,
                            resource::RenderPassUseHandle pass);
    auto source() const -> Option<resource::TextureUseHandle> { return source_; }
    auto pipeline() const -> Option<resource::PipelineUseHandle> { return pipeline_; }
    auto render_pass() const -> Option<resource::RenderPassUseHandle> { return render_pass_; }
    auto descriptor() const -> Option<resource::DescriptorBindingHandle>;
    auto graphics() const -> bool { return format_ != VK_FORMAT_UNDEFINED; }
    void clear();
    auto prepare(Arc<rstd::sync::Mutex<resource_registry::RenderResourceSystem>> resources,
                 const PipelineLayoutAssignments&                                layouts)
        -> Result<empty, resource::ResourceError>;
    auto capture(const CompiledGraph& compiled, ResourceId logical_surface, PassId output,
                 PassId release, SurfaceTarget target, Arc<GraphicsScopeCache> scopes) const
        -> Result<GraphFrameRequest, GraphExecutionError>;
};
} // namespace vrento::vulkan
