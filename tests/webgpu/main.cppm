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

auto check_invalid_reads(wg::Renderer& renderer) -> Result<empty, JsError> {
    constexpr auto   color = GPUTextureFormat::Rgba8unorm;
    wg::GraphBuilder missing(20);
    auto             array = rstd_try(
        missing.texture({ 2_u32,
                          1_u32,
                          color,
                          1_u32,
                          GPUTextureUsage::TEXTURE_BINDING | GPUTextureUsage::RENDER_ATTACHMENT,
                          2_u32,
                          2_u32 }),
        Err(wg::graph_error(_e)));
    auto base = rstd_try(missing.render(array, {}), Err(wg::graph_error(_e)));
    rstd_try(missing.generate_mips(base), Err(wg::graph_error(_e)));
    auto result = rstd::move(missing).compile();
    if (result.is_ok() || result.unwrap_err().kind != fg::ErrorKind::Undefined)
        return Err(wg::error("Missing array layer in mip chain was not detected"_str));

    wg::GraphBuilder discarded(21);
    auto image = rstd_try(discarded.color({ 1_u32, 1_u32, color }), Err(wg::graph_error(_e)));
    wg::PassSpec clear;
    clear.colors.push({ .target = image, .store = GPUStoreOp::Discard });
    auto output = rstd_try(discarded.render(rstd::move(clear), {}), Err(wg::graph_error(_e)));
    wg::RenderPass load;
    load.load = GPULoadOp::Load;
    rstd_try(discarded.render(output.colors[usize {}], rstd::move(load)), Err(wg::graph_error(_e)));
    if (rstd::move(discarded).compile().is_ok())
        return Err(wg::error("Discarded color was loaded"_str));

    wg::GraphBuilder unavailable(22);
    auto             canvas = rstd_try(unavailable.surface(), Err(wg::graph_error(_e)));
    auto             frame  = rstd_try(unavailable.render(canvas, {}), Err(wg::graph_error(_e)));
    auto target = rstd_try(unavailable.color({ 2_u32, 2_u32, color }), Err(wg::graph_error(_e)));
    wg::PassSpec sample;
    sample.colors.push({ target });
    sample.reads.push(rstd::move(frame));
    rstd_try(unavailable.render(rstd::move(sample), {}), Err(wg::graph_error(_e)));
    if (renderer.compile(rstd::move(unavailable)).is_ok())
        return Err(wg::error("Surface sampling accepted without TEXTURE_BINDING"_str));
    return Ok(empty {});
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
        const auto color = rstd_try(
            builder.color({ 2_u32,
                            2_u32,
                            present.format(),
                            1_u32,
                            GPUTextureUsage::RENDER_ATTACHMENT | GPUTextureUsage::COPY_SRC }));
        auto frame    = rstd_try(builder.render(color, draw(present, scene)));
        auto output   = rstd_try(builder.copy({ frame, canvas }));
        auto snapshot = rstd_try(
            builder.texture({ 2_u32, 2_u32, present.format(), 1_u32, GPUTextureUsage::COPY_DST }));
        rstd_try(builder.copy({ output, snapshot }));
        return rstd::move(builder).compile();
    }

    auto begin(GPUDevice device, GPUCanvasContext context) -> Result<empty, JsError> {
        constexpr auto format = GPUTextureFormat::Rgba8unorm;
        renderer_ = Some(rstd_try(wg::Renderer::create(rstd::move(device),
                                                       rstd::move(context),
                                                       format,
                                                       GPUCanvasAlphaMode::Opaque,
                                                       usize(1),
                                                       GPUTextureUsage::RENDER_ATTACHMENT |
                                                           GPUTextureUsage::COPY_DST |
                                                           GPUTextureUsage::COPY_SRC)));
        const auto& session = renderer_->session();
        rstd_try(check_invalid_reads(*renderer_));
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

namespace
{
constexpr auto raster = R"wgsl(
struct MRT {
    @location(0) red: vec4f,
    @location(1) blue: vec4f,
}
@vertex fn vs_main(@location(0) xy: vec2f, @location(1) z: f32) -> @builtin(position) vec4f {
    return vec4f(xy, z, 1);
}
@fragment fn fs_main() -> MRT {
    return MRT(vec4f(1,0,0,1), vec4f(0,0,1,1));
}
)wgsl"_str;

constexpr auto compute = R"wgsl(
@group(0) @binding(0) var first: texture_2d<f32>;
@group(0) @binding(1) var second: texture_2d<f32>;
@group(1) @binding(0) var<storage, read_write> colors: array<u32>;
@compute @workgroup_size(1) fn cs_main() {
    colors[0] = pack4x8unorm(textureLoad(first, vec2i(0), 0));
    colors[1] = pack4x8unorm(textureLoad(second, vec2i(0), 0));
}
)wgsl"_str;

