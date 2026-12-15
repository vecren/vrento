module;
#include <rstd/macro.hpp>
export module vrento:webgpu.commands;
export import :webgpu.bindings;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using rstd::sync::Arc;
using wasmto::JsError;

namespace vrento::webgpu::commands
{
using Status = Result<empty, JsError>;

auto buffer(const GraphPrepareContext& context, const pass::ContentRef& source, u32 usage,
            u64 offset = {}) -> Result<BufferView, JsError> {
    auto view = rstd_try(context.buffer(source));
    if ((rstd_try(view.buffer.usage()) & usage) != usage || offset >= view.size)
        return Err(error("Invalid WebGPU buffer usage or offset"_str));
    view.offset += offset;
    view.size -= offset;
    return Ok(rstd::move(view));
}

struct Group {
    u32          index;
    GPUBindGroup handle;
    slice<u32>   offsets;
};

struct Arguments {
    Vec<Group>         groups;
    Option<BufferView> indirect;

    template<class Command>
    static auto prepare(const GraphPrepareContext& context, const Command& command, u64 bytes)
        -> Result<Arguments, JsError> {
        Arguments result;
        for (const auto& item : command.groups) {
            for (const auto& existing : result.groups)
                if (existing.index == item.index)
                    return Err(error("Duplicate WebGPU bind group"_str));
            auto group = rstd_try(context.group(command.pipeline, item));
            result.groups.push({ item.index, rstd::move(group), item.dynamic_offsets.as_slice() });
        }
        if (command.indirect) {
            const auto& input = *command.indirect;
            auto        view =
                rstd_try(buffer(context, input.source, GPUBufferUsage::INDIRECT, input.offset));
            if (view.offset % 4_u64 != u64 {} || view.size < bytes)
                return Err(error("Invalid WebGPU indirect argument range"_str));
            result.indirect = Some(rstd::move(view));
        }
        return Ok(rstd::move(result));
    }

    template<class Encoder>
    auto bind(const Encoder& encoder) const -> Status {
        for (const auto& group : groups)
            rstd_try(encoder.set_bind_group(
                group.index, Some(GPUBindGroup(group.handle)), group.offsets));
        return Ok(empty {});
    }
};

struct Vertex {
    u32        slot;
    BufferView view;
};

struct PreparedDraw {
    const Draw&        command;
    Arguments          arguments;
    Vec<Vertex>        streams;
    Option<BufferView> indices;

    static auto prepare(const GraphPrepareContext& context, const Draw& draw)
        -> Result<PreparedDraw, JsError> {
        if (draw.scissor) {
            const auto& s = *draw.scissor;
            if (s.x > context.width || s.y > context.height || s.width > context.width - s.x ||
                s.height > context.height - s.y)
                return Err(error("WebGPU scissor exceeds attachment"_str));
        }
        PreparedDraw prepared {
            draw, rstd_try(Arguments::prepare(context, draw, draw.indices ? 20_u64 : 16_u64))
        };
        for (const auto& stream : draw.streams) {
            if (stream.slot >= context.session.max_vertex_buffers())
                return Err(error("Invalid WebGPU vertex stream index"_str));
            for (const auto& bound : prepared.streams)
                if (bound.slot == stream.slot)
                    return Err(error("Duplicate WebGPU vertex stream"_str));
            auto view = rstd_try(buffer(context, stream.source, GPUBufferUsage::VERTEX));
            if (view.offset % 4_u64 != u64 {})
                return Err(error("Unaligned WebGPU vertex stream"_str));
            prepared.streams.push({ stream.slot, rstd::move(view) });
        }
        if (draw.indices) {
            auto view = rstd_try(buffer(context, draw.indices->source, GPUBufferUsage::INDEX));
            const auto stride = draw.indices->format == GPUIndexFormat::Uint16 ? 2_u64 : 4_u64;
            if (view.offset % stride != u64 {} ||
                (! draw.indirect &&
                 draw.first.as_cast<u64>() + draw.vertices.as_cast<u64>() > view.size / stride))
                return Err(error("Invalid WebGPU index range"_str));
            prepared.indices = Some(rstd::move(view));
        }
        return Ok(rstd::move(prepared));
    }

