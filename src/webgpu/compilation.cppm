module;
#include <rstd/macro.hpp>
export module vrento:webgpu.compilation;
export import :webgpu.graph;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using rstd::sync::Arc;
using wasmto::JsError;

export namespace vrento::webgpu
{
class GraphCompilation {
    friend class Renderer;
    using Registry = pass::FactoryRegistry<PassBackend>;
    struct Stage {
        RenderSignature       signature;
        Arc<dyn<PassFactory>> factory;
    };
    CompiledGraph          graph_;
    CompiledGraph::Program program_;
    Vec<Stage>             stages_;

    GraphCompilation(CompiledGraph graph, const DeviceSession& session,
                     Option<GPUTextureFormat> format)
        : graph_(rstd::move(graph)), program_ { session, rstd::move(format) } {}

    auto attachment(const pass::ContentRef& ref, TexturePlane plane) const
        -> Result<TextureSpec, JsError> {
        if (ref.version().resource == graph_.data_->inputs.surface)
            return Ok(TextureSpec { {}, {}, *program_.surface_format });
        return graph_.resource(ref.version().resource).texture->plane(plane);
    }
    auto surface_usage(const PassExecutionInfo& info) const -> u32 {
        const auto id = graph_.data_->inputs.surface;
        if (! id.valid()) return {};
        u32 usage {};
        for (const auto& color : info.spec.colors)
            if (color.target.version().resource == id ||
                (color.resolve && color.resolve->version().resource == id))
                usage |= GPUTextureUsage::RENDER_ATTACHMENT;
        for (const auto& input : info.spec.reads)
            if (input.version().resource == id)
                usage |= info.spec.kind == PassKind::Transfer ? GPUTextureUsage::COPY_SRC
                                                              : GPUTextureUsage::TEXTURE_BINDING;
        for (const auto& output : info.spec.writes)
            if (output.target.version().resource == id)
                usage |= info.spec.kind == PassKind::Transfer ? GPUTextureUsage::COPY_DST
                                                              : GPUTextureUsage::STORAGE_BINDING;
        return usage;
    }
    auto signature(const PassExecutionInfo& info) const -> Result<RenderSignature, JsError> {
        RenderSignature result;
        u32             width {}, height {}, samples {};
        auto check = [&](TextureSpec texture, bool resolve = false) -> Result<empty, JsError> {
            if (samples == u32 {}) samples = texture.samples;
            if ((resolve && samples == 1_u32) || texture.samples != (resolve ? 1_u32 : samples))
                return Err(error("Incompatible WebGPU attachment sample counts"_str));
            if (texture.width != u32 {}) {
                if (width != u32 {} && (texture.width != width || texture.height != height))
                    return Err(error("Incompatible WebGPU attachment extents"_str));
                width  = texture.width;
                height = texture.height;
            }
            return Ok(empty {});
        };
        if (info.spec.colors.len() > program_.session.max_color_attachments().as_cast<usize>())
            return Err(error("Too many WebGPU render targets"_str));
        for (const auto& color : info.spec.colors) {
            const auto spec = rstd_try(attachment(color.target, color.plane));
            rstd_try(check(spec));
            result.colors.push(GPUTextureFormat(spec.format));
            if (color.resolve) {
                const auto resolve = rstd_try(attachment(*color.resolve, color.resolve_plane));
                if (resolve.format != spec.format)
                    return Err(error("Incompatible WebGPU resolve format"_str));
                rstd_try(check(resolve, true));
            }
        }
        if (info.spec.depth) {
            const auto spec = rstd_try(attachment(info.spec.depth->target, info.spec.depth->plane));
            rstd_try(check(spec));
            result.depth = Some(GPUTextureFormat(spec.format));
        }
        if (samples != u32 {}) result.samples = samples;
        return Ok(rstd::move(result));
    }
    static auto begin(CompiledGraph graph, const DeviceSession& session,
                      const Option<Surface>& surface, const Registry& registry)
        -> Result<GraphCompilation, JsError> {
        Option<GPUTextureFormat> format;
        if (graph.data_->inputs.surface.valid()) {
            if (! surface) return Err(error("WebGPU graph requires a surface"_str));
            format = Some(surface->format());
        }
        GraphCompilation work(rstd::move(graph), session, rstd::move(format));
        for (const auto& entry : work.graph_.data_->inputs.passes) {
            const auto required = work.surface_usage(entry.info);
            if (required != u32 {} && (surface->usage() & required) != required)
                return Err(
                    operation_error(error("WebGPU surface does not support the declared usage"_str),
                                    entry.info.id,
                                    {}));
            work.program_.surface_usage |= required;
            auto factory = registry.lookup(entry.input.type());
            if (! factory) return Err(PassBackend::schema(entry.info.id));
            auto signature = rstd_try(work.signature(entry.info),
                                      Err(operation_error(rstd::move(_e), entry.info.id, {})));
            work.stages_.push({ rstd::move(signature), factory.unwrap() });
        }
        return Ok(rstd::move(work));
    }

public:
    auto advance() -> Result<Preparation<CompiledGraph>, JsError> {
        if (graph_.program_) return Ok(CompiledGraph(graph_));
        while (program_.passes.len() < stages_.len()) {
            const auto         i     = program_.passes.len();
            auto&              stage = stages_[i];
            const auto&        entry = graph_.data_->inputs.passes[i];
            PassCompileContext context { program_.session, stage.signature, graph_ };
            auto               result =
                rstd_try(Registry::compile(stage.factory, entry.input, entry.info, context),
                         Err(operation_error(rstd::move(_e), entry.info.id, {})));
            if (! result.ready()) return Ok(PendingPreparation {});
            program_.passes.push(
                { rstd::move(stage.signature), rstd::move(stage.factory), result.take_ready() });
        }
        graph_.program_ = Some(Arc<CompiledGraph::Program>::make(rstd::move(program_)));
        return Ok(CompiledGraph(graph_));
    }
};
} // namespace vrento::webgpu
