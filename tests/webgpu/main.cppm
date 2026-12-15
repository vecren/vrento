module;
#include <rstd/macro.hpp>
export module vrento.tests.webgpu;
import rstd;
import vrento;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;
namespace wg = vrento::webgpu;
namespace fg = vrento::fg;

namespace
{
constexpr auto shader = R"wgsl(
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var nearest: sampler;
@group(0) @binding(2) var<uniform> tint: vec4f;
@vertex fn vs_main(@builtin(vertex_index) id: u32) -> @builtin(position) vec4f {
    return vec4f(array<vec2f, 3>(vec2f(-1,1), vec2f(3,1), vec2f(-1,-3))[id], 0, 1);
}
@fragment fn fs_main(@builtin(position) position: vec4f) -> @location(0) vec4f {
    return textureSample(image, nearest, position.xy / 2) * tint;
}
)wgsl"_str;

auto check_storage(const wg::Pipeline& paint, const GPUSampler& sampler, wg::BufferView tint)
    -> Result<bool, fg::Error> {
    wg::GraphBuilder      builder(2);
    const wg::TextureSpec spec { 2_u32, 2_u32, paint.format() };
    const auto            uniform = rstd_try(builder.buffer(rstd::move(tint)));
    const auto            first   = rstd_try(builder.color(spec));
    const auto            second  = rstd_try(builder.color(spec));
    const auto            a       = rstd_try(builder.render(first, {}));
    wg::RenderPass        load;
    load.load    = GPULoadOp::Load;
    const auto b = rstd_try(builder.render(a, rstd::move(load)));
    const auto c = rstd_try(builder.render(second, {}));
    const auto d = rstd_try(builder.render(c, {}));
    wg::Draw   sample { paint, 3_u32 };
    sample.samples.push({ c, sampler });
    sample.buffers.push({ uniform, 2_u32 });
    wg::RenderPass blend;
    blend.load = GPULoadOp::Load;
    blend.draws.push(rstd::move(sample));
    const auto  e       = rstd_try(builder.render(d, rstd::move(blend)));
    auto        program = rstd_try(rstd::move(builder).compile());
    const auto& graph   = program.frame_graph();
    const auto  slot    = graph.allocation_slot(a.version());
    return Ok(slot != fg::invalid_index && slot == graph.allocation_slot(b.version()) &&
              slot == graph.allocation_slot(c.version()) &&
              slot != graph.allocation_slot(d.version()) &&
              graph.allocation_slot(d.version()) == graph.allocation_slot(e.version()));
}
} // namespace

export namespace vrento_test
{
class [[wasmto::object]] GraphTest {
    Option<wg::Renderer> renderer_;
    wg::StreamBuffer     buffer_ { GPUBufferUsage::UNIFORM };
    Option<wg::Texture>  image_;
    wg::Submission       ticket_ {};

    auto compile(wg::BufferView tint, const GPUSampler& sampler, const wg::Pipeline& paint,
                 const wg::Pipeline& present) -> Result<wg::CompiledGraph, fg::Error> {
        wg::GraphBuilder builder(1);
        const auto       source  = rstd_try(builder.image(image_->view()));
        const auto       uniform = rstd_try(builder.buffer(rstd::move(tint)));
        const auto       layer   = rstd_try(builder.color({ 2_u32, 2_u32, paint.format() }));
        const auto       canvas  = rstd_try(builder.surface());
        auto draw = [&](const wg::Pipeline& pipeline, const vrento::pass::ContentRef& input) {
            wg::Draw quad { pipeline, 3_u32 };
            quad.samples.push({ input, sampler });
            quad.buffers.push({ uniform, 2_u32 });
            wg::RenderPass pass;
            pass.draws.push(rstd::move(quad));
            pass.blue = pass.alpha = 1.0_f64;
            return pass;
        };
        const auto scene = rstd_try(builder.render(layer, draw(paint, source)));
        rstd_try(builder.render(canvas, draw(present, scene)));
        return rstd::move(builder).compile();
    }

    auto begin(GPUDevice device, GPUCanvasContext context) -> Result<empty, JsError> {
        constexpr auto format = GPUTextureFormat::Rgba8unorm;
        renderer_ =
            Some(rstd_try(wg::Renderer::create(rstd::move(device), rstd::move(context), format)));
        const auto& session = renderer_->session();
        image_              = Some(rstd_try(
            wg::Texture::create(session,
                                { 2_u32, 2_u32, format },
                                GPUTextureUsage::COPY_DST | GPUTextureUsage::TEXTURE_BINDING)));
        const byte pixels[] = { byte(128), byte(0),   byte(0), byte(128), byte(0),   byte(255),
                                byte(0),   byte(255), byte(0), byte(0),   byte(255), byte(255),
                                byte(255), byte(255), byte(0), byte(255) };
        rstd_try(image_->upload(session, slice<byte>::from_raw_parts(pixels, usize(16)), 8_u32));
        const f32 tint[] = { 1.0_f32, 1.0_f32, 1.0_f32, 1.0_f32 };
        auto      uniform =
            rstd_try(buffer_.upload(session, slice<f32>::from_raw_parts(tint, usize(4))));
        const auto sampler = rstd_try(session.device().create_sampler());
        const auto paint   = rstd_try(wg::Pipeline::create(
            session,
            { .shader = shader, .format = GPUTextureFormat::Rgba16float, .source_over = true }));
        const auto present = rstd_try(wg::Pipeline::create(session, { shader, format }));
        if (! rstd_try(check_storage(paint, sampler, uniform), Err(wg::graph_error(_e))))
            return Err(wg::error("Graph slots did not respect attachment lifetimes"_str));
        auto graph = rstd_try(compile(rstd::move(uniform), sampler, paint, present),
                              Err(wg::graph_error(_e)));
        ticket_    = rstd_try(renderer_->submit(rstd::move(graph)));
        if (renderer_->ready() || renderer_->complete({}).is_ok() ||
            renderer_->close(false).is_ok() || renderer_->ready())
            return Err(wg::error("Stale completion retired live resources"_str));
        return Ok(empty {});
    }

public:
    [[wasmto::method(factory)]]
    static auto start(wasmto::JsValue device, wasmto::JsValue context)
        -> Result<wasmto::Owned<GraphTest>, JsError> {
        auto test = wasmto::Owned<GraphTest>::make();
        rstd_try(
            test.get().begin(GPUDevice(rstd::move(device)), GPUCanvasContext(rstd::move(context))));
        return Ok(rstd::move(test));
    }
    [[wasmto::method]]
    auto completion() const -> wasmto::JsValue {
        return ticket_.completion().into_value();
    }
    [[wasmto::method]]
    auto finish() && -> Result<bool, JsError> {
        rstd_try(renderer_->complete(ticket_));
        if (! renderer_->ready() || renderer_->complete(ticket_).is_ok())
            return Err(wg::error("Duplicate completion accepted"_str));
        rstd_try(buffer_.close());
        rstd_try(image_->destroy());
        rstd_try(renderer_->close(false));
        return Ok(! renderer_->ready());
    }
};
} // namespace vrento_test