constexpr auto format       = GPUTextureFormat::Rgba8unorm;
constexpr auto depth_format = GPUTextureFormat::Depth24plus_stencil8;

auto graphics_pipeline(const wg::DeviceSession& session) -> Result<wg::Pipeline, JsError> {
    wg::Program program { .shader = raster, .samples = 4_u32 };
    for (u32 i {}; i < 2_u32; ++i) {
        GPUColorTargetState target;
        target.format(format);
        program.targets.push(rstd::move(target));
        GPUVertexAttribute attribute;
        attribute.shader_location(i)
            .format(i == u32 {} ? GPUVertexFormat::Float32x2 : GPUVertexFormat::Float32)
            .offset({});
        Vec<GPUVertexAttribute> attributes;
        attributes.push(rstd::move(attribute));
        GPUVertexBufferLayout layout;
        layout.array_stride(i == u32 {} ? 8_u64 : 4_u64).attributes(rstd::move(attributes));
        program.streams.push(Some(rstd::move(layout)));
    }
    GPUDepthStencilState depth;
    depth.format(depth_format).depth_write_enabled(true).depth_compare(GPUCompareFunction::Less);
    program.depth_stencil = Some(rstd::move(depth));
    return wg::Pipeline::create(session, rstd::move(program));
}

auto dispatch_pipeline(const wg::DeviceSession& session) -> Result<wg::ComputePipeline, JsError> {
    Vec<Option<GPUBindGroupLayout>> groups;
    for (u32 group {}; group < 2_u32; ++group) {
        Vec<GPUBindGroupLayoutEntry> entries;
        for (u32 i {}; i < 2_u32 - group; ++i) {
            GPUBindGroupLayoutEntry entry;
            entry.binding(i).visibility(GPUShaderStage::COMPUTE);
            if (group == u32 {})
                entry.texture(GPUTextureBindingLayout {});
            else {
                GPUBufferBindingLayout storage;
                storage.type(GPUBufferBindingType::Storage).min_binding_size(8_u64);
                entry.buffer(rstd::move(storage));
            }
            entries.push(rstd::move(entry));
        }
        GPUBindGroupLayoutDescriptor desc;
        desc.entries(rstd::move(entries));
        groups.push(Some(rstd_try(session.device().create_bind_group_layout(desc))));
    }
    wg::ComputeProgram desc { compute };
    desc.layout = Some(rstd_try(wg::create_pipeline_layout(session, rstd::move(groups))));
    return wg::ComputePipeline::create(session, rstd::move(desc));
}

struct ProbeDesc {
    vrento::pass::ContentRef undeclared;
};
struct ProbeRecord {
    wg::BufferView target;
    auto           Record(wg::GraphRecordContext& context) const -> Result<empty, JsError> {
        if (! context.transfer || context.compute || context.render)
            return Err(wg::error("Wrong pass encoder"_str));
        return context.transfer->clear_buffer(target.buffer, target.offset, Some(u64(target.size)));
    }
};
struct Probe {
    struct FrameData {
        bool pending;
    };
    vrento::pass::ContentRef undeclared;
    auto Instantiate(const wg::GraphPrepareContext& context, rstd::sync::Arc<FrameData> frame) const
        -> wg::PassResult {
        if (frame->pending) return Ok(vrento::PendingPreparation {});
        if (context.buffer(undeclared).is_ok())
            return Err(wg::error("Undeclared resource escaped"_str));
        auto target = rstd_try(context.buffer(context.pass.outputs.writes[usize {}]));
        return Ok(wg::PassHandle::make(ProbeRecord { rstd::move(target) }));
    }
};
struct ProbeFactory {
    using Pass = Probe;
    bool pending { true };
    auto Compile(const ProbeDesc& desc, const wg::PassExecutionInfo&, const wg::PassCompileContext&)
        -> wg::PassResult {
        if (pending) {
            pending = false;
            return Ok(vrento::PendingPreparation {});
        }
        return Ok(wg::PassHandle::make(Probe { desc.undeclared }));
    }
};

