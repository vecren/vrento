module;
#include <rstd/macro.hpp>
module vrento:webgpu.scope;
import :webgpu.bindings;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

namespace vrento::webgpu
{
struct GraphicsScope {
    u32                     width {}, height {};
    GPURenderPassDescriptor descriptor;

    auto prepare(const fg::FrameGraph& graph, const FrameBindings& bindings,
                 const PassExecutionInfo& info) -> Result<empty, JsError> {
        auto view = [&](const pass::ContentRef& output,
                        TexturePlane            plane) -> Result<GPUTextureView, JsError> {
            const auto& source = bindings.at(graph, output);
            const auto  spec   = rstd_try(source.spec->plane(plane));
            if (width != u32 {} && (spec.width != width || spec.height != height))
                return Err(operation_error(
                    error("WebGPU surface and attachments have different extents"_str),
                    info.id,
                    output.version()));
            width  = spec.width;
            height = spec.height;
            if (source.spec->mip_levels != 1_u32 || source.spec->layers != 1_u32)
                return plane_view(*source.texture, plane);
            return Ok(GPUTextureView(*source.view));
        };
        Vec<Option<GPURenderPassColorAttachment>> attachments;
        for (usize i {}; i < info.spec.colors.len(); ++i) {
            const auto&                  color = info.spec.colors[i];
            GPURenderPassColorAttachment attachment;
            auto target = rstd_try(view(info.outputs.colors[i], color.plane));
            attachment.view(GPURenderPassColorAttachment::View(rstd::move(target)))
                .load_op(color.load)
                .store_op(color.store);
            if (color.load == GPULoadOp::Clear) {
                GPUColorDict clear;
                clear.r(color.red).g(color.green).b(color.blue).a(color.alpha);
                attachment.clear_value(GPURenderPassColorAttachment::ClearValue(rstd::move(clear)));
            }
            if (info.outputs.resolves[i]) {
                auto resolve = rstd_try(view(*info.outputs.resolves[i], color.resolve_plane));
                attachment.resolve_target(
                    GPURenderPassColorAttachment::ResolveTarget(rstd::move(resolve)));
            }
            attachments.push(Some(rstd::move(attachment)));
        }
        descriptor.color_attachments(rstd::move(attachments));
        if (info.spec.depth) {
            const auto& depth  = *info.spec.depth;
            auto        target = rstd_try(view(*info.outputs.depth, depth.plane));
            const auto  format = bindings.at(graph, *info.outputs.depth).spec->format;
            GPURenderPassDepthStencilAttachment attachment;
            attachment.view(GPURenderPassDepthStencilAttachment::View(rstd::move(target)));
            if (has_depth(format)) {
                attachment.depth_load_op(depth.depth_load).depth_store_op(depth.depth_store);
                if (depth.depth_load == GPULoadOp::Clear)
                    attachment.depth_clear_value(depth.clear_depth);
            }
            if (has_stencil(format)) {
                attachment.stencil_load_op(depth.stencil_load)
                    .stencil_store_op(depth.stencil_store);
                if (depth.stencil_load == GPULoadOp::Clear)
                    attachment.stencil_clear_value(depth.clear_stencil);
            }
            descriptor.depth_stencil_attachment(rstd::move(attachment));
        }
        return Ok(empty {});
    }
};

struct PreparedPass {
    const PassExecutionInfo& info;
    PassHandle               selected, commands;
    Option<GraphicsScope>    scope;

    auto record(const GPUCommandEncoder& encoder) const -> Result<empty, JsError> {
        GraphRecordContext context { info };
        if (scope) {
            auto render    = rstd_try(encoder.begin_render_pass(scope->descriptor));
            context.render = &render;
            auto result    = commands->Record(context);
            auto end       = render.end();
            if (result.is_err()) return result;
            return end;
        }
        if (info.spec.kind == PassKind::Compute) {
            auto compute    = rstd_try(encoder.begin_compute_pass(GPUComputePassDescriptor {}));
            context.compute = &compute;
            auto result     = commands->Record(context);
            auto end        = compute.end();
            if (result.is_err()) return result;
            return end;
        }
        context.transfer = &encoder;
        return commands->Record(context);
    }
};
} // namespace vrento::webgpu
