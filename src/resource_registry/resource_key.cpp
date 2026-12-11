module;

#include <vulkan/vulkan_core.h>

module vrento;
import :resource_registry.resource_key;
import :types.shader;
import :vulkan.api;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::slice_::sort_unstable_by;

namespace vrento::vulkan
{

auto PipelineResourceRequest::clone() const -> PipelineResourceRequest {
    PipelineResourceRequest result {
        .pipeline_layout          = pipeline_layout,
        .vertex_bindings          = vertex_bindings.clone(),
        .vertex_attrs             = vertex_attrs.clone(),
        .color_blend              = color_blend,
        .color_blend_flags        = color_blend_flags,
        .blend_constants          = blend_constants,
        .depth                    = depth,
        .raster                   = raster,
        .depth_clip               = depth_clip,
        .multisample              = multisample,
        .create_flags             = create_flags,
        .topology                 = topology,
        .subpass                  = subpass,
        .primitive_restart_enable = primitive_restart_enable,
        .viewport_count           = viewport_count,
        .scissor_count            = scissor_count,
        .logic_op_enable          = logic_op_enable,
        .logic_op                 = logic_op,
        .dynamic_states           = dynamic_states.clone(),
        .color_format             = color_format,
        .color_initial_layout     = color_initial_layout,
        .color_final_layout       = color_final_layout,
        .color_load_op            = color_load_op,
        .depth_load_op            = depth_load_op,
        .depth_store_op           = depth_store_op,
        .depth_initial_layout     = depth_initial_layout,
        .depth_final_layout       = depth_final_layout,
        .has_color_attachment     = has_color_attachment,
        .has_depth_attachment     = has_depth_attachment,
    };
    for (const auto& stage : shader_stages)
        result.shader_stages.push(Box<ShaderSpv>::make(stage->clone()));
    return result;
}
FramebufferAttachmentDesc FramebufferAttachmentDesc::clone() const {
    return { .view = view, .identity = identity.clone() };
}
void FramebufferAttachmentDesc::clone_from(const FramebufferAttachmentDesc& other) {
    view = other.view;
    identity.clone_from(other.identity);
}
auto PipelineResourceDesc::clone() const -> PipelineResourceDesc {
    PipelineResourceDesc result {
        .pipeline_layout          = pipeline_layout,
        .vertex_bindings          = vertex_bindings.clone(),
        .vertex_attrs             = vertex_attrs.clone(),
        .color_blend              = color_blend,
        .color_blend_flags        = color_blend_flags,
        .blend_constants          = blend_constants,
        .depth                    = depth,
        .raster                   = raster,
        .depth_clip               = depth_clip,
        .multisample              = multisample,
        .create_flags             = create_flags,
        .topology                 = topology,
        .subpass                  = subpass,
        .primitive_restart_enable = primitive_restart_enable,
        .viewport_count           = viewport_count,
        .scissor_count            = scissor_count,
        .logic_op_enable          = logic_op_enable,
        .logic_op                 = logic_op,
        .dynamic_states           = dynamic_states.clone(),
        .render_pass              = render_pass,
    };
    for (const auto& stage : shader_stages) result.shader_stages.push(stage.clone());
    return result;
}
bool SamePipelineCacheKey(const PipelineCacheKey& lhs, const PipelineCacheKey& rhs) {
    // Hashes select candidates; retained immutable code resolves content collisions.
    return lhs.value == rhs.value && lhs.bytes == rhs.bytes && lhs.shader_codes == rhs.shader_codes;
}
bool SameRenderPassCacheKey(const RenderPassCacheKey& lhs, const RenderPassCacheKey& rhs) {
    return lhs.value == rhs.value && lhs.bytes == rhs.bytes;
}
bool SameFramebufferCacheKey(const FramebufferCacheKey& lhs, const FramebufferCacheKey& rhs) {
    return lhs.value == rhs.value && lhs.bytes == rhs.bytes;
}
void PipelineKeyWriter::writeArraySize(rstd::size_t value) {
    writeType(ValueType::ArraySize);
    writeRawU64(static_cast<rstd::uint64_t>(value));
}
void PipelineKeyWriter::writeBool(bool value) {
    writeType(ValueType::Bool);
    writeRawU8(static_cast<rstd::uint8_t>(value ? 1u : 0u));
}
void PipelineKeyWriter::writeU32(rstd::uint32_t value) {
    writeType(ValueType::U32);
    writeRawU32(value);
}
void PipelineKeyWriter::writeU64(rstd::uint64_t value) {
    writeType(ValueType::U64);
    writeRawU64(value);
}
void PipelineKeyWriter::writeF32(float value) {
    writeType(ValueType::F32);
    writeRawU32(rstd::bit_cast<rstd::uint32_t>(value));
}
void PipelineKeyWriter::writeString(ref<str> value) {
    writeType(ValueType::String);
    writeRawU64(static_cast<rstd::uint64_t>(value.len().to_primitive()));
    for (auto ch : value.as_bytes()) writeRawU8(ch.to_primitive());
}
void PipelineKeyWriter::writeBytes(slice<u8> value) {
    writeType(ValueType::Bytes);
    writeRawU64(static_cast<rstd::uint64_t>(value.len().to_primitive()));
    m_bytes.extend_from_slice(value);
}
CanonicalCacheKeyData PipelineKeyWriter::finish() && {
    return CanonicalCacheKeyData {
        .value = HashCanonicalBytes(m_bytes.as_slice()),
        .bytes = rstd::move(m_bytes),
    };
}
rstd::size_t PipelineKeyWriter::HashCanonicalBytes(slice<u8> bytes) {
    rstd::uint64_t hash { 1469598103934665603ull };
    for (auto byte : bytes) {
        hash ^= byte.to_primitive();
        hash *= 1099511628211ull;
    }
    return static_cast<rstd::size_t>(hash);
}
void PipelineKeyWriter::writeType(ValueType type) { writeRawU8(static_cast<rstd::uint8_t>(type)); }
void PipelineKeyWriter::writeRawU8(rstd::uint8_t value) { m_bytes.push(u8(value)); }
void PipelineKeyWriter::writeRawU32(rstd::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        writeRawU8(static_cast<rstd::uint8_t>((value >> shift) & 0xffu));
    }
}
void PipelineKeyWriter::writeRawU64(rstd::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8) {
        writeRawU8(static_cast<rstd::uint8_t>((value >> shift) & 0xffull));
    }
}
void WriteCacheKey(PipelineKeyWriter& writer, const RenderPassCacheKey& key) {
    writer.writeU64(static_cast<rstd::uint64_t>(key.value));
    writer.writeBytes(key.bytes.as_slice());
}
auto WritePipelineShaderStages(PipelineKeyWriter& writer, slice<ShaderSpv> stages)
    -> CacheKeyShaders {
    struct StageRecord {
        vrento::ShaderType stage;
        ref<str>           entry_point;
        ref<ShaderCode>    code;
    };

    Vec<StageRecord> records;
    records.reserve(stages.len());
    for (const auto& stage : stages) {
        records.push(StageRecord {
            .stage       = stage.stage,
            .entry_point = stage.entry_point.as_str(),
            .code        = ref<ShaderCode>::from_raw_parts(rstd::addressof(stage.spirv)),
        });
    }
    sort_unstable_by(records.as_mut_slice().as_mut_ref(), [](const auto& lhs, const auto& rhs) {
        if (lhs.stage != rhs.stage) {
            return static_cast<int>(lhs.stage) < static_cast<int>(rhs.stage);
        }
        return lhs.entry_point.bytes().cmp(rhs.entry_point.bytes()) < 0;
    });

    writer.writeArraySize(records.len().to_primitive());
    auto codes = CacheKeyShaders::with_capacity_in(records.len(), writer.allocator().clone());
    for (const auto& record : records) {
        WritePipelineScalar(writer, record.stage);
        writer.writeString(record.entry_point);
        writer.writeArraySize(record.code->len().to_primitive());
        writer.writeU64(record.code->content_hash().to_primitive());
        codes.push(record.code->clone());
    }
    return codes;
}
void WritePipelineVertexInput(PipelineKeyWriter&                       writer,
                              slice<VkVertexInputBindingDescription>   bindings,
                              slice<VkVertexInputAttributeDescription> attrs) {
    auto sorted_bindings = Vec<VkVertexInputBindingDescription>::from(bindings);
    sort_unstable_by(sorted_bindings.as_mut_slice().as_mut_ref(),
                     [](const auto& lhs, const auto& rhs) {
                         return lhs.binding < rhs.binding;
                     });

    auto sorted_attrs = Vec<VkVertexInputAttributeDescription>::from(attrs);
    sort_unstable_by(sorted_attrs.as_mut_slice().as_mut_ref(),
                     [](const auto& lhs, const auto& rhs) {
                         if (lhs.location != rhs.location) return lhs.location < rhs.location;
                         return lhs.binding < rhs.binding;
                     });

    writer.writeArraySize(sorted_bindings.len().to_primitive());
    for (const auto& binding : sorted_bindings) {
        writer.writeU32(binding.binding);
        writer.writeU32(binding.stride);
        WritePipelineScalar(writer, binding.inputRate);
    }
    writer.writeArraySize(sorted_attrs.len().to_primitive());
    for (const auto& attr : sorted_attrs) {
        writer.writeU32(attr.location);
        writer.writeU32(attr.binding);
        WritePipelineScalar(writer, attr.format);
        writer.writeU32(attr.offset);
    }
}
void WritePipelineColorBlend(PipelineKeyWriter&                         writer,
                             const VkPipelineColorBlendAttachmentState& state) {
    writer.writeBool(state.blendEnable == VK_TRUE);
    WritePipelineScalar(writer, state.srcColorBlendFactor);
    WritePipelineScalar(writer, state.dstColorBlendFactor);
    WritePipelineScalar(writer, state.colorBlendOp);
    WritePipelineScalar(writer, state.srcAlphaBlendFactor);
    WritePipelineScalar(writer, state.dstAlphaBlendFactor);
    WritePipelineScalar(writer, state.alphaBlendOp);
    writer.writeU32(state.colorWriteMask);
}
void WritePipelineColorBlendState(PipelineKeyWriter& writer, const PipelineResourceDesc& desc) {
    writer.writeU32(desc.color_blend_flags);
    writer.writeBool(desc.logic_op_enable);
    WritePipelineScalar(writer, desc.logic_op);
    for (auto value : desc.blend_constants) writer.writeF32(value);
    writer.writeArraySize(1u);
    WritePipelineColorBlend(writer, desc.color_blend);
}
void WritePipelineInputAssembly(PipelineKeyWriter& writer, const PipelineResourceDesc& desc) {
    WritePipelineScalar(writer, desc.topology);
    writer.writeBool(desc.primitive_restart_enable);
}
void WritePipelineViewportState(PipelineKeyWriter& writer, const PipelineResourceDesc& desc) {
    writer.writeU32(desc.viewport_count);
    writer.writeU32(desc.scissor_count);
}
void WritePipelineDynamicStates(PipelineKeyWriter& writer, slice<VkDynamicState> states) {
    auto sorted_states = Vec<VkDynamicState>::from(states);
    sort_unstable_by(sorted_states.as_mut_slice().as_mut_ref(), [](auto lhs, auto rhs) {
        return lhs < rhs;
    });
    writer.writeArraySize(sorted_states.len().to_primitive());
    for (auto state : sorted_states) WritePipelineScalar(writer, state);
}
void WritePipelineDepthStencil(PipelineKeyWriter&                           writer,
                               const VkPipelineDepthStencilStateCreateInfo& state) {
    writer.writeU32(state.flags);
    writer.writeBool(state.depthTestEnable == VK_TRUE);
    writer.writeBool(state.depthWriteEnable == VK_TRUE);
    WritePipelineScalar(writer, state.depthCompareOp);
    writer.writeBool(state.depthBoundsTestEnable == VK_TRUE);
    writer.writeBool(state.stencilTestEnable == VK_TRUE);
    WritePipelineStencil(writer, state.front);
    WritePipelineStencil(writer, state.back);
    writer.writeF32(state.minDepthBounds);
    writer.writeF32(state.maxDepthBounds);
}
void WritePipelineRaster(PipelineKeyWriter&                            writer,
                         const VkPipelineRasterizationStateCreateInfo& state) {
    writer.writeU32(state.flags);
    writer.writeBool(state.depthClampEnable == VK_TRUE);
    writer.writeBool(state.rasterizerDiscardEnable == VK_TRUE);
    WritePipelineScalar(writer, state.polygonMode);
    WritePipelineScalar(writer, state.cullMode);
    WritePipelineScalar(writer, state.frontFace);
    writer.writeBool(state.depthBiasEnable == VK_TRUE);
    writer.writeF32(state.depthBiasConstantFactor);
    writer.writeF32(state.depthBiasClamp);
    writer.writeF32(state.depthBiasSlopeFactor);
    writer.writeF32(state.lineWidth);
}
void WritePipelineMultisample(PipelineKeyWriter&                          writer,
                              const VkPipelineMultisampleStateCreateInfo& state) {
    writer.writeU32(state.flags);
    WritePipelineScalar(writer, state.rasterizationSamples);
    writer.writeBool(state.sampleShadingEnable == VK_TRUE);
    writer.writeF32(state.minSampleShading);
    const auto mask_word_count = SampleMaskWordCount(state.rasterizationSamples);
    writer.writeArraySize(state.pSampleMask != nullptr ? static_cast<rstd::size_t>(mask_word_count)
                                                       : rstd::size_t { 0 });
    if (state.pSampleMask != nullptr) {
        for (rstd::uint32_t i = 0; i < mask_word_count; ++i) {
            writer.writeU32(state.pSampleMask[i]);
        }
    }
    writer.writeBool(state.alphaToCoverageEnable == VK_TRUE);
    writer.writeBool(state.alphaToOneEnable == VK_TRUE);
}
RenderPassResourceDesc MakeRenderPassResourceDesc(const PipelineResourceRequest& request) {
    RenderPassResourceDesc desc {
        .color_format           = request.color_format,
        .depth_format           = VK_FORMAT_D32_SFLOAT,
        .samples                = request.multisample.rasterizationSamples,
        .color_initial_layout   = request.color_initial_layout,
        .color_final_layout     = request.color_final_layout,
        .color_load_op          = request.color_load_op,
        .resolve_final_layout   = request.color_final_layout,
        .depth_initial_layout   = request.depth_initial_layout,
        .depth_final_layout     = request.depth_final_layout,
        .depth_load_op          = request.depth_load_op,
        .depth_store_op         = request.depth_store_op,
        .has_color_attachment   = request.has_color_attachment,
        .has_resolve_attachment = request.has_color_attachment &&
                                  request.multisample.rasterizationSamples != VK_SAMPLE_COUNT_1_BIT,
        .has_depth_attachment   = request.has_depth_attachment,
    };
    if (request.color_initial_layout == VK_IMAGE_LAYOUT_UNDEFINED &&
        request.color_load_op == VK_ATTACHMENT_LOAD_OP_LOAD) {
        desc.color_initial_layout =
            request.multisample.rasterizationSamples != VK_SAMPLE_COUNT_1_BIT
                ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (request.depth_initial_layout == VK_IMAGE_LAYOUT_UNDEFINED &&
        request.depth_load_op == VK_ATTACHMENT_LOAD_OP_LOAD) {
        desc.depth_initial_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    if (request.color_initial_layout != VK_IMAGE_LAYOUT_UNDEFINED)
        desc.resolve_initial_layout = request.color_initial_layout;
    return desc;
}
PipelineResourceDesc MakePipelineResourceDesc(const PipelineResourceRequest& request) {
    Vec<ShaderSpv> shader_stages;
    shader_stages.reserve(request.shader_stages.len());
    for (const auto& stage : request.shader_stages) {
        shader_stages.push(stage->clone());
    }

    return PipelineResourceDesc {
        .pipeline_layout          = request.pipeline_layout,
        .vertex_bindings          = request.vertex_bindings.clone(),
        .vertex_attrs             = request.vertex_attrs.clone(),
        .shader_stages            = rstd::move(shader_stages),
        .color_blend              = request.color_blend,
        .color_blend_flags        = request.color_blend_flags,
        .blend_constants          = request.blend_constants,
        .depth                    = request.depth,
        .raster                   = request.raster,
        .depth_clip               = request.depth_clip,
        .multisample              = request.multisample,
        .create_flags             = request.create_flags,
        .topology                 = request.topology,
        .subpass                  = request.subpass,
        .primitive_restart_enable = request.primitive_restart_enable,
        .viewport_count           = request.viewport_count,
        .scissor_count            = request.scissor_count,
        .logic_op_enable          = request.logic_op_enable,
        .logic_op                 = request.logic_op,
        .dynamic_states           = request.dynamic_states.clone(),
        .render_pass              = MakeRenderPassResourceDesc(request),
    };
}
FramebufferResourceDesc MakeFramebufferResourceDesc(const FramebufferResourceRequest& request) {
    return FramebufferResourceDesc {
        .render_pass     = request.render_pass,
        .render_pass_key = request.render_pass_key.clone(),
        .attachments     = request.attachments.clone(),
        .extent          = request.extent,
        .layers          = request.layers,
    };
}
RenderPassRuntimeKey::RenderPassRuntimeKey(const RenderPassResourceDesc& desc) {
    WriteRenderPassDesc(*this, desc);
}
bool RenderPassRuntimeKey::operator==(const RenderPassRuntimeKey& other) const {
    if (count_ != other.count_) return false;
    for (unsigned i {}; i < count_; ++i)
        if (fields_[i] != other.fields_[i]) return false;
    return true;
}
PipelineCacheKey ToPipelineCacheKey(CanonicalCacheKeyData data) {
    return PipelineCacheKey { .value = data.value, .bytes = rstd::move(data.bytes) };
}
RenderPassCacheKey ToRenderPassCacheKey(CanonicalCacheKeyData data) {
    return RenderPassCacheKey { .value = data.value, .bytes = rstd::move(data.bytes) };
}
FramebufferCacheKey ToFramebufferCacheKey(CanonicalCacheKeyData data) {
    return FramebufferCacheKey { .value = data.value, .bytes = rstd::move(data.bytes) };
}
FramebufferAttachmentIdentity ToFramebufferAttachmentIdentity(CanonicalCacheKeyData data) {
    return FramebufferAttachmentIdentity { .value = data.value, .bytes = rstd::move(data.bytes) };
}
PipelineCacheKey MakePipelineStateKey(const PipelineResourceDesc&         desc,
                                      const rstd::alloc::SharedAllocator& allocator) {
    PipelineKeyWriter writer(allocator.clone());
    writer.writeString("pipeline-state-v2"_str);
    writer.writeU32(desc.create_flags);
    writer.writeU32(desc.subpass);
    auto shader_codes = WritePipelineShaderStages(writer, desc.shader_stages.as_slice());
    writer.writeU64(desc.pipeline_layout.index.to_primitive());
    writer.writeU64(desc.pipeline_layout.generation.to_primitive());
    WritePipelineVertexInput(writer, desc.vertex_bindings.as_slice(), desc.vertex_attrs.as_slice());
    WritePipelineInputAssembly(writer, desc);
    WritePipelineViewportState(writer, desc);
    WritePipelineColorBlendState(writer, desc);
    WritePipelineDepthStencil(writer, desc.depth);
    WritePipelineRaster(writer, desc.raster);
    writer.writeBool(desc.depth_clip.is_some());
    if (desc.depth_clip.is_some()) writer.writeBool(*desc.depth_clip);
    WritePipelineMultisample(writer, desc.multisample);
    WritePipelineDynamicStates(writer, desc.dynamic_states.as_slice());
    auto key         = ToPipelineCacheKey(rstd::move(writer).finish());
    key.shader_codes = rstd::move(shader_codes);
    return key;
}
PipelineCacheKey MakePipelineVariantKey(const PipelineCacheKey&       state,
                                        const RenderPassResourceDesc& render_pass) {
    PipelineKeyWriter writer;
    writer.writeString("pipeline-v5"_str);
    writer.writeU64(static_cast<rstd::uint64_t>(state.value));
    writer.writeBytes(state.bytes.as_slice());
    writer.writeBool(render_pass.has_color_attachment);
    if (render_pass.has_color_attachment) WritePipelineScalar(writer, render_pass.color_format);
    writer.writeBool(render_pass.has_depth_attachment);
    if (render_pass.has_depth_attachment) WritePipelineScalar(writer, render_pass.depth_format);
    writer.writeBool(render_pass.has_resolve_attachment);
    WritePipelineScalar(writer, render_pass.samples);
    auto key         = ToPipelineCacheKey(rstd::move(writer).finish());
    key.shader_codes = state.shader_codes.clone();
    return key;
}
auto MakePipelinePassSignature(const RenderPassResourceDesc& pass) -> PipelinePassSignature {
    return { pass.has_color_attachment ? pass.color_format : VK_FORMAT_UNDEFINED,
             pass.has_depth_attachment ? pass.depth_format : VK_FORMAT_UNDEFINED,
             pass.samples,
             (pass.has_color_attachment ? 1u : 0u) | (pass.has_depth_attachment ? 2u : 0u) |
                 (pass.has_resolve_attachment ? 4u : 0u) };
}
auto MakePipelineVariantKey(u64 state, u64 generation, const RenderPassResourceDesc& pass)
    -> PipelineVariantKey {
    auto signature = MakePipelinePassSignature(pass);
    return { state,           generation,        signature.color,
             signature.depth, signature.samples, signature.attachments };
}
PipelineCacheKey MakePipelineCacheKey(const PipelineResourceDesc& desc) {
    return MakePipelineVariantKey(MakePipelineStateKey(desc), desc.render_pass);
}
PipelineCacheKey MakePipelineCacheKey(const PipelineResourceRequest& request) {
    return MakePipelineCacheKey(MakePipelineResourceDesc(request));
}
RenderPassCacheKey MakeRenderPassCacheKey(const RenderPassResourceDesc&       desc,
                                          const rstd::alloc::SharedAllocator& allocator) {
    PipelineKeyWriter writer(allocator.clone());
    writer.writeString("render-pass-v1"_str);
    WriteRenderPassDesc(writer, desc);
    return ToRenderPassCacheKey(rstd::move(writer).finish());
}
RenderPassCacheKey MakeRenderPassCacheKey(const PipelineResourceRequest& request) {
    return MakeRenderPassCacheKey(MakeRenderPassResourceDesc(request));
}
FramebufferCacheKey MakeFramebufferCacheKey(const FramebufferResourceDesc& desc) {
    PipelineKeyWriter writer;
    writer.writeString("framebuffer-v1"_str);
    WriteCacheKey(writer, desc.render_pass_key);
    writer.writeArraySize(desc.attachments.len().to_primitive());
    for (const auto& attachment : desc.attachments) {
        writer.writeU64(
            static_cast<rstd::uint64_t>(reinterpret_cast<rstd::uintptr_t>(attachment.view)));
        writer.writeU64(static_cast<rstd::uint64_t>(attachment.identity.value));
        writer.writeBytes(attachment.identity.bytes.as_slice());
    }
    writer.writeU32(desc.extent.width);
    writer.writeU32(desc.extent.height);
    writer.writeU32(desc.layers);
    return ToFramebufferCacheKey(rstd::move(writer).finish());
}
FramebufferCacheKey MakeFramebufferCacheKey(const FramebufferResourceRequest& request) {
    return MakeFramebufferCacheKey(MakeFramebufferResourceDesc(request));
}

} // namespace vrento::vulkan
