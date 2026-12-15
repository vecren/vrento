module;
#include <rstd/macro.hpp>
export module vrento:webgpu.graph;
export import :webgpu.pipeline;
export import :webgpu.resources;
import :pass.graph_builder;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace wasmto::web;

export namespace vrento::webgpu
{
struct SampledTexture {
    pass::ContentRef source;
    GPUSampler       sampler;
    u32              texture_binding {};
    u32              sampler_binding { 1 };
};

struct BufferBinding {
    pass::ContentRef source;
    u32              binding;
};

struct Draw {
    Pipeline                 pipeline;
    u32                      vertices;
    u32                      instances { 1 };
    Option<pass::ContentRef> stream;
    Vec<SampledTexture>      samples;
    Vec<BufferBinding>       buffers;
};

struct RenderPass {
    Vec<Draw> draws;
    GPULoadOp load { GPULoadOp::Clear };
    f64       red {}, green {}, blue {}, alpha {};
};

class CompiledGraph {
    friend class GraphBuilder;
    friend class Renderer;
    friend class FrameBindings;

    struct Pass {
        fg::ResourceVersion target;
        RenderPass          commands;
    };
    struct Inputs {
        fg::ResourceId      surface;
        Vec<TextureSpec>    specs;
        Vec<GPUTextureView> images;
        Vec<BufferView>     buffers;
        Vec<Pass>           passes;
    };
    fg::FrameGraph graph_;
    Inputs         inputs_;

    CompiledGraph(fg::FrameGraph graph, Inputs inputs)
        : graph_(rstd::move(graph)), inputs_(rstd::move(inputs)) {}

public:
    auto frame_graph() const -> const fg::FrameGraph& { return graph_; }
};

class GraphBuilder {
    fg::FrameGraphBuilder                               graph_;
    CompiledGraph::Inputs                               inputs_;
    rstd::collections::HashMap<TextureSpec, fg::Serial> classes_;

    auto read(pass::PassIO& io, fg::PassId id, const pass::ContentRef& source,
              fg::ResourceKind kind) -> Result<empty, fg::Error> {
        const auto  version = rstd_try(source.resolve(graph_));
        const auto& desc    = *graph_.find_resource(version.resource);
        if (desc.kind != kind || desc.id == inputs_.surface)
            return Err(fg::Error { fg::ErrorKind::Conflict, id, desc.id });
        io.inputs.push({ source, fg::full_range(desc) });
        return Ok(empty {});
    }

public:
    explicit GraphBuilder(fg::Serial scope): graph_(scope) {}

    auto color(TextureSpec spec) -> Result<pass::ContentRef, fg::Error> {
        const auto existing = classes_.get(spec);
        const auto index    = existing ? **existing : inputs_.specs.len().to_primitive();
        if (! existing) {
            inputs_.specs.push(TextureSpec(spec));
            (void)classes_.insert(TextureSpec(spec), fg::Serial(index));
        }
        fg::ResourceDescription desc { .id               = graph_.next_resource_id(),
                                       .spec             = index,
                                       .allocation_class = index + 1 };
        const auto              version = rstd_try(graph_.create_resource(rstd::move(desc)));
        return pass::ContentRef::bind(graph_, version);
    }

    auto surface() -> Result<pass::ContentRef, fg::Error> {
        if (inputs_.surface.valid())
            return Err(fg::Error { fg::ErrorKind::Duplicate, {}, inputs_.surface });
        const auto version = rstd_try(graph_.import_resource({ .id = graph_.next_resource_id() }));
        inputs_.surface    = version.resource;
        return pass::ContentRef::bind(graph_, version);
    }

    auto image(GPUTextureView view) -> Result<pass::ContentRef, fg::Error> {
        fg::ResourceDescription desc { .id   = graph_.next_resource_id(),
                                       .spec = inputs_.images.len().to_primitive() };
        const auto              version = rstd_try(graph_.import_resource(rstd::move(desc)));
        inputs_.images.push(rstd::move(view));
        return pass::ContentRef::bind(graph_, version);
    }

    auto buffer(BufferView view) -> Result<pass::ContentRef, fg::Error> {
        fg::ResourceDescription desc { .id    = graph_.next_resource_id(),
                                       .kind  = fg::ResourceKind::Buffer,
                                       .bytes = view.size.to_primitive(),
                                       .spec  = inputs_.buffers.len().to_primitive() };
        const auto              version = rstd_try(graph_.import_resource(rstd::move(desc)));
        inputs_.buffers.push(rstd::move(view));
        return pass::ContentRef::bind(graph_, version);
    }

    auto render(const pass::ContentRef& target, RenderPass commands)
        -> Result<pass::ContentRef, fg::Error> {
        const auto  base   = rstd_try(target.resolve(graph_));
        const auto& desc   = *graph_.find_resource(base.resource);
        const auto  canvas = desc.id == inputs_.surface;
        if (desc.kind != fg::ResourceKind::Texture || (desc.imported && ! canvas))
            return Err(fg::Error { fg::ErrorKind::Conflict, {}, desc.id });
        const auto   id   = graph_.reserve_pass_id();
        const auto   load = commands.load == GPULoadOp::Load;
        pass::PassIO io;
        if (load) io.inputs.push({ target, fg::full_range(desc) });
        for (const auto& draw : commands.draws) {
            if (draw.stream) rstd_try(read(io, id, *draw.stream, fg::ResourceKind::Buffer));
            for (const auto& input : draw.buffers)
                rstd_try(read(io, id, input.source, fg::ResourceKind::Buffer));
            for (const auto& sample : draw.samples)
                rstd_try(read(io, id, sample.source, fg::ResourceKind::Texture));
        }
        rstd_try(graph_.add_pass(id));
        auto output = rstd_try(pass::ContentRef::write(graph_, id, target, canvas || load, load));
        io.outputs.push({ output, fg::full_range(desc) });
        rstd_try(pass::declare_io(graph_, id, {}, io));
        inputs_.passes.push({ output.version(), rstd::move(commands) });
        return Ok(rstd::move(output));
    }

    auto compile() && -> Result<CompiledGraph, fg::Error> {
        auto graph = rstd_try(rstd::move(graph_).finish());
        return Ok(CompiledGraph(rstd::move(graph), rstd::move(inputs_)));
    }
};
} // namespace vrento::webgpu
