export module vrento:vulkan.graph;
export import :vulkan.pass.execution;
export import :vulkan.texture;
export import :vulkan.pass.pass;
import :resource_registry.resource_key;
import :resource_registry.physical_bindings;
import :vulkan.graph_probe;
import rstd;

using namespace rstd::prelude;

export namespace vrento::vulkan
{
namespace graph_texture = vrento::texture;
struct GraphBinding;
struct GraphHostBufferBinding;
class GraphTextureBinding;
namespace detail
{
struct CompiledResourceUse {
    GraphIndex                 index;
    graph_texture::AccessState target;
};
auto builtin_texture_binding(ref<dyn<GraphBinding>>) -> const GraphTextureBinding*;
} // namespace detail
struct GraphBindingInfo {
    GraphResourceKind       kind;
    graph_texture::Identity identity;
    GraphSerial             bytes {};
    GraphIndex              mip_levels { 1 }, layers { 1 }, aspects { 1 };
    GraphSerial             content_revision {};
};
class GraphBindingFrame {
    friend class GraphTextureBinding;
    friend class GraphBindings;
    Option<graph_texture::Serial>                  revision_;
    Option<rstd::sync::Arc<TextureReadReservation>> reservation_;
    const NativeTexture*                            native_ {};
};
struct GraphBinding {
    using Trait        = GraphBinding;
    using FreezeResult = Result<Option<rstd::sync::Arc<dyn<GraphBinding>>>, GraphExecutionError>;
    static constexpr bool direct = false;
    template<class Self, class = void>
    struct Api {
        using Trait = GraphBinding;
        auto Info() const -> GraphBindingInfo { return rstd::trait_call<0>(this); }
        auto Texture() const -> Option<graph_texture::TextureViewRef> {
            return rstd::trait_call<1>(this);
        }
        auto Use(graph_texture::Submission& work, const PassResourceUse& use,
                 const GraphBindingFrame& frame) const
            -> Result<empty, GraphExecutionError> {
            return rstd::trait_call<2>(this, work, use, frame);
        }
        // None keeps the original binding; mutable access state belongs to this frame.
        auto Freeze(bool read_only, GraphBindingFrame& frame) const -> FreezeResult {
            return rstd::trait_call<3>(this, read_only, frame);
        }
        auto Release(graph_texture::Submission& work, rstd::uint32_t family,
                     const PassResourceUse& next) const -> Result<empty, GraphExecutionError> {
            return rstd::trait_call<4>(this, work, family, next);
        }
    };
    template<class T>
    using Funcs = TraitFuncs<&T::Info, &T::Texture, &T::Use, &T::Freeze, &T::Release>;
};
class GraphPhysicalSlots {
    friend class GraphBindings;
    Option<GraphBindingLayout>                 layout_;
    Vec<resource_registry::PhysicalBindingKey> keys_;
    Vec<bool>                                  written_;
};
class GraphBindings {
    struct Entry {
        Option<rstd::sync::Arc<dyn<GraphBinding>>> binding;
        GraphBindingFrame                         frame;
        const GraphTextureBinding*                 texture {};
    };
    GraphBindingLayout layout_;
    Vec<Entry>         entries_;

    Option<resource_registry::PhysicalBindingLayout> physical_layout_;
    Vec<Option<usize>>                               physical_slots_;
    Option<resource_registry::PhysicalBindingKey>    unique_physical_;

    friend class TextureOutput;
    friend auto record_pass_access(const DeviceSession&, const PassExecutionInfo&,
                                   const GraphBindings&, graph_texture::Submission&,
                                   Option<slice<detail::CompiledResourceUse>>)
        -> Result<empty, GraphExecutionError>;
    auto use_compiled(const DeviceSession&, graph_texture::Submission&, TextureRecording*&,
                      const PassResourceUse&, graph_texture::AccessState, PassId) const
        -> Result<empty, GraphExecutionError>;

    auto add_unique_physical(resource_registry::PhysicalBindingKey key) -> Option<usize>;

