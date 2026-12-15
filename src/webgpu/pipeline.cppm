module;
#include <rstd/macro.hpp>
export module vrento:webgpu.pipeline;
export import :webgpu.device;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

export namespace vrento::webgpu
{
struct Program {
    ref<str>          shader;
    GPUTextureFormat  format;
    u32               vec4_attributes {};
    GPUVertexStepMode step_mode { GPUVertexStepMode::Instance };
    bool              source_over {};
};

class Pipeline {
    GPURenderPipeline pipeline_;
    GPUTextureFormat  format_;

    static auto source_over() -> GPUBlendComponent {
        GPUBlendComponent value;
        value.src_factor(GPUBlendFactor::One).dst_factor(GPUBlendFactor::One_minus_src_alpha);
        return value;
    }

public:
    Pipeline(GPURenderPipeline pipeline, GPUTextureFormat format)
        : pipeline_(rstd::move(pipeline)), format_(format) {}

    static auto create(const DeviceSession& session, Program program) -> Result<Pipeline, JsError> {
        GPUShaderModuleDescriptor source;
        source.code(program.shader);
        auto           shader = rstd_try(session.device().create_shader_module(source));
        GPUVertexState vertex;
        vertex.module(shader).entry_point("vs_main"_str);
        if (program.vec4_attributes != u32 {}) {
            Vec<GPUVertexAttribute> attributes;
            for (u32 i {}; i < program.vec4_attributes; ++i) {
                GPUVertexAttribute field;
                field.shader_location(i)
                    .offset(i.as_cast<u64>() * 16_u64)
                    .format(GPUVertexFormat::Float32x4);
                attributes.push(rstd::move(field));
            }
            GPUVertexBufferLayout stream;
            stream.array_stride(program.vec4_attributes.as_cast<u64>() * 16_u64)
                .step_mode(program.step_mode)
                .attributes(rstd::move(attributes));
            Vec<Option<GPUVertexBufferLayout>> streams;
            streams.push(Some(rstd::move(stream)));
            vertex.buffers(rstd::move(streams));
        }
        GPUColorTargetState target;
        target.format(program.format);
        if (program.source_over) {
            GPUBlendState blend;
            blend.color(source_over()).alpha(source_over());
            target.blend(rstd::move(blend));
        }
        Vec<Option<GPUColorTargetState>> targets;
        targets.push(Some(rstd::move(target)));
        GPUFragmentState fragment;
        fragment.module(rstd::move(shader)).entry_point("fs_main"_str).targets(rstd::move(targets));
        GPURenderPipelineDescriptor desc;
        desc.layout(GPURenderPipelineDescriptor::Layout(GPUAutoLayoutMode::Auto))
            .vertex(rstd::move(vertex))
            .fragment(rstd::move(fragment));
        auto pipeline = rstd_try(session.device().create_render_pipeline(desc));
        return Ok(Pipeline(rstd::move(pipeline), program.format));
    }
    auto handle() const -> const GPURenderPipeline& { return pipeline_; }
    auto format() const -> GPUTextureFormat { return format_; }
};
} // namespace vrento::webgpu
