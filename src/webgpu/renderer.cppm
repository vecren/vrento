module;
#include <rstd/macro.hpp>
export module vrento:webgpu.renderer;
export import :webgpu.compilation;
export import :webgpu.bindings;
import :webgpu.scope;
import :webgpu.commands;
import :webgpu.mips;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using rstd::sync::Arc;
using wasmto::JsError;
using wasmto::JsValue;

export namespace vrento::webgpu
{
class Submission {
    friend class Renderer;
    JsValue completion_;
    explicit Submission(wasmto::Promise<empty> completion): completion_(completion.into_value()) {}

public:
    Submission() = default;
    auto completion() const -> wasmto::Promise<empty> {
        return wasmto::Promise<empty>(completion_);
    }
    auto same(const Submission& other) const -> bool {
        return completion_.same_value(other.completion_);
    }
};

class Renderer {
    struct Frame {
        CompiledGraph     graph;
        FrameBindings     bindings;
        Vec<PreparedPass> passes;
    };
    struct Pending {
        Submission submission;
        Frame      frame;
    };
    struct Flight {
        TexturePool     textures;
        BufferPool      buffers;
        Option<Pending> pending;
    };
    DeviceSession                      session_;
    Option<Surface>                    surface_;
    pass::FactoryRegistry<PassBackend> registry_;
    Vec<Flight>                        flights_;
    bool                               closed_ {};

    Renderer(DeviceSession session, Option<Surface> surface)
        : session_(rstd::move(session)), surface_(rstd::move(surface)) {}

    static auto open(DeviceSession session, Option<Surface> surface, usize capacity)
        -> Result<Renderer, JsError> {
        Renderer renderer(rstd::move(session), rstd::move(surface));
        rstd_try(bind_commands(renderer.registry_));
        rstd_try(renderer.bind<GenerateMips>(MipFactory {}));
        for (usize i {}; i < capacity; ++i) renderer.flights_.push({});
        return Ok(rstd::move(renderer));
    }
    auto link(CompiledGraph graph) const -> Result<CompiledGraph, JsError> {
        if (graph.linked()) {
            const auto& program = **graph.program_;
            if (! program.session.same(session_) ||
                (program.surface_format &&
                 (! surface_ || *program.surface_format != surface_->format() ||
                  (surface_->usage() & program.surface_usage) != program.surface_usage)))
                return Err(error("Incompatible WebGPU device or surface"_str));
            return Ok(rstd::move(graph));
        }
        auto work =
            rstd_try(GraphCompilation::begin(rstd::move(graph), session_, surface_, registry_));
        auto result = rstd_try(work.advance());
        if (! result.ready())
            return Err(error("WebGPU compilation pending, use begin_compile"_str));
        return Ok(result.take_ready());
    }

    auto prepare(Flight& flight, CompiledGraph graph, slice<PassFrameBinding> inputs,
                 slice<FrameBuffer> buffers, slice<FrameImage> images)
        -> Result<Preparation<Frame>, JsError> {
        Frame                        frame { rstd::move(graph) };
        const auto&                  program = **frame.graph.program_;
        const auto&                  data    = *frame.graph.data_;
        Vec<const PassFrameBinding*> overrides;
        overrides.resize(program.passes.len(), nullptr);
        for (const auto& input : inputs) {
            const auto i = input.slot();
            if (i >= program.passes.len() || overrides[i])
                return Err(PassBackend::schema(input.id()));
            const auto& info = data.inputs.passes[i].info;
            if (! input.matches(
                    program.identity, i, info.id, info.revision, program.passes[i].native))
                return Err(PassBackend::schema(input.id()));
            overrides[i] = rstd::addressof(input);
        }
        rstd_try(frame.bindings.prepare(
            session_, surface_, flight.textures, flight.buffers, frame.graph, buffers, images));
        for (auto index : data.graph.inspect().order) {
            const auto  i     = usize(index);
            const auto& info  = data.inputs.passes[i].info;
            const auto& entry = program.passes[i];
            rstd_try(frame.bindings.validate(data.graph, info),
                     Err(operation_error(rstd::move(_e), info.id, {})));
            Option<GraphicsScope> scope;
            if (info.spec.kind == PassKind::Graphics) {
                scope = Some(GraphicsScope {});
                rstd_try(scope->prepare(data.graph, frame.bindings, info));
            }
            GraphPrepareContext context(session_,
                                        info,
                                        entry.signature,
                                        scope ? scope->width : u32 {},
                                        scope ? scope->height : u32 {},
                                        data.graph,
                                        frame.bindings);
            const auto&         selected = overrides[i] ? overrides[i]->selected() : entry.native;
            auto result = rstd_try(selected->Prepare(context),
                                   Err(operation_error(rstd::move(_e), info.id, {})));
            // A canvas texture expires across browser turns. Retry with fresh frame bindings.
            if (! result.ready()) return Ok(PendingPreparation {});
            frame.passes.push({ info, selected.clone(), result.take_ready(), rstd::move(scope) });
        }
        return Ok(rstd::move(frame));
    }

