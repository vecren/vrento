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
inline auto builtin_texture_binding(ref<dyn<GraphBinding>>) -> const GraphTextureBinding*;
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

    auto add_unique_physical(resource_registry::PhysicalBindingKey key) -> Option<usize> {
        if (! physical_layout_ || unique_physical_) return None();
        unique_physical_ = Some(resource_registry::PhysicalBindingKey(key));
        return Some(physical_layout_->keys().len());
    }

    static auto physical_key(ref<dyn<GraphBinding>> binding, const GraphBindingInfo& info,
                             bool written)
        -> resource_registry::PhysicalBindingKey {
        const bool buffer = info.kind == GraphResourceKind::Buffer;
        // Host bytes stay immutable until retirement; their reads need no write alias state.
        if (buffer && ! written &&
            binding.concrete_type_id() == rstd::any::TypeId::of<GraphHostBufferBinding>())
            return resource_registry::PhysicalBindingKey::excluded_binding();
        return { buffer, info.identity.resource };
    }
    auto physical_writes(slice<resource_registry::PhysicalBindingKey> physical) const -> Vec<bool> {
        const auto versions     = layout_.versions();
        const auto participates = [&](usize i) {
            return versions[i].used && ! physical[i].excluded;
        };
        Vec<bool> written;
        written.resize(versions.len(), false);
        if (physical_layout_) {
            auto      keys = physical_layout_->keys();
            Vec<bool> slots;
            slots.resize(keys.len() + usize(bool(unique_physical_)), false);
            bool indexed = true;
            for (usize i {}; i < versions.len(); ++i) {
                if (! participates(i)) continue;
                auto index = physical_slots_[i];
                if (! index || *index >= slots.len() ||
                    physical[i] != (*index < keys.len() ? keys[*index] : *unique_physical_)) {
                    indexed = false;
                    break;
                }
                if (versions[i].written) slots[*index] = true;
            }
            if (indexed) {
                for (usize i {}; i < versions.len(); ++i)
                    if (participates(i)) written[i] = slots[*physical_slots_[i]];
                return written;
            }
        }

        Vec<fg::Index> order;
        order.reserve(versions.len());
        for (usize i {}; i < versions.len(); ++i)
            if (participates(i)) order.push(fg::Index(i.to_primitive()));
        rstd::slice_::sort_unstable_by(
            order.as_mut_slice().as_mut_ref(), [&](fg::Index a, fg::Index b) {
                auto left = physical[usize(a)], right = physical[usize(b)];
                return left.buffer == right.buffer ? left.resource < right.resource
                                                   : left.buffer < right.buffer;
            });
        for (usize first {}; first < order.len();) {
            const auto key    = physical[usize(order[first])];
            bool       writes = versions[usize(order[first])].written;
            auto       last   = first + usize(1);
            for (; last < order.len() && physical[usize(order[last])] == key; ++last)
                writes |= versions[usize(order[last])].written;
            if (writes)
                for (auto i = first; i < last; ++i) written[usize(order[i])] = true;
            first = last;
        }
        return written;
    }

