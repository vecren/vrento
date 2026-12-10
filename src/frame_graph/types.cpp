module vrento;
import :frame_graph.types;
import ligraph;
import rstd;

using namespace rstd::prelude;

namespace vrento::fg
{
auto ResourceDescription::clone() const -> ResourceDescription {
    return { id,      kind,     bytes,    mip_levels,  layers, aspects, spec, allocation_class,
             storage, imported, retained, name.clone() };
}

auto PassNode::clone() const -> PassNode { return { id, queue, name.clone(), uses.clone() }; }

auto FrameGraphData::clone() const -> FrameGraphData {
    FrameGraphData result { .scope = scope };
    for (const auto& resource : resources) result.resources.push(resource.clone());
    result.versions = versions.clone();
    for (const auto& pass : passes) result.passes.push(pass.clone());
    result.dependencies = dependencies.clone();
    result.exports      = exports.clone();
    return result;
}

auto ExecutionBatch::clone() const -> ExecutionBatch {
    return { queue, passes.clone(), waits.clone() };
}

auto VersionLifetime::clone() const -> VersionLifetime {
    return { version, uses.clone(), first, last, retained };
}

auto FrameGraphPlan::clone() const -> FrameGraphPlan {
    FrameGraphPlan result { .use_count        = use_count,
                            .name_bytes       = name_bytes,
                            .order            = order.clone(),
                            .allocations      = allocations.clone(),
                            .accesses         = accesses.clone(),
                            .resource_written = resource_written.clone(),
                            .dependencies     = dependencies.clone() };
    for (const auto& batch : batches) result.batches.push(batch.clone());
    for (const auto& life : lifetimes) result.lifetimes.push(life.clone());
    for (const auto& next : successors) result.successors.push(next.clone());
    return result;
}

bool FrameGraphPlan::precedes(Index before, Index after) const {
    ligraph::SearchWorkspace workspace;
    return precedes(before, after, workspace);
}

bool FrameGraphPlan::precedes(Index before, Index after,
                              ligraph::SearchWorkspace& workspace) const {
    if (before >= successors.len().to_primitive() || after >= successors.len().to_primitive() ||
        before == after)
        return false;
    auto view = ligraph::indexed_view(successors.len(), [this](usize node) {
        return successors[node].iter().map([](auto index) {
            return usize(*index);
        });
    });
    return ligraph::has_path(view, usize(before), usize(after), workspace).unwrap();
}

auto subtract_range(ResourceKind kind, ResourceRange source, ResourceRange written)
    -> Vec<ResourceRange> {
    Vec<ResourceRange> result;
    if (! overlaps(kind, source, written)) {
        result.push(rstd::move(source));
        return result;
    }
    if (kind == ResourceKind::Buffer) {
        auto begin = rstd::cmp::max(source.offset, written.offset);
        auto end   = rstd::cmp::min(source.offset + source.size, written.offset + written.size);
        if (source.offset < begin)
            result.push({ .offset = source.offset, .size = begin - source.offset });
        if (end < source.offset + source.size)
            result.push({ .offset = end, .size = source.offset + source.size - end });
        return result;
    }
    auto separate = source.aspect & ~written.aspect;
    if (separate) {
        auto range   = source;
        range.aspect = separate;
        result.push(rstd::move(range));
    }
    source.aspect &= written.aspect;
    auto m0 = rstd::cmp::max(source.first_mip, written.first_mip);
    auto m1 =
        rstd::cmp::min(source.first_mip + source.mip_count, written.first_mip + written.mip_count);
    auto l0 = rstd::cmp::max(source.first_layer, written.first_layer);
    auto l1 = rstd::cmp::min(source.first_layer + source.layer_count,
                             written.first_layer + written.layer_count);
    if (source.first_mip < m0) {
        auto range      = source;
        range.mip_count = m0 - source.first_mip;
        result.push(rstd::move(range));
    }
    if (m1 < source.first_mip + source.mip_count) {
        auto range      = source;
        range.first_mip = m1;
        range.mip_count = source.first_mip + source.mip_count - m1;
        result.push(rstd::move(range));
    }
    source.first_mip = m0;
    source.mip_count = m1 - m0;
    if (source.first_layer < l0) {
        auto range        = source;
        range.layer_count = l0 - source.first_layer;
        result.push(rstd::move(range));
    }
    if (l1 < source.first_layer + source.layer_count) {
        auto range        = source;
        range.first_layer = l1;
        range.layer_count = source.first_layer + source.layer_count - l1;
        result.push(rstd::move(range));
    }
    return result;
}
} // namespace vrento::fg