    auto enqueue(Flight& flight, Frame frame) -> Result<Submission, JsError> {
        auto encoder = rstd_try(session_.device().create_command_encoder());
        for (const auto& pass : frame.passes) {
            const auto& output = pass.info.outputs;
            const auto  target = ! output.colors.is_empty()   ? output.colors[usize {}].version()
                                 : output.depth               ? output.depth->version()
                                 : ! output.writes.is_empty() ? output.writes[usize {}].version()
                                                              : fg::ResourceVersion {};
            rstd_try(pass.record(encoder),
                     Err(operation_error(rstd::move(_e), pass.info.id, target)));
        }
        const GPUCommandBuffer commands[] = { rstd_try(encoder.finish()) };
        rstd_try(
            session_.queue().submit(slice<GPUCommandBuffer>::from_raw_parts(commands, usize(1))));
        // The queue has already accepted the work. Retain it even if observing it fails.
        auto       done = session_.queue().on_submitted_work_done();
        Submission ticket(done.is_ok()
                              ? rstd::move(done).unwrap()
                              : wasmto::Promise<empty>::rejected(rstd::move(done).unwrap_err()));
        flight.pending = Some(Pending { ticket, rstd::move(frame) });
        return Ok(Submission(ticket));
    }

public:
    Renderer(const Renderer&)               = delete;
    Renderer(Renderer&&)                    = default;
    auto operator=(Renderer&&) -> Renderer& = default;

    static auto create(GPUDevice device, GPUCanvasContext context, GPUTextureFormat format,
                       GPUCanvasAlphaMode alpha         = GPUCanvasAlphaMode::Opaque,
                       usize              capacity      = usize(1),
                       u32                surface_usage = GPUTextureUsage::RENDER_ATTACHMENT)
        -> Result<Renderer, JsError> {
        if (capacity == usize {}) return Err(error("WebGPU needs a frame slot"_str));
        auto session = rstd_try(DeviceSession::open(rstd::move(device)));
        auto surface = rstd_try(
            Surface::configure(session, rstd::move(context), format, alpha, surface_usage));
        return open(rstd::move(session), Some(rstd::move(surface)), capacity);
    }
    static auto create(GPUDevice device, usize capacity = usize(1)) -> Result<Renderer, JsError> {
        if (capacity == usize {}) return Err(error("WebGPU needs a frame slot"_str));
        return open(rstd_try(DeviceSession::open(rstd::move(device))), None(), capacity);
    }
    auto session() const -> const DeviceSession& { return session_; }
    auto ready() const -> bool {
        if (! closed_)
            for (const auto& flight : flights_)
                if (! flight.pending) return true;
        return false;
    }
    auto bind(Arc<dyn<PassFactory>> factory) -> Result<empty, JsError> {
        if (closed_) return Err(error("WebGPU renderer is closed"_str));
        return registry_.bind(rstd::move(factory));
    }
    template<class Desc, class Factory>
    auto bind(Factory factory) -> Result<empty, JsError> {
        return bind(
            Arc<dyn<PassFactory>>::make(TypedPassFactory<Desc, Factory> { rstd::move(factory) }));
    }
    auto begin_compile(GraphBuilder builder) const -> Result<GraphCompilation, JsError> {
        if (closed_) return Err(error("WebGPU renderer is closed"_str));
        auto graph = rstd_try(rstd::move(builder).compile(), Err(graph_error(_e)));
        return GraphCompilation::begin(rstd::move(graph), session_, surface_, registry_);
    }
    auto compile(GraphBuilder builder) const -> Result<CompiledGraph, JsError> {
        if (closed_) return Err(error("WebGPU renderer is closed"_str));
        return link(rstd_try(rstd::move(builder).compile(), Err(graph_error(_e))));
    }
    auto try_submit(const CompiledGraph& graph, slice<PassFrameBinding> inputs = {},
                    slice<FrameBuffer> buffers = {}, slice<FrameImage> images = {})
        -> Result<Preparation<Submission>, JsError> {
        if (ready())
            for (auto& flight : flights_) {
                if (flight.pending) continue;
                auto prepared =
                    rstd_try(prepare(flight, rstd_try(link(graph)), inputs, buffers, images));
                if (! prepared.ready()) return Ok(PendingPreparation {});
                return Ok(rstd_try(enqueue(flight, prepared.take_ready())));
            }
        return Err(error("WebGPU renderer is closed or busy"_str));
    }
    auto submit(const CompiledGraph& graph, slice<PassFrameBinding> inputs = {},
                slice<FrameBuffer> buffers = {}, slice<FrameImage> images = {})
        -> Result<Submission, JsError> {
        auto result = rstd_try(try_submit(graph, inputs, buffers, images));
        if (! result.ready()) return Err(error("WebGPU frame pending, use try_submit"_str));
        return Ok(result.take_ready());
    }
    // The host acknowledges the exact submission after GPUQueue.onSubmittedWorkDone resolves.
    auto complete(const Submission& ticket) -> Result<empty, JsError> {
        for (auto& flight : flights_)
            if (flight.pending && flight.pending->submission.same(ticket)) {
                flight.pending = None();
                return Ok(empty {});
            }
        return Err(error("Stale WebGPU submission"_str));
    }
    auto close(bool lost) -> Result<empty, JsError> {
        if (closed_) return Ok(empty {});
        if (! lost) {
            for (const auto& flight : flights_)
                if (flight.pending) return Err(error("WebGPU submission is still pending"_str));
            for (auto& flight : flights_) {
                rstd_try(flight.textures.trim(usize {}));
                rstd_try(flight.buffers.trim(usize {}));
            }
        }
        flights_.clear();
        registry_ = {};
        closed_   = true;
        if (surface_) return surface_.take().unwrap().close();
        return Ok(empty {});
    }
};
} // namespace vrento::webgpu
