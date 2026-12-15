module;
#include <rstd/macro.hpp>
export module vrento:webgpu.pipeline;
export import :webgpu.resources;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

export namespace vrento::webgpu
{
inline auto create_pipeline_layout(const DeviceSession&            session,
                                   Vec<Option<GPUBindGroupLayout>> groups)
    -> Result<GPUPipelineLayout, JsError> {
    if (groups.len() > session.max_bind_groups().as_cast<usize>())
        return Err(error("Too many WebGPU bind groups"_str));
    GPUPipelineLayoutDescriptor desc;
    desc.bind_group_layouts(rstd::move(groups));
    return session.device().create_pipeline_layout(desc);
}

inline auto create_shader(const DeviceSession& session, ref<str> wgsl)
    -> Result<GPUShaderModule, JsError> {
    GPUShaderModuleDescriptor source;
    source.code(wgsl);
    return session.device().create_shader_module(source);
}

inline auto pipeline_layout(const Option<GPUPipelineLayout>& layout)
    -> GPURenderPipelineDescriptor::Layout {
    using Layout = GPURenderPipelineDescriptor::Layout;
    return layout ? Layout(*layout) : Layout(GPUAutoLayoutMode::Auto);
}

struct Program {
    ref<str>                           shader;
    GPUTextureFormat                   format {};
    u32                                vec4_attributes {};
    GPUVertexStepMode                  step_mode { GPUVertexStepMode::Instance };
    bool                               source_over {};
    u32                                samples { 1 };
    Vec<GPUColorTargetState>           targets;
    Option<GPUDepthStencilState>       depth_stencil;
    Vec<Option<GPUVertexBufferLayout>> streams;
    Option<GPUPipelineLayout>          layout;
    Option<GPUPrimitiveState>          primitive;
    bool                               depth_only {};
    ref<str>                           vertex_entry { "vs_main"_str };
    ref<str>                           fragment_entry { "fs_main"_str };
    u32                                sample_mask { u32::MAX };
    bool                               alpha_to_coverage {};
};

class Pipeline {
    struct State {
        GPURenderPipeline        handle;
        Vec<GPUTextureFormat>    colors;
        Option<GPUTextureFormat> depth;
        u32                      samples;
        Option<GPUDevice>        device;
    };
    rstd::sync::Arc<State> state_;

    explicit Pipeline(State state): state_(rstd::sync::Arc<State>::make(rstd::move(state))) {}

    static auto source_over() -> GPUBlendComponent {
        GPUBlendComponent value;
        value.src_factor(GPUBlendFactor::One).dst_factor(GPUBlendFactor::One_minus_src_alpha);
        return value;
    }

    static auto vertex_state(const DeviceSession& session, const GPUShaderModule& shader,
                             Program& program) -> Result<GPUVertexState, JsError> {
        if (program.vec4_attributes != u32 {}) {
            if (! program.streams.is_empty() ||
                program.vec4_attributes > session.max_vertex_attributes())
                return Err(error("Invalid WebGPU vec4 vertex stream"_str));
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
            program.streams.push(Some(rstd::move(stream)));
        }
        if (program.streams.len() > session.max_vertex_buffers().as_cast<usize>())
            return Err(error("Too many WebGPU vertex streams"_str));
        usize attributes {};
        for (const auto& stream : program.streams) {
            if (! stream) continue;
            const auto& stride = stream->array_stride_value();
            if (! stride || *stride > session.max_vertex_buffer_array_stride().as_cast<u64>() ||
                *stride % 4_u64 != u64 {} || ! stream->attributes_value())
                return Err(error("Invalid WebGPU vertex layout"_str));
            attributes += stream->attributes_value()->len();
            if (attributes > session.max_vertex_attributes().as_cast<usize>())
                return Err(error("Too many WebGPU vertex attributes"_str));
        }
        GPUVertexState vertex;
        vertex.module(shader).entry_point(program.vertex_entry);
        if (! program.streams.is_empty()) vertex.buffers(rstd::move(program.streams));
        return Ok(rstd::move(vertex));
    }

    static auto color_states(const DeviceSession& session, Program& program)
        -> Result<Vec<GPUTextureFormat>, JsError> {
        Vec<GPUTextureFormat> colors;
        if (program.depth_only) {
            if (! program.depth_stencil || ! program.targets.is_empty() || program.source_over ||
                program.alpha_to_coverage)
                return Err(error("Invalid WebGPU depth-only pipeline"_str));
            return Ok(rstd::move(colors));
        }
        if (program.targets.is_empty()) {
            GPUColorTargetState target;
            target.format(program.format);
            if (program.source_over) {
                GPUBlendState blend;
                blend.color(source_over()).alpha(source_over());
                target.blend(rstd::move(blend));
            }
            program.targets.push(rstd::move(target));
        }
        if (program.targets.len() > session.max_color_attachments().as_cast<usize>())
            return Err(error("Too many WebGPU color attachments"_str));
        for (const auto& target : program.targets) {
            const auto& format = target.format_value();
            if (! format || has_depth(*format) || has_stencil(*format))
                return Err(error("Invalid WebGPU color format"_str));
            colors.push(GPUTextureFormat(*format));
        }
        return Ok(rstd::move(colors));
    }

public:
    Pipeline(GPURenderPipeline pipeline, GPUTextureFormat format)
        : Pipeline([&] {
              State state { rstd::move(pipeline), {}, {}, 1_u32, {} };
              state.colors.push(rstd::move(format));
              return state;
          }()) {}
    Pipeline(const Pipeline& other): state_(other.state_.clone()) {}
    Pipeline(Pipeline&&)                    = default;
    auto operator=(Pipeline&&) -> Pipeline& = default;
    auto operator=(const Pipeline& other) -> Pipeline& {
        state_ = other.state_.clone();
        return *this;
    }