    auto reset_bindings(const GPURenderPassEncoder& encoder, const PreparedDraw& previous) const
        -> Status {
        for (const auto& old : previous.arguments.groups) {
            bool replaced = false;
            for (const auto& group : arguments.groups) replaced |= group.index == old.index;
            if (! replaced) rstd_try(encoder.set_bind_group(old.index, None()));
        }
        for (const auto& old : previous.streams) {
            bool replaced = false;
            for (const auto& stream : streams) replaced |= stream.slot == old.slot;
            if (! replaced) rstd_try(encoder.set_vertex_buffer(old.slot, None(), {}, None()));
        }
        return Ok(empty {});
    }

    auto record(const GPURenderPassEncoder& encoder, const PreparedDraw* previous, u32 width,
                u32 height) const -> Status {
        const auto& d = command;
        if (previous) rstd_try(reset_bindings(encoder, *previous));
        rstd_try(encoder.set_pipeline(d.pipeline.handle()));
        rstd_try(arguments.bind(encoder));
        for (const auto& vertex : streams) {
            const auto& view = vertex.view;
            rstd_try(encoder.set_vertex_buffer(
                vertex.slot, Some(GPUBuffer(view.buffer)), view.offset, Some(u64(view.size))));
        }
        if (indices)
            rstd_try(encoder.set_index_buffer(
                indices->buffer, d.indices->format, indices->offset, Some(u64(indices->size))));
        const auto* last = previous ? &previous->command : nullptr;
        if (d.viewport || (last && last->viewport)) {
            const auto v = d.viewport
                               ? *d.viewport
                               : Viewport { {}, {}, width.as_cast<f32>(), height.as_cast<f32>() };
            rstd_try(encoder.set_viewport(v.x, v.y, v.width, v.height, v.min_depth, v.max_depth));
        }
        if (d.scissor || (last && last->scissor)) {
            const auto s = d.scissor ? *d.scissor : Scissor { {}, {}, width, height };
            rstd_try(encoder.set_scissor_rect(s.x, s.y, s.width, s.height));
        }
        if (d.stencil_reference || (last && last->stencil_reference))
            rstd_try(
                encoder.set_stencil_reference(d.stencil_reference ? *d.stencil_reference : u32 {}));
        if (d.blend_constant || (last && last->blend_constant)) {
            const auto   blend = d.blend_constant ? *d.blend_constant : BlendConstant {};
            GPUColorDict color;
            color.r(blend.red).g(blend.green).b(blend.blue).a(blend.alpha);
            rstd_try(encoder.set_blend_constant(
                wasmto::Union<Vec<f64>, GPUColorDict>(rstd::move(color))));
        }
        if (arguments.indirect) {
            const auto& view = *arguments.indirect;
            if (indices) return encoder.draw_indexed_indirect(view.buffer, view.offset);
            return encoder.draw_indirect(view.buffer, view.offset);
        }
        if (indices)
            return encoder.draw_indexed(
                d.vertices, d.instances, d.first, d.indices->base_vertex, d.first_instance);
        return encoder.draw(d.vertices, d.instances, d.first, d.first_instance);
    }
};

struct Graphics {
    u32               width, height;
    Vec<PreparedDraw> draws;
    auto              Record(GraphRecordContext& context) const -> Status {
        if (! context.render) return Err(PassBackend::schema(context.pass.id));
        const PreparedDraw* previous = nullptr;
        for (const auto& draw : draws) {
            rstd_try(draw.record(*context.render, previous, width, height));
            previous = &draw;
        }
        return Ok(empty {});
    }
};

auto binds_output(const Vec<BindGroup>& groups, usize index) -> bool {
    for (const auto& group : groups)
        for (const auto& item : group.outputs)
            if (item.output == index) return true;
    return false;
}

auto validate(const RenderPass& commands, const PassExecutionInfo& info,
              const PassCompileContext& context) -> Status {
    if (info.spec.kind != PassKind::Graphics) return Err(PassBackend::schema(info.id));
    const auto limit = context.session.max_extent().as_cast<f32>();
    const auto range = limit * 2.0_f32;
    for (usize i {}; i < info.outputs.writes.len(); ++i) {
        bool bound = false;
        for (const auto& draw : commands.draws) bound |= binds_output(draw.groups, i);
        if (! bound) return Err(error("Unbound WebGPU render storage output"_str));
    }
    for (const auto& draw : commands.draws) {
        if (draw.stream || ! draw.samples.is_empty() || ! draw.buffers.is_empty())
            return Err(error("Use GraphBuilder::render to declare WebGPU draw resources"_str));
        if (! draw.pipeline.belongs_to(context.session) ||
            ! context.signature.accepts(draw.pipeline))
            return Err(error("WebGPU pipeline does not match pass device or attachments"_str));
        if (draw.viewport) {
            const auto& v = *draw.viewport;
            if (! (v.x >= -range && v.y >= -range && v.width >= f32 {} && v.height >= f32 {} &&
                   v.width <= limit && v.height <= limit && v.x + v.width <= range - 1.0_f32 &&
                   v.y + v.height <= range - 1.0_f32 && v.min_depth >= f32 {} &&
                   v.max_depth <= 1.0_f32 && v.min_depth <= v.max_depth))
                return Err(error("Invalid WebGPU viewport"_str));
        }
        if (draw.blend_constant) {
            const auto& c = *draw.blend_constant;
            if (! c.red.is_finite() || ! c.green.is_finite() || ! c.blue.is_finite() ||
                ! c.alpha.is_finite())
                return Err(error("Invalid WebGPU blend constant"_str));
        }
    }
    return Ok(empty {});
}

auto prepare(const RenderPass& commands, const GraphPrepareContext& context) -> PassResult {
    Graphics state { context.width, context.height };
    for (const auto& draw : commands.draws)
        state.draws.push(rstd_try(PreparedDraw::prepare(context, draw)));
    return Ok(PassHandle::make(rstd::move(state)));
}

struct Compute {
    const ComputePass& command;
    Arguments          arguments;

