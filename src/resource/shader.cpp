module vrento;
import :resource.shader;
import rstd;
import :types.shader;

using namespace rstd::prelude;

namespace vrento::resource
{

auto ShaderRequest::clone() const -> ShaderRequest {
    return ShaderRequest {
        .name            = name.clone(),
        .source          = source,
        .content_version = content_version,
    };
}

auto ShaderArtifactStage::clone() const -> ShaderArtifactStage {
    return ShaderArtifactStage {
        .stage       = stage,
        .entry_point = entry_point.clone(),
        .code        = code.clone(),
    };
}

auto ShaderArtifactUniformMember::clone() const -> ShaderArtifactUniformMember {
    auto dimensions = Vec<u32>::with_capacity(array_dimensions.len());
    for (auto dimension : array_dimensions) dimensions.push(u32(dimension));
    return ShaderArtifactUniformMember {
        .name              = name.clone(),
        .offset            = offset,
        .size              = size,
        .count             = count,
        .scalar_kind       = scalar_kind,
        .scalar_width      = scalar_width,
        .vector_components = vector_components,
        .matrix_rows       = matrix_rows,
        .matrix_columns    = matrix_columns,
        .matrix_stride     = matrix_stride,
        .matrix_major      = matrix_major,
        .array_stride      = array_stride,
        .array_dimensions  = rstd::move(dimensions),
    };
}

auto ShaderArtifactUniformBlock::clone() const -> ShaderArtifactUniformBlock {
    auto cloned = Vec<ShaderArtifactUniformMember>::with_capacity(members.len());
    for (const auto& member : members) cloned.push(member.clone());
    return ShaderArtifactUniformBlock {
        .name     = name.clone(),
        .size     = size,
        .set      = set,
        .binding  = binding,
        .scope    = scope,
        .identity = identity,
        .members  = rstd::move(cloned),
    };
}

auto ShaderArtifactDescriptorBinding::clone() const -> ShaderArtifactDescriptorBinding {
    return ShaderArtifactDescriptorBinding {
        .name             = name.clone(),
        .set              = set,
        .binding          = binding,
        .descriptor_type  = descriptor_type,
        .descriptor_count = descriptor_count,
        .stage_flags      = stage_flags,
    };
}

auto ShaderArtifactDescriptorSet::clone() const -> ShaderArtifactDescriptorSet {
    auto cloned = Vec<ShaderArtifactDescriptorBinding>::with_capacity(bindings.len());
    for (const auto& binding : bindings) cloned.push(binding.clone());
    return ShaderArtifactDescriptorSet {
        .set             = set,
        .push_descriptor = push_descriptor,
        .identity        = identity,
        .bindings        = rstd::move(cloned),
    };
}

auto ShaderArtifactVertexInput::clone() const -> ShaderArtifactVertexInput {
    return ShaderArtifactVertexInput {
        .name     = name.clone(),
        .location = location,
        .format   = format,
    };
}

auto ShaderArtifact::clone() const -> ShaderArtifact {
    auto cloned_stages = Vec<ShaderArtifactStage>::with_capacity(stages.len());
    for (const auto& stage : stages) cloned_stages.push(stage.clone());
    auto cloned_blocks = Vec<ShaderArtifactUniformBlock>::with_capacity(uniform_blocks.len());
    for (const auto& block : uniform_blocks) cloned_blocks.push(block.clone());
    auto cloned_bindings =
        Vec<ShaderArtifactDescriptorBinding>::with_capacity(descriptor_bindings.len());
    for (const auto& binding : descriptor_bindings) cloned_bindings.push(binding.clone());
    auto cloned_sets = Vec<ShaderArtifactDescriptorSet>::with_capacity(descriptor_sets.len());
    for (const auto& set : descriptor_sets) cloned_sets.push(set.clone());
    auto cloned_inputs = Vec<ShaderArtifactVertexInput>::with_capacity(vertex_inputs.len());
    for (const auto& input : vertex_inputs) cloned_inputs.push(input.clone());
    return ShaderArtifact {
        .source              = source,
        .content_version     = content_version,
        .matrix_convention   = matrix_convention,
        .matrix_abi          = matrix_abi,
        .stages              = rstd::move(cloned_stages),
        .uniform_blocks      = rstd::move(cloned_blocks),
        .descriptor_bindings = rstd::move(cloned_bindings),
        .descriptor_sets     = rstd::move(cloned_sets),
        .vertex_inputs       = rstd::move(cloned_inputs),
    };
}

} // namespace vrento::resource
