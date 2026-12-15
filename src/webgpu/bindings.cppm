module;
#include <rstd/macro.hpp>
module vrento:webgpu.bindings;
import :webgpu.graph;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

namespace vrento::webgpu
{
class TexturePool {
    Vec<Option<Texture>> slots_;

public:
    auto acquire(const DeviceSession& session, usize index, TextureSpec spec)
        -> Result<GPUTextureView, JsError> {
        while (slots_.len() <= index) slots_.push(None());
        auto& slot = slots_[index];
        if (! slot || slot->spec() != spec) {
            auto texture = rstd_try(Texture::create(session,
                                                    spec,
                                                    GPUTextureUsage::RENDER_ATTACHMENT |
                                                        GPUTextureUsage::TEXTURE_BINDING));
            if (slot) rstd_try(slot->destroy());
            slot = Some(rstd::move(texture));
        }
        return Ok(GPUTextureView(slot->view()));
    }

    auto release(usize index) -> Result<empty, JsError> {
        if (index < slots_.len() && slots_[index]) return slots_[index].take().unwrap().destroy();
        return Ok(empty {});
    }

    auto trim(usize size) -> Result<empty, JsError> {
        while (slots_.len() > size) {
            auto slot = slots_.pop().unwrap();
            if (slot) rstd_try(slot->destroy());
        }
        return Ok(empty {});
    }
};

class FrameBindings {
    Vec<Option<GPUTextureView>> views_;
    Vec<GPUBindGroup>           groups_;

    static auto buffer(const CompiledGraph& graph, const pass::ContentRef& ref)
        -> const BufferView& {
        const auto& desc = *graph.graph_.find_resource(ref.version().resource);
        return graph.inputs_.buffers[usize(desc.spec)];
    }

    auto group(const DeviceSession& session, const CompiledGraph& graph, fg::Index target,
               const Draw& draw) -> Result<GPUBindGroup, JsError> {
        Vec<GPUBindGroupEntry> entries;
        auto                   bind = [&](u32 index, GPUBindGroupEntry::Resource resource) {
            GPUBindGroupEntry entry;
            entry.binding(index).resource(rstd::move(resource));
            entries.push(rstd::move(entry));
        };
        for (const auto& input : draw.samples) {
            const auto slot = graph.graph_.allocation_slot(input.source.version());
            if (slot == target) return Err(error("Cannot sample the active WebGPU attachment"_str));
            bind(input.texture_binding, GPUBindGroupEntry::Resource(view(slot)));
            bind(input.sampler_binding, GPUBindGroupEntry::Resource(input.sampler));
        }
        for (const auto& input : draw.buffers) {
            const auto&      src = buffer(graph, input.source);
            GPUBufferBinding binding;
            binding.buffer(src.buffer).size(src.size);
            bind(input.binding, GPUBindGroupEntry::Resource(rstd::move(binding)));
        }
        auto layout = rstd_try(draw.pipeline.handle().get_bind_group_layout(0_u32));
        GPUBindGroupDescriptor desc;
        desc.layout(rstd::move(layout)).entries(rstd::move(entries));
        return session.device().create_bind_group(desc);
    }

public:
    auto prepare(const DeviceSession& session, const Surface& surface, TexturePool& pool,
                 const CompiledGraph& graph) -> Result<empty, JsError> {
        const auto& plan = graph.graph_.inspect();
        for (usize i {}; i < plan.allocations.len(); ++i) {
            if (! plan.accesses[i].used()) continue;
            const auto& allocation = plan.allocations[i];
            const auto& desc       = *graph.graph_.find_resource(allocation.version.resource);
            if (desc.kind != fg::ResourceKind::Texture) continue;
            const auto index = usize(allocation.slot);
            while (views_.len() <= index) views_.push(None());
            if (views_[index]) continue;
            const auto writer = graph.graph_.versions()[i].writer.clone().unwrap_or(fg::PassId {});
            if (desc.imported) {
                rstd_try(pool.release(index));
                if (desc.id == graph.inputs_.surface) {
                    auto current =
                        rstd_try(surface.acquire(),
                                 Err(operation_error(rstd::move(_e), writer, allocation.version)));
                    views_[index] = Some(rstd::move(current));
                } else {
                    views_[index] = Some(GPUTextureView(graph.inputs_.images[usize(desc.spec)]));
                }
            } else {
                auto view =
                    rstd_try(pool.acquire(session, index, graph.inputs_.specs[usize(desc.spec)]),
                             Err(operation_error(rstd::move(_e), writer, allocation.version)));
                views_[index] = Some(rstd::move(view));
            }
        }
        for (usize i {}; i < views_.len(); ++i)
            if (! views_[i]) rstd_try(pool.release(i));
        return pool.trim(views_.len());
    }

    auto view(fg::Index slot) const -> const GPUTextureView& { return *views_[usize(slot)]; }

    auto record(const DeviceSession& session, const CompiledGraph& graph,
                const GPURenderPassEncoder& encoder, fg::Index target, const Draw& draw)
        -> Result<empty, JsError> {
        rstd_try(encoder.set_pipeline(draw.pipeline.handle()));
        if (draw.stream) {
            const auto& src = buffer(graph, *draw.stream);
            rstd_try(encoder.set_vertex_buffer(
                0_u32, Some(GPUBuffer(src.buffer)), u64 {}, Some(u64(src.size))));
        }
        if (! draw.samples.is_empty() || ! draw.buffers.is_empty()) {
            auto bindings = rstd_try(group(session, graph, target, draw));
            rstd_try(encoder.set_bind_group(0_u32, Some(GPUBindGroup(bindings))));
            groups_.push(rstd::move(bindings));
        }
        return encoder.draw(draw.vertices, draw.instances);
    }
};
} // namespace vrento::webgpu
