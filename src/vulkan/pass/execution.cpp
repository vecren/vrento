module vrento;
import :vulkan.pass.execution;
import :texture.core;
import rstd;

using namespace rstd::prelude;
using rstd::collections::HashMap;

namespace vrento::vulkan
{
auto GraphAttachment::load_aspects(GraphIndex aspects) const -> GraphIndex {
    const auto mask = texture::aspect_mask(texture::Aspect::Stencil);
    return (load == AttachmentLoad::Load ? aspects & ~mask : 0) |
           (effective_stencil_load() == AttachmentLoad::Load ? aspects & mask : 0);
}

auto GraphAttachment::output_contents(GraphIndex aspects) const -> OutputContents {
    const auto mask = texture::aspect_mask(texture::Aspect::Stencil);
    const auto discarded =
        (store == AttachmentStore::Discard ? aspects & ~mask : 0) |
        (effective_stencil_store() == AttachmentStore::Discard ? aspects & mask : 0);
    return discarded == aspects ? OutputContents { false, 0 } : OutputContents { true, discarded };
}

auto PassExecutionInfo::clone() const -> PassExecutionInfo {
    return { id, kind, schema_version, queue, parameters.clone(), uses.clone(), graphics.clone() };
}

auto validate_use(const GraphBindingRequirement& resource, const PassResourceUse& use,
                  LogicalQueue queue) -> Result<empty, GraphError> {
    auto error = [&](GraphErrorKind kind) {
        return Err(GraphError { kind, {}, use.resource });
    };
    if (GraphIndex(use.access) > GraphIndex(GraphAccess::Write) ||
        GraphIndex(use.usage) > GraphIndex(PassUsage::Release) || ! GraphIndex(use.stages) ||
        (GraphIndex(use.stages) & ~GraphIndex(255)))
        return error(GraphErrorKind::Conflict);
    if (queue.capability == QueueClass::Transfer &&
        ((use.usage != PassUsage::Transfer && use.usage != PassUsage::Release) ||
         use.stages != PassStages::Transfer))
        return error(GraphErrorKind::Conflict);
    if (queue.capability == QueueClass::Compute &&
        (GraphIndex(use.stages) &
         ~GraphIndex(PassStages::Compute | PassStages::Transfer | PassStages::Indirect)))
        return error(GraphErrorKind::Conflict);
    if (resource.kind == GraphResourceKind::Buffer) {
        if (! use.range.size || use.range.offset > resource.bytes ||
            use.range.size > resource.bytes - use.range.offset)
            return error(GraphErrorKind::Range);
        if (use.usage == PassUsage::Sampled || use.usage == PassUsage::ColorAttachment ||
            use.usage == PassUsage::DepthAttachment)
            return error(GraphErrorKind::Conflict);
    } else {
        const auto& range = use.range;
        if (range.offset || range.size || ! range.aspect || (range.aspect & ~resource.aspects) ||
            ! range.mip_count || ! range.layer_count || range.first_mip >= resource.mip_levels ||
            range.mip_count > resource.mip_levels - range.first_mip ||
            range.first_layer >= resource.layers ||
            range.layer_count > resource.layers - range.first_layer)
            return error(GraphErrorKind::Range);
        if (use.usage == PassUsage::Vertex || use.usage == PassUsage::Index ||
            use.usage == PassUsage::Indirect || use.usage == PassUsage::Uniform)
            return error(GraphErrorKind::Conflict);
    }
    if (use.access == GraphAccess::Write &&
        (use.version == 0 || use.usage == PassUsage::Sampled || use.usage == PassUsage::Vertex ||
         use.usage == PassUsage::Index || use.usage == PassUsage::Indirect ||
         use.usage == PassUsage::Uniform || use.usage == PassUsage::Release))
        return error(GraphErrorKind::Conflict);
    GraphIndex allowed {};
    switch (use.usage) {
    case PassUsage::Release: allowed = 255; break;
    case PassUsage::Transfer: allowed = GraphIndex(PassStages::Transfer); break;
    case PassUsage::ColorAttachment: allowed = GraphIndex(PassStages::Color); break;
    case PassUsage::DepthAttachment: allowed = GraphIndex(PassStages::Depth); break;
    case PassUsage::Vertex:
    case PassUsage::Index: allowed = GraphIndex(PassStages::Vertex); break;
    case PassUsage::Indirect: allowed = GraphIndex(PassStages::Indirect); break;
    default:
        allowed = GraphIndex(PassStages::Vertex | PassStages::Fragment | PassStages::Compute |
                             PassStages::Geometry);
        break;
    }
    if (GraphIndex(use.stages) & ~allowed) return error(GraphErrorKind::Conflict);
    return Ok(empty {});
}

auto validate_pass_execution(const PassExecutionInfo&       pass,
                             slice<GraphBindingRequirement> resources, GraphLimits limits,
                             slice<fg::AllocationSlot> allocations) -> Result<empty, GraphError> {
    return check_pass_execution(
        pass,
        limits,
        [&](const PassResourceUse& use) -> const GraphBindingRequirement* {
            for (const auto& resource : resources)
                if (resource.id == use.resource) return rstd::addressof(resource);
            return nullptr;
        },
        [&](fg::ResourceVersion id) -> fg::Index {
            for (auto allocation : allocations)
                if (allocation.version == id) return allocation.slot;
            return fg::invalid_index;
        });
}

auto GraphBindingLayout::from_graph(const fg::FrameGraph& graph) -> GraphBindingLayout {
    const auto& plan = graph.inspect();
    Data        data { .scope = graph.scope() };
    data.versions.reserve(graph.versions().len());
    bool reads_only {}, writes {};
    for (usize i {}; i < graph.versions().len(); ++i) {
        auto        version = graph.versions()[i].id;
        auto        first   = plan.lifetimes[i].uses.first();
        const auto& access  = plan.accesses[i];
        const bool  used    = access.used();
        writes |= access.written;
        reads_only |= used && ! access.written;
        data.versions.push({ version,
                             graph.resource_slot(version.resource),
                             first ? graph.passes()[usize(**first)].id : PassId {},
                             used,
                             access.written });
    }
    data.mixed_access = reads_only && writes;
    return GraphBindingLayout(rstd::move(data));
}

auto GraphBindingLayout::for_pass(GraphSerial scope, PassExecutionInfo& pass)
    -> GraphBindingLayout {
    Data                                           data { .scope = scope };
    HashMap<fg::ResourceVersion, GraphBindingSlot> lookup;
    usize                                          writes {};
    for (auto& use : pass.uses) {
        fg::ResourceVersion version { use.resource, use.version };
        auto                found = lookup.get(version);
        if (found) {
            use.binding = **found;
        } else {
            use.binding = { fg::Index(data.versions.len().to_primitive()) };
            (void)lookup.insert(version, use.binding);
            data.versions.push({ .version = version, .first_pass = pass.id, .used = true });
        }
        auto& version_slot = data.versions[usize(use.binding.index)];
        if (use.access == GraphAccess::Write && ! version_slot.written) {
            version_slot.written = true;
            ++writes;
        }
    }
    data.mixed_access = writes != usize() && writes != data.versions.len();
    if (pass.graphics) {
        Option<GraphAttachment>* attachments[] { &pass.graphics->color,
                                                 &pass.graphics->depth,
                                                 &pass.graphics->resolve };
        for (auto* attachment : attachments) {
            if (! *attachment) continue;
            auto& value   = **attachment;
            auto  found   = lookup.get({ value.resource, value.version });
            value.binding = found ? **found : GraphBindingSlot {};
        }
    }
    return GraphBindingLayout(rstd::move(data));
}

auto VulkanPassSet::associate(fg::FrameGraph graph, Vec<PassExecutionInfo> passes,
                              GraphLimits limits, slice<GraphBindingRequirement> requirements)
    -> Result<VulkanPassSet, GraphError> {
    auto plan = graph.check_limits({ .resources    = limits.resources,
                                     .passes       = limits.passes,
                                     .uses         = limits.uses,
                                     .dependencies = limits.dependencies });
    if (plan.is_err()) return Err(plan.unwrap_err());
    VulkanPassData data { .scope = graph.scope() };
    for (const auto& resource : graph.resources())
        data.resources.push({ .id            = resource.id,
                              .kind          = resource.kind,
                              .bytes         = resource.bytes,
                              .mip_levels    = resource.mip_levels,
                              .layers        = resource.layers,
                              .aspects       = resource.aspects,
                              .imported      = resource.imported,
                              .fixed_storage = resource.storage != 0 });
    if (! requirements.is_empty()) {
        if (requirements.len() != data.resources.len())
            return Err(GraphError { GraphErrorKind::Conflict });
        for (auto& resource : data.resources) {
            bool found {};
            for (const auto& expected : requirements)
                if (expected.id == resource.id) {
                    if (found || expected.kind != resource.kind ||
                        expected.bytes != resource.bytes ||
                        expected.mip_levels != resource.mip_levels ||
                        expected.layers != resource.layers ||
                        expected.aspects != resource.aspects ||
                        expected.imported != resource.imported ||
                        expected.fixed_storage != resource.fixed_storage)
                        return Err(GraphError { GraphErrorKind::Conflict, {}, resource.id });
                    found                     = true;
                    resource.content_revision = expected.content_revision;
                    resource.check_revision   = expected.check_revision;
                }
            if (! found)
                return Err(GraphError { GraphErrorKind::MissingResource, {}, resource.id });
        }
    }
    if (passes.len() != graph.passes().len())
        return Err(GraphError { GraphErrorKind::MissingPass });
    Vec<fg::Index> pass_inputs;
    pass_inputs.resize(passes.len(), fg::invalid_index);
    for (usize i {}; i < passes.len(); ++i) {
        auto id   = passes[i].id;
        auto slot = graph.pass_slot(id);
        if (slot == fg::invalid_index) return Err(GraphError { GraphErrorKind::MissingPass, id });
        auto& input = pass_inputs[usize(slot)];
        if (input != fg::invalid_index) return Err(GraphError { GraphErrorKind::Duplicate, id });
        input = fg::Index(i.to_primitive());
    }
    HashMap<u32, LogicalQueue> queues;
    for (usize slot {}; slot < graph.passes().len(); ++slot) {
        const auto& node = graph.passes()[slot];
        auto        pass = rstd::move(passes[usize(pass_inputs[slot])]);
        if (pass.queue.id != node.queue.value || pass.uses.len() != node.uses.len())
            return Err(GraphError { GraphErrorKind::Conflict, node.id });
        for (usize i {}; i < pass.uses.len(); ++i) {
            auto&       use      = pass.uses[i];
            const auto& declared = node.uses[i];
            if (use.logical_use
                    ? use.logical_use != declared.id
                    : (declared.version != fg::ResourceVersion { use.resource, use.version } ||
                       declared.access != use.access || declared.range != use.range))
                return Err(GraphError { GraphErrorKind::Conflict, node.id, use.resource });
            use.logical_use = declared.id;
            use.resource    = declared.version.resource;
            use.version     = declared.version.version;
            use.access      = declared.access;
            use.range       = declared.range;
            use.binding     = { graph.version_index(declared.version) };
            if (use.access == GraphAccess::Write && pass.graphics) {
                Option<GraphAttachment>* attachments[] { &pass.graphics->color,
                                                         &pass.graphics->depth,
                                                         &pass.graphics->resolve };
                for (auto value : attachments)
                    if (*value && (**value).resource == use.resource &&
                        (**value).version == use.version) {
                        auto       version  = graph.find_version({ use.resource, use.version });
                        const auto contents = (**value).output_contents(use.range.aspect);
                        if (! version || version->available != contents.available ||
                            version->discarded_aspects != contents.discarded_aspects)
                            return Err(
                                GraphError { GraphErrorKind::Conflict, node.id, use.resource });
                        (**value).binding = use.binding;
                    }
            }
        }
        auto valid = check_pass_execution(
            pass,
            limits,
            [&](const PassResourceUse& use) -> const GraphBindingRequirement* {
                auto index = graph.resource_slot(use.resource);
                return index == fg::invalid_index ? nullptr
                                                  : rstd::addressof(data.resources[usize(index)]);
            },
            [&](fg::ResourceVersion id) {
                return graph.allocation_slot(id);
            });
        if (valid.is_err()) return Err(valid.unwrap_err());
        auto queue = u32(pass.queue.id);
        if (auto previous = queues.get(queue)) {
            if (**previous != pass.queue)
                return Err(GraphError { GraphErrorKind::Conflict, node.id });
        } else
            (void)queues.insert(queue, LogicalQueue(pass.queue));
        data.passes.push(rstd::move(pass));
    }
    data.dependencies = Vec<GraphDependency>::from(graph.dependencies());
    return Ok(VulkanPassSet(rstd::move(data), rstd::move(graph)));
}

auto VulkanPassSet::compile(GraphLimits limits) const -> Result<GraphExecutionPlan, GraphError> {
    return data_->graph.compile({ .resources    = limits.resources,
                                  .passes       = limits.passes,
                                  .uses         = limits.uses,
                                  .dependencies = limits.dependencies });
}

auto detail::validate_graphics_attachments(const PassExecutionInfo&   pass,
                                           const GraphicsDescription& graphics)
    -> Result<empty, GraphError> {
    if (pass.queue.capability != QueueClass::Graphics || (! graphics.color && ! graphics.depth) ||
        (graphics.resolve && ! graphics.color) ||
        (graphics.full_target && (graphics.x || graphics.y || graphics.width || graphics.height)) ||
        (! graphics.full_target && (! graphics.width || ! graphics.height)))
        return Err(GraphError { GraphErrorKind::Invalid, pass.id });
    auto attachment = [&](const Option<GraphAttachment>& value,
                          PassUsage                      usage) -> Result<empty, GraphError> {
        if (value.is_none()) return Ok(empty {});
        const auto& target = *value;
        if (GraphIndex(target.load) > GraphIndex(AttachmentLoad::Discard) ||
            GraphIndex(target.store) > GraphIndex(AttachmentStore::Discard) ||
            GraphIndex(target.effective_stencil_load()) > GraphIndex(AttachmentLoad::Discard) ||
            GraphIndex(target.effective_stencil_store()) > GraphIndex(AttachmentStore::Discard) ||
            (usage != PassUsage::DepthAttachment && (target.stencil_load || target.stencil_store)))
            return Err(GraphError { GraphErrorKind::Invalid, pass.id, target.resource });
        for (auto channel : target.clear)
            if ((__builtin_bit_cast(GraphIndex, channel) & 0x7f800000u) == 0x7f800000u)
                return Err(GraphError { GraphErrorKind::Invalid, pass.id, target.resource });
        GraphIndex written {}, read {};
        for (const auto& use : pass.uses) {
            if (use.resource != target.resource || use.usage != usage) continue;
            if (use.access == GraphAccess::Write && use.version == target.version)
                written |= use.range.aspect;
            if (use.access == GraphAccess::Read && target.version &&
                use.version == target.version - 1)
                read |= use.range.aspect;
        }
        if (usage == PassUsage::DepthAttachment &&
            (written & texture::aspect_mask(texture::Aspect::Depth)) &&
            target.load == AttachmentLoad::Clear &&
            (target.clear[usize()] < 0 || target.clear[usize()] > 1))
            return Err(GraphError { GraphErrorKind::Invalid, pass.id, target.resource });
        if (! written || (target.load_aspects(written) & ~read))
            return Err(GraphError { GraphErrorKind::Conflict, pass.id, target.resource });
        return Ok(empty {});
    };
    for (unsigned role {}; role < 3; ++role) {
        auto valid = role == 0   ? attachment(graphics.color, PassUsage::ColorAttachment)
                     : role == 1 ? attachment(graphics.depth, PassUsage::DepthAttachment)
                                 : attachment(graphics.resolve, PassUsage::ColorAttachment);
        if (valid.is_err()) return Err(valid.unwrap_err());
    }
    if (graphics.resolve && graphics.resolve->load != AttachmentLoad::Discard)
        return Err(GraphError { GraphErrorKind::Conflict, pass.id, graphics.resolve->resource });
    return Ok(empty {});
}
} // namespace vrento::vulkan