struct Work {
    wg::GraphBuilder builder;
    fg::PassId       probe;
};
auto build_work(wg::Pipeline graphics, wg::ComputePipeline pipeline, wg::BufferView xy,
                wg::BufferView z, wg::BufferView indices, wg::BufferView readback)
    -> Result<Work, fg::Error> {
    wg::GraphBuilder graph(17);
    auto             positions   = rstd_try(graph.buffer(rstd::move(xy)));
    auto             depths      = rstd_try(graph.buffer(rstd::move(z)));
    auto             order       = rstd_try(graph.buffer(rstd::move(indices)));
    auto             destination = rstd_try(graph.buffer(rstd::move(readback)));
    auto             storage     = rstd_try(graph.buffer(wg::BufferSpec {
        8_u64, GPUBufferUsage::COPY_SRC | GPUBufferUsage::COPY_DST | GPUBufferUsage::STORAGE }));
    auto             clear       = rstd_try(graph.clear_buffer(storage));
    wg::PassSpec     transfer { .kind = wg::PassKind::Transfer };
    transfer.writes.push({ clear, true });
    auto probe = rstd_try(graph.add(rstd::move(transfer), ProbeDesc { order }, 7));

    wg::PassSpec targets;
    for (int i = 0; i < 2; ++i) {
        auto msaa = rstd_try(
            graph.color({ 1_u32, 1_u32, format, 4_u32, GPUTextureUsage::RENDER_ATTACHMENT }));
        auto resolved = rstd_try(graph.color({ 1_u32, 1_u32, format }));
        targets.colors.push({ .target  = msaa,
                              .store   = GPUStoreOp::Discard,
                              .resolve = Some(rstd::move(resolved)) });
    }
    auto depth = rstd_try(
        graph.texture({ 1_u32, 1_u32, depth_format, 4_u32, GPUTextureUsage::RENDER_ATTACHMENT }));
    targets.depth = Some(wg::DepthStencilAttachment { depth });

    wg::PassSpec invalid;
    invalid.colors.push({ targets.colors[usize {}].target });
    invalid.colors.push({ order });
    if (graph.render(rstd::move(invalid), {}).is_ok() || graph.clear_buffer(depth).is_ok())
        return Err(fg::Error { fg::ErrorKind::Schema });

    wg::Draw draw { rstd::move(graphics), 3_u32 };
    draw.streams.push({ positions, 0_u32 });
    draw.streams.push({ depths, 1_u32 });
    draw.indices           = Some(wg::IndexStream { order, GPUIndexFormat::Uint32 });
    draw.viewport          = Some(wg::Viewport { {}, {}, 1.0_f32, 1.0_f32 });
    draw.scissor           = Some(wg::Scissor { {}, {}, 1_u32, 1_u32 });
    draw.stencil_reference = Some(1_u32);
    draw.blend_constant    = Some(wg::BlendConstant {});
    wg::RenderPass commands;
    commands.draws.push(rstd::move(draw));
    auto rendered = rstd_try(graph.render(rstd::move(targets), rstd::move(commands)));

    wg::ComputePass dispatch { rstd::move(pipeline) };
    wg::BindGroup   images {};
    images.textures.push({ *rendered.resolves[usize(0)], 0_u32 });
    images.textures.push({ *rendered.resolves[usize(1)], 1_u32 });
    wg::BindGroup output { 1_u32 };
    output.outputs.push({ usize {}, 0_u32 });
    dispatch.groups.push(rstd::move(images));
    dispatch.groups.push(rstd::move(output));
    Vec<wg::StorageTarget> writes;
    writes.push({ probe.writes[usize {}], true });
    auto computed = rstd_try(graph.compute(rstd::move(dispatch), rstd::move(writes)));

    const wg::TextureSpec spec {
        2_u32, 1_u32, format, 1_u32, GPUTextureUsage::COPY_DST | GPUTextureUsage::COPY_SRC
    };
    auto first       = rstd_try(graph.texture(spec));
    auto array       = spec;
    array.mip_levels = 2_u32;
    array.layers     = 2_u32;
    array.usage |= GPUTextureUsage::TEXTURE_BINDING | GPUTextureUsage::RENDER_ATTACHMENT;
    auto second = rstd_try(graph.texture(array));
    auto tmp    = rstd_try(graph.buffer(
        wg::BufferSpec { 8_u64, GPUBufferUsage::COPY_SRC | GPUBufferUsage::COPY_DST }));
    auto a      = rstd_try(graph.copy({ computed.writes[usize {}], first }));
    auto b      = rstd_try(graph.copy({ a, second }));
    auto duplicate =
        rstd_try(graph.copy({ .source = b, .target = b, .target_plane = { 0_u32, 1_u32 } }));
    auto c = rstd_try(
        graph.copy({ .source = duplicate, .target = tmp, .source_plane = { 0_u32, 1_u32 } }));
    auto         empty  = rstd_try(graph.clear_buffer(destination));
    auto         pixels = rstd_try(graph.copy({ .source = c, .target = empty, .preserve = true }));
    wg::PassSpec other_layer;
    other_layer.colors.push(
        { .target = duplicate, .green = 1.0_f64, .alpha = 1.0_f64, .plane = { 0_u32, 1_u32 } });
    const auto green   = rstd_try(graph.render(rstd::move(other_layer), {}));
    const auto mips    = rstd_try(graph.generate_mips(green.colors[usize {}]));
    auto       average = rstd_try(graph.copy({ .source        = mips,
                                               .target        = pixels,
                                               .target_offset = 8_u64,
                                               .preserve      = true,
                                               .source_plane  = { 1_u32, 0_u32 } }));
    rstd_try(graph.copy({ .source        = mips,
                          .target        = average,
                          .target_offset = 12_u64,
                          .preserve      = true,
                          .source_plane  = { 1_u32, 1_u32 } }));
    return Ok(Work { rstd::move(graph), probe.id });
}
} // namespace