public:
    explicit GraphBindings(const GraphBindingLayout& layout): layout_(layout) {
        entries_.reserve(layout_.versions().len());
        for (usize i {}; i < layout_.versions().len(); ++i) entries_.push({});
    }
    bool matches(const GraphBindingLayout& layout) const { return layout_.same_layout(layout); }
    auto scope() const -> GraphSerial { return layout_.scope(); }
    void use_physical_layout(Option<resource_registry::PhysicalBindingLayout> layout) {
        physical_layout_ = rstd::move(layout);
        unique_physical_ = None();
        physical_slots_.clear();
        if (! physical_layout_) return;
        physical_slots_.reserve(entries_.len());
        for (usize i {}; i < entries_.len(); ++i) physical_slots_.push(None());
    }
    // Bindings must follow the graph's declared storage and allocation relationships.
    auto bind(GraphBindingSlot slot, rstd::sync::Arc<dyn<GraphBinding>> binding,
              Option<usize> physical = None()) -> Result<empty, GraphExecutionError> {
        if (usize(slot.index) >= entries_.len())
            return Err(GraphExecutionError { GraphExecutionStage::Binding });
        auto& entry = entries_[usize(slot.index)].binding;
        if (entry) {
            const auto& version = layout_.versions()[usize(slot.index)];
            return Err(GraphExecutionError {
                GraphExecutionStage::Binding, version.first_pass, version.version.resource });
        }
        entry = Some(rstd::move(binding));
        if (physical_layout_) physical_slots_[usize(slot.index)] = physical;
        return Ok(empty {});
    }
    auto resolve(GraphBindingSlot slot) const [[clang::lifetimebound]]
    -> Option<ref<dyn<GraphBinding>>> {
        if (usize(slot.index) >= entries_.len()) return None();
        const auto& entry = entries_[usize(slot.index)].binding;
        return entry ? Some((*entry).as_ptr().as_ptr().as_ref()) : None();
    }
    auto use(graph_texture::Submission& work, const PassResourceUse& access, PassId pass) const
        -> Result<empty, GraphExecutionError> {
        const auto index = usize(access.binding.index);
        if (index >= entries_.len() || ! entries_[index].binding)
            return Err(GraphExecutionError { GraphExecutionStage::Binding, pass, access.resource });
        const auto& entry = entries_[index];
        return (*entry.binding)->Use(work, access, entry.frame);
    }
    auto freeze(const DeviceSession& session, slice<GraphBindingRequirement> resources,
                graph_texture::Submission* work, GraphPhysicalSlots* cached = nullptr) &&
        -> Result<GraphBindings, GraphExecutionError> {
        auto* probe    = detail::GraphProbe::current();
        auto  validate = detail::GraphProbe::span(probe, detail::GraphWork::ValidateBindings);
        auto entries = rstd::move(entries_);
        if (! session.valid() || session.lost())
            return Err(GraphExecutionError {
                GraphExecutionStage::Device,
                {},
                {},
                session.lost() ? GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST)
                               : GraphExecutionCause::Reason(GraphFailure::Closed) });
        auto versions = layout_.versions();
        Vec<resource_registry::PhysicalBindingKey> temporary;
        auto& physical = cached ? cached->keys_ : temporary;
        bool reuse_slots = cached && cached->layout_ && matches(*cached->layout_);
        if (cached) {
            if (! reuse_slots) {
                cached->layout_ = None();
                physical.resize_with(versions.len(), [] { return resource_registry::PhysicalBindingKey {}; });
            }
        } else {
            physical.reserve(versions.len());
        }
        for (usize i {}; i < versions.len(); ++i) {
            const auto& version = versions[i];
            auto&       entry   = entries[i].binding;
            if (! version.used) {
                entry = None();
                if (! cached) physical.push({});
                continue;
            }
            const auto id = version.version.resource;
            if (! entry)
                return Err(
                    GraphExecutionError { GraphExecutionStage::Binding, version.first_pass, id });
            auto info = (*entry)->Info();
            if (info.identity.device != session.epoch() || info.identity.epoch != session.epoch())
                return Err(
                    GraphExecutionError { GraphExecutionStage::Device, version.first_pass, id });
            if (! resources.is_empty()) {
                const auto& resource = resources[usize(version.resource)];
                if ((resource.check_revision && version.version.version == 0 &&
                     resource.content_revision != info.content_revision) ||
                    info.kind != resource.kind ||
                    (info.kind == GraphResourceKind::Buffer && resource.bytes > info.bytes) ||
                    (info.kind == GraphResourceKind::Texture &&
                     (resource.mip_levels > info.mip_levels || resource.layers > info.layers ||
                      (resource.aspects & ~info.aspects))))
                    return Err(GraphExecutionError {
                        GraphExecutionStage::Binding, version.first_pass, id });
            }
            auto key = physical_key((*entry).deref(), info, version.written);
            if (cached) {
                if (reuse_slots && key != physical[i]) {
                    // A failed freeze may leave only a prefix updated.
                    cached->layout_ = None();
                    reuse_slots = false;
                }
                if (! reuse_slots) physical[i] = key;
            } else {
                physical.push(rstd::move(key));
            }
        }
        (void)validate.finish();
        auto classify = detail::GraphProbe::span(probe, detail::GraphWork::ClassifyAliases);
        Vec<bool> local_written;
        if (! reuse_slots) {
            auto written = physical_writes(physical.as_slice());
            if (cached) {
                cached->layout_ = Some(GraphBindingLayout(layout_));
                cached->written_ = rstd::move(written);
            } else {
                local_written = rstd::move(written);
            }
        }
        if (cached && probe)
            probe->count(reuse_slots ? detail::GraphEvent::PhysicalSlotsHit
                                     : detail::GraphEvent::PhysicalSlotsMiss);
        const auto written = cached ? cached->written_.as_slice() : local_written.as_slice();
        (void)classify.finish();
        auto freeze = detail::GraphProbe::span(probe, detail::GraphWork::FreezeBindings);
        for (usize i {}; i < entries.len(); ++i) {
            auto& entry = entries[i].binding;
            if (! entry) continue;
            if (probe) probe->count(detail::GraphEvent::FrozenSlots);
            const auto& version = versions[i];
            bool        read_only =
                (resources.is_empty() || resources[usize(version.resource)].imported) &&
                ! written[i];
            if (read_only && work) {
                if (auto view = (*entry)->Texture()) {
                    auto recorded = texture_recorded_in(*work, session, *view);
                    if (recorded.is_err())
                        return Err(GraphExecutionError {
                            GraphExecutionStage::Binding,
                            version.first_pass,
                            version.version.resource,
                            GraphExecutionCause::Texture(recorded.unwrap_err()) });
                    read_only = ! recorded.unwrap();
                }
            }
            auto frozen = (*entry)->Freeze(read_only, entries[i].frame);
            if (frozen.is_err()) {
                auto error     = frozen.unwrap_err();
                error.resource = version.version.resource;
                if (! error.pass.value) error.pass = version.first_pass;
                return Err(rstd::move(error));
            }
            auto& selected = entries[i].texture;
            if (frozen->is_some()) {
                entry    = frozen.unwrap();
                selected = nullptr;
            } else {
                selected = entries[i].frame.native_
                               ? detail::builtin_texture_binding((*entry).deref())
                               : nullptr;
            }
        }
        physical_layout_ = None();
        physical_slots_  = {};
        unique_physical_ = None();
        entries_ = rstd::move(entries);
        return Ok(rstd::move(*this));
    }
};
inline auto graph_stages(PassStages stages) -> graph_texture::Stages {
    graph_texture::Stages result = graph_texture::Stages::None;
    auto                  bits   = GraphIndex(stages);
    if (bits & GraphIndex(PassStages::Vertex)) result = result | graph_texture::Stages::Vertex;
    if (bits & GraphIndex(PassStages::Fragment)) result = result | graph_texture::Stages::Fragment;
    if (bits & GraphIndex(PassStages::Compute)) result = result | graph_texture::Stages::Compute;
    if (bits & GraphIndex(PassStages::Transfer)) result = result | graph_texture::Stages::Transfer;
    if (bits & GraphIndex(PassStages::Color)) result = result | graph_texture::Stages::Color;
    if (bits & GraphIndex(PassStages::Depth)) result = result | graph_texture::Stages::Depth;
    if (bits & GraphIndex(PassStages::Geometry)) result = result | graph_texture::Stages::Geometry;
    return result;
}
inline auto graph_texture_access(const PassResourceUse& use) -> Option<graph_texture::Access> {
    graph_texture::Access access;
    switch (use.usage) {
    case PassUsage::Sampled: access = graph_texture::Access::Sampled; break;
    case PassUsage::Storage:
        access = use.access == GraphAccess::Write ? graph_texture::Access::StorageWrite
                                                  : graph_texture::Access::StorageRead;
        break;
    case PassUsage::ColorAttachment: access = graph_texture::Access::ColorAttachment; break;
    case PassUsage::DepthAttachment: access = graph_texture::Access::DepthAttachment; break;
    case PassUsage::Transfer:
        access = use.access == GraphAccess::Write ? graph_texture::Access::TransferDestination
                                                  : graph_texture::Access::TransferSource;
        break;
    default: return None();
    }
    return Some(access);
}
class GraphTextureBinding {
    graph_texture::TextureViewRef view_;
    friend class GraphBindings;

