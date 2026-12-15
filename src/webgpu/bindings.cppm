module;
#include <rstd/macro.hpp>
export module vrento:webgpu.bindings;
export import :webgpu.graph;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

namespace vrento::webgpu
{
class FrameBindings {
    struct Slot {
        Option<BufferView>     buffer;
        Option<GPUTexture>     texture;
        Option<GPUTextureView> view;
        Option<TextureSpec>    spec;
        bool                   pooled {};
    };
    Vec<Slot> slots_;

    auto attach(const CompiledGraph& graph, const pass::ContentRef& source, fg::ResourceKind kind)
        -> Result<usize, JsError> {
        const auto  v    = rstd_try(source.resolve(graph.frame_graph()), Err(graph_error(_e)));
        const auto* desc = graph.frame_graph().find_resource(v.resource);
        if (v.version || ! graph.resource(v.resource).external || desc->kind != kind)
            return Err(error("Invalid external WebGPU resource"_str));
        const auto index = graph.frame_graph().allocation_slot(v);
        if (index == fg::invalid_index || usize(index) >= slots_.len() ||
            slots_[usize(index)].view || slots_[usize(index)].buffer)
            return Err(error("Unused or duplicate external WebGPU resource"_str));
        return Ok(usize(index));
    }

    auto allocate(const DeviceSession& session, const Option<Surface>& surface,
                  TexturePool& textures, BufferPool& buffers, const CompiledGraph& graph,
                  fg::ResourceVersion version, usize index) -> Result<empty, JsError> {
        auto&       slot   = slots_[index];
        const auto& desc   = *graph.frame_graph().find_resource(version.resource);
        const auto& source = graph.resource(desc.id);
        if (! desc.imported) {
            slot.pooled = true;
            if (source.texture) {
                auto texture = rstd_try(textures.acquire(session, index, *source.texture));
                slot.view    = Some(GPUTextureView(texture->view()));
                slot.texture = Some(GPUTexture(texture->handle()));
                slot.spec    = Some(texture->spec());
            } else {
                auto buffer = rstd_try(buffers.acquire(session, index, *source.buffer));
                slot.buffer = Some(buffer->view());
            }
        } else if (desc.id == graph.data_->inputs.surface) {
            if (! surface) return Err(error("WebGPU graph requires a surface"_str));
            slot.texture = Some(rstd_try(surface->acquire_texture()));
            slot.spec    = Some(rstd_try(TextureSpec::inspect(*slot.texture)));
            slot.view    = Some(rstd_try(slot.texture->create_view()));
        } else {
            if (! source.device.matches(session))
                return Err(error("WebGPU texture belongs to another device"_str));
            if (! source.external) {
                slot.view    = source.image.clone();
                slot.texture = source.handle.clone();
                slot.spec    = source.texture.clone();
                slot.buffer  = source.range.clone();
            }
            if (! slot.view && ! slot.buffer)
                return Err(error("Missing external WebGPU resource"_str));
            if (slot.buffer) {
                if (! slot.buffer->device.matches(session))
                    return Err(error("WebGPU buffer belongs to another device"_str));
                const auto size = rstd_try(slot.buffer->buffer.size());
                if (slot.buffer->size < u64(desc.bytes) || slot.buffer->offset > size ||
                    slot.buffer->size > size - slot.buffer->offset)
                    return Err(error("Invalid WebGPU buffer range"_str));
            }
        }
        return Ok(empty {});
    }

public:
    auto prepare(const DeviceSession& session, const Option<Surface>& surface,
                 TexturePool& textures, BufferPool& buffers, const CompiledGraph& graph,
                 slice<FrameBuffer> external_buffers, slice<FrameImage> external_images)
        -> Result<empty, JsError> {
        const auto& plan = graph.frame_graph().inspect();
        for (usize i {}; i < plan.allocations.len(); ++i) {
            if (! plan.accesses[i].used()) continue;
            const auto index = plan.allocations[i].slot;
            if (index == fg::invalid_index) return Err(error("Missing WebGPU allocation"_str));
            while (slots_.len() <= usize(index)) slots_.push({});
        }
        for (const auto& input : external_buffers) {
            auto i           = rstd_try(attach(graph, input.source, fg::ResourceKind::Buffer));
            slots_[i].buffer = Some(BufferView(input.view));
        }
        for (const auto& input : external_images) {
            auto i         = rstd_try(attach(graph, input.source, fg::ResourceKind::Texture));
            slots_[i].view = Some(GPUTextureView(input.view));
        }
        Vec<bool> allocated;
        allocated.resize(slots_.len(), false);
        for (usize i {}; i < plan.allocations.len(); ++i) {
            if (! plan.accesses[i].used()) continue;
            const auto& allocation = plan.allocations[i];
            const auto  index      = usize(allocation.slot);
            if (allocated[index]) continue;
            const auto writer =
                graph.frame_graph().versions()[i].writer.clone().unwrap_or(fg::PassId {});
            rstd_try(
                allocate(session, surface, textures, buffers, graph, allocation.version, index),
                Err(operation_error(rstd::move(_e), writer, allocation.version)));
            allocated[index] = true;
        }
        for (usize i {}; i < slots_.len(); ++i) {
            const auto& slot = slots_[i];
            if (! slot.pooled || ! slot.texture) rstd_try(textures.release(i));
            if (! slot.pooled || ! slot.buffer) rstd_try(buffers.release(i));
        }
        rstd_try(textures.trim(slots_.len()));
        return buffers.trim(slots_.len());
    }

