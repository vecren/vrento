module;
#include <rstd/macro.hpp>
export module vrento:webgpu.renderer;
export import :webgpu.graph;
import :webgpu.bindings;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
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
    struct Pending {
        Submission    submission;
        CompiledGraph graph;
        FrameBindings bindings;
    };
    DeviceSession   session_;
    Surface         surface_;
    TexturePool     pool_;
    Option<Pending> pending_;
    bool            closed_ {};

    Renderer(DeviceSession session, Surface surface)
        : session_(rstd::move(session)), surface_(rstd::move(surface)) {}

    auto record(const GPUCommandEncoder& encoder, const CompiledGraph& graph,
                FrameBindings& bindings, const CompiledGraph::Pass& pass)
        -> Result<empty, JsError> {
        const auto& commands = pass.commands;
        const auto& target   = *graph.graph_.find_resource(pass.target.resource);
        const auto  format =
            target.imported ? surface_.format() : graph.inputs_.specs[usize(target.spec)].format;
        const auto                   slot = graph.graph_.allocation_slot(pass.target);
        GPURenderPassColorAttachment attachment;
        attachment.view(GPURenderPassColorAttachment::View(bindings.view(slot)))
            .load_op(commands.load)
            .store_op(GPUStoreOp::Store);
        if (commands.load == GPULoadOp::Clear) {
            GPUColorDict clear;
            clear.r(commands.red).g(commands.green).b(commands.blue).a(commands.alpha);
            attachment.clear_value(GPURenderPassColorAttachment::ClearValue(rstd::move(clear)));
        }
        Vec<Option<GPURenderPassColorAttachment>> attachments;
        attachments.push(Some(rstd::move(attachment)));
        GPURenderPassDescriptor desc;
        desc.color_attachments(rstd::move(attachments));
        auto render = rstd_try(encoder.begin_render_pass(desc));
        for (const auto& draw : commands.draws) {
            if (draw.pipeline.format() != format)
                return Err(error("WebGPU pipeline and attachment formats differ"_str));
            rstd_try(bindings.record(session_, graph, render, slot, draw));
        }
        return render.end();
    }

public:
    Renderer(const Renderer&)               = delete;
    Renderer(Renderer&&)                    = default;
    auto operator=(Renderer&&) -> Renderer& = default;

    static auto create(GPUDevice device, GPUCanvasContext context, GPUTextureFormat format,
                       GPUCanvasAlphaMode alpha = GPUCanvasAlphaMode::Opaque)
        -> Result<Renderer, JsError> {
        auto session = rstd_try(DeviceSession::open(rstd::move(device)));
        auto surface = rstd_try(Surface::configure(session, rstd::move(context), format, alpha));
        return Ok(Renderer(rstd::move(session), rstd::move(surface)));
    }
    auto session() const -> const DeviceSession& { return session_; }
    auto ready() const -> bool { return ! closed_ && ! pending_; }

    auto submit(CompiledGraph graph) -> Result<Submission, JsError> {
        if (! ready()) return Err(error("WebGPU renderer is closed or busy"_str));
        FrameBindings bindings;
        rstd_try(bindings.prepare(session_, surface_, pool_, graph));
        auto encoder = rstd_try(session_.device().create_command_encoder());
        for (auto index : graph.graph_.inspect().order) {
            const auto& pass = graph.inputs_.passes[usize(index)];
            rstd_try(record(encoder, graph, bindings, pass),
                     Err(operation_error(
                         rstd::move(_e), graph.graph_.passes()[usize(index)].id, pass.target)));
        }
        const GPUCommandBuffer commands[] = { rstd_try(encoder.finish()) };
        rstd_try(
            session_.queue().submit(slice<GPUCommandBuffer>::from_raw_parts(commands, usize(1))));
        // The queue has already accepted the work. Retain it even if observing it fails.
        auto       done = session_.queue().on_submitted_work_done();
        Submission ticket(done.is_ok()
                              ? rstd::move(done).unwrap()
                              : wasmto::Promise<empty>::rejected(rstd::move(done).unwrap_err()));
        pending_ = Some(Pending { ticket, rstd::move(graph), rstd::move(bindings) });
        return Ok(Submission(ticket));
    }

    // The host acknowledges the exact submission after GPUQueue.onSubmittedWorkDone resolves.
    auto complete(const Submission& ticket) -> Result<empty, JsError> {
        if (! pending_ || ! pending_->submission.same(ticket))
            return Err(error("Stale WebGPU submission"_str));
        pending_ = None();
        return Ok(empty {});
    }
    auto close(bool lost) -> Result<empty, JsError> {
        if (closed_) return Ok(empty {});
        if (pending_ && ! lost) return Err(error("WebGPU submission is still pending"_str));
        if (! lost)
            rstd_try(pool_.trim(usize {}));
        else
            pool_ = TexturePool {};
        pending_ = None();
        closed_  = true;
        return surface_.close();
    }
};
} // namespace vrento::webgpu