    auto range(const PassResourceUse& use) const -> graph_texture::Range {
        const auto& base = view_.description().range;
        return { graph_texture::Aspect(use.range.aspect),
                 base.first_mip + use.range.first_mip,
                 use.range.mip_count,
                 base.first_layer + use.range.first_layer,
                 use.range.layer_count };
    }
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
                 const PassResourceUse& next) const -> Result<empty, GraphExecutionError> {
        auto native = rstd::any::downcast_ref<NativeTexture>(
                          graph_texture::BackendAccess::Storage(view_.texture())->backing.deref())
                          .unwrap();
        auto access = graph_texture_access(next);
        if (! access)
            return Err(GraphExecutionError { GraphExecutionStage::Access, {}, next.resource });
        auto result = release_texture(work,
                                      native->session,
                                      { view_,
                                        *access,
                                        graph_stages(next.stages),
                                        false,
                                        Some(range(next)),
                                        next.access == GraphAccess::Read },
                                      family);
        if (result.is_err()) return Err(access_error(next, result.unwrap_err()));
        return Ok(empty {});
    }
    auto Info() const -> GraphBindingInfo {
        if (! view_.valid()) return { GraphResourceKind::Texture, {} };
        const auto& range = view_.description().range;
        return { GraphResourceKind::Texture,
                 view_.texture().identity(),
                 0,
                 range.mip_count,
                 range.layer_count,
                 graph_texture::aspect_mask(
                     graph_texture::attachment_aspect(view_.texture().description(), range.aspect)),
                 view_.texture().content_revision() };
    }
    auto Texture() const -> Option<graph_texture::TextureViewRef> {
        return Some(graph_texture::TextureViewRef(view_));
    }
    auto Use(graph_texture::Submission& work, const PassResourceUse& use,
             const GraphBindingFrame& frame) const
        -> Result<empty, GraphExecutionError> {
        if (! revision_matches(use, frame))
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, use.resource });
        if (frame.reservation_) {
            auto native = rstd::any::downcast_ref<NativeTexture>(
                graph_texture::BackendAccess::Storage(view_.texture())->backing.deref());
            auto attached =
                attach_prepared_texture_read(work, native.unwrap()->session, *frame.reservation_);
            if (attached.is_err()) return Err(access_error(use, attached.unwrap_err()));
        }
        auto resolved = graph_texture_access(use);
        if (! resolved)
            return Err(GraphExecutionError { GraphExecutionStage::Access, {}, use.resource });
        auto used = work.commands()->UseTexture({ view_,
                                                  *resolved,
                                                  graph_stages(use.stages),
                                                  false,
                                                  Some(range(use)),
                                                  use.access == GraphAccess::Read });
        if (used.is_err()) return Err(access_error(use, used.unwrap_err()));
        return Ok(empty {});
    }
};
inline auto detail::builtin_texture_binding(ref<dyn<GraphBinding>> binding)
    -> const GraphTextureBinding* {
    if (binding.concrete_type_id() != rstd::any::TypeId::of<GraphTextureBinding>()) return nullptr;
    return static_cast<const GraphTextureBinding*>(binding.as_raw_ptr());
}
inline auto GraphBindings::use_compiled(const DeviceSession&       session,
                                        graph_texture::Submission& work,
                                        TextureRecording*& recorder, const PassResourceUse& access,
                                        graph_texture::AccessState target, PassId pass) const
    -> Result<empty, GraphExecutionError> {
    const auto& entry = entries_[usize(access.binding.index)];
    if (! entry.texture || target.access == graph_texture::Access::Undefined) {
        // A custom callback has access to the submission; do not borrow its recorder across it.
        recorder = nullptr;
        return use(work, access, pass);
    }
    const auto& binding = *entry.texture;
    const auto& frame   = entry.frame;
    if (! binding.revision_matches(access, frame))
        return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, access.resource });
    if (! recorder) {
        auto resolved = texture_recording(work, session);
        if (resolved.is_err())
            return Err(GraphTextureBinding::access_error(access, resolved.unwrap_err()));
        recorder = &**resolved;
    }
    if (frame.reservation_) {
        auto attached = attach_prepared_texture_read(*recorder, *frame.reservation_);
        if (attached.is_err())
            return Err(GraphTextureBinding::access_error(access, attached.unwrap_err()));
    }
    auto used = recorder->record_graph_access(binding.view_,
                                              *frame.native_,
                                              target,
                                              binding.range(access),
                                              access.access == GraphAccess::Read);
    if (used.is_err()) return Err(GraphTextureBinding::access_error(access, used.unwrap_err()));
    return Ok(empty {});
}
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
    auto Info() const -> GraphBindingInfo {
        if (! session_.valid() || ! allocation_ ||
            allocation_.device() != *session_.device().handle())
            return { GraphResourceKind::Buffer, {}, 0 };
        return { GraphResourceKind::Buffer,
                 { session_.epoch(), session_.epoch(), allocation_.identity() },
                 allocation_.size() };
    }
    auto Texture() const -> Option<graph_texture::TextureViewRef> { return None(); }
    auto Release(graph_texture::Submission&, rstd::uint32_t family,
                 const PassResourceUse& next) const -> Result<empty, GraphExecutionError> {
        if (family != session_.device().graphics_queue().family_index)
            return Err(GraphExecutionError { GraphExecutionStage::Unsupported, {}, next.resource });
        return Ok(empty {});
    }
    auto Use(graph_texture::Submission& work, const PassResourceUse& use) const
        -> Result<empty, GraphExecutionError> {
        if (! session_.valid() || ! allocation_ ||
            allocation_.device() != *session_.device().handle() ||
            (! receipt_ && (use.access != GraphAccess::Read || use.version)) ||
            use.range.offset > allocation_.size() ||
            use.range.size > allocation_.size() - use.range.offset)
            return Err(GraphExecutionError { GraphExecutionStage::Unsupported, {}, use.resource });
        if (receipt_ && ! receipt_->same(work.receipt()))
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, use.resource });
        if (use.access == GraphAccess::Write) {
            bool declared {};
            for (auto range : writes_) declared |= use.range == range;
            if (! declared || use.usage != PassUsage::Transfer ||
                use.stages != PassStages::Transfer)
                return Err(GraphExecutionError { GraphExecutionStage::Access, {}, use.resource });
        }
        auto queue = native_queue(work, session_);
        if (queue.is_err() || *queue->handle != *session_.device().graphics_queue().handle)
            return Err(GraphExecutionError { GraphExecutionStage::Unsupported, {}, use.resource });
        auto recording = native_recording(work, session_);
        if (recording.is_err())
            return Err(GraphExecutionError {
                GraphExecutionStage::Access,
                {},
                use.resource,
                vrento::vulkan::GraphExecutionCause::Texture(recording.unwrap_err()) });
        return Ok(empty {});
    }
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
inline auto attachment_load(AttachmentLoad load) -> VkAttachmentLoadOp {
    return load == AttachmentLoad::Load    ? VK_ATTACHMENT_LOAD_OP_LOAD
           : load == AttachmentLoad::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                           : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}
