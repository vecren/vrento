export module vrento:vulkan.pass.compiled;
export import :vulkan.pass.graph_input;
export import :vulkan.pass.resources;
import :vulkan.pass.factory;
import :vulkan.graph_probe;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

export namespace vrento::vulkan
{
template<typename T>
inline auto try_vulkan_pass(ref<dyn<VulkanPass>> value) -> Option<ref<T>> {
    return pass::try_pass<PassTypes, T>(value);
}
template<typename T>
using BoundVulkanPass  = pass::BoundPass<PassTypes, T>;
using PassBindingOwner = pass::BindingOwner;
using PassFrameBinding = pass::FrameBinding<PassTypes>;

class CompiledPass {
    struct Data {
        DeviceSession                         session;
        PassInput                             description;
        PassExecutionInfo                     pass;
        GraphBindingLayout                    layout;
        Arc<dyn<VulkanPass>>                  native;
        Arc<dyn<PassFactory>>                 factory;
        Option<Arc<GraphicsCompileResources>> resources;
        Arc<ExecutionCounters>                execution;
        Arc<PassBindingOwner>                 identity;
        Data(DeviceSession device, PassInput desc, PassExecutionInfo lowered,
             GraphBindingLayout binding_layout, Arc<dyn<VulkanPass>> implementation,
             Arc<dyn<PassFactory>> factory_owner, Option<Arc<GraphicsCompileResources>> context,
             Arc<ExecutionCounters> counters);
    };
    Arc<Data> data_;
    explicit CompiledPass(Arc<Data> data);
    friend class Renderer;
    friend struct StandaloneFrameBackend;

public:
    CompiledPass(const CompiledPass& other);
    CompiledPass(CompiledPass&&) = default;
    template<typename T>
    auto frame(PassId id, GraphSerial revision, typename T::FrameData input) const
        -> Result<PassFrameBinding, GraphExecutionError> {
        if (data_->description.execution().id != id || data_->description.revision() != revision)
            return Err(GraphExecutionError { GraphExecutionStage::Schema, id });
        return PassFrameBinding::create<T>(
            data_->identity, usize(), id, revision, data_->native, rstd::move(input));
    }
    auto binding_layout() const -> const GraphBindingLayout& { return data_->layout; }
    auto make_bindings() const -> GraphBindings;
    auto record(GraphBindings, Option<PassFrameBinding>, Box<dyn<GraphicsScopeBackend>>,
                texture::Submission&) const -> Result<FrameProgress, GraphExecutionError>;
};

class GraphPreparation;
class CompiledGraph {
    struct Entry {
        PassId                id;
        GraphSerial           revision;
        Arc<dyn<VulkanPass>>  native;
        Arc<dyn<PassFactory>> factory;
    };
    struct Data {
        VulkanPassSet                                graph;
        DeviceSession                                session;
        GraphInput                                   input;
        Vec<Entry>                                   entries;
        Option<Arc<GraphicsCompileResources>>        resources;
        Arc<ExecutionCounters>                       execution;
        Arc<PassBindingOwner>                        identity;
        Arc<PreparedGraphProgram::CompiledExecution> dispatch;
        Data(VulkanPassSet set, DeviceSession device, GraphInput values, Vec<Entry> passes,
             Option<Arc<GraphicsCompileResources>> context, Arc<ExecutionCounters> counters,
             Vec<usize> routes);
    };
    Arc<Data> data_;
    explicit CompiledGraph(Arc<Data> data);
    friend class Renderer;
    friend struct NativeFrameBackend;
    static auto publish(VulkanPassSet graph, DeviceSession session, GraphInput input,
                        Vec<Entry> entries, Option<Arc<GraphicsCompileResources>> resources,
                        Arc<ExecutionCounters> execution)
        -> Result<CompiledGraph, GraphExecutionError>;

public:
    CompiledGraph(const CompiledGraph& other);
    CompiledGraph(CompiledGraph&&)                    = default;
    auto operator=(CompiledGraph&&) -> CompiledGraph& = default;
    auto description() const -> const VulkanPassSet&;
    auto make_bindings() const -> GraphBindings;
    auto description(PassId id) const -> Option<ref<PassInput>>;
    auto input() const -> const GraphInput& { return data_->input; }
    auto descriptions() const -> slice<PassInput> { return data_->input.descriptions(); }
    auto session() const -> const DeviceSession& { return data_->session; }
    template<typename T>
    auto frame(PassId id, GraphSerial revision, typename T::FrameData input) const
        -> Result<PassFrameBinding, GraphExecutionError> {
        auto slot = data_->graph.frame_graph().pass_slot(id);
        if (slot == fg::invalid_index)
            return Err(GraphExecutionError { GraphExecutionStage::Schema, id });
        auto        index = data_->dispatch->routes[usize(slot)];
        const auto& entry = data_->entries[index];
        if (entry.revision != revision)
            return Err(GraphExecutionError { GraphExecutionStage::Schema, id });
        return PassFrameBinding::create<T>(
            data_->identity, index, id, revision, entry.native, rstd::move(input));
    }
    auto prepare_frame(GraphBindings, slice<PassFrameBinding>, Box<dyn<GraphicsScopeBackend>>,
                       bool merge_scopes = true, texture::Submission* work = nullptr,
                       GraphPhysicalSlots* physical = nullptr) const
        -> Result<GraphPreparation, GraphExecutionError>;
    auto instantiate(GraphBindings, slice<PassFrameBinding>, Box<dyn<GraphicsScopeBackend>>,
                     bool merge_scopes = true, texture::Submission* work = nullptr,
                     GraphPhysicalSlots* physical = nullptr) const
        -> Result<Preparation<PreparedGraphProgram>, GraphExecutionError>;
};

template<typename Owner>
struct RetainedNativePass {
    Arc<dyn<VulkanPass>> commands;
    Arc<Owner>           owner;
    Arc<dyn<VulkanPass>> selected;
    auto Record(GraphRecordContext& context) const -> Result<empty, GraphExecutionError> {
        owner->execution->record();
        auto result = commands->Record(context);
        if (result.is_err()) owner->execution->record_failed();
        return result;
    }
};
auto prepare_native(const ExecutionCounters& counters, PassId id,
                    const Arc<dyn<VulkanPass>>& selected, const GraphPrepareContext& context,
                    detail::GraphProbe* probe)
    -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
struct NativeFrameBackend {
    Arc<CompiledGraph::Data>          owner;
    Vec<Option<Arc<dyn<VulkanPass>>>> inputs;
    Box<dyn<GraphicsScopeBackend>>    scopes;
    auto prepare_scope(const GraphicsDescription& description, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError>;
    auto prepare_at(usize slot, const PassExecutionInfo& pass, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<PreparedGraphProgram::PreparedPass>,
                  GraphExecutionError>;
};
struct StandaloneFrameBackend {
    Arc<CompiledPass::Data>        owner;
    Option<PassFrameBinding>       input;
    Box<dyn<GraphicsScopeBackend>> scopes;
    auto prepare_scope(const GraphicsDescription& description, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError>;
    auto prepare(const PassExecutionInfo& pass, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError>;
};
class GraphPreparation {
    PreparedGraphProgram                program_;
    NativeFrameBackend                  backend_;
    Option<GraphExecutionErrorSnapshot> failure_;
    friend class CompiledGraph;
    GraphPreparation(PreparedGraphProgram program, NativeFrameBackend backend);

public:
    GraphPreparation(const GraphPreparation&) = delete;
    GraphPreparation(GraphPreparation&&)      = default;
    auto advance() -> Result<FrameProgress, GraphExecutionError>;
    auto ready() const -> bool { return ! failure_ && program_.ready(); }
    auto failure() const -> Option<GraphExecutionErrorSnapshot>;
    auto program() const -> Option<PreparedGraphProgram>;
};

} // namespace vrento::vulkan
