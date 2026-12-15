module;
#include <rstd/macro.hpp>
export module vrento:webgpu.graph;
export import :webgpu.pass;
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
class CompiledGraph {
    friend class GraphBuilder;
    friend class Renderer;
    friend class FrameBindings;
    friend class GraphCompilation;

    struct Resource {
        Option<TextureSpec>    texture;
        Option<BufferSpec>     buffer;
        Option<GPUTextureView> image;
        Option<GPUTexture>     handle;
        ResourceDevice         device;
        Option<BufferView>     range;
        bool                   external {};
    };
    struct Entry {
        PassExecutionInfo info;
        PassInput         input;
    };
    struct Inputs {
        fg::ResourceId surface;
        Vec<Resource>  resources;
        Vec<Entry>     passes;
    };
    struct Data {
        fg::FrameGraph graph;
        Inputs         inputs;
    };
    struct Executable {
        RenderSignature       signature;
        Arc<dyn<PassFactory>> factory;
        PassHandle            native;
    };
    struct Program {
        DeviceSession            session;
        Option<GPUTextureFormat> surface_format;
        u32                      surface_usage {};
        Vec<Executable>          passes;
        Arc<pass::BindingOwner>  identity { Arc<pass::BindingOwner>::make() };
    };
    Arc<Data>            data_;
    Option<Arc<Program>> program_;
    explicit CompiledGraph(Data data): data_(Arc<Data>::make(rstd::move(data))) {}

    auto resource(fg::ResourceId id) const -> const Resource& {
        return data_->inputs.resources[usize(data_->graph.resource_slot(id))];
    }

public:
    CompiledGraph(const CompiledGraph& other)
        : data_(other.data_.clone()), program_(other.program_.clone()) {}
    CompiledGraph(CompiledGraph&&)                    = default;
    auto operator=(CompiledGraph&&) -> CompiledGraph& = default;
    auto frame_graph() const -> const fg::FrameGraph& { return data_->graph; }
    auto texture_spec(const pass::ContentRef& source) const -> Result<TextureSpec, JsError> {
        const auto  version = rstd_try(source.resolve(frame_graph()), Err(graph_error(_e)));
        const auto& desc    = resource(version.resource);
        if (! desc.texture) return Err(error("WebGPU texture has no static specification"_str));
        return Ok(TextureSpec(*desc.texture));
    }
    auto linked() const -> bool { return program_.is_some(); }

    template<class T>
    auto frame(fg::PassId id, fg::Serial revision, typename T::FrameData data) const
        -> Result<PassFrameBinding, JsError> {
        const auto index = frame_graph().pass_slot(id);
        if (! program_ || index == fg::invalid_index ||
            data_->inputs.passes[usize(index)].info.revision != revision)
            return Err(PassBackend::schema(id));
        const auto& program = **program_;
        return PassFrameBinding::create<T>(program.identity,
                                           usize(index),
                                           id,
                                           revision,
                                           program.passes[usize(index)].native,
                                           rstd::move(data));
    }
};

struct PassCompileContext {
    const DeviceSession&   session;
    const RenderSignature& signature;
    const CompiledGraph&   graph;
};

class GraphBuilder {
    using Resource = CompiledGraph::Resource;
    fg::FrameGraphBuilder                               graph_;
    CompiledGraph::Inputs                               inputs_;
    rstd::collections::HashMap<TextureSpec, fg::Serial> texture_classes_;
    rstd::collections::HashMap<BufferSpec, fg::Serial>  buffer_classes_;
    fg::Serial                                          next_class_ { 1 };

    template<class Spec>
    auto allocation_class(rstd::collections::HashMap<Spec, fg::Serial>& classes, Spec spec)
        -> fg::Serial {
        if (auto existing = classes.get(spec)) return **existing;
        const auto next = next_class_++;
        (void)classes.insert(rstd::move(spec), fg::Serial(next));
        return next;
    }