    static auto create(const DeviceSession& session, Program program) -> Result<Pipeline, JsError> {
        if ((program.samples != 1_u32 && program.samples != 4_u32) ||
            (program.alpha_to_coverage && program.samples == 1_u32))
            return Err(error("Invalid WebGPU multisample state"_str));
        auto                        colors = rstd_try(color_states(session, program));
        Option<GPUTextureFormat>    depth;
        GPURenderPipelineDescriptor desc;
        if (program.depth_stencil) {
            depth = program.depth_stencil->format_value();
            if (! depth || (! has_depth(*depth) && ! has_stencil(*depth)))
                return Err(error("Invalid WebGPU depth/stencil format"_str));
            desc.depth_stencil(program.depth_stencil.take().unwrap());
        }
        auto shader = rstd_try(create_shader(session, program.shader));
        auto vertex = rstd_try(vertex_state(session, shader, program));
        desc.layout(pipeline_layout(program.layout)).vertex(rstd::move(vertex));
        if (program.primitive) desc.primitive(program.primitive.take().unwrap());
        GPUMultisampleState msaa;
        msaa.count(program.samples)
            .mask(program.sample_mask)
            .alpha_to_coverage_enabled(program.alpha_to_coverage);
        desc.multisample(rstd::move(msaa));
        if (! program.depth_only) {
            Vec<Option<GPUColorTargetState>> targets;
            for (auto& target : program.targets) targets.push(Some(rstd::move(target)));
            GPUFragmentState fragment;
            fragment.module(rstd::move(shader))
                .entry_point(program.fragment_entry)
                .targets(rstd::move(targets));
            desc.fragment(rstd::move(fragment));
        }
        auto pipeline = rstd_try(session.device().create_render_pipeline(desc));
        return Ok(Pipeline(State { rstd::move(pipeline),
                                   rstd::move(colors),
                                   depth,
                                   program.samples,
                                   Some(GPUDevice(session.device())) }));
    }
    auto handle() const -> const GPURenderPipeline& { return state_->handle; }
    auto format() const -> GPUTextureFormat {
        return state_->colors.is_empty() ? *state_->depth : state_->colors[usize {}];
    }
    auto formats() const -> slice<GPUTextureFormat> { return state_->colors.as_slice(); }
    auto depth_format() const -> Option<GPUTextureFormat> { return state_->depth; }
    auto samples() const -> u32 { return state_->samples; }
    auto compatible(slice<GPUTextureFormat> colors, const Option<GPUTextureFormat>& depth,
                    u32 samples) const -> bool {
        if (state_->samples != samples || state_->colors.len() != colors.len() ||
            state_->depth.is_some() != depth.is_some() || (depth && *depth != *state_->depth))
            return false;
        for (usize i {}; i < colors.len(); ++i)
            if (state_->colors[i] != colors[i]) return false;
        return true;
    }
    auto belongs_to(const DeviceSession& session) const -> bool {
        return ! state_->device || session.same(*state_->device);
    }
};

struct ComputeProgram {
    ref<str>                  shader;
    ref<str>                  entry { "cs_main"_str };
    Option<GPUPipelineLayout> layout;
};

class ComputePipeline {
    GPUComputePipeline pipeline_;
    GPUDevice          device_;

    ComputePipeline(GPUComputePipeline pipeline, GPUDevice device)
        : pipeline_(rstd::move(pipeline)), device_(rstd::move(device)) {}

public:
    static auto create(const DeviceSession& session, ComputeProgram program)
        -> Result<ComputePipeline, JsError> {
        auto                 shader = rstd_try(create_shader(session, program.shader));
        GPUProgrammableStage compute;
        compute.module(rstd::move(shader)).entry_point(program.entry);
        GPUComputePipelineDescriptor desc;
        desc.layout(pipeline_layout(program.layout)).compute(rstd::move(compute));
        auto pipeline = rstd_try(session.device().create_compute_pipeline(desc));
        return Ok(ComputePipeline(rstd::move(pipeline), session.device()));
    }

    auto handle() const -> const GPUComputePipeline& { return pipeline_; }
    auto belongs_to(const DeviceSession& session) const -> bool { return session.same(device_); }
};
} // namespace vrento::webgpu
