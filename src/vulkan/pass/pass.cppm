export module vrento:vulkan.pass.pass;
export import :vulkan.pass.error;
export import :pass.lifecycle;
import rstd;

export namespace vrento::vulkan
{
struct GraphPrepareContext;
struct GraphRecordContext;
struct PassCompileContext;
class PassInput;

struct PassTypes {
    using Input          = PassInput;
    using CompileContext = PassCompileContext;
    using ExecutionInfo  = PassExecutionInfo;
    using PrepareContext = GraphPrepareContext;
    using RecordContext  = GraphRecordContext;
    using Error          = GraphExecutionError;

    static auto schema(PassId id) -> Error { return Error { GraphExecutionStage::Schema, id }; }
    static auto prepare_error() -> Error { return Error { GraphExecutionStage::Prepare }; }
    static auto record_error() -> Error { return Error { GraphExecutionStage::Record }; }
};

using VulkanPass = pass::Pass<PassTypes>;
} // namespace vrento::vulkan

export namespace rstd
{
template<class T>
using VulkanPassImplementation = PassImplementation<vrento::vulkan::PassTypes, T>;
} // namespace rstd