    static auto physical_key(ref<dyn<GraphBinding>> binding, const GraphBindingInfo& info,
                             bool written)
        -> resource_registry::PhysicalBindingKey;
    auto physical_writes(slice<resource_registry::PhysicalBindingKey> physical) const -> Vec<bool>;

public:
    explicit GraphBindings(const GraphBindingLayout& layout);
    bool matches(const GraphBindingLayout& layout) const { return layout_.same_layout(layout); }
    auto scope() const -> GraphSerial { return layout_.scope(); }
    void use_physical_layout(Option<resource_registry::PhysicalBindingLayout> layout);
    // Bindings must follow the graph's declared storage and allocation relationships.
    auto bind(GraphBindingSlot slot, rstd::sync::Arc<dyn<GraphBinding>> binding,
              Option<usize> physical = None()) -> Result<empty, GraphExecutionError>;
    auto resolve(GraphBindingSlot slot) const [[clang::lifetimebound]]
    -> Option<ref<dyn<GraphBinding>>>;
    auto use(graph_texture::Submission& work, const PassResourceUse& access, PassId pass) const
        -> Result<empty, GraphExecutionError>;
    auto freeze(const DeviceSession& session, slice<GraphBindingRequirement> resources,
                graph_texture::Submission* work, GraphPhysicalSlots* cached = nullptr) &&
        -> Result<GraphBindings, GraphExecutionError>;
};
auto graph_stages(PassStages stages) -> graph_texture::Stages;
auto graph_texture_access(const PassResourceUse& use) -> Option<graph_texture::Access>;
class GraphTextureBinding {
    graph_texture::TextureViewRef view_;
    friend class GraphBindings;