export namespace vrento_test
{
class [[wasmto::object]] BackendTest {
    Option<wg::Renderer> backend_;
    wg::StreamBuffer     xy_, depths_, indices_ { GPUBufferUsage::INDEX };
    Option<wg::Buffer>   readback_;
    wg::Submission       first_, second_;

    auto begin(GPUDevice device) -> Result<empty, JsError> {
        backend_              = Some(rstd_try(wg::Renderer::create(rstd::move(device), usize(2))));
        const auto& session   = backend_->session();
        readback_             = Some(rstd_try(wg::Buffer::create(
            session, { 16_u64, GPUBufferUsage::COPY_DST | GPUBufferUsage::MAP_READ })));
        const f32 positions[] = { -1.0_f32, -1.0_f32, 3.0_f32, -1.0_f32, -1.0_f32, 3.0_f32 };
        const f32 depths[]    = { 0.5_f32, 0.5_f32, 0.5_f32 };
        const u32 indices[]   = { 0_u32, 1_u32, 2_u32 };
        auto xy = rstd_try(xy_.upload(session, slice<f32>::from_raw_parts(positions, usize(6))));
        auto z  = rstd_try(depths_.upload(session, slice<f32>::from_raw_parts(depths, usize(3))));
        auto order =
            rstd_try(indices_.upload(session, slice<u32>::from_raw_parts(indices, usize(3))));
        auto graphics = rstd_try(graphics_pipeline(session));
        auto dispatch = rstd_try(dispatch_pipeline(session));
        auto work     = rstd_try(build_work(graphics, dispatch, xy, z, order, readback_->view()),
                                 Err(wg::graph_error(_e)));
        rstd_try(backend_->bind<ProbeDesc>(ProbeFactory {}));
        auto compilation = rstd_try(backend_->begin_compile(rstd::move(work.builder)));
        if (rstd_try(compilation.advance()).ready())
            return Err(wg::error("Pending pass compiled early"_str));
        auto compiled = rstd_try(compilation.advance());
        if (! compiled.ready()) return Err(wg::error("Pass did not resume"_str));
        auto graph = compiled.take_ready();
        if (graph.frame<Probe>(work.probe, 8, { false }).is_ok() || backend_->submit(graph).is_ok())
            return Err(wg::error("Missing frame data or stale revision accepted"_str));
        auto stalled = rstd_try(graph.frame<Probe>(work.probe, 7, { true }));
        if (rstd_try(backend_->try_submit(
                         graph, slice<wg::PassFrameBinding>::from_raw_parts(&stalled, usize(1))))
                .ready())
            return Err(wg::error("Pending frame submitted"_str));
        auto       ready  = rstd_try(graph.frame<Probe>(work.probe, 7, { false }));
        const auto inputs = slice<wg::PassFrameBinding>::from_raw_parts(&ready, usize(1));
        auto       other = rstd_try(build_work(graphics, dispatch, xy, z, order, readback_->view()),
                                    Err(wg::graph_error(_e)));
        auto       unrelated = rstd_try(backend_->compile(rstd::move(other.builder)));
        if (backend_->submit(unrelated, inputs).is_ok())
            return Err(wg::error("Foreign binding accepted"_str));
        first_  = rstd_try(backend_->submit(graph, inputs));
        second_ = rstd_try(backend_->submit(graph, inputs));
        if (backend_->ready() || backend_->submit(graph, inputs).is_ok() ||
            backend_->close(false).is_ok())
            return Err(wg::error("In-flight frame slot was reused"_str));
        return Ok(empty {});
    }

public:
    [[wasmto::method(factory)]]
    static auto start(wasmto::JsValue device) -> Result<wasmto::Owned<BackendTest>, JsError> {
        auto test = wasmto::Owned<BackendTest>::make();
        rstd_try(test.get().begin(GPUDevice(rstd::move(device))));
        return Ok(rstd::move(test));
    }
    [[wasmto::method]]
    auto completion() const -> wasmto::JsValue {
        return second_.completion().into_value();
    }
    [[wasmto::method]]
    auto map() -> Result<wasmto::JsValue, JsError> {
        rstd_try(backend_->complete(second_));
        if (! backend_->ready() || backend_->complete(second_).is_ok() ||
            backend_->close(false).is_ok())
            return Err(wg::error("Wrong submission retired"_str));
        rstd_try(backend_->complete(first_));
        return Ok(rstd_try(readback_->map_read()).into_value());
    }
    [[wasmto::method]]
    auto finish() && -> Result<bool, JsError> {
        byte actual[16] {};
        rstd_try(readback_->read_mapped(mut_ref<byte[]>::from_raw_parts(actual, usize(16))));
        const byte expected[] = { byte(255), byte(0),   byte(0),   byte(255), byte(0),   byte(0),
                                  byte(255), byte(255), byte(128), byte(0),   byte(128), byte(255),
                                  byte(0),   byte(255), byte(0),   byte(255) };
        for (int i = 0; i < 16; ++i) {
            if ((i == 8 || i == 10) && actual[i] == byte(127)) continue;
            if (actual[i] != expected[i])
                return Err(wg::error("Incorrect WebGPU layer readback"_str));
        }
        rstd_try(readback_->destroy());
        rstd_try(xy_.close());
        rstd_try(depths_.close());
        rstd_try(indices_.close());
        rstd_try(backend_->close(false));
        return Ok(! backend_->ready());
    }
};
} // namespace vrento_test