    auto resource(Resource resource, fg::ResourceKind kind, bool imported)
        -> Result<pass::ContentRef, fg::Error> {
        fg::ResourceDescription desc { .id   = graph_.next_resource_id(),
                                       .kind = kind,
                                       .spec = inputs_.resources.len().to_primitive() };
        if (kind == fg::ResourceKind::Buffer) {
            desc.bytes = resource.buffer ? resource.buffer->size.to_primitive()
                                         : resource.range->size.to_primitive();
            if (! desc.bytes) return Err(fg::Error { fg::ErrorKind::Range, {}, desc.id });
            if (! imported)
                desc.allocation_class = allocation_class(buffer_classes_, *resource.buffer);
        } else if (resource.texture) {
            const auto& spec = *resource.texture;
            desc.mip_levels  = spec.mip_levels.to_primitive();
            desc.layers      = spec.layers.to_primitive();
            desc.aspects =
                (has_depth(spec.format) ? 2u : 0u) | (has_stencil(spec.format) ? 4u : 0u);
            if (! desc.aspects) desc.aspects = 1;
            if (! imported) desc.allocation_class = allocation_class(texture_classes_, spec);
        }
        const auto version = rstd_try(imported ? graph_.import_resource(rstd::move(desc))
                                               : graph_.create_resource(rstd::move(desc)));
        inputs_.resources.push(rstd::move(resource));
        return pass::ContentRef::bind(graph_, version);
    }

    enum class Use
    {
        Color,
        Resolve,
        Depth,
        Storage,
        Copy,
        Mips,
        Clear
    };
    struct Destination {
        Use               use;
        pass::ContentRef  target;
        fg::ResourceRange range;
        bool              reuse, inherits, available;
        fg::Index         discard;
    };
    struct Declaration {
        fg::PassId           id;
        pass::PassIO         io;
        Vec<Destination>     destinations;
        Option<TexturePlane> write_plane;
    };

    static auto selection(fg::PassId id, const fg::ResourceDescription& desc,
                          const TexturePlane* plane) -> Result<fg::ResourceRange, fg::Error> {
        auto range = fg::full_range(desc);
        if (plane) {
            if (desc.kind == fg::ResourceKind::Buffer) {
                if (plane->mip != u32 {} || plane->layer != u32 {})
                    return Err(fg::Error { fg::ErrorKind::Range, id, desc.id });
            } else {
                range.first_mip   = plane->mip.to_primitive();
                range.first_layer = plane->layer.to_primitive();
                range.mip_count = range.layer_count = 1;
                if (! fg::valid_range(desc, range))
                    return Err(fg::Error { fg::ErrorKind::Range, id, desc.id });
            }
        }
        return Ok(rstd::move(range));
    }

    auto read(Declaration& declaration, const pass::ContentRef& source,
              Option<fg::ResourceKind> expected = None(), const TexturePlane* plane = nullptr) const
        -> Result<empty, fg::Error> {
        const auto  version = rstd_try(source.resolve(graph_));
        const auto& desc    = *graph_.find_resource(version.resource);
        if ((desc.id == inputs_.surface && source.initial()) ||
            (expected && *expected != desc.kind))
            return Err(fg::Error { fg::ErrorKind::Conflict, declaration.id, desc.id });
        declaration.io.inputs.push({ source, rstd_try(selection(declaration.id, desc, plane)) });
        return Ok(empty {});
    }

    auto source(Declaration& declaration, PassSpec& spec, const pass::ContentRef& input,
                fg::ResourceKind kind, const TexturePlane* plane = nullptr) const
        -> Result<empty, fg::Error> {
        rstd_try(read(declaration, input, Some(rstd::move(kind)), plane));
        spec.reads.push(input.clone());
        return Ok(empty {});
    }

    auto sources(Declaration& declaration, PassSpec& spec, const Vec<BindGroup>& groups) const
        -> Result<empty, fg::Error> {
        for (const auto& group : groups) {
            for (const auto& item : group.buffers)
                rstd_try(source(declaration, spec, item.source, fg::ResourceKind::Buffer));
            for (const auto& item : group.textures)
                rstd_try(source(declaration, spec, item.source, fg::ResourceKind::Texture));
            for (const auto& item : group.samples)
                rstd_try(source(declaration,
                                spec,
                                item.source,
                                fg::ResourceKind::Texture,
                                item.plane ? &*item.plane : nullptr));
        }
        return Ok(empty {});
    }

