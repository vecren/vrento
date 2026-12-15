module;
#include <rstd/macro.hpp>
module vrento:webgpu.mips;
import :webgpu.bindings;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

namespace vrento::webgpu
{
constexpr auto mip_shader = R"wgsl(
struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> Vertex {
    let uv = array<vec2f, 3>(vec2f(0,0), vec2f(2,0), vec2f(0,2))[i];
    return Vertex(vec4f(uv * vec2f(2,-2) + vec2f(-1,1), 0, 1), uv);
}
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var linearSampler: sampler;
@fragment fn fs_main(v: Vertex) -> @location(0) vec4f {
    return textureSampleLevel(image, linearSampler, v.uv, 0.0);
}
)wgsl"_str;

struct MipCommands {
    struct Level {
        GPUBindGroup            source;
        GPURenderPassDescriptor target;
    };
    Pipeline   pipeline;
    Vec<Level> levels;

    auto Record(GraphRecordContext& context) const -> Result<empty, JsError> {
        if (! context.transfer) return Err(PassBackend::schema(context.pass.id));
        for (const auto& level : levels) {
            auto encoder = rstd_try(context.transfer->begin_render_pass(level.target));
            rstd_try(encoder.set_pipeline(pipeline.handle()));
            rstd_try(encoder.set_bind_group(0_u32, Some(GPUBindGroup(level.source))));
            rstd_try(encoder.draw(3_u32));
            rstd_try(encoder.end());
        }
        return Ok(empty {});
    }
};

struct MipPass {
    Pipeline   pipeline;
    GPUSampler sampler;

    auto Prepare(const GraphPrepareContext& context) const -> PassResult {
        const auto& output = context.pass.outputs.writes[usize {}];
        const auto  spec   = rstd_try(context.texture_spec(output));
        MipCommands commands { pipeline };
        for (u32 layer {}; layer < spec.layers; ++layer) {
            for (u32 level = 1_u32; level < spec.mip_levels; ++level) {
                SampledTexture input { output, sampler };
                input.plane = Some(TexturePlane { level - 1_u32, layer });
                auto group  = rstd_try(context.group(pipeline, input));
                auto target = rstd_try(context.view(output, { level, layer }));
                GPURenderPassColorAttachment color;
                color.view(GPURenderPassColorAttachment::View(rstd::move(target)))
                    .clear_value(GPURenderPassColorAttachment::ClearValue(
                        GPUColorDict {}.r({}).g({}).b({}).a({})))
                    .load_op(GPULoadOp::Clear)
                    .store_op(GPUStoreOp::Store);
                Vec<Option<GPURenderPassColorAttachment>> attachments;
                attachments.push(Some(rstd::move(color)));
                GPURenderPassDescriptor descriptor;
                descriptor.color_attachments(rstd::move(attachments));
                commands.levels.push({ rstd::move(group), rstd::move(descriptor) });
            }
        }
        return Ok(PassHandle::make(rstd::move(commands)));
    }
};

struct MipFactory {
    using Pass = MipPass;
    Option<GPUSampler> sampler;
    Vec<Pipeline>      pipelines;

    auto Compile(const GenerateMips& desc, const PassExecutionInfo& info,
                 const PassCompileContext& context) -> PassResult {
        if (info.spec.kind != PassKind::Transfer || info.outputs.writes.len() != usize(1) ||
            info.spec.writes[usize {}].target.version() != desc.target.version())
            return Err(PassBackend::schema(info.id));
        const auto spec = rstd_try(context.graph.texture_spec(desc.target));
        // These filterable color formats do not require optional device features.
        using enum GPUTextureFormat;
        switch (linear_format(spec.format)) {
        case R8unorm:
        case Rg8unorm:
        case Rgba8unorm:
        case Bgra8unorm:
        case R16float:
        case Rg16float:
        case Rgba16float:
        case Rgb10a2unorm: break;
        default: return Err(error("Unsupported WebGPU mip generation format"_str));
        }
        if (! sampler) {
            GPUSamplerDescriptor sampling;
            sampling.min_filter(GPUFilterMode::Linear).mag_filter(GPUFilterMode::Linear);
            sampler = Some(rstd_try(context.session.device().create_sampler(sampling)));
        }
        for (const auto& pipeline : pipelines)
            if (pipeline.format() == spec.format)
                return Ok(PassHandle::make(Pass { pipeline, *sampler }));
        auto pipeline = rstd_try(Pipeline::create(context.session, { mip_shader, spec.format }));
        pipelines.push(Pipeline(pipeline));
        return Ok(PassHandle::make(Pass { rstd::move(pipeline), *sampler }));
    }
};
} // namespace vrento::webgpu