    auto range(const PassResourceUse& use) const -> graph_texture::Range;
    auto revision_matches(const PassResourceUse& use, const GraphBindingFrame& frame) const
        -> bool {
        return ! frame.revision_ || use.access != GraphAccess::Read || use.version != 0 ||
               *frame.revision_ == view_.texture().content_revision();
    }
    static auto access_error(const PassResourceUse& use, graph_texture::Error error)
        -> GraphExecutionError {
        return { GraphExecutionStage::Access,
                 {},
                 use.resource,
                 GraphExecutionCause::Texture(rstd::move(error)) };
    }

public:
    explicit GraphTextureBinding(graph_texture::TextureViewRef view): view_(rstd::move(view)) {}
    auto Freeze(bool read_only, GraphBindingFrame& frame) const
        -> Result<empty, GraphExecutionError>;
    auto Release(graph_texture::Submission& work, rstd::uint32_t family,
                 const PassResourceUse& next) const -> Result<empty, GraphExecutionError>;
    auto Info() const -> GraphBindingInfo;
    auto Texture() const -> Option<graph_texture::TextureViewRef> {
        return Some(graph_texture::TextureViewRef(view_));
    }
    auto Use(graph_texture::Submission& work, const PassResourceUse& use,
             const GraphBindingFrame& frame) const
        -> Result<empty, GraphExecutionError>;
};
// BufferManager owns barriers; published writes are restricted to their submission.
class GraphUploadedBufferBinding {
    DeviceSession                      session_;
    BufferAllocation                   allocation_;
    Option<texture::SubmissionReceipt> receipt_;
    Vec<GraphRange>                    writes_;

public:
    GraphUploadedBufferBinding(DeviceSession session, BufferAllocation allocation)
        : session_(rstd::move(session)), allocation_(rstd::move(allocation)) {}
    GraphUploadedBufferBinding(DeviceSession session, BufferAllocation allocation,
                               texture::SubmissionReceipt receipt, Vec<GraphRange> writes)
        : session_(rstd::move(session)),
          allocation_(rstd::move(allocation)),
          receipt_(Some(rstd::move(receipt))),
          writes_(rstd::move(writes)) {}
    auto Info() const -> GraphBindingInfo;
    auto Texture() const -> Option<graph_texture::TextureViewRef> { return None(); }
    auto Release(graph_texture::Submission&, rstd::uint32_t family,
                 const PassResourceUse& next) const -> Result<empty, GraphExecutionError>;
    auto Use(graph_texture::Submission& work, const PassResourceUse& use) const
        -> Result<empty, GraphExecutionError>;
};
struct GraphicsScopeInfo {
    VkRenderPass                 render_pass {};
    VkFramebuffer                framebuffer {};
    RenderPassResourceDesc       signature;
    VkRect2D                     area {};
    VkExtent2D                   extent {};
    rstd::array<VkClearValue, 3> clear {};
    unsigned                     clear_count {};
};
auto attachment_load(AttachmentLoad load) -> VkAttachmentLoadOp;
auto attachment_store(AttachmentStore store) -> VkAttachmentStoreOp;
namespace detail
{
enum class ScopeAttachmentRole
{
    Color,
    Resolve,
    Depth
};
struct ScopeAttachmentPlan {
    GraphBindingSlot    binding;
    ResourceId          resource;
    ScopeAttachmentRole role;
};
struct GraphicsScopePlan {
    RenderPassResourceDesc              signature;
    rstd::array<VkClearValue, 3>        clear {};
    rstd::array<ScopeAttachmentPlan, 3> attachments {};
    VkRect2D                            area {};
    bool                                full_target {};
    unsigned                            count {};
    static auto compile(const GraphicsDescription& description) -> GraphicsScopePlan;
};
struct GraphicsScopePlanRef {
    const GraphicsDescription* description {};
    const GraphicsScopePlan*   plan {};
};
} // namespace detail
struct PreparedGraphicsScope {
    using Trait                  = PreparedGraphicsScope;
    static constexpr bool direct = false;
    template<class Self, class = void>
    struct Api {
        using Trait = PreparedGraphicsScope;
        auto Info() const -> GraphicsScopeInfo { return rstd::trait_call<0>(this); }
    };
    template<class T>
    using Funcs = TraitFuncs<&T::Info>;
};
struct GraphPrepareContext {
    const DeviceSession&                                session;
    const GraphBindings&                                bindings;
    Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>> scope;
    detail::GraphicsScopePlanRef                        builtin_scope;
};
struct GraphRecordContext {
    const DeviceSession&                                session;
    const GraphBindings&                                bindings;
    const PassExecutionInfo&                            pass;
    graph_texture::Submission&                          submission;
    Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>> scope;
    auto texture(GraphBindingSlot slot) const -> Option<graph_texture::TextureViewRef> {
        auto bound = bindings.resolve(slot);
        return bound.is_some() ? (*bound)->Texture() : None<graph_texture::TextureViewRef>();
    }
};
struct ExecutionStatistics {
    GraphSerial frame_preparations {}, native_instantiations {}, native_pending {},
        native_failures {}, native_records {}, record_failures {};
};
class ExecutionCounters {
    using Counter = rstd::sync::atomic::Atomic<u64>;
    Counter     frames_, instances_, pending_, failures_, records_, record_failures_;
    static void increment(const Counter& value) {
        value.fetch_add(u64(1), rstd::sync::atomic::Ordering::Relaxed);
    }

public:
    void frame() const { increment(frames_); }
    void instantiate() const { increment(instances_); }
    void pending() const { increment(pending_); }
    void fail() const { increment(failures_); }
    void record() const { increment(records_); }
    void record_failed() const { increment(record_failures_); }
    auto snapshot() const -> ExecutionStatistics {
        auto read = [](const Counter& value) {
            return value.load(rstd::sync::atomic::Ordering::Relaxed).to_primitive();
        };
        return { read(frames_),   read(instances_), read(pending_),
                 read(failures_), read(records_),   read(record_failures_) };
    }
};
struct GraphicsScopeBackend {
    using Trait                  = GraphicsScopeBackend;
    static constexpr bool direct = false;
    template<class Self, class = void>
    struct Api {
        using Trait = GraphicsScopeBackend;
        auto Prepare(const GraphicsDescription& description, const GraphPrepareContext& context)
            -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
                      GraphExecutionError> {
            return rstd::trait_call<0>(this, description, context);
        }
    };
    template<class T>
    using Funcs = TraitFuncs<&T::Prepare>;
};
struct VulkanPassBackend {
    using Trait                  = VulkanPassBackend;
    static constexpr bool direct = false;
    template<class Self, class = void>
    struct Api {
        using Trait = VulkanPassBackend;
        auto Prepare(const PassExecutionInfo& pass, const GraphPrepareContext& context)
            -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                      GraphExecutionError> {
            return rstd::trait_call<0>(this, pass, context);
        }
    };
    template<class T>
    using Funcs = TraitFuncs<&T::Prepare>;
};
class VulkanPassBackends {
    struct Entry {
        GraphSerial                 kind;
        GraphIndex                  schema;
        Box<dyn<VulkanPassBackend>> backend;
    };
    Vec<Entry>                             entries_;
    Option<Box<dyn<GraphicsScopeBackend>>> scopes_;

public:
    void set_scopes(Box<dyn<GraphicsScopeBackend>> scopes);
    auto prepare_scope(const GraphicsDescription& description, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError>;
    auto bind(GraphSerial kind, GraphIndex schema, Box<dyn<VulkanPassBackend>> backend)
        -> Result<empty, GraphExecutionError>;
    auto resolve_passes(const VulkanPassSet& graph, slice<GraphIndex> order)
        -> Result<rstd::sync::Arc<Vec<usize>>, GraphExecutionError>;
    auto prepare_at(usize slot, const PassExecutionInfo& pass, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                  GraphExecutionError>;
    auto prepare(const PassExecutionInfo& pass, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                  GraphExecutionError>;
};
auto record_pass_access(const DeviceSession& session, const PassExecutionInfo& pass,
                               const GraphBindings& bindings, graph_texture::Submission& work,
                               Option<slice<detail::CompiledResourceUse>> order = None())
    -> Result<empty, GraphExecutionError>;
auto record_prepared_pass(const DeviceSession& session, const PassExecutionInfo& pass,
                                 const GraphBindings&                    bindings,
                                 const rstd::sync::Arc<dyn<VulkanPass>>& prepared,
                                 const Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>& scope,
                                 graph_texture::Submission& work, bool enter = true,
                                 bool leave = true, bool access = true,
                                 Option<slice<detail::CompiledResourceUse>> access_order = None(),
                                 const Option<rstd::sync::Arc<ExecutionCounters>>& counters = {})
    -> Result<empty, GraphExecutionError>;
template<typename Backends>
inline auto record_vulkan_pass(DeviceSession session, const PassExecutionInfo& pass,
                               GraphBindings bindings, Backends& backends,
                               graph_texture::Submission& work)
    -> Result<FrameProgress, GraphExecutionError> {
    auto fail = [&](GraphExecutionError error) -> Result<FrameProgress, GraphExecutionError> {
        error.pass = pass.id;
        work.discard();
        return Err(rstd::move(error));
    };
    GraphBindingRequirement requirement;
    auto                    valid = check_pass_execution(
        pass,
        {},
        [&](const PassResourceUse& use) -> const GraphBindingRequirement* {
            auto binding = bindings.resolve(use.binding);
            if (! binding) return nullptr;
            auto info   = (*binding)->Info();
            requirement = { use.resource, info.kind,    info.bytes, info.mip_levels,
                            info.layers,  info.aspects, true };
            return &requirement;
        },
        [](fg::ResourceVersion) {
            return fg::invalid_index;
        });
    if (valid.is_err())
        return fail(
            GraphExecutionError { GraphExecutionStage::Graph,
                                  {},
                                  {},
                                  vrento::vulkan::GraphExecutionCause::Graph(valid.unwrap_err()) });
    auto frozen = rstd::move(bindings).freeze(session, {}, &work);
    if (frozen.is_err()) return fail(frozen.unwrap_err());
    auto flags = session.device().graphics_queue().flags;
    if (pass.queue.capability == QueueClass::Compute && ! (flags & VK_QUEUE_COMPUTE_BIT))
        return fail(GraphExecutionError { GraphExecutionStage::Unsupported });
    GraphPrepareContext context { session, *frozen };
    if (pass.graphics) {
        auto scope = backends.prepare_scope(*pass.graphics, context);
        if (scope.is_err()) return fail(scope.unwrap_err());
        if (! scope->ready()) return Ok(FrameProgress::Pending);
        context.scope = Some(scope->take_ready());
    }
    auto prepared = backends.prepare(pass, context);
    if (prepared.is_err()) return fail(prepared.unwrap_err());
    struct Lease {
        DeviceSession                                       session;
        GraphBindings                                       bindings;
        rstd::sync::Arc<dyn<VulkanPass>>                    pass;
        Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>> scope;
    };
    if (! prepared->ready()) return Ok(FrameProgress::Pending);
    auto instance = prepared->take_ready();
    auto recorded = record_prepared_pass(session, pass, *frozen, instance, context.scope, work);
    if (recorded.is_err()) return Err(recorded.unwrap_err());
    work.retain(Lease { session, frozen.unwrap(), instance.clone(), context.scope.clone() });
    return Ok(FrameProgress::Ready);
}
auto merge_graphics(const PassExecutionInfo& previous, const PassExecutionInfo& next)
    -> bool;
class PreparedGraphProgram {
    struct ScopeGroup {
        usize               first, last;
        GraphicsDescription description;
        detail::GraphicsScopePlan plan;
    };
    struct CompiledExecution {
        Vec<usize> routes;
        // Only merged groups need an override of the declared graphics description.
        Vec<ScopeGroup> groups;
        Vec<usize>      use_offsets;
        Vec<detail::CompiledResourceUse> use_order;
        Vec<detail::GraphicsScopePlan> scope_plans;
        Vec<GraphIndex>                scope_by_pass;

        auto accesses(usize slot) const -> slice<detail::CompiledResourceUse> {
            auto first = use_offsets[slot];
            return use_order.as_slice().subslice(first, use_offsets[slot + usize(1)] - first);
        }
    };
    friend class CompiledGraph;
    friend class GraphPreparation;
    friend struct NativeFrameBackend;

    static auto group_end(slice<PassExecutionInfo> passes, slice<GraphIndex> order, usize first)
        -> usize;
    static auto group_description(const GraphicsDescription& first, const GraphicsDescription& last)
        -> GraphicsDescription;
    static auto compile_execution(const VulkanPassSet& graph, Vec<usize> routes)
        -> rstd::sync::Arc<CompiledExecution>;
    struct PreparedGroup {
        usize                                               last;
        Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>> scope;
    };
    struct PreparedPass {
        Option<rstd::sync::Arc<dyn<VulkanPass>>> input;
        rstd::sync::Arc<dyn<VulkanPass>>         commands;
        explicit PreparedPass(rstd::sync::Arc<dyn<VulkanPass>>         command,
                              Option<rstd::sync::Arc<dyn<VulkanPass>>> bound = {})
            : input(rstd::move(bound)), commands(rstd::move(command)) {}
    };
    struct Prepared {
        Vec<PreparedPass>  passes;
        Vec<PreparedGroup> groups;
        usize              scope_count {};

        auto singleton_group(usize position) const -> const PreparedGroup* {
            if (groups.len() == passes.len()) return &groups[position];
            usize first {}, end = groups.len();
            while (first < end) {
                auto middle = first + (end - first) / usize(2);
                if (groups[middle].last < position)
                    first = middle + usize(1);
                else
                    end = middle;
            }
            if (first == groups.len() || groups[first].last != position) return nullptr;
            auto start = first == usize() ? usize() : groups[first - usize(1)].last + usize(1);
            return start == position ? &groups[first] : nullptr;
        }
    };
    struct Progress {
        Option<rstd::sync::Arc<Vec<usize>>> routes;
        Prepared                            prepared;
        bool                                group_ready {};
        usize                               next_group {};
    };
    struct Data {
        DeviceSession                                            session;
        VulkanPassSet                                            graph;
        const GraphExecutionPlan&                                plan;
        Option<rstd::sync::Arc<CompiledExecution>>                execution;
        GraphBindings                                            bindings;
        Option<rstd::sync::Arc<dyn<rstd::any::Any>>>              native_owner;
        Option<rstd::sync::Arc<ExecutionCounters>>               counters;
        bool                                                     merge_scopes {};
        Option<graph_texture::SubmissionReceipt>                 receipt;
        rstd::sync::Mutex<Progress>                              progress;
        rstd::sync::OnceLock<Prepared>                            prepared;
        Data(DeviceSession device, VulkanPassSet description, GraphBindings resources)
            : session(rstd::move(device)),
              graph(rstd::move(description)),
              plan(graph.frame_graph().inspect()),
              bindings(rstd::move(resources)) {}

        auto access_order(usize slot) const -> Option<slice<detail::CompiledResourceUse>> {
            return execution ? Some((*execution)->accesses(slot)) : None();
        }
    };
    rstd::sync::Arc<Data> data_;
    explicit PreparedGraphProgram(rstd::sync::Arc<Data> data): data_(rstd::move(data)) {}
    static auto begin_preparation(DeviceSession session, VulkanPassSet graph,
                                  GraphBindings bindings, bool merge_scopes,
                                  graph_texture::Submission*                 work,
                                  Option<rstd::sync::Arc<CompiledExecution>> execution,
                                  detail::GraphProbe*                        probe = nullptr,
                                  GraphPhysicalSlots*                        physical = nullptr)
        -> Result<PreparedGraphProgram, GraphExecutionError>;

    template<bool Compiled, typename Backends>
    auto advance(Backends& backends) -> Result<FrameProgress, GraphExecutionError> {
        const auto& data = *data_;
        auto* probe = detail::GraphProbe::current();
        auto  dispatch = detail::GraphProbe::span(probe, detail::GraphWork::Dispatch);
        if (data.session.lost())
            return Err(GraphExecutionError { GraphExecutionStage::Device,
                                             {},
                                             {},
                                             GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST) });
        if (data.receipt &&
            (data.receipt->cancelled() || data.receipt->submitted() || data.receipt->uncertain()))
            return Err(GraphExecutionError { GraphExecutionStage::Prepare });
        auto progress = data.progress.lock().unwrap();
        if (data.prepared.get()) return Ok(FrameProgress::Ready);
        auto& prepared_frame = progress->prepared;
        auto passes = data.graph.passes();
        auto order  = data.plan.order.as_slice();
        if constexpr (! Compiled) {
            if (! progress->routes) {
                auto routes = backends.resolve_passes(data.graph, order);
                if (routes.is_err()) return Err(routes.unwrap_err());
                if ((**routes).len() != passes.len())
                    return Err(GraphExecutionError { GraphExecutionStage::Schema });
                progress->routes = Some(routes.unwrap());
            }
        }
        const auto& routes = [&]() -> const Vec<usize>& {
            if constexpr (Compiled)
                return (*data.execution)->routes;
            else
                return **progress->routes;
        }();
        GraphPrepareContext context { data.session, data.bindings };
        while (prepared_frame.passes.len() < order.len()) {
            auto        position = prepared_frame.passes.len();
            auto        slot     = usize(order[position]);
            const auto& pass     = passes[slot];
            if (! progress->group_ready) {
                auto  group      = detail::GraphProbe::span(probe, detail::GraphWork::PrepareGroup);
                usize last       = position;
                Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>> group_scope;
                context.scope    = None();
                if (pass.graphics) {
                    const auto*                 description = &*pass.graphics;
                    Option<GraphicsDescription> merged;
                    const detail::GraphicsScopePlan* scope_plan {};
                    if (data.merge_scopes) {
                        if constexpr (Compiled) {
                            const auto& groups = (*data.execution)->groups;
                            if (progress->next_group < groups.len() &&
                                groups[progress->next_group].first == position) {
                                const auto& group = groups[progress->next_group];
                                last              = group.last;
                                description       = &group.description;
                                scope_plan        = &group.plan;
                            }
                        } else {
                            last = group_end(passes, order, position);
                            if (last != position) {
                                merged      = Some(group_description(
                                    *description, *passes[usize(order[last])].graphics));
                                description = &*merged;
                            }
                        }
                    }
                    if constexpr (Compiled) {
                        if (! scope_plan) {
                            const auto& compiled = **data.execution;
                            scope_plan = &compiled.scope_plans[usize(compiled.scope_by_pass[slot])];
                        }
                        context.builtin_scope = { description, scope_plan };
                    }
                    auto prepare = detail::GraphProbe::span(probe, detail::GraphWork::PrepareScope);
                    auto scope = backends.prepare_scope(*description, context);
                    if constexpr (Compiled) context.builtin_scope = {};
                    (void)prepare.finish();
                    if (scope.is_err()) {
                        auto error = scope.unwrap_err();
                        error.pass = pass.id;
                        return Err(rstd::move(error));
                    }
                    if (! scope->ready()) return Ok(FrameProgress::Pending);
                    if constexpr (Compiled) {
                        if (last != position) ++progress->next_group;
                    }
                    group_scope = Some(scope->take_ready());
                    ++prepared_frame.scope_count;
                }
                prepared_frame.groups.push({ last, rstd::move(group_scope) });
                progress->group_ready = true;
            }
            const auto& group = prepared_frame.groups[prepared_frame.groups.len() - usize(1)];
            context.scope     = group.scope.clone();
            auto prepare      = detail::GraphProbe::span(probe, detail::GraphWork::PreparePass);
            auto prepared = backends.prepare_at(routes[slot], pass, context);
            (void)prepare.finish();
            if (prepared.is_err()) {
                auto error = prepared.unwrap_err();
                error.pass = pass.id;
                return Err(rstd::move(error));
            }
            if (! prepared->ready()) return Ok(FrameProgress::Pending);
            auto pack = detail::GraphProbe::span(probe, detail::GraphWork::PackPass);
            prepared_frame.passes.push(PreparedPass(prepared->take_ready()));
            if (position == group.last) progress->group_ready = false;
        }
        (void)data.prepared.set(rstd::exchange(prepared_frame, Prepared {}));
        return Ok(FrameProgress::Ready);
    }

public:
    PreparedGraphProgram(const PreparedGraphProgram& other): data_(other.data_.clone()) {}
    PreparedGraphProgram(PreparedGraphProgram&&)                           = default;
    auto        operator=(PreparedGraphProgram&&) -> PreparedGraphProgram& = default;
    static auto begin_prepare(DeviceSession session, VulkanPassSet graph, GraphBindings bindings,
                              bool merge_scopes = true, graph_texture::Submission* work = nullptr)
        -> Result<PreparedGraphProgram, GraphExecutionError>;
    template<typename Backends>
    auto continue_prepare(Backends& backends) -> Result<FrameProgress, GraphExecutionError> {
        return data_->execution ? advance<true>(backends) : advance<false>(backends);
    }
    static auto prepare(DeviceSession session, VulkanPassSet graph, GraphBindings bindings,
                        VulkanPassBackends& backends, bool merge_scopes = true,
                        graph_texture::Submission* work = nullptr)
        -> Result<PreparedGraphProgram, GraphExecutionError>;
    auto ready() const -> bool { return data_->prepared.get().is_some(); }
    auto scope_count() const -> usize;
    auto description() const -> const VulkanPassSet& { return data_->graph; }
    auto schedule() const -> const GraphExecutionPlan& { return data_->plan; }
    auto binding(GraphBindingSlot slot) const -> Option<ref<dyn<GraphBinding>>> {
        return data_->bindings.resolve(slot);
    }
    auto record_batch(usize batch, graph_texture::Submission& work) const
        -> Result<empty, GraphExecutionError>;
    auto record(graph_texture::Submission& work) const -> Result<empty, GraphExecutionError>;
};
} // namespace vrento::vulkan

export namespace rstd
{
template<>
struct Impl<vrento::vulkan::GraphBinding, vrento::vulkan::GraphUploadedBufferBinding>
    : ImplBase<vrento::vulkan::GraphUploadedBufferBinding> {
    auto Info() const -> vrento::vulkan::GraphBindingInfo { return self().Info(); }
    auto Texture() const -> Option<vrento::texture::TextureViewRef> { return self().Texture(); }
    auto Use(vrento::texture::Submission& work, const vrento::vulkan::PassResourceUse& use,
             const vrento::vulkan::GraphBindingFrame&) const
        -> Result<empty, vrento::vulkan::GraphExecutionError> {
        return self().Use(work, use);
    }
    auto Release(vrento::texture::Submission& work, rstd::uint32_t family,
                 const vrento::vulkan::PassResourceUse& next) const
        -> Result<empty, vrento::vulkan::GraphExecutionError> {
        return self().Release(work, family, next);
    }
    auto Freeze(bool, vrento::vulkan::GraphBindingFrame&) const
        -> vrento::vulkan::GraphBinding::FreezeResult {
        return Ok(None());
    }
};
template<>
struct Impl<vrento::vulkan::GraphBinding, vrento::vulkan::GraphTextureBinding>
    : ImplBase<vrento::vulkan::GraphTextureBinding> {
    auto Info() const -> vrento::vulkan::GraphBindingInfo { return self().Info(); }
    auto Texture() const -> Option<vrento::texture::TextureViewRef> { return self().Texture(); }
    auto Use(vrento::texture::Submission& work, const vrento::vulkan::PassResourceUse& use,
             const vrento::vulkan::GraphBindingFrame& frame) const
        -> Result<empty, vrento::vulkan::GraphExecutionError> {
        return self().Use(work, use, frame);
    }
    auto Release(vrento::texture::Submission& work, rstd::uint32_t family,
                 const vrento::vulkan::PassResourceUse& next) const
        -> Result<empty, vrento::vulkan::GraphExecutionError> {
        return self().Release(work, family, next);
    }
    auto Freeze(bool read_only, vrento::vulkan::GraphBindingFrame& frame) const
        -> vrento::vulkan::GraphBinding::FreezeResult {
        auto result = self().Freeze(read_only, frame);
        if (result.is_err()) return Err(result.unwrap_err());
        return Ok(None());
    }
};
} // namespace rstd