    auto at(const fg::FrameGraph& graph, const pass::ContentRef& source) const -> const Slot& {
        return slots_[usize(graph.allocation_slot(source.version()))];
    }

    auto validate(const fg::FrameGraph& graph, const PassExecutionInfo& info) const
        -> Result<empty, JsError> {
        auto aliases = [&](const pass::ContentRef& a,
                           fg::ResourceRange       range,
                           const pass::Output&     output) {
            const auto& left  = at(graph, a);
            const auto& right = at(graph, output.target);
            if (left.buffer && right.buffer)
                return left.buffer->buffer.value().same_value(right.buffer->buffer.value());
            if (left.texture && right.texture)
                return fg::overlaps(fg::ResourceKind::Texture, range, output.range) &&
                       left.texture->value().same_value(right.texture->value());
            return left.view && right.view && left.view->value().same_value(right.view->value());
        };
        for (usize i {}; i < info.io.outputs.len(); ++i) {
            const auto& target = info.io.outputs[i];
            // Attachment loads and storage inheritance follow the explicit reads.
            for (usize j {}; j < info.spec.reads.len(); ++j) {
                const auto& read = info.io.inputs[j];
                if (aliases(read.source, read.range, target))
                    return Err(error("WebGPU pass reads an active output"_str));
            }
            for (usize j {}; j < i; ++j) {
                const auto& other = info.io.outputs[j];
                if (aliases(other.target, other.range, target))
                    return Err(error("WebGPU outputs alias"_str));
            }
        }
        return Ok(empty {});
    }
};
} // namespace vrento::webgpu

export namespace vrento::webgpu
{
struct GraphPrepareContext {
    const DeviceSession&     session;
    const PassExecutionInfo& pass;
    const RenderSignature&   signature;
    u32                      width, height;

private:
    const fg::FrameGraph& graph_;
    const FrameBindings&  bindings_;
    friend class Renderer;
    GraphPrepareContext(const DeviceSession& device, const PassExecutionInfo& info,
                        const RenderSignature& layout, u32 w, u32 h, const fg::FrameGraph& graph,
                        const FrameBindings& bindings)
        : session(device),
          pass(info),
          signature(layout),
          width(w),
          height(h),
          graph_(graph),
          bindings_(bindings) {}

