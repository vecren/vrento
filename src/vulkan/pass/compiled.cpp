module vrento;
import :vulkan.pass.compiled;
import :vulkan.pass.graph_input;
import :vulkan.pass.resources;
import :vulkan.pass.factory;
import :vulkan.graph_probe;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

namespace vrento::vulkan
{
PassFrameBinding::PassFrameBinding(Arc<PassBindingOwner> owner, usize slot, PassId id,
                                   GraphSerial revision, Arc<dyn<VulkanPass>> pass,
                                   Arc<dyn<VulkanPass>> binding)
    : owner_(rstd::move(owner)),
      slot_(slot),
      id_(id),
      revision_(revision),
      pass_(rstd::move(pass)),
      binding_(rstd::move(binding)) {}

auto PassFrameBinding::clone() const -> PassFrameBinding {
    return { owner_.clone(), slot_, id_, revision_, pass_.clone(), binding_.clone() };
}

CompiledPass::Data::Data(DeviceSession device, PassInput desc, PassExecutionInfo lowered,
                         GraphBindingLayout binding_layout, Arc<dyn<VulkanPass>> implementation,
                         Arc<dyn<PassFactory>>                 factory_owner,
                         Option<Arc<GraphicsCompileResources>> context,
                         Arc<ExecutionCounters>                counters)
    : session(rstd::move(device)),
      description(rstd::move(desc)),
      pass(rstd::move(lowered)),
      layout(rstd::move(binding_layout)),
      native(rstd::move(implementation)),
      factory(rstd::move(factory_owner)),
      resources(rstd::move(context)),
      execution(rstd::move(counters)),
      identity(Arc<PassBindingOwner>::make()) {}

CompiledPass::CompiledPass(Arc<Data> data): data_(rstd::move(data)) {}

CompiledPass::CompiledPass(const CompiledPass& other): data_(other.data_.clone()) {}

auto CompiledPass::make_bindings() const -> GraphBindings { return GraphBindings(data_->layout); }

CompiledGraph::Data::Data(VulkanPassSet set, DeviceSession device, GraphInput values,
                          Vec<Entry> passes, Option<Arc<GraphicsCompileResources>> context,
                          Arc<ExecutionCounters> counters, Vec<usize> routes)
    : graph(rstd::move(set)),
      session(rstd::move(device)),
      input(rstd::move(values)),
      entries(rstd::move(passes)),
      resources(rstd::move(context)),
      execution(rstd::move(counters)),
      identity(Arc<PassBindingOwner>::make()),
      dispatch(PreparedGraphProgram::compile_execution(graph, rstd::move(routes))) {}

CompiledGraph::CompiledGraph(Arc<Data> data): data_(rstd::move(data)) {}

auto CompiledGraph::publish(VulkanPassSet graph, DeviceSession session, GraphInput input,
                            Vec<Entry> entries, Option<Arc<GraphicsCompileResources>> resources,
                            Arc<ExecutionCounters> execution)
    -> Result<CompiledGraph, GraphExecutionError> {
    Vec<usize> routes;
    routes.resize(graph.passes().len(), usize());
    for (usize i {}; i < entries.len(); ++i) {
        auto slot           = graph.frame_graph().pass_slot(entries[i].id);
        routes[usize(slot)] = i;
    }
    return Ok(CompiledGraph(Arc<Data>::make(rstd::move(graph),
                                            rstd::move(session),
                                            rstd::move(input),
                                            rstd::move(entries),
                                            rstd::move(resources),
                                            rstd::move(execution),
                                            rstd::move(routes))));
}

CompiledGraph::CompiledGraph(const CompiledGraph& other): data_(other.data_.clone()) {}

auto CompiledGraph::description() const -> const VulkanPassSet& { return data_->graph; }

auto CompiledGraph::make_bindings() const -> GraphBindings {
    return GraphBindings(data_->graph.binding_layout());
}

auto CompiledGraph::description(PassId id) const -> Option<ref<PassInput>> {
    auto slot = data_->graph.frame_graph().pass_slot(id);
    if (slot == fg::invalid_index) return None();
    return Some(ref<PassInput>::from_raw_parts(
        &data_->input.descriptions()[data_->dispatch->routes[usize(slot)]]));
}

auto prepare_native(const ExecutionCounters& counters, PassId id,
                    const Arc<dyn<VulkanPass>>& selected, const GraphPrepareContext& context,
                    detail::GraphProbe* probe)
    -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError> {
    auto callback = detail::GraphProbe::span(probe, detail::GraphWork::PassCallback);
    counters.instantiate();
    auto prepared = selected->Prepare(context);
    (void)callback.finish();
    if (prepared.is_err()) {
        auto error = prepared.unwrap_err();
        counters.fail();
        error.pass = id;
        return Err(rstd::move(error));
    }
    if (! prepared->ready()) counters.pending();
    return prepared;
}

auto NativeFrameBackend::prepare_scope(const GraphicsDescription& description,
                                       const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<Arc<dyn<PreparedGraphicsScope>>>, GraphExecutionError> {
    return scopes->Prepare(description, context);
}

auto NativeFrameBackend::prepare_at(usize slot, const PassExecutionInfo& pass,
                                    const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<PreparedGraphProgram::PreparedPass>,
              GraphExecutionError> {
    if (slot >= owner->entries.len() || owner->entries[slot].id != pass.id)
        return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
    auto*       input    = inputs.is_empty() ? nullptr : &inputs[slot];
    const auto& selected = input && *input ? **input : owner->entries[slot].native;
    auto*       probe    = detail::GraphProbe::current();
    auto        prepared = prepare_native(*owner->execution, pass.id, selected, context, probe);
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    if (! prepared->ready()) return Ok(PendingPreparation {});
    auto wrap = detail::GraphProbe::span(probe, detail::GraphWork::WrapPass);
    if (! input) return Ok(PreparedGraphProgram::PreparedPass(prepared->take_ready()));
    return Ok(PreparedGraphProgram::PreparedPass(prepared->take_ready(), input->take()));
}

auto StandaloneFrameBackend::prepare_scope(const GraphicsDescription& description,
                                           const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<Arc<dyn<PreparedGraphicsScope>>>, GraphExecutionError> {
    return scopes->Prepare(description, context);
}

auto StandaloneFrameBackend::prepare(const PassExecutionInfo&   pass,
                                     const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<Arc<dyn<VulkanPass>>>, GraphExecutionError> {
    if (pass.id != owner->description.execution().id)
        return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
    const auto& selected = input ? input->binding_ : owner->native;
    auto*       probe    = detail::GraphProbe::current();
    auto        prepared = prepare_native(*owner->execution, pass.id, selected, context, probe);
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    if (! prepared->ready()) return Ok(PendingPreparation {});
    auto wrap = detail::GraphProbe::span(probe, detail::GraphWork::WrapPass);
    return Ok(Arc<dyn<VulkanPass>>::make(RetainedNativePass<CompiledPass::Data> {
        prepared->take_ready(), owner.clone(), selected.clone() }));
}

GraphPreparation::GraphPreparation(PreparedGraphProgram program, NativeFrameBackend backend)
    : program_(rstd::move(program)), backend_(rstd::move(backend)) {}

auto GraphPreparation::advance() -> Result<FrameProgress, GraphExecutionError> {
    if (failure_)
        return Err(GraphExecutionError { GraphExecutionStage::Prepare,
                                         {},
                                         {},
                                         GraphExecutionCause::Reason(GraphFailure::InvalidState) });
    auto result = program_.advance<true>(backend_);
    if (result.is_err())
        failure_ = Some(GraphExecutionErrorSnapshot::capture(result.as_ref().unwrap_err()));
    return result;
}

auto GraphPreparation::failure() const -> Option<GraphExecutionErrorSnapshot> {
    return failure_.clone();
}

auto GraphPreparation::program() const -> Option<PreparedGraphProgram> {
    return ready() ? Some(PreparedGraphProgram(program_)) : None<PreparedGraphProgram>();
}

auto CompiledPass::record(GraphBindings bindings, Option<PassFrameBinding> input,
                          Box<dyn<GraphicsScopeBackend>> scopes, texture::Submission& work) const
    -> Result<FrameProgress, GraphExecutionError> {
    data_->execution->frame();
    const auto& desc = data_->description;
    const auto& pass = data_->pass;
    if (! bindings.matches(data_->layout) ||
        (input &&
         (! Arc<PassBindingOwner>::ptr_eq(input->owner_, data_->identity) ||
          input->slot_ != usize() || input->id_ != pass.id || input->revision_ != desc.revision() ||
          ! Arc<dyn<VulkanPass>>::ptr_eq(input->pass_, data_->native))))
        return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
    StandaloneFrameBackend backend { data_.clone(), rstd::move(input), rstd::move(scopes) };
    return record_vulkan_pass(data_->session, pass, rstd::move(bindings), backend, work);
}

auto CompiledGraph::prepare_frame(GraphBindings bindings, slice<PassFrameBinding> inputs,
                                  Box<dyn<GraphicsScopeBackend>> scopes, bool merge_scopes,
                                  texture::Submission* work, GraphPhysicalSlots* physical) const
    -> Result<GraphPreparation, GraphExecutionError> {
    auto* probe = detail::GraphProbe::current();
    auto  setup = detail::GraphProbe::span(probe, detail::GraphWork::FrameSetup);
    data_->execution->frame();
    auto inputs_span = detail::GraphProbe::span(probe, detail::GraphWork::Inputs);
    Vec<Option<Arc<dyn<VulkanPass>>>> slots;
    if (! inputs.is_empty())
        slots.resize_with(data_->entries.len(), [] {
            return None<Arc<dyn<VulkanPass>>>();
        });
    for (const auto& input : inputs) {
        if (! Arc<PassBindingOwner>::ptr_eq(input.owner_, data_->identity) ||
            input.slot_ >= data_->entries.len())
            return Err(GraphExecutionError { GraphExecutionStage::Schema, input.id_ });
        const auto& entry = data_->entries[input.slot_];
        if (entry.id != input.id_ || entry.revision != input.revision_ ||
            ! Arc<dyn<VulkanPass>>::ptr_eq(input.pass_, entry.native) || slots[input.slot_])
            return Err(GraphExecutionError { GraphExecutionStage::Schema, input.id_ });
        slots[input.slot_] = Some(input.binding_.clone());
    }
    (void)inputs_span.finish();
    auto started = PreparedGraphProgram::begin_preparation(data_->session,
                                                           data_->graph,
                                                           rstd::move(bindings),
                                                           merge_scopes,
                                                           work,
                                                           Some(data_->dispatch.clone()),
                                                           probe,
                                                           physical);
    if (started.is_err()) return Err(started.unwrap_err());
    auto pack    = detail::GraphProbe::span(probe, detail::GraphWork::PackFrame);
    auto program = started.unwrap();
    {
        auto state          = program.data_.get_mut().unwrap();
        state->native_owner = Some(Arc<dyn<rstd::any::Any>>::make(data_.clone()));
        state->counters     = Some(data_->execution.clone());
    }
    return Ok(GraphPreparation(
        rstd::move(program),
        NativeFrameBackend { data_.clone(), rstd::move(slots), rstd::move(scopes) }));
}

auto CompiledGraph::instantiate(GraphBindings bindings, slice<PassFrameBinding> inputs,
                                Box<dyn<GraphicsScopeBackend>> scopes, bool merge_scopes,
                                texture::Submission* work, GraphPhysicalSlots* physical) const
    -> Result<Preparation<PreparedGraphProgram>, GraphExecutionError> {
    auto* probe = detail::GraphProbe::current();
    if (probe) probe->report();
    auto span = detail::GraphProbe::span(probe, detail::GraphWork::Instantiate);
    // Declare before the frame locals so finish includes releasing temporary backend and inputs.
    decltype(span) finish;
    auto           started = prepare_frame(
        rstd::move(bindings), inputs, rstd::move(scopes), merge_scopes, work, physical);
    if (started.is_err()) return Err(started.unwrap_err());
    auto preparation = started.unwrap();
    auto result      = preparation.advance();
    if (probe) finish = probe->span(detail::GraphWork::Finish);
    if (result.is_err()) return Err(result.unwrap_err());
    if (*result == FrameProgress::Pending) return Ok(PendingPreparation {});
    return Ok(rstd::move(preparation.program_));
}
} // namespace vrento::vulkan