inline auto attachment_store(AttachmentStore store) -> VkAttachmentStoreOp {
    return store == AttachmentStore::Store ? VK_ATTACHMENT_STORE_OP_STORE
                                           : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}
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
    static auto compile(const GraphicsDescription& description) -> GraphicsScopePlan {
        using enum ScopeAttachmentRole;
        GraphicsScopePlan plan;
        plan.signature.has_color_attachment = false;
        plan.area        = { { rstd::int32_t(description.x), rstd::int32_t(description.y) },
                             { description.width, description.height } };
        plan.full_target = description.full_target;
        auto add         = [&](const GraphAttachment& attachment, ScopeAttachmentRole role) {
            const auto index        = usize(plan.count++);
            plan.attachments[index] = { attachment.binding, attachment.resource, role };
            auto&      signature    = plan.signature;
            const auto load         = attachment_load(attachment.load);
            const auto store        = attachment_store(attachment.store);
            if (role == Depth) {
                signature.has_depth_attachment = true;
                signature.depth_load_op        = load;
                signature.depth_store_op       = store;
                signature.depth_stencil_load_op =
                    attachment_load(attachment.effective_stencil_load());
                signature.depth_stencil_store_op =
                    attachment_store(attachment.effective_stencil_store());
                signature.depth_initial_layout = signature.depth_final_layout =
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                plan.clear[index].depthStencil = { attachment.clear[usize()], attachment.stencil };
            } else {
                if (role == Resolve) {
                    signature.has_resolve_attachment = true;
                    signature.resolve_store_op       = store;
                    signature.resolve_initial_layout = signature.resolve_final_layout =
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                } else {
                    signature.has_color_attachment = true;
                    signature.color_load_op        = load;
                    signature.color_store_op       = store;
                    signature.color_initial_layout = signature.color_final_layout =
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                }
                for (unsigned i {}; i < 4; ++i)
                    plan.clear[index].color.float32[i] = attachment.clear[usize(i)];
            }
        };
        if (description.color) add(*description.color, Color);
        if (description.resolve) add(*description.resolve, Resolve);
        if (description.depth) add(*description.depth, Depth);
        return plan;
    }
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
    void set_scopes(Box<dyn<GraphicsScopeBackend>> scopes) { scopes_ = Some(rstd::move(scopes)); }
    auto prepare_scope(const GraphicsDescription& description, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError> {
        if (scopes_.is_none()) return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
        return (*scopes_)->Prepare(description, context);
    }
    auto bind(GraphSerial kind, GraphIndex schema, Box<dyn<VulkanPassBackend>> backend)
        -> Result<empty, GraphExecutionError> {
        if (! kind || ! schema) return Err(GraphExecutionError { GraphExecutionStage::Schema });
        for (const auto& entry : entries_)
            if (entry.kind == kind && entry.schema == schema)
                return Err(GraphExecutionError { GraphExecutionStage::Schema });
        entries_.push({ kind, schema, rstd::move(backend) });
        return Ok(empty {});
    }
    auto resolve_passes(const VulkanPassSet& graph, slice<GraphIndex> order)
        -> Result<rstd::sync::Arc<Vec<usize>>, GraphExecutionError> {
        Vec<usize> routes;
        routes.resize(graph.passes().len(), usize::MAX);
        for (auto index : order) {
            if (usize(index) >= graph.passes().len())
                return Err(GraphExecutionError { GraphExecutionStage::Schema });
            const auto& pass = graph.passes()[usize(index)];
            for (usize i {}; i < entries_.len(); ++i)
                if (entries_[i].kind == pass.kind && entries_[i].schema == pass.schema_version) {
                    routes[usize(index)] = i;
                    break;
                }
            if (routes[usize(index)] == usize::MAX)
                return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
        }
        return Ok(rstd::sync::Arc<Vec<usize>>::make(rstd::move(routes)));
    }
    auto prepare_at(usize slot, const PassExecutionInfo& pass, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                  GraphExecutionError> {
        if (slot >= entries_.len() || entries_[slot].kind != pass.kind ||
            entries_[slot].schema != pass.schema_version)
            return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
        return entries_[slot].backend->Prepare(pass, context);
    }
    auto prepare(const PassExecutionInfo& pass, const GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>,
                  GraphExecutionError> {
        for (usize i {}; i < entries_.len(); ++i)
            if (entries_[i].kind == pass.kind && entries_[i].schema == pass.schema_version)
                return prepare_at(i, pass, context);
        return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
    }
};
inline auto record_pass_access(const DeviceSession& session, const PassExecutionInfo& pass,
                               const GraphBindings& bindings, graph_texture::Submission& work,
                               Option<slice<detail::CompiledResourceUse>> order = None())
    -> Result<empty, GraphExecutionError> {
    auto* probe       = detail::GraphProbe::current();
    auto  access      = detail::GraphProbe::span(probe, detail::GraphWork::PassAccess);
    auto  observe_use = [&] {
        if (probe) probe->count(detail::GraphEvent::PhysicalUses);
        return detail::GraphProbe::span(probe, detail::GraphWork::BindingUse);
    };
    if (order) {
        TextureRecording* recorder {};
        for (const auto& compiled : *order) {
            auto binding_use = observe_use();
            auto used        = bindings.use_compiled(session,
                                                     work,
                                                     recorder,
                                                     pass.uses[usize(compiled.index)],
                                                     compiled.target,
                                                     pass.id);
            if (used.is_err()) return Err(used.unwrap_err());
        }
    } else {
        for (unsigned writing {}; writing < 2; ++writing)
            for (const auto& use : pass.uses) {
                if ((use.access == GraphAccess::Write) != bool(writing)) continue;
                auto binding_use = observe_use();
                auto used        = bindings.use(work, use, pass.id);
                if (used.is_err()) return Err(used.unwrap_err());
            }
    }
    return Ok(empty {});
}
inline auto record_prepared_pass(const DeviceSession& session, const PassExecutionInfo& pass,
                                 const GraphBindings&                    bindings,
                                 const rstd::sync::Arc<dyn<VulkanPass>>& prepared,
                                 const Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>& scope,
                                 graph_texture::Submission& work, bool enter = true,
                                 bool leave = true, bool access = true,
                                 Option<slice<detail::CompiledResourceUse>> access_order = None(),
                                 const Option<rstd::sync::Arc<ExecutionCounters>>& counters = {})
    -> Result<empty, GraphExecutionError> {
    auto fail = [&](GraphExecutionError error) -> Result<empty, GraphExecutionError> {
        error.pass = pass.id;
        work.discard();
        return Err(rstd::move(error));
    };
    auto recording = native_recording(work, session);
    if (recording.is_err())
        return fail(GraphExecutionError {
            GraphExecutionStage::Record,
            {},
            {},
            vrento::vulkan::GraphExecutionCause::Texture(recording.unwrap_err()) });
    auto queue = native_queue(work, session).unwrap();
    if ((pass.queue.capability == QueueClass::Graphics &&
         ! (queue.flags & VK_QUEUE_GRAPHICS_BIT)) ||
        (pass.queue.capability == QueueClass::Compute && ! (queue.flags & VK_QUEUE_COMPUTE_BIT)) ||
        (pass.queue.capability == QueueClass::Transfer &&
         ! (queue.flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT))))
        return fail(GraphExecutionError { GraphExecutionStage::Unsupported });
    if (access) {
        auto accessed = record_pass_access(session, pass, bindings, work, access_order);
        if (accessed.is_err()) return fail(accessed.unwrap_err());
    }
    GraphRecordContext context { session, bindings, pass, work, scope.clone() };
    const auto&        dispatch = session.device().handle().Dispatch();
    if (scope && enter) {
        auto                  info = (*scope)->Info();
        VkRenderPassBeginInfo begin { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        begin.renderPass      = info.render_pass;
        begin.framebuffer     = info.framebuffer;
        begin.renderArea      = info.area;
        begin.clearValueCount = info.clear_count;
        begin.pClearValues    = info.clear.data();
        dispatch.vkCmdBeginRenderPass(recording.unwrap(), &begin, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport { float(info.area.offset.x),
                              float(info.area.offset.y),
                              float(info.area.extent.width),
                              float(info.area.extent.height),
                              0,
                              1 };
        dispatch.vkCmdSetViewport(recording.unwrap(), 0, 1, &viewport);
        dispatch.vkCmdSetScissor(recording.unwrap(), 0, 1, &info.area);
    }
    if (scope && ! enter) {
        auto       info = (*scope)->Info();
        VkViewport viewport { float(info.area.offset.x),
                              float(info.area.offset.y),
                              float(info.area.extent.width),
                              float(info.area.extent.height),
                              0,
                              1 };
        dispatch.vkCmdSetViewport(recording.unwrap(), 0, 1, &viewport);
        dispatch.vkCmdSetScissor(recording.unwrap(), 0, 1, &info.area);
    }
    if (counters) (*counters)->record();
    auto recorded = prepared->Record(context);
    if (counters && recorded.is_err()) (*counters)->record_failed();
    if (scope && (leave || recorded.is_err())) dispatch.vkCmdEndRenderPass(recording.unwrap());
    if (recorded.is_err()) return fail(recorded.unwrap_err());
    if (pass.graphics && leave) {
        const Option<GraphAttachment>* attachments[] { &pass.graphics->color,
                                                       &pass.graphics->depth,
                                                       &pass.graphics->resolve };
        for (const auto* attachment : attachments) {
            if (! *attachment) continue;
            const auto& declared = **attachment;
            const bool  depth = attachment == &pass.graphics->depth;
            if (declared.store != AttachmentStore::Discard &&
                (! depth || declared.effective_stencil_store() != AttachmentStore::Discard))
                continue;
            auto binding = bindings.resolve(declared.binding);
            if (! binding) return fail(GraphExecutionError { GraphExecutionStage::Binding });
            auto view    = (*binding)->Texture();
            if (view.is_none()) return fail(GraphExecutionError { GraphExecutionStage::Binding });
            if (depth) {
                const auto aspects = graph_texture::aspect_mask(graph_texture::attachment_aspect(
                    view->texture().description(), view->description().range.aspect));
                if (declared.output_contents(aspects).available) continue;
            }
            auto discarded = discard_texture_contents(work, session, *view);
            if (discarded.is_err())
                return fail(GraphExecutionError {
                    GraphExecutionStage::Access,
                    {},
                    declared.resource,
                    vrento::vulkan::GraphExecutionCause::Texture(discarded.unwrap_err()) });
        }
    }
    return Ok(empty {});
}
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
inline auto merge_graphics(const PassExecutionInfo& previous, const PassExecutionInfo& next)
    -> bool {
    if (! previous.graphics || ! next.graphics || previous.queue != next.queue) return false;
    const auto& a = *previous.graphics;
    const auto& b = *next.graphics;
    if (a.x != b.x || a.y != b.y || a.width != b.width || a.height != b.height ||
        a.full_target != b.full_target)
        return false;
    const Option<GraphAttachment>* left[] { &a.color, &a.depth, &a.resolve };
    const Option<GraphAttachment>* right[] { &b.color, &b.depth, &b.resolve };
    for (unsigned role {}; role < 3; ++role) {
        if (left[role]->is_some() != right[role]->is_some()) return false;
        if (! *left[role]) continue;
        const auto& before = **left[role];
        const auto& after  = **right[role];
        if (before.resource != after.resource ||
            (role != 2 &&
             (before.store != AttachmentStore::Store || after.load != AttachmentLoad::Load)) ||
            (role == 1 &&
             (before.effective_stencil_store() != AttachmentStore::Store ||
              after.effective_stencil_load() != AttachmentLoad::Load)) ||
            (role == 2 && after.load != AttachmentLoad::Discard))
            return false;
    }
    const PassExecutionInfo* passes[] { &previous, &next };
    for (const auto* pass : passes)
        for (const auto& use : pass->uses) {
            bool attachment {};
            for (const auto* declared : left)
                attachment |= declared->is_some() && use.resource == (**declared).resource;
            if (attachment && use.usage != PassUsage::ColorAttachment &&
                use.usage != PassUsage::DepthAttachment)
                return false;
            if (! attachment && use.access == GraphAccess::Write) return false;
        }
    return true;
}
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
        -> usize {
        auto last = first;
        while (last + usize(1) < order.len() &&
               merge_graphics(passes[usize(order[last])], passes[usize(order[last + usize(1)])]))
            ++last;
        return last;
    }
    static auto group_description(const GraphicsDescription& first, const GraphicsDescription& last)
        -> GraphicsDescription {
        auto description = GraphicsDescription(first);
        if (description.color) description.color->store = last.color->store;
        if (description.depth) {
            description.depth->store = last.depth->store;
            description.depth->stencil_store = last.depth->stencil_store;
        }
        if (description.resolve) description.resolve->store = last.resolve->store;
        return description;
    }
    static auto compile_execution(const VulkanPassSet& graph, Vec<usize> routes)
        -> rstd::sync::Arc<CompiledExecution> {
        auto            passes = graph.passes();
        auto            order  = graph.frame_graph().inspect().order.as_slice();
        Vec<ScopeGroup> groups;
        for (usize first {}; first < order.len();) {
            const auto& pass = passes[usize(order[first])];
            auto        last = pass.graphics ? group_end(passes, order, first) : first;
            if (last != first) {
                auto description =
                    group_description(*pass.graphics, *passes[usize(order[last])].graphics);
                groups.push(
                    { first, last, description, detail::GraphicsScopePlan::compile(description) });
            }
            first = last + usize(1);
        }
        CompiledExecution execution { rstd::move(routes), rstd::move(groups) };
        execution.use_offsets.reserve(passes.len() + usize(1));
        execution.use_order.reserve(usize(graph.frame_graph().inspect().use_count));
        for (usize i {}; i < passes.len(); ++i) {
            const auto& pass = passes[i];
            execution.use_offsets.push(execution.use_order.len());
            for (unsigned writing {}; writing < 2; ++writing)
                for (usize index {}; index < pass.uses.len(); ++index) {
                    const auto& use = pass.uses[index];
                    if ((use.access == GraphAccess::Write) != bool(writing)) continue;
                    execution.use_order.push(
                        { GraphIndex(index.to_primitive()),
                          { graph_texture_access(use).unwrap_or(graph_texture::Access::Undefined),
                            graph_stages(use.stages) } });
                }
            if (! pass.graphics) continue;
            if (execution.scope_by_pass.is_empty())
                execution.scope_by_pass.resize(passes.len(), fg::invalid_index);
            execution.scope_by_pass[i] = GraphIndex(execution.scope_plans.len().to_primitive());
            execution.scope_plans.push(detail::GraphicsScopePlan::compile(*pass.graphics));
        }
        execution.use_offsets.push(execution.use_order.len());
        return rstd::sync::Arc<CompiledExecution>::make(rstd::move(execution));
    }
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
        -> Result<PreparedGraphProgram, GraphExecutionError> {
        if (! bindings.matches(graph.binding_layout()))
            return Err(GraphExecutionError { GraphExecutionStage::Binding });
        auto frozen = rstd::move(bindings).freeze(session, graph.resources(), work, physical);
        if (frozen.is_err()) return Err(frozen.unwrap_err());
        auto store = detail::GraphProbe::span(probe, detail::GraphWork::StoreProgram);
        auto data = rstd::sync::Arc<Data>::make(
            rstd::move(session), rstd::move(graph), rstd::move(frozen).unwrap());
        {
            auto initial = data.get_mut().unwrap();
            if (work) initial->receipt = Some(work->receipt());
            initial->merge_scopes = merge_scopes;
            initial->execution    = rstd::move(execution);
            const auto count = initial->plan.order.len();
            if (count == usize()) {
                (void)initial->prepared.set({});
            } else {
                auto progress = initial->progress.lock().unwrap();
                progress->prepared.passes.reserve(count);
                progress->prepared.groups.reserve(count);
            }
        }
        return Ok(PreparedGraphProgram(rstd::move(data)));
    }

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
        -> Result<PreparedGraphProgram, GraphExecutionError> {
        return begin_preparation(rstd::move(session),
                                 rstd::move(graph),
                                 rstd::move(bindings),
                                 merge_scopes,
                                 work,
                                 None());
    }
    template<typename Backends>
    auto continue_prepare(Backends& backends) -> Result<FrameProgress, GraphExecutionError> {
        return data_->execution ? advance<true>(backends) : advance<false>(backends);
    }
    static auto prepare(DeviceSession session, VulkanPassSet graph, GraphBindings bindings,
                        VulkanPassBackends& backends, bool merge_scopes = true,
                        graph_texture::Submission* work = nullptr)
        -> Result<PreparedGraphProgram, GraphExecutionError> {
        auto started = begin_prepare(
            rstd::move(session), rstd::move(graph), rstd::move(bindings), merge_scopes, work);
        if (started.is_err()) return Err(started.unwrap_err());
        auto program  = started.unwrap();
        auto advanced = program.continue_prepare(backends);
        if (advanced.is_err()) return Err(advanced.unwrap_err());
        return Ok(rstd::move(program));
    }
    auto ready() const -> bool { return data_->prepared.get().is_some(); }
    auto scope_count() const -> usize {
        if (auto prepared = data_->prepared.get()) return (*prepared)->scope_count;
        auto progress = data_->progress.lock().unwrap();
        if (auto prepared = data_->prepared.get()) return (*prepared)->scope_count;
        return progress->prepared.scope_count;
    }
    auto description() const -> const VulkanPassSet& { return data_->graph; }
    auto schedule() const -> const GraphExecutionPlan& { return data_->plan; }
    auto binding(GraphBindingSlot slot) const -> Option<ref<dyn<GraphBinding>>> {
        return data_->bindings.resolve(slot);
    }
    auto record_batch(usize batch, graph_texture::Submission& work) const
        -> Result<empty, GraphExecutionError> {
        auto prepared = data_->prepared.get();
        if (! prepared) return Err(GraphExecutionError { GraphExecutionStage::Record });
        if (data_->receipt && ! data_->receipt->same(work.receipt()))
            return Err(GraphExecutionError { GraphExecutionStage::Binding });
        if (batch >= data_->plan.batches.len() ||
            data_->plan.batches[batch].passes.len() != usize(1))
            return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
        const auto* group = (*prepared)->singleton_group(batch);
        if (! group) return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
        work.retain(data_.clone());
        auto        slot = usize(data_->plan.batches[batch].passes[usize()]);
        const auto& pass = data_->graph.passes()[slot];
        return record_prepared_pass(data_->session,
                                    pass,
                                    data_->bindings,
                                    (*prepared)->passes[batch].commands,
                                    group->scope,
                                    work,
                                    true,
                                    true,
                                    true,
                                    data_->access_order(slot),
                                    data_->counters);
    }
    auto record(graph_texture::Submission& work) const -> Result<empty, GraphExecutionError> {
        auto span =
            detail::GraphProbe::span(detail::GraphProbe::current(), detail::GraphWork::Record);
        auto prepared = data_->prepared.get();
        if (! prepared) return Err(GraphExecutionError { GraphExecutionStage::Record });
        if (data_->receipt && ! data_->receipt->same(work.receipt()))
            return Err(GraphExecutionError { GraphExecutionStage::Binding });
        if (data_->session.lost())
            return Err(GraphExecutionError {
                GraphExecutionStage::Device,
                {},
                {},
                vrento::vulkan::GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST) });
        auto recording = native_recording(work, data_->session);
        if (recording.is_err())
            return Err(GraphExecutionError {
                GraphExecutionStage::Record,
                {},
                {},
                vrento::vulkan::GraphExecutionCause::Texture(recording.unwrap_err()) });
        // Hold the whole execution snapshot even if a later recorder fails.
        work.retain(data_.clone());
        usize first {};
        for (const auto& group : (*prepared)->groups) {
            auto last = group.last;
            if (last > first)
                for (usize index = first; index <= last; ++index) {
                    auto        slot = usize(data_->plan.order[index]);
                    const auto& pass = data_->graph.passes()[slot];
                    auto        accessed = record_pass_access(
                        data_->session, pass, data_->bindings, work, data_->access_order(slot));
                    if (accessed.is_err()) {
                        auto error = accessed.unwrap_err();
                        error.pass = pass.id;
                        work.discard();
                        return Err(rstd::move(error));
                    }
                }
            for (usize index = first; index <= last; ++index) {
                auto        slot = usize(data_->plan.order[index]);
                const auto& pass = data_->graph.passes()[slot];
                auto        recorded =
                    record_prepared_pass(data_->session,
                                         pass,
                                         data_->bindings,
                                         (*prepared)->passes[index].commands,
                                         group.scope,
                                         work,
                                         index == first,
                                         index == last,
                                         first == last,
                                         first == last ? data_->access_order(slot) : None(),
                                         data_->counters);
                if (recorded.is_err()) return Err(recorded.unwrap_err());
            }
            first = last + usize(1);
        }
        return Ok(empty {});
    }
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
namespace vrento::vulkan
{
auto GraphTextureBinding::Freeze(bool read_only, GraphBindingFrame& frame) const
    -> Result<empty, GraphExecutionError> {
    frame.revision_ = Some(view_.valid() ? view_.texture().content_revision() : 0);
    frame.native_   = nullptr;
    if (view_.valid()) {
        auto native = rstd::any::downcast_ref<NativeTexture>(
            graph_texture::BackendAccess::Storage(view_.texture())->backing.deref());
        if (native) frame.native_ = &**native;
    }
    if (read_only) {
        if (! frame.native_) return Err(GraphExecutionError { GraphExecutionStage::Device });
        auto reserved = reserve_texture_read(frame.native_->session, view_);
        if (reserved.is_err())
            return Err(GraphExecutionError {
                GraphExecutionStage::Binding,
                {},
                {},
                vrento::vulkan::GraphExecutionCause::Texture(reserved.unwrap_err()) });
        frame.reservation_ = Some(rstd::move(reserved).unwrap());
    } else
        frame.reservation_ = None();
    return Ok(empty {});
}
} // namespace vrento::vulkan
