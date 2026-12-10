export module vrento:vulkan.graph_queue;
import :vulkan.graph;
import rstd;

namespace vrento::vulkan
{
struct QueueSubmitDelegate {
    rstd::sync::Arc<dyn<NativeQueueSubmit>> owner;
    auto Submit(const vvk::Queue& queue, const VkSubmitInfo& info, VkFence fence) const
        -> VkResult {
        return owner->Submit(queue, info, fence);
    }
};
} // namespace vrento::vulkan
namespace rstd
{
template<>
struct Impl<vrento::vulkan::NativeQueueSubmit, vrento::vulkan::QueueSubmitDelegate>
    : ImplBase<vrento::vulkan::QueueSubmitDelegate> {
    auto Submit(const vvk::Queue& queue, const VkSubmitInfo& info, VkFence fence) const
        -> VkResult {
        return self().Submit(queue, info, fence);
    }
};
} // namespace rstd
export namespace vrento::vulkan
{
struct GraphQueueAssignment {
    LogicalQueue    logical;
    QueueParameters native;
};
enum class GraphSubmissionStatus
{
    Submitted,
    Failed,
    Partial,
    Uncertain
};
struct GraphQueueState {
    PreparedGraphProgram     program;
    Vec<Box<TextureContext>> queues;
    Vec<usize>               mapping;
    struct Handoff {
        usize            source, target;
        PassResourceUse  use;
        GraphBindingSlot source_binding;
    };
    Vec<Handoff> handoffs;
    explicit GraphQueueState(PreparedGraphProgram value): program(rstd::move(value)) {}
};
using SharedGraphQueue = rstd::sync::Arc<rstd::sync::Mutex<GraphQueueState>>;
class GraphSubmission {
    SharedGraphQueue                    owner_;
    Vec<graph_texture::SubmissionToken> tokens_;
    GraphSubmissionStatus               status_ { GraphSubmissionStatus::Submitted };
    Option<GraphExecutionError>         error_;
    Option<GraphExecutionErrorSnapshot> diagnostic_;
    friend class GraphQueueProgram;
    explicit GraphSubmission(SharedGraphQueue owner): owner_(rstd::move(owner)) {}

public:
    GraphSubmission(GraphSubmission&&) = default;
    auto status() const -> GraphSubmissionStatus { return status_; }
    auto error() const -> const Option<GraphExecutionError>& { return error_; }
    auto take_error() -> Option<GraphExecutionError> { return error_.take(); }
    auto failure() const -> Option<GraphExecutionErrorSnapshot> { return diagnostic_.clone(); }
    auto accepted() const -> slice<graph_texture::SubmissionToken> { return tokens_.as_slice(); }
    auto poll() -> Result<bool, graph_texture::Error> {
        if (status_ == GraphSubmissionStatus::Uncertain)
            return Err(graph_texture::Error { graph_texture::ErrorKind::Closed });
        bool complete = true;
        for (const auto& token : tokens_) {
            auto ready = token.poll();
            if (ready.is_err()) return Err(ready.unwrap_err());
            complete &= ready.unwrap();
        }
        if (complete && ! tokens_.is_empty()) {
            auto owner = owner_->lock().unwrap();
            for (auto& queue : owner->queues) {
                auto retired = queue->Poll();
                if (retired.is_err()) return Err(retired.unwrap_err());
            }
        }
        return Ok(complete);
    }
    auto ready() -> Result<bool, graph_texture::Error> {
        if (status_ != GraphSubmissionStatus::Submitted) return Ok(false);
        return poll();
    }
    auto wait(graph_texture::Serial timeout = 5'000'000'000)
        -> Result<empty, graph_texture::Error> {
        if (status_ == GraphSubmissionStatus::Uncertain)
            return Err(graph_texture::Error { graph_texture::ErrorKind::Closed });
        auto begin = rstd::time::Instant::now();
        for (const auto& token : tokens_) {
            auto elapsed   = begin.elapsed().as_nanos().to_primitive();
            auto remaining = elapsed >= timeout ? graph_texture::Serial()
                                                : timeout - graph_texture::Serial(elapsed);
            auto owner     = owner_->lock().unwrap();
            auto waited    = owner->queues[usize()]->wait(token, remaining);
            if (waited.is_err()) return Err(waited.unwrap_err());
        }
        auto retired = poll();
        if (retired.is_err()) return Err(retired.unwrap_err());
        return Ok(empty {});
    }
};
class GraphQueueProgram {
    SharedGraphQueue state_;
    bool             used_ {};
    explicit GraphQueueProgram(SharedGraphQueue state): state_(rstd::move(state)) {}

public:
    GraphQueueProgram(GraphQueueProgram&&) = default;
    static auto prepare(DeviceSession session, VulkanPassSet graph, GraphBindings bindings,
                        VulkanPassBackends& backends, slice<GraphQueueAssignment> assignments,
                        Option<rstd::sync::Arc<dyn<NativeQueueSubmit>>> submitter = None())
        -> Result<GraphQueueProgram, GraphExecutionError> {
        auto prepared = PreparedGraphProgram::prepare(
            session, rstd::move(graph), rstd::move(bindings), backends, false);
        if (prepared.is_err()) return Err(prepared.unwrap_err());
        GraphQueueState state(prepared.unwrap());
        for (const auto& batch : state.program.schedule().batches) {
            const auto logical =
                state.program.description().passes()[usize(batch.passes[usize()])].queue;
            Option<QueueParameters> selected;
            for (const auto& entry : assignments)
                if (entry.logical.id == batch.queue.value) {
                    if (selected || entry.logical != logical)
                        return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
                    selected = Some(QueueParameters(entry.native));
                }
            if (! selected) return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
            auto flags = selected->flags;
            if ((logical.capability == QueueClass::Graphics && ! (flags & VK_QUEUE_GRAPHICS_BIT)) ||
                (logical.capability == QueueClass::Compute && ! (flags & VK_QUEUE_COMPUTE_BIT)) ||
                (logical.capability == QueueClass::Transfer &&
                 ! (flags &
                    (VK_QUEUE_TRANSFER_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT))))
                return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
            usize index {};
            while (index < state.queues.len() &&
                   *state.queues[index]->queue().handle != *selected->handle)
                ++index;
            if (index == state.queues.len()) {
                Option<Box<dyn<NativeQueueSubmit>>> delegate;
                if (submitter)
                    delegate = Some(Box<dyn<NativeQueueSubmit>>::make(
                        QueueSubmitDelegate { submitter->clone() }));
                auto context =
                    TextureContext::create_on_queue(session, *selected, rstd::move(delegate));
                if (context.is_err())
                    return Err(GraphExecutionError {
                        GraphExecutionStage::Device,
                        {},
                        {},
                        vrento::vulkan::GraphExecutionCause::Texture(context.unwrap_err()) });
                state.queues.push(Box<TextureContext>::make(context.unwrap()));
            }
            state.mapping.push(usize(index));
        }
        struct RangeOwner {
            GraphBindingSlot binding;
            GraphRange       range;
            usize            batch;
        };
        Vec<RangeOwner> owners;
        const auto&     schedule = state.program.schedule();
        for (usize batch {}; batch < schedule.batches.len(); ++batch) {
            const auto& pass = state.program.description()
                                   .passes()[usize(schedule.batches[batch].passes[usize()])];
            for (const auto& use : pass.uses) {
                auto            info = state.program.binding(use.binding).unwrap()->Info();
                Vec<GraphRange> ranges;
                if (info.kind == GraphResourceKind::Buffer)
                    ranges.push(GraphRange(use.range));
                else
                    for (GraphIndex layer = use.range.first_layer;
                         layer < use.range.first_layer + use.range.layer_count;
                         ++layer)
                        for (GraphIndex mip = use.range.first_mip;
                             mip < use.range.first_mip + use.range.mip_count;
                             ++mip)
                            ranges.push({ .aspect      = use.range.aspect,
                                          .first_mip   = mip,
                                          .first_layer = layer });
                for (const auto& range : ranges) {
                    Vec<RangeOwner> next;
                    for (const auto& old : owners) {
                        bool overlaps =
                            state.program.binding(old.binding).unwrap()->Info().identity ==
                                info.identity &&
                            (info.kind == GraphResourceKind::Buffer
                                 ? old.range.offset < range.offset + range.size &&
                                       range.offset < old.range.offset + old.range.size
                                 : old.range == range);
                        if (! overlaps) {
                            next.push(RangeOwner(old));
                            continue;
                        }
                        auto intersection = range;
                        if (info.kind == GraphResourceKind::Buffer) {
                            intersection.offset = rstd::cmp::max(range.offset, old.range.offset);
                            intersection.size = rstd::cmp::min(range.offset + range.size,
                                                               old.range.offset + old.range.size) -
                                                intersection.offset;
                            if (old.range.offset < intersection.offset) {
                                auto left       = old;
                                left.range.size = intersection.offset - old.range.offset;
                                next.push(rstd::move(left));
                            }
                            if (intersection.offset + intersection.size <
                                old.range.offset + old.range.size) {
                                auto right         = old;
                                right.range.offset = intersection.offset + intersection.size;
                                right.range.size =
                                    old.range.offset + old.range.size - right.range.offset;
                                next.push(rstd::move(right));
                            }
                        }
                        auto source_family =
                            state.queues[state.mapping[old.batch]]->queue().family_index;
                        auto target_family =
                            state.queues[state.mapping[batch]]->queue().family_index;
                        if (old.batch != batch && source_family != target_family) {
                            auto transferred  = use;
                            transferred.range = intersection;
                            state.handoffs.push({ old.batch, batch, transferred, old.binding });
                        }
                    }
                    next.push({ use.binding, range, batch });
                    owners = rstd::move(next);
                }
            }
        }
        return Ok(GraphQueueProgram(SharedGraphQueue::make(rstd::move(state))));
    }
    auto execute() -> GraphSubmission {
        GraphSubmission result(state_.clone());
        auto            fail = [&](GraphExecutionError error, bool uncertain = false) {
            result.status_     = uncertain                   ? GraphSubmissionStatus::Uncertain
                                 : result.tokens_.is_empty() ? GraphSubmissionStatus::Failed
                                                             : GraphSubmissionStatus::Partial;
            result.diagnostic_ = Some(GraphExecutionErrorSnapshot::capture(error));
            result.error_      = Some(rstd::move(error));
        };
        if (used_) {
            fail(GraphExecutionError { GraphExecutionStage::Record });
            return result;
        }
        used_                = true;
        auto        state    = state_->lock().unwrap();
        const auto& schedule = state->program.schedule();
        for (usize index {}; index < schedule.batches.len(); ++index) {
            auto& queue = state->queues[state->mapping[index]];
            auto  begun = queue->Begin();
            if (begun.is_err()) {
                fail(GraphExecutionError {
                    GraphExecutionStage::Record,
                    {},
                    {},
                    vrento::vulkan::GraphExecutionCause::Texture(begun.unwrap_err()) });
                break;
            }
            auto work     = begun.unwrap();
            auto add_wait = [&](usize before) -> Result<empty, graph_texture::Error> {
                return work.commands()->Wait(result.tokens_[before], graph_texture::Stages::All);
            };
            Option<graph_texture::Error> wait_error;
            for (auto before : schedule.batches[index].waits) {
                auto waited = add_wait(usize(before));
                if (waited.is_err()) {
                    wait_error = Some(waited.unwrap_err());
                    break;
                }
            }
            for (const auto& handoff : state->handoffs)
                if (! wait_error && handoff.target == index) {
                    auto waited = add_wait(handoff.source);
                    if (waited.is_err()) wait_error = Some(waited.unwrap_err());
                }
            if (wait_error) {
                fail(GraphExecutionError { GraphExecutionStage::Access,
                                           {},
                                           {},
                                           vrento::vulkan::GraphExecutionCause::Texture(
                                               (rstd::move(wait_error)).unwrap()) });
                break;
            }
            auto recorded = state->program.record_batch(index, work);
            if (recorded.is_err()) {
                fail(recorded.unwrap_err());
                break;
            }
            bool release_failed {};
            for (const auto& handoff : state->handoffs)
                if (handoff.source == index) {
                    auto destination =
                        state->queues[state->mapping[handoff.target]]->queue().family_index;
                    auto released = state->program.binding(handoff.source_binding)
                                        .unwrap()
                                        ->Release(work, destination, handoff.use);
                    if (released.is_err()) {
                        fail(released.unwrap_err());
                        release_failed = true;
                        break;
                    }
                }
            if (release_failed) break;
            auto receipt   = work.receipt();
            auto submitted = queue->Submit(rstd::move(work));
            if (submitted.is_err()) {
                fail(GraphExecutionError { GraphExecutionStage::Submit,
                                           {},
                                           {},
                                           vrento::vulkan::GraphExecutionCause::Texture(
                                               submitted.unwrap_err()) },
                     receipt.uncertain());
                break;
            }
            result.tokens_.push(submitted.unwrap());
        }
        return result;
    }
};
} // namespace vrento::vulkan
