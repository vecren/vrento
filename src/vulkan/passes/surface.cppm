export module vrento:vulkan.passes.surface;
export import :vulkan.graph_surface;
export import :vulkan.renderer;
import rstd;

export namespace vrento::vulkan
{
struct SurfaceTransferDesc {
    using PassDescriptor = pass::PassDesc;
    pass::ContentRef source, target;
    auto             vulkan_io() const -> VulkanPassIO;
};
struct SurfaceReleaseDesc {
    using PassDescriptor = pass::PassDesc;
    pass::ContentRef source;
    PassStages       stages { PassStages::Transfer };
    auto             vulkan_io() const -> VulkanPassIO;
};
struct SurfaceFrameData {
    FrameSurfaceLease lease;
};
struct DeclaredSurfaceOutput {
    PassInput           transfer, release;
    fg::ResourceVersion output;
};
auto declare_surface_output(fg::FrameGraphBuilder& graph, PassId transfer_id,
                                   PassId release_id, pass::ContentRef source,
                                   pass::ContentRef target, GraphSerial revision = 1)
    -> Result<DeclaredSurfaceOutput, GraphError>;
auto declare_surface_output(fg::FrameGraphBuilder& graph, PassId transfer_id,
                                   PassId release_id, fg::ResourceVersion source,
                                   fg::ResourceVersion target, GraphSerial revision = 1)
    -> Result<DeclaredSurfaceOutput, GraphError>;
struct SurfacePass {
    using FrameData = SurfaceFrameData;
    PassExecutionInfo declaration;
    bool              transfer {};
    auto              Instantiate(const GraphPrepareContext&, Arc<SurfaceFrameData>) const
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
struct SurfaceTransferFactory {
    using Pass = SurfacePass;
    auto Compile(const SurfaceTransferDesc&, const PassExecutionInfo& pass,
                 const PassCompileContext&)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
struct SurfaceReleaseFactory {
    using Pass = SurfacePass;
    auto Compile(const SurfaceReleaseDesc&, const PassExecutionInfo& pass,
                 const PassCompileContext&)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
auto register_surface_factories(Renderer& renderer) -> Result<empty, GraphExecutionError>;
} // namespace vrento::vulkan