    auto sources(Declaration& declaration, PassSpec& spec, RenderPass& commands) const
        -> Result<empty, fg::Error> {
        if (spec.kind != PassKind::Graphics)
            return Err(fg::Error { fg::ErrorKind::Schema, declaration.id });
        for (auto& draw : commands.draws) {
            if (draw.stream) draw.streams.push({ draw.stream.take().unwrap(), {} });
            for (const auto& stream : draw.streams)
                rstd_try(source(declaration, spec, stream.source, fg::ResourceKind::Buffer));
            if (draw.indices)
                rstd_try(source(declaration, spec, draw.indices->source, fg::ResourceKind::Buffer));
            if (draw.indirect)
                rstd_try(
                    source(declaration, spec, draw.indirect->source, fg::ResourceKind::Buffer));
            if (! draw.samples.is_empty() || ! draw.buffers.is_empty())
                draw.groups.push(
                    { .samples = rstd::move(draw.samples), .buffers = rstd::move(draw.buffers) });
            rstd_try(sources(declaration, spec, draw.groups));
        }
        return Ok(empty {});
    }

    auto sources(Declaration& declaration, PassSpec& spec, const ComputePass& commands) const
        -> Result<empty, fg::Error> {
        if (spec.kind != PassKind::Compute)
            return Err(fg::Error { fg::ErrorKind::Schema, declaration.id });
        rstd_try(sources(declaration, spec, commands.groups));
        if (commands.indirect)
            rstd_try(
                source(declaration, spec, commands.indirect->source, fg::ResourceKind::Buffer));
        return Ok(empty {});
    }

    auto destination(Declaration& declaration, const pass::ContentRef& target, Use use,
                     const TexturePlane* plane, fg::Index load = 0, fg::Index discard = 0) const
        -> Result<empty, fg::Error> {
        const auto  base     = rstd_try(target.resolve(graph_));
        const auto& desc     = *graph_.find_resource(base.resource);
        const auto& resource = inputs_.resources[usize(desc.spec)];
        const auto  conflict = fg::Error { fg::ErrorKind::Conflict, declaration.id, desc.id };
        for (const auto& output : declaration.destinations)
            if (output.target.version().resource == desc.id) return Err(fg::Error(conflict));
        const auto color = use == Use::Color || use == Use::Resolve;
        auto       range = rstd_try(selection(declaration.id, desc, plane));
        if (desc.id == inputs_.surface) {
            if ((! color && use != Use::Copy) || (load && target.initial()))
                return Err(fg::Error(conflict));
        } else if (desc.kind == fg::ResourceKind::Texture) {
            if (! resource.texture || use == Use::Clear) return Err(fg::Error(conflict));
            const auto& spec  = *resource.texture;
            auto        usage = use == Use::Copy      ? GPUTextureUsage::COPY_DST
                                : use == Use::Storage ? GPUTextureUsage::STORAGE_BINDING
                                                      : GPUTextureUsage::RENDER_ATTACHMENT;
            if (use == Use::Mips) {
                if (desc.aspects != 1 || desc.mip_levels < 2 || spec.samples != 1_u32)
                    return Err(fg::Error(conflict));
                usage |= GPUTextureUsage::TEXTURE_BINDING;
                range.first_mip = 1;
                range.mip_count = desc.mip_levels - 1;
                load            = desc.aspects;
            }
            if ((spec.usage & usage) != usage || (color && desc.aspects != 1) ||
                (use == Use::Depth && desc.aspects == 1) ||
                (use == Use::Storage && (desc.mip_levels != 1 || desc.layers != 1)))
                return Err(fg::Error(conflict));
        } else {
            if (color || use == Use::Depth || use == Use::Mips) return Err(fg::Error(conflict));
            const auto usage =
                use == Use::Storage ? GPUBufferUsage::STORAGE : GPUBufferUsage::COPY_DST;
            if (! desc.imported && (resource.buffer->usage & usage) == u32 {})
                return Err(fg::Error(conflict));
        }

        load &= desc.aspects;
        discard &= desc.aspects;
        if (load) {
            auto required   = range;
            required.aspect = load;
            if (use == Use::Mips) {
                required.first_mip = 0;
                required.mip_count = 1;
            }
            declaration.io.inputs.push({ target, required });
        }
        const auto available = discard != desc.aspects;
        const auto inherits  = load != 0 || range != fg::full_range(desc);
        declaration.destinations.push({ use,
                                        target,
                                        range,
                                        desc.imported || inherits,
                                        inherits,
                                        available,
                                        available ? discard : 0 });
        return Ok(empty {});
    }