    auto Record(GraphRecordContext& context) const -> Status {
        if (! context.compute) return Err(PassBackend::schema(context.pass.id));
        const auto& encoder = *context.compute;
        rstd_try(encoder.set_pipeline(command.pipeline.handle()));
        rstd_try(arguments.bind(encoder));
        if (arguments.indirect)
            return encoder.dispatch_workgroups_indirect(arguments.indirect->buffer,
                                                        arguments.indirect->offset);
        return encoder.dispatch_workgroups(command.x, command.y, command.z);
    }
};

auto validate(const ComputePass& command, const PassExecutionInfo& info,
              const PassCompileContext& context) -> Status {
    if (info.spec.kind != PassKind::Compute || ! command.pipeline.belongs_to(context.session))
        return Err(PassBackend::schema(info.id));
    for (usize i {}; i < info.outputs.writes.len(); ++i)
        if (! binds_output(command.groups, i))
            return Err(error("Unbound WebGPU compute storage output"_str));
    const auto limit = context.session.max_compute_workgroups_per_dimension();
    if (! command.indirect && (command.x > limit || command.y > limit || command.z > limit))
        return Err(error("WebGPU dispatch exceeds device limits"_str));
    return Ok(empty {});
}

auto prepare(const ComputePass& command, const GraphPrepareContext& context) -> PassResult {
    auto inputs = rstd_try(Arguments::prepare(context, command, 12_u64));
    return Ok(PassHandle::make(Compute { command, rstd::move(inputs) }));
}

struct Clear {
    BufferView target;
    auto       Record(GraphRecordContext& context) const -> Status {
        if (! context.transfer) return Err(PassBackend::schema(context.pass.id));
        return context.transfer->clear_buffer(target.buffer, target.offset, Some(u64(target.size)));
    }
};

struct BufferCopy {
    BufferView source, target;
    u64        bytes;
    auto       Record(GraphRecordContext& context) const -> Status {
        if (! context.transfer) return Err(PassBackend::schema(context.pass.id));
        return context.transfer->copy_buffer_to_buffer(
            source.buffer, source.offset, target.buffer, target.offset, Some(u64(bytes)));
    }
};

template<class Source, class Target>
struct TextureCopy {
    Source                     source;
    Target                     target;
    GPUTextureDescriptor::Size size;
    auto                       Record(GraphRecordContext& context) const -> Status {
        if (! context.transfer) return Err(PassBackend::schema(context.pass.id));
        if constexpr (rstd::mtp::same_as<Source, GPUTexelCopyBufferInfo>)
            return context.transfer->copy_buffer_to_texture(source, target, size);
        else if constexpr (rstd::mtp::same_as<Target, GPUTexelCopyBufferInfo>)
            return context.transfer->copy_texture_to_buffer(source, target, size);
        else
            return context.transfer->copy_texture_to_texture(source, target, size);
    }
};

template<class Desc>
auto validate(const Desc& command, const PassExecutionInfo& info, const PassCompileContext&)
    -> Status {
    if (info.spec.kind != PassKind::Transfer || info.outputs.writes.len() != usize(1) ||
        info.spec.writes[usize {}].target.version() != command.target.version())
        return Err(PassBackend::schema(info.id));
    if constexpr (rstd::mtp::same_as<Desc, Copy>) {
        if (info.spec.reads.len() != usize(1) ||
            info.spec.reads[usize {}].version() != command.source.version() ||
            info.spec.writes[usize {}].load != command.preserve)
            return Err(PassBackend::schema(info.id));
    }
    return Ok(empty {});
}

auto prepare(const ClearBuffer&, const GraphPrepareContext& context) -> PassResult {
    auto target =
        rstd_try(buffer(context, context.pass.outputs.writes[usize {}], GPUBufferUsage::COPY_DST));
    if (target.offset % 4_u64 != u64 {} || target.size % 4_u64 != u64 {})
        return Err(error("Unaligned WebGPU buffer clear"_str));
    return Ok(PassHandle::make(Clear { rstd::move(target) }));
}

auto prepare(const Copy& copy, const GraphPrepareContext& context) -> PassResult {
    const auto& output      = context.pass.outputs.writes[usize {}];
    const auto  from_buffer = rstd_try(context.kind(copy.source)) == fg::ResourceKind::Buffer;
    const auto  to_buffer   = rstd_try(context.kind(output)) == fg::ResourceKind::Buffer;
    if ((from_buffer && copy.source_plane != TexturePlane {}) ||
        (to_buffer && copy.target_plane != TexturePlane {}))
        return Err(error("Unexpected texture plane on WebGPU buffer copy"_str));
    if (from_buffer && to_buffer) {
        auto src =
            rstd_try(buffer(context, copy.source, GPUBufferUsage::COPY_SRC, copy.source_offset));
        auto dst = rstd_try(buffer(context, output, GPUBufferUsage::COPY_DST, copy.target_offset));
        const auto bytes = copy.bytes == u64 {} ? src.size.min(dst.size) : copy.bytes;
        if (src.offset % 4_u64 != u64 {} || dst.offset % 4_u64 != u64 {} ||
            bytes % 4_u64 != u64 {} || bytes > src.size || bytes > dst.size ||
            copy.width != u32 {} || copy.height != u32 {} || copy.bytes_per_row != u32 {} ||
            (! copy.preserve && (copy.target_offset != u64 {} || bytes != dst.size)))
            return Err(error("Invalid WebGPU buffer copy or partial overwrite"_str));
        return Ok(PassHandle::make(BufferCopy { rstd::move(src), rstd::move(dst), bytes }));
    }

    if (copy.bytes != u64 {} || (! from_buffer && copy.source_offset != u64 {}) ||
        (! to_buffer && copy.target_offset != u64 {}))
        return Err(error("Unexpected WebGPU texture copy byte range"_str));

    Option<TextureSpec> source, target;
    if (! from_buffer) {
        const auto spec = rstd_try(context.texture_spec(copy.source));
        source          = Some(rstd_try(spec.transfer_plane(copy.source_plane)));
    }
    if (! to_buffer) {
        const auto spec = rstd_try(context.texture_spec(output));
        target          = Some(rstd_try(spec.transfer_plane(copy.target_plane)));
    }
    const auto& image = source ? *source : *target;
    auto        w = image.width, h = image.height;
    if (source && target) {
        w = w.min(target->width);
        h = h.min(target->height);
    }
    if (copy.width != u32 {}) w = copy.width;
    if (copy.height != u32 {}) h = copy.height;
    if ((source &&
         ((source->usage & GPUTextureUsage::COPY_SRC) == u32 {} || ! source->copy_extent(w, h))) ||
        (target &&
         ((target->usage & GPUTextureUsage::COPY_DST) == u32 {} || ! target->copy_extent(w, h) ||
          (! copy.preserve && (target->width != w || target->height != h)))))
        return Err(error("Invalid WebGPU texture copy or partial overwrite"_str));

    GPUExtent3DDict extent;
    extent.width(w).height(h);
    GPUTextureDescriptor::Size size(rstd::move(extent));
    GPUTexelCopyTextureInfo    src, dst;
    if (source) src = copy.source_plane.copy_location(rstd_try(context.texture(copy.source)));
    if (target) dst = copy.target_plane.copy_location(rstd_try(context.texture(output)));
    if (source && target) {
        if (copy.bytes_per_row != u32 {} ||
            linear_format(source->format) != linear_format(target->format) ||
            source->samples != target->samples)
            return Err(error("Incompatible WebGPU texture copy"_str));
        return Ok(
            PassHandle::make(TextureCopy { rstd::move(src), rstd::move(dst), rstd::move(size) }));
    }
    auto view = rstd_try(
        from_buffer ? buffer(context, copy.source, GPUBufferUsage::COPY_SRC, copy.source_offset)
                    : buffer(context, output, GPUBufferUsage::COPY_DST, copy.target_offset));
    if ((to_buffer && ! copy.preserve && copy.target_offset != u64 {}) ||
        ! image.linear_copy(w,
                            h,
                            copy.bytes_per_row,
                            view.offset,
                            view.size,
                            from_buffer,
                            true,
                            from_buffer || copy.preserve))
        return Err(error("Invalid WebGPU linear texture copy or partial overwrite"_str));
    GPUTexelCopyBufferInfo linear;
    linear.buffer(rstd::move(view.buffer)).offset(view.offset);
    if (copy.bytes_per_row != u32 {}) linear.bytes_per_row(copy.bytes_per_row);
    if (from_buffer)
        return Ok(PassHandle::make(
            TextureCopy { rstd::move(linear), rstd::move(dst), rstd::move(size) }));
    return Ok(
        PassHandle::make(TextureCopy { rstd::move(src), rstd::move(linear), rstd::move(size) }));
}

template<class Desc>
struct Factory {
    struct Pass {
        // The immutable descriptor is retained by the graph through queue completion.
        const Desc& command;

        auto Prepare(const GraphPrepareContext& context) const -> PassResult {
            return prepare(command, context);
        }
    };

    auto Compile(const Desc& command, const PassExecutionInfo& info,
                 const PassCompileContext& context) -> PassResult {
        rstd_try(validate(command, info, context));
        return Ok(PassHandle::make(Pass { command }));
    }
};

template<class Desc>
auto bind(pass::FactoryRegistry<PassBackend>& registry) -> Status {
    return registry.bind(
        Arc<dyn<PassFactory>>::make(TypedPassFactory<Desc, Factory<Desc>> { Factory<Desc> {} }));
}
} // namespace vrento::webgpu::commands

namespace vrento::webgpu
{
auto bind_commands(pass::FactoryRegistry<PassBackend>& registry) -> Result<empty, JsError> {
    rstd_try(commands::bind<RenderPass>(registry));
    rstd_try(commands::bind<ComputePass>(registry));
    rstd_try(commands::bind<Copy>(registry));
    return commands::bind<ClearBuffer>(registry);
}
} // namespace vrento::webgpu
