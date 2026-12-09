export module vrento:vulkan.passes.texture_transfer;
export import :vulkan.graph;
export import :vulkan.renderer;
import rstd;

using namespace rstd::prelude;

namespace vrento::vulkan
{
struct TextureTransferPass {
    PassExecutionInfo description;
    auto              Instantiate(const GraphPrepareContext& context) const
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                  GraphExecutionError>;
};
} // namespace vrento::vulkan
export namespace vrento::vulkan
{
struct TextureCopyDesc {
    using PassDescriptor = pass::PassDesc;
    pass::ContentRef source, target;
    GraphRange       source_range, target_range;
    LogicalQueue     queue { 1, QueueClass::Transfer };
    auto             vulkan_io() const -> VulkanPassIO;
};
struct TextureMipsDesc {
    using PassDescriptor = pass::PassDesc;
    pass::ContentRef source, target;
    GraphIndex       mip_levels {}, layers { 1 };
    LogicalQueue     queue { 1, QueueClass::Transfer };
    auto             validate() const -> Result<empty, GraphError>;
    auto vulkan_io() const -> VulkanPassIO;
};
struct TextureTransferFactory {
    using Pass = TextureTransferPass;
    template<typename T>
    auto Compile(const T&, const PassExecutionInfo& declaration, const PassCompileContext&)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                  GraphExecutionError> {
        bool valid =
            (rstd::mtp::same_as<T, TextureCopyDesc> && declaration.kind == texture_copy_kind) ||
            (rstd::mtp::same_as<T, TextureMipsDesc> && declaration.kind == texture_mips_kind);
        if (! valid)
            return Err(GraphExecutionError { GraphExecutionStage::Schema, declaration.id });
        return CompileDeclared(declaration);
    }

private:
    static auto CompileDeclared(const PassExecutionInfo& declaration)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
struct DeclaredTexturePass {
    PassInput           description;
    fg::ResourceVersion output;
};
auto declare_texture_copy_output(fg::FrameGraphBuilder& builder, PassId id,
                                        pass::ContentRef source, pass::ContentRef output,
                                        GraphRange from = {}, GraphRange to = {},
                                        GraphSerial revision = 1) -> Result<PassInput, GraphError>;
auto declare_texture_copy_output(fg::FrameGraphBuilder& builder, PassId id,
                                        fg::ResourceVersion source, fg::ResourceVersion output,
                                        GraphRange from = {}, GraphRange to = {},
                                        GraphSerial revision = 1) -> Result<PassInput, GraphError>;
auto declare_texture_copy(fg::FrameGraphBuilder& builder, PassId id, pass::ContentRef source,
                                 pass::ContentRef target, GraphRange from = {}, GraphRange to = {},
                                 GraphSerial revision = 1)
    -> Result<DeclaredContentPass, GraphError>;
auto declare_texture_copy(fg::FrameGraphBuilder& builder, PassId id,
                                 fg::ResourceVersion source, fg::ResourceVersion target,
                                 GraphRange from = {}, GraphRange to = {}, GraphSerial revision = 1)
    -> Result<DeclaredTexturePass, GraphError>;
auto declare_texture_mips(fg::FrameGraphBuilder& builder, PassId id, pass::ContentRef source,
                                 GraphIndex mips, GraphIndex layers = 1, GraphSerial revision = 1)
    -> Result<DeclaredContentPass, GraphError>;
auto declare_texture_mips(fg::FrameGraphBuilder& builder, PassId id,
                                 fg::ResourceVersion source, GraphIndex mips, GraphIndex layers = 1,
                                 GraphSerial revision = 1)
    -> Result<DeclaredTexturePass, GraphError>;
auto register_texture_factories(Renderer& renderer) -> Result<empty, GraphExecutionError>;
auto register_texture_passes(VulkanPassBackends& backends)
    -> Result<empty, GraphExecutionError>;
} // namespace vrento::vulkan