    auto declare(Declaration& declaration, PassSpec spec, PassInput input, fg::Serial revision,
                 Use write) -> Result<PassOutputs, fg::Error> {
        for (const auto& color : spec.colors) {
            rstd_try(destination(declaration,
                                 color.target,
                                 Use::Color,
                                 &color.plane,
                                 color.load == GPULoadOp::Load,
                                 color.store == GPUStoreOp::Discard));
            if (color.resolve)
                rstd_try(
                    destination(declaration, *color.resolve, Use::Resolve, &color.resolve_plane));
        }
        if (spec.depth) {
            const auto& depth = *spec.depth;
            auto        mask  = [](bool d, bool s) {
                return (d ? 2u : 0u) | (s ? 4u : 0u);
            };
            rstd_try(destination(
                declaration,
                depth.target,
                Use::Depth,
                &depth.plane,
                mask(depth.depth_load == GPULoadOp::Load, depth.stencil_load == GPULoadOp::Load),
                mask(depth.depth_store == GPUStoreOp::Discard,
                     depth.stencil_store == GPUStoreOp::Discard)));
        }
        for (const auto& output : spec.writes)
            rstd_try(destination(declaration,
                                 output.target,
                                 write,
                                 declaration.write_plane ? &*declaration.write_plane : nullptr,
                                 output.load ? ~fg::Index {} : 0));

        // Publish only after validating every attachment and resource use.
        const auto id = declaration.id;
        rstd_try(graph_.add_pass(id));
        PassOutputs outputs { .id = id };
        for (const auto& item : declaration.destinations) {
            auto output = rstd_try(
                pass::ContentRef::write(graph_, id, item.target, item.reuse, item.inherits));
            declaration.io.outputs.push({ output, item.range, {}, item.available, item.discard });
            switch (item.use) {
            case Use::Color:
                outputs.colors.push(rstd::move(output));
                outputs.resolves.push(None());
                break;
            case Use::Resolve:
                outputs.resolves[outputs.resolves.len() - usize(1)] = Some(rstd::move(output));
                break;
            case Use::Depth: outputs.depth = Some(rstd::move(output)); break;
            default: outputs.writes.push(rstd::move(output)); break;
            }
        }
        rstd_try(pass::declare_io(graph_, id, {}, declaration.io));
        inputs_.passes.push(
            { { id, revision, rstd::move(spec), outputs.clone(), rstd::move(declaration.io) },
              rstd::move(input) });
        return Ok(rstd::move(outputs));
    }

public:
    explicit GraphBuilder(fg::Serial scope): graph_(scope) {}