    auto resolve(const pass::ContentRef& source) const -> Result<fg::ResourceVersion, JsError> {
        const auto version = rstd_try(source.resolve(graph_), Err(graph_error(_e)));
        for (const auto& item : pass.spec.reads)
            if (item.version() == version) return Ok(fg::ResourceVersion(version));
        for (const auto& item : pass.outputs.writes)
            if (item.version() == version) return Ok(fg::ResourceVersion(version));
        return Err(operation_error(error("Undeclared WebGPU resource"_str), pass.id, version));
    }

public:
    auto kind(const pass::ContentRef& source) const -> Result<fg::ResourceKind, JsError> {
        const auto version = rstd_try(resolve(source));
        return Ok(fg::ResourceKind(graph_.find_resource(version.resource)->kind));
    }
    auto buffer(const pass::ContentRef& source) const -> Result<BufferView, JsError> {
        rstd_try(resolve(source));
        const auto& buffer = bindings_.at(graph_, source).buffer;
        if (! buffer) return Err(error("WebGPU pass expected a buffer"_str));
        return Ok(BufferView(*buffer));
    }
    auto view(const pass::ContentRef& source) const -> Result<GPUTextureView, JsError> {
        rstd_try(resolve(source));
        const auto& view = bindings_.at(graph_, source).view;
        if (! view) return Err(error("WebGPU pass expected a texture view"_str));
        return Ok(GPUTextureView(*view));
    }
    auto view(const pass::ContentRef& source, TexturePlane plane) const
        -> Result<GPUTextureView, JsError> {
        const auto spec = rstd_try(texture_spec(source));
        rstd_try(spec.plane(plane));
        return plane_view(rstd_try(texture(source)), plane);
    }
    auto texture_spec(const pass::ContentRef& source) const -> Result<TextureSpec, JsError> {
        rstd_try(resolve(source));
        const auto& spec = bindings_.at(graph_, source).spec;
        if (! spec) return Err(error("Missing WebGPU texture specification"_str));
        return Ok(TextureSpec(*spec));
    }
    auto texture(const pass::ContentRef& source) const -> Result<GPUTexture, JsError> {
        rstd_try(resolve(source));
        const auto& texture = bindings_.at(graph_, source).texture;
        if (! texture) return Err(error("WebGPU pass expected a copyable texture"_str));
        return Ok(GPUTexture(*texture));
    }
    auto group(const Pipeline& pipeline, const SampledTexture& sample, u32 index = {}) const
        -> Result<GPUBindGroup, JsError> {
        BindGroup desc { .index = index };
        desc.samples.push(SampledTexture(sample));
        return group(pipeline, desc);
    }
    template<class P>
    auto group(const P& pipeline, const BindGroup& group) const -> Result<GPUBindGroup, JsError> {
        if (group.index >= session.max_bind_groups() || ! pipeline.belongs_to(session))
            return Err(error("Invalid WebGPU bind group or pipeline device"_str));
        Vec<GPUBindGroupEntry> entries;
        using Resource = GPUBindGroupEntry::Resource;
        auto bind      = [&](u32 index, Resource resource) -> Result<empty, JsError> {
            for (const auto& item : entries)
                if (*item.binding_value() == index)
                    return Err(error("Duplicate WebGPU binding"_str));
            GPUBindGroupEntry entry;
            entry.binding(index).resource(rstd::move(resource));
            entries.push(rstd::move(entry));
            return Ok(empty {});
        };
        auto bind_buffer = [&](u32                     index,
                               const pass::ContentRef& source,
                               bool                    writable) -> Result<empty, JsError> {
            const auto input    = rstd_try(buffer(source));
            const auto usage    = rstd_try(input.buffer.usage());
            const auto required = writable ? GPUBufferUsage::STORAGE
                                           : GPUBufferUsage::STORAGE | GPUBufferUsage::UNIFORM;
            if ((usage & required) == u32 {})
                return Err(error("Invalid WebGPU buffer binding usage"_str));
            GPUBufferBinding data;
            data.buffer(input.buffer).offset(input.offset).size(input.size);
            return bind(index, Resource(rstd::move(data)));
        };
        for (const auto& input : group.samples) {
            auto image =
                rstd_try(input.plane ? view(input.source, *input.plane) : view(input.source));
            rstd_try(bind(input.texture_binding, Resource(rstd::move(image))));
            rstd_try(bind(input.sampler_binding, Resource(input.sampler)));
        }
        for (const auto& input : group.textures)
            rstd_try(bind(input.binding, Resource(rstd_try(view(input.source)))));
        for (const auto& input : group.samplers)
            rstd_try(bind(input.binding, Resource(input.sampler)));
        for (const auto& input : group.buffers)
            rstd_try(bind_buffer(input.binding, input.source, false));
        for (const auto& output : group.outputs) {
            if (output.output >= pass.outputs.writes.len())
                return Err(error("Missing WebGPU storage output"_str));
            const auto& source = pass.outputs.writes[output.output];
            if (rstd_try(kind(source)) == fg::ResourceKind::Buffer)
                rstd_try(bind_buffer(output.binding, source, true));
            else
                rstd_try(bind(output.binding, Resource(rstd_try(view(source)))));
        }
        auto layout = rstd_try(pipeline.handle().get_bind_group_layout(group.index));
        GPUBindGroupDescriptor desc;
        desc.layout(rstd::move(layout)).entries(rstd::move(entries));
        return session.device().create_bind_group(desc);
    }
};
} // namespace vrento::webgpu
