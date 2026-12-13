module vrento;
import :vulkan.graph;
import :vulkan.pass.execution;
import :vulkan.texture;
import :vulkan.pass.pass;
import :resource_registry.resource_key;
import :resource_registry.physical_bindings;
import :vulkan.graph_probe;
import rstd;

using namespace rstd::prelude;

namespace vrento::vulkan
{

auto graph_stages(PassStages stages) -> graph_texture::Stages {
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

auto graph_texture_access(const PassResourceUse& use) -> Option<graph_texture::Access> {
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

auto attachment_load(AttachmentLoad load) -> VkAttachmentLoadOp {
    return load == AttachmentLoad::Load    ? VK_ATTACHMENT_LOAD_OP_LOAD
           : load == AttachmentLoad::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                           : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

auto attachment_store(AttachmentStore store) -> VkAttachmentStoreOp {
    return store == AttachmentStore::Store ? VK_ATTACHMENT_STORE_OP_STORE
                                           : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}

GraphBindings::GraphBindings(const GraphBindingLayout& layout): layout_(layout) {
    entries_.reserve(layout_.versions().len());
    for (usize i {}; i < layout_.versions().len(); ++i) entries_.push({});
}

auto GraphBindings::add_unique_physical(resource_registry::PhysicalBindingKey key)
    -> Option<usize> {
    if (! physical_layout_ || unique_physical_) return None();
    unique_physical_ = Some(resource_registry::PhysicalBindingKey(key));
    return Some(physical_layout_->keys().len());
}

auto GraphBindings::physical_key(ref<dyn<GraphBinding>> binding, const GraphBindingInfo& info,
                                 bool written) -> resource_registry::PhysicalBindingKey {
    const bool buffer = info.kind == GraphResourceKind::Buffer;
    // Host bytes stay immutable until retirement; their reads need no write alias state.
    if (buffer && ! written &&
        binding.concrete_type_id() == rstd::any::TypeId::of<GraphHostBufferBinding>())
        return resource_registry::PhysicalBindingKey::excluded_binding();
    return { buffer, info.identity.resource };
}

auto GraphBindings::resolve(GraphBindingSlot slot) const [[clang::lifetimebound]]
-> Option<ref<dyn<GraphBinding>>> {
    if (usize(slot.index) >= entries_.len()) return None();
    const auto& entry = entries_[usize(slot.index)].binding;
    return entry ? Some((*entry).as_ptr().as_ptr().as_ref()) : None();
}

auto GraphBindings::use(graph_texture::Submission& work, const PassResourceUse& access,
                        PassId pass) const -> Result<empty, GraphExecutionError> {
    const auto index = usize(access.binding.index);
    if (index >= entries_.len() || ! entries_[index].binding)
        return Err(GraphExecutionError { GraphExecutionStage::Binding, pass, access.resource });
    const auto& entry = entries_[index];
    return (*entry.binding)->Use(work, access, entry.frame);
}

auto GraphTextureBinding::range(const PassResourceUse& use) const -> graph_texture::Range {
    const auto& base = view_.description().range;
    return { graph_texture::Aspect(use.range.aspect),
             base.first_mip + use.range.first_mip,
             use.range.mip_count,
             base.first_layer + use.range.first_layer,
             use.range.layer_count };
}

auto GraphTextureBinding::Release(graph_texture::Submission& work, rstd::uint32_t family,
                                  const PassResourceUse& next) const
    -> Result<empty, GraphExecutionError> {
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

auto GraphTextureBinding::Info() const -> GraphBindingInfo { return info(true); }

auto GraphTextureBinding::info(bool revision) const -> GraphBindingInfo {
    if (! view_.valid()) return { GraphResourceKind::Texture, {} };
    const auto& range = view_.description().range;
    return { GraphResourceKind::Texture,
             view_.texture().identity(),
             0,
             range.mip_count,
             range.layer_count,
             graph_texture::aspect_mask(
                 graph_texture::attachment_aspect(view_.texture().description(), range.aspect)),
             revision ? view_.texture().content_revision() : 0 };
}

auto GraphTextureBinding::Use(graph_texture::Submission& work, const PassResourceUse& use,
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

auto GraphUploadedBufferBinding::Info() const -> GraphBindingInfo {
    if (! session_.valid() || ! allocation_ || allocation_.device() != *session_.device().handle())
        return { GraphResourceKind::Buffer, {}, 0 };
    return { GraphResourceKind::Buffer,
             { session_.epoch(), session_.epoch(), allocation_.identity() },
             allocation_.size() };
}

auto GraphUploadedBufferBinding::Release(graph_texture::Submission&, rstd::uint32_t family,
                                         const PassResourceUse& next) const
    -> Result<empty, GraphExecutionError> {
    if (family != session_.device().graphics_queue().family_index)
        return Err(GraphExecutionError { GraphExecutionStage::Unsupported, {}, next.resource });
    return Ok(empty {});
}

auto GraphUploadedBufferBinding::Use(graph_texture::Submission& work,
                                     const PassResourceUse&     use) const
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
        if (! declared || use.usage != PassUsage::Transfer || use.stages != PassStages::Transfer)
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

auto detail::GraphicsScopePlan::compile(const GraphicsDescription& description)
    -> GraphicsScopePlan {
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
            signature.has_depth_attachment  = true;
            signature.depth_load_op         = load;
            signature.depth_store_op        = store;
            signature.depth_stencil_load_op = attachment_load(attachment.effective_stencil_load());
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

void VulkanPassBackends::set_scopes(Box<dyn<GraphicsScopeBackend>> scopes) {
    scopes_ = Some(rstd::move(scopes));
}

auto VulkanPassBackends::prepare_scope(const GraphicsDescription& description,
                                       const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
              GraphExecutionError> {
    if (scopes_.is_none()) return Err(GraphExecutionError { GraphExecutionStage::Unsupported });
    return (*scopes_)->Prepare(description, context);
}

auto VulkanPassBackends::bind(GraphSerial kind, GraphIndex schema,
                              Box<dyn<VulkanPassBackend>> backend)
    -> Result<empty, GraphExecutionError> {
    if (! kind || ! schema) return Err(GraphExecutionError { GraphExecutionStage::Schema });
    for (const auto& entry : entries_)
        if (entry.kind == kind && entry.schema == schema)
            return Err(GraphExecutionError { GraphExecutionStage::Schema });
    entries_.push({ kind, schema, rstd::move(backend) });
    return Ok(empty {});
}

auto VulkanPassBackends::resolve_passes(const VulkanPassSet& graph, slice<GraphIndex> order)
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

auto VulkanPassBackends::prepare_at(usize slot, const PassExecutionInfo& pass,
                                    const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>, GraphExecutionError> {
    if (slot >= entries_.len() || entries_[slot].kind != pass.kind ||
        entries_[slot].schema != pass.schema_version)
        return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
    return entries_[slot].backend->Prepare(pass, context);
}

auto VulkanPassBackends::prepare(const PassExecutionInfo& pass, const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<VulkanPass>>>, GraphExecutionError> {
    for (usize i {}; i < entries_.len(); ++i)
        if (entries_[i].kind == pass.kind && entries_[i].schema == pass.schema_version)
            return prepare_at(i, pass, context);
    return Err(GraphExecutionError { GraphExecutionStage::Schema, pass.id });
}

auto PreparedGraphProgram::scope_count() const -> usize {
    if (auto prepared = data_->prepared.get()) return (*prepared)->scope_count;
    auto progress = data_->progress.lock().unwrap();
    if (auto prepared = data_->prepared.get()) return (*prepared)->scope_count;
    return progress->prepared.scope_count;
}
auto GraphBindings::physical_writes(slice<resource_registry::PhysicalBindingKey> physical) const
    -> Vec<bool> {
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

void GraphBindings::use_physical_layout(Option<resource_registry::PhysicalBindingLayout> layout) {
    physical_layout_ = rstd::move(layout);
    unique_physical_ = None();
    physical_slots_.clear();
    if (! physical_layout_) return;
    physical_slots_.reserve(entries_.len());
    for (usize i {}; i < entries_.len(); ++i) physical_slots_.push(None());
}

auto GraphBindings::bind(GraphBindingSlot slot, rstd::sync::Arc<dyn<GraphBinding>> binding,
                         Option<usize> physical) -> Result<empty, GraphExecutionError> {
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

auto GraphBindings::freeze(
    const DeviceSession& session, slice<GraphBindingRequirement> resources,
    graph_texture::Submission* work,
    GraphPhysicalSlots*        cached) && -> Result<GraphBindings, GraphExecutionError> {
    auto* probe    = detail::GraphProbe::current();
    auto  validate = detail::GraphProbe::span(probe, detail::GraphWork::ValidateBindings);
    auto  entries  = rstd::move(entries_);
    if (! session.valid() || session.lost())
        return Err(GraphExecutionError { GraphExecutionStage::Device,
                                         {},
                                         {},
                                         session.lost()
                                             ? GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST)
                                             : GraphExecutionCause::Reason(GraphFailure::Closed) });
    auto                                       versions = layout_.versions();
    Vec<resource_registry::PhysicalBindingKey> temporary;
    const bool                                 mixed = layout_.needs_write_propagation();
    if (! mixed) cached = nullptr;
    auto& physical    = cached ? cached->keys_ : temporary;
    bool  reuse_slots = cached && cached->layout_ && matches(*cached->layout_);
    if (cached) {
        if (! reuse_slots) {
            cached->layout_ = None();
            physical.resize_with(versions.len(), [] {
                return resource_registry::PhysicalBindingKey {};
            });
        }
    } else if (mixed) {
        physical.reserve(versions.len());
    }
    for (usize i {}; i < versions.len(); ++i) {
        const auto& version = versions[i];
        auto&       entry   = entries[i].binding;
        if (! version.used) {
            entry = None();
            if (mixed && ! cached) physical.push({});
            continue;
        }
        const auto id = version.version.resource;
        if (! entry)
            return Err(
                GraphExecutionError { GraphExecutionStage::Binding, version.first_pass, id });
        auto        binding  = (*entry).deref();
        const auto* resource = resources.is_empty() ? nullptr : &resources[usize(version.resource)];
        const bool  check_revision =
            resource && resource->check_revision && version.version.version == 0;
        auto* texture      = resource && resource->kind == GraphResourceKind::Buffer
                                 ? nullptr
                                 : detail::builtin_texture_binding(binding);
        entries[i].texture = texture;
        auto info          = texture ? texture->info(check_revision) : binding->Info();
        if (info.identity.device != session.epoch() || info.identity.epoch != session.epoch())
            return Err(GraphExecutionError { GraphExecutionStage::Device, version.first_pass, id });
        if (resource) {
            if ((check_revision && resource->content_revision != info.content_revision) ||
                info.kind != resource->kind ||
                (info.kind == GraphResourceKind::Buffer && resource->bytes > info.bytes) ||
                (info.kind == GraphResourceKind::Texture &&
                 (resource->mip_levels > info.mip_levels || resource->layers > info.layers ||
                  (resource->aspects & ~info.aspects))))
                return Err(
                    GraphExecutionError { GraphExecutionStage::Binding, version.first_pass, id });
        }
        if (! mixed) continue;
        auto key = physical_key(binding, info, version.written);
        if (cached) {
            if (reuse_slots && key != physical[i]) {
                // A failed freeze may leave only a prefix updated.
                cached->layout_ = None();
                reuse_slots     = false;
            }
            if (! reuse_slots) physical[i] = key;
        } else {
            physical.push(rstd::move(key));
        }
    }
    (void)validate.finish();
    auto      classify = detail::GraphProbe::span(probe, detail::GraphWork::ClassifyAliases);
    Vec<bool> local_written;
    if (mixed && ! reuse_slots) {
        auto written = physical_writes(physical.as_slice());
        if (cached) {
            cached->layout_  = Some(GraphBindingLayout(layout_));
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
    auto freeze    = detail::GraphProbe::span(probe, detail::GraphWork::FreezeBindings);
    texture_slots_ = read_slots_ = usize();
    for (usize i {}; i < entries.len(); ++i) {
        auto& entry = entries[i].binding;
        if (! entry) continue;
        if (probe) probe->count(detail::GraphEvent::FrozenSlots);
        const auto& version = versions[i];
        bool  read_only     = ! (mixed ? written[i] : version.written) &&
                              (resources.is_empty() || resources[usize(version.resource)].imported);
        auto& slot          = entries[i];
        if (read_only && work) {
            Option<graph_texture::TextureViewRef> owned;
            if (! slot.texture) owned = (*entry)->Texture();
            const auto* view = slot.texture ? &slot.texture->view_ : (owned ? &*owned : nullptr);
            if (view) {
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
        auto frozen = (*entry)->Freeze(read_only, slot.frame);
        if (frozen.is_err()) {
            auto error     = frozen.unwrap_err();
            error.resource = version.version.resource;
            if (! error.pass.value) error.pass = version.first_pass;
            return Err(rstd::move(error));
        }
        if (frozen->is_some()) {
            entry        = frozen.unwrap();
            slot.texture = nullptr;
        } else if (! slot.frame.native_) {
            slot.texture = nullptr;
        }
        if (slot.texture) {
            ++texture_slots_;
            if (slot.frame.reservation_) ++read_slots_;
        }
    }
    physical_layout_ = None();
    physical_slots_  = {};
    unique_physical_ = None();
    entries_         = rstd::move(entries);
    return Ok(rstd::move(*this));
}

auto PreparedGraphProgram::group_end(slice<PassExecutionInfo> passes, slice<GraphIndex> order,
                                     usize first) -> usize {
    auto last = first;
    while (last + usize(1) < order.len() &&
           merge_graphics(passes[usize(order[last])], passes[usize(order[last + usize(1)])]))
        ++last;
    return last;
}

auto PreparedGraphProgram::group_description(const GraphicsDescription& first,
                                             const GraphicsDescription& last)
    -> GraphicsDescription {
    auto description = GraphicsDescription(first);
    if (description.color) description.color->store = last.color->store;
    if (description.depth) {
        description.depth->store         = last.depth->store;
        description.depth->stencil_store = last.depth->stencil_store;
    }
    if (description.resolve) description.resolve->store = last.resolve->store;
    return description;
}

auto PreparedGraphProgram::compile_execution(const VulkanPassSet& graph, Vec<usize> routes)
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

auto PreparedGraphProgram::begin_preparation(DeviceSession session, VulkanPassSet graph,
                                             GraphBindings bindings, bool merge_scopes,
                                             graph_texture::Submission*                 work,
                                             Option<rstd::sync::Arc<CompiledExecution>> execution,
                                             detail::GraphProbe*                        probe,
                                             GraphPhysicalSlots*                        physical)
    -> Result<PreparedGraphProgram, GraphExecutionError> {
    if (! bindings.matches(graph.binding_layout()))
        return Err(GraphExecutionError { GraphExecutionStage::Binding });
    auto frozen = rstd::move(bindings).freeze(session, graph.resources(), work, physical);
    if (frozen.is_err()) return Err(frozen.unwrap_err());
    auto store = detail::GraphProbe::span(probe, detail::GraphWork::StoreProgram);
    auto data  = rstd::sync::Arc<Data>::make(
        rstd::move(session), rstd::move(graph), rstd::move(frozen).unwrap());
    {
        auto initial = data.get_mut().unwrap();
        if (work) initial->receipt = Some(work->receipt());
        initial->merge_scopes = merge_scopes;
        initial->execution    = rstd::move(execution);
        const auto count      = initial->plan.order.len();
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

auto PreparedGraphProgram::begin_prepare(DeviceSession session, VulkanPassSet graph,
                                         GraphBindings bindings, bool merge_scopes,
                                         graph_texture::Submission* work)
    -> Result<PreparedGraphProgram, GraphExecutionError> {
    return begin_preparation(
        rstd::move(session), rstd::move(graph), rstd::move(bindings), merge_scopes, work, None());
}

auto PreparedGraphProgram::prepare(DeviceSession session, VulkanPassSet graph,
                                   GraphBindings bindings, VulkanPassBackends& backends,
                                   bool merge_scopes, graph_texture::Submission* work)
    -> Result<PreparedGraphProgram, GraphExecutionError> {
    auto started = begin_prepare(
        rstd::move(session), rstd::move(graph), rstd::move(bindings), merge_scopes, work);
    if (started.is_err()) return Err(started.unwrap_err());
    auto program  = started.unwrap();
    auto advanced = program.continue_prepare(backends);
    if (advanced.is_err()) return Err(advanced.unwrap_err());
    return Ok(rstd::move(program));
}

auto PreparedGraphProgram::record_batch(usize batch, graph_texture::Submission& work) const
    -> Result<empty, GraphExecutionError> {
    auto prepared = data_->prepared.get();
    if (! prepared) return Err(GraphExecutionError { GraphExecutionStage::Record });
    if (data_->receipt && ! data_->receipt->same(work.receipt()))
        return Err(GraphExecutionError { GraphExecutionStage::Binding });
    if (batch >= data_->plan.batches.len() || data_->plan.batches[batch].passes.len() != usize(1))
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

auto PreparedGraphProgram::record(graph_texture::Submission& work) const
    -> Result<empty, GraphExecutionError> {
    auto span = detail::GraphProbe::span(detail::GraphProbe::current(), detail::GraphWork::Record);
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
    auto recording = detail::flushed_recording(work, data_->session);
    if (recording.is_err())
        return Err(GraphExecutionError {
            GraphExecutionStage::Record,
            {},
            {},
            vrento::vulkan::GraphExecutionCause::Texture(recording.unwrap_err()) });
    const auto& bindings = data_->bindings;
    (*recording)
        ->reserve_graph(rstd::cmp::min(bindings.texture_slots_, data_->graph.resources().len()),
                        bindings.read_slots_);
    // Hold the whole execution snapshot even if a later recorder fails.
    work.retain(data_.clone());
    usize first {};
    for (const auto& group : (*prepared)->groups) {
        auto last = group.last;
        if (last > first)
            for (usize index = first; index <= last; ++index) {
                auto        slot     = usize(data_->plan.order[index]);
                const auto& pass     = data_->graph.passes()[slot];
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
            auto recorded = record_prepared_pass(data_->session,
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

auto detail::builtin_texture_binding(ref<dyn<GraphBinding>> binding) -> const GraphTextureBinding* {
    if (binding.concrete_type_id() != rstd::any::TypeId::of<GraphTextureBinding>()) return nullptr;
    return static_cast<const GraphTextureBinding*>(binding.as_raw_ptr());
}

auto GraphBindings::use_compiled(const DeviceSession& session, graph_texture::Submission& work,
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

struct detail::PassAccess {
    static auto record(const DeviceSession&, const PassExecutionInfo&, const GraphBindings&,
                       graph_texture::Submission&, Option<slice<CompiledResourceUse>>,
                       TextureRecording*) -> Result<empty, GraphExecutionError>;
};

auto detail::PassAccess::record(const DeviceSession& session, const PassExecutionInfo& pass,
                                const GraphBindings& bindings, graph_texture::Submission& work,
                                Option<slice<CompiledResourceUse>> order,
                                TextureRecording* recorder) -> Result<empty, GraphExecutionError> {
    auto* probe       = detail::GraphProbe::current();
    auto  access      = detail::GraphProbe::span(probe, detail::GraphWork::PassAccess);
    auto  observe_use = [&] {
        if (probe) probe->count(detail::GraphEvent::PhysicalUses);
        return detail::GraphProbe::span(probe, detail::GraphWork::BindingUse);
    };
    if (order) {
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

auto record_pass_access(const DeviceSession& session, const PassExecutionInfo& pass,
                        const GraphBindings& bindings, graph_texture::Submission& work,
                        Option<slice<detail::CompiledResourceUse>> order)
    -> Result<empty, GraphExecutionError> {
    return detail::PassAccess::record(session, pass, bindings, work, order, nullptr);
}

auto record_prepared_pass(const DeviceSession& session, const PassExecutionInfo& pass,
                          const GraphBindings&                                       bindings,
                          const rstd::sync::Arc<dyn<VulkanPass>>&                    prepared,
                          const Option<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>& scope,
                          graph_texture::Submission& work, bool enter, bool leave, bool access,
                          Option<slice<detail::CompiledResourceUse>>        access_order,
                          const Option<rstd::sync::Arc<ExecutionCounters>>& counters)
    -> Result<empty, GraphExecutionError> {
    auto fail = [&](GraphExecutionError error) -> Result<empty, GraphExecutionError> {
        error.pass = pass.id;
        work.discard();
        return Err(rstd::move(error));
    };
    auto recording = detail::flushed_recording(work, session);
    if (recording.is_err())
        return fail(GraphExecutionError {
            GraphExecutionStage::Record,
            {},
            {},
            vrento::vulkan::GraphExecutionCause::Texture(recording.unwrap_err()) });
    auto&       recorder = **recording;
    const auto  command  = recorder.command;
    const auto& queue    = recorder.signal->queue;
    if ((pass.queue.capability == QueueClass::Graphics &&
         ! (queue.flags & VK_QUEUE_GRAPHICS_BIT)) ||
        (pass.queue.capability == QueueClass::Compute && ! (queue.flags & VK_QUEUE_COMPUTE_BIT)) ||
        (pass.queue.capability == QueueClass::Transfer &&
         ! (queue.flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT))))
        return fail(GraphExecutionError { GraphExecutionStage::Unsupported });
    if (access) {
        auto accessed =
            detail::PassAccess::record(session, pass, bindings, work, access_order, &recorder);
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
        dispatch.vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport { float(info.area.offset.x),
                              float(info.area.offset.y),
                              float(info.area.extent.width),
                              float(info.area.extent.height),
                              0,
                              1 };
        dispatch.vkCmdSetViewport(command, 0, 1, &viewport);
        dispatch.vkCmdSetScissor(command, 0, 1, &info.area);
    }
    if (scope && ! enter) {
        auto       info = (*scope)->Info();
        VkViewport viewport { float(info.area.offset.x),
                              float(info.area.offset.y),
                              float(info.area.extent.width),
                              float(info.area.extent.height),
                              0,
                              1 };
        dispatch.vkCmdSetViewport(command, 0, 1, &viewport);
        dispatch.vkCmdSetScissor(command, 0, 1, &info.area);
    }
    if (counters) (*counters)->record();
    auto recorded = prepared->Record(context);
    if (counters && recorded.is_err()) (*counters)->record_failed();
    if (scope && (leave || recorded.is_err())) dispatch.vkCmdEndRenderPass(command);
    if (recorded.is_err()) return fail(recorded.unwrap_err());
    if (pass.graphics && leave) {
        const Option<GraphAttachment>* attachments[] { &pass.graphics->color,
                                                       &pass.graphics->depth,
                                                       &pass.graphics->resolve };
        for (const auto* attachment : attachments) {
            if (! *attachment) continue;
            const auto& declared = **attachment;
            const bool  depth    = attachment == &pass.graphics->depth;
            if (declared.store != AttachmentStore::Discard &&
                (! depth || declared.effective_stencil_store() != AttachmentStore::Discard))
                continue;
            auto binding = bindings.resolve(declared.binding);
            if (! binding) return fail(GraphExecutionError { GraphExecutionStage::Binding });
            auto view = (*binding)->Texture();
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

auto merge_graphics(const PassExecutionInfo& previous, const PassExecutionInfo& next) -> bool {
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
            (role == 1 && (before.effective_stencil_store() != AttachmentStore::Store ||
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

auto GraphTextureBinding::Freeze(bool read_only, GraphBindingFrame& frame) const
    -> Result<empty, GraphExecutionError> {
    frame.native_ = nullptr;
    if (view_.valid()) {
        auto native = rstd::any::downcast_ref<NativeTexture>(
            graph_texture::BackendAccess::Storage(view_.texture())->backing.deref());
        if (native) frame.native_ = &**native;
    }
    if (read_only) {
        if (! frame.native_) return Err(GraphExecutionError { GraphExecutionStage::Device });
        auto reserved =
            TextureReadReservation::reserve(frame.native_->session, view_, frame.native_);
        if (reserved.is_err())
            return Err(GraphExecutionError {
                GraphExecutionStage::Binding,
                {},
                {},
                vrento::vulkan::GraphExecutionCause::Texture(reserved.unwrap_err()) });
        frame.revision_    = Some(graph_texture::Serial((*reserved)->revision_));
        frame.reservation_ = Some(rstd::move(reserved).unwrap());
    } else {
        frame.revision_    = Some(view_.valid() ? view_.texture().content_revision() : 0);
        frame.reservation_ = None();
    }
    return Ok(empty {});
}
} // namespace vrento::vulkan