    auto texture(TextureSpec spec) -> Result<pass::ContentRef, fg::Error> {
        if (! spec.valid()) return Err(fg::Error { fg::ErrorKind::Invalid });
        return resource({ .texture = Some(TextureSpec(spec)) }, fg::ResourceKind::Texture, false);
    }
    auto color(TextureSpec spec) -> Result<pass::ContentRef, fg::Error> { return texture(spec); }
    auto texture(const Texture& texture) -> Result<pass::ContentRef, fg::Error> {
        return resource({ .texture = Some(texture.spec()),
                          .image   = Some(GPUTextureView(texture.view())),
                          .handle  = Some(GPUTexture(texture.handle())),
                          .device  = texture.owner() },
                        fg::ResourceKind::Texture,
                        true);
    }
    auto surface() -> Result<pass::ContentRef, fg::Error> {
        if (inputs_.surface.valid())
            return Err(fg::Error { fg::ErrorKind::Duplicate, {}, inputs_.surface });
        auto ref        = rstd_try(resource({}, fg::ResourceKind::Texture, true));
        inputs_.surface = ref.version().resource;
        return Ok(rstd::move(ref));
    }
    auto image(GPUTextureView view) -> Result<pass::ContentRef, fg::Error> {
        return resource({ .image = Some(rstd::move(view)) }, fg::ResourceKind::Texture, true);
    }
    auto external_image() -> Result<pass::ContentRef, fg::Error> {
        return resource({ .external = true }, fg::ResourceKind::Texture, true);
    }
    auto buffer(BufferView view) -> Result<pass::ContentRef, fg::Error> {
        return resource({ .range = Some(rstd::move(view)) }, fg::ResourceKind::Buffer, true);
    }
    auto buffer(BufferSpec spec) -> Result<pass::ContentRef, fg::Error> {
        if (! spec.valid()) return Err(fg::Error { fg::ErrorKind::Invalid });
        return resource({ .buffer = Some(BufferSpec(spec)) }, fg::ResourceKind::Buffer, false);
    }
    auto external_buffer(u64 minimum = {}) -> Result<pass::ContentRef, fg::Error> {
        // The graph tracks the whole imported view. Its actual length is bound per frame.
        Resource input { .buffer = Some(BufferSpec { minimum.max(1_u64), {} }), .external = true };
        return resource(rstd::move(input), fg::ResourceKind::Buffer, true);
    }
    auto depends_on(fg::PassId after, fg::PassId before) -> Result<empty, fg::Error> {
        return graph_.depends_on(after, before);
    }
    template<class T>
    auto add(PassSpec spec, T desc, fg::Serial revision = 1) -> Result<PassOutputs, fg::Error> {
        if constexpr (requires { desc.validate(); }) {
            rstd_try(desc.validate());
        }
        Declaration declaration { .id = graph_.reserve_pass_id() };
        if (! revision ||
            (spec.kind == PassKind::Graphics) != (! spec.colors.is_empty() || bool(spec.depth)))
            return Err(fg::Error { fg::ErrorKind::Schema, declaration.id });
        if constexpr (rstd::mtp::same_as<T, Copy>) {
            for (const auto& input : spec.reads)
                rstd_try(read(declaration, input, None(), &desc.source_plane));
            declaration.write_plane = Some(TexturePlane(desc.target_plane));
        } else {
            for (const auto& input : spec.reads) rstd_try(read(declaration, input));
        }
        if constexpr (rstd::mtp::same_as<T, RenderPass> || rstd::mtp::same_as<T, ComputePass>)
            rstd_try(sources(declaration, spec, desc));
        const auto write = rstd::mtp::same_as<T, ClearBuffer>    ? Use::Clear
                           : rstd::mtp::same_as<T, GenerateMips> ? Use::Mips
                           : spec.kind == PassKind::Transfer     ? Use::Copy
                                                                 : Use::Storage;
        return declare(declaration, rstd::move(spec), PassInput(rstd::move(desc)), revision, write);
    }
    auto render(PassSpec spec, RenderPass commands) -> Result<PassOutputs, fg::Error> {
        return add(rstd::move(spec), rstd::move(commands));
    }
    auto render(const pass::ContentRef& target, RenderPass commands)
        -> Result<pass::ContentRef, fg::Error> {
        PassSpec spec;
        spec.colors.push({ .target = target,
                           .load   = commands.load,
                           .red    = commands.red,
                           .green  = commands.green,
                           .blue   = commands.blue,
                           .alpha  = commands.alpha });
        auto outputs = rstd_try(render(rstd::move(spec), rstd::move(commands)));
        return Ok(outputs.colors.pop().unwrap());
    }
    auto compute(ComputePass commands, Vec<StorageTarget> writes = {})
        -> Result<PassOutputs, fg::Error> {
        PassSpec spec { .kind = PassKind::Compute, .writes = rstd::move(writes) };
        return add(rstd::move(spec), rstd::move(commands));
    }
    auto copy(Copy command) -> Result<pass::ContentRef, fg::Error> {
        PassSpec spec { .kind = PassKind::Transfer };
        spec.reads.push(command.source.clone());
        spec.writes.push({ command.target, command.preserve });
        auto outputs = rstd_try(add(rstd::move(spec), rstd::move(command)));
        return Ok(outputs.writes.pop().unwrap());
    }
    auto generate_mips(const pass::ContentRef& source) -> Result<pass::ContentRef, fg::Error> {
        PassSpec spec { .kind = PassKind::Transfer };
        spec.writes.push({ source, true });
        auto outputs = rstd_try(add(rstd::move(spec), GenerateMips { source }));
        return Ok(outputs.writes.pop().unwrap());
    }
    auto clear_buffer(const pass::ContentRef& target) -> Result<pass::ContentRef, fg::Error> {
        PassSpec spec { .kind = PassKind::Transfer };
        spec.writes.push({ target });
        auto outputs = rstd_try(add(rstd::move(spec), ClearBuffer { target }));
        return Ok(outputs.writes.pop().unwrap());
    }
    auto compile() && -> Result<CompiledGraph, fg::Error> {
        auto graph = rstd_try(rstd::move(graph_).finish());
        if (graph.passes().len() != inputs_.passes.len())
            return Err(fg::Error { fg::ErrorKind::Schema });
        return Ok(CompiledGraph({ rstd::move(graph), rstd::move(inputs_) }));
    }
};
} // namespace vrento::webgpu
