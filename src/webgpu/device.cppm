module;
#include <rstd/macro.hpp>
export module vrento:webgpu.device;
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
inline auto error(ref<str> message) -> JsError { return JsError(JsValue::error(message)); }

inline auto graph_error(const fg::Error& cause) -> JsError {
    return error(rstd::format("{}", cause).as_str());
}

inline auto operation_error(JsError cause, fg::PassId pass, fg::ResourceVersion version)
    -> JsError {
    auto result = JsValue::error(rstd::format("WebGPU pass={} resource={} generation={} version={}",
                                              pass.value,
                                              version.resource.value,
                                              version.resource.generation,
                                              version.version)
                                     .as_str());
    result.set_property("cause"_str, cause.value());
    return JsError(rstd::move(result));
}

class DeviceSession {
    struct Limits {
        u32 extent;
        u32 array_layers;
        u64 buffer;
        u32 color_attachments;
        u32 vertex_buffers;
        u32 vertex_attributes;
        u32 vertex_stride;
        u32 bind_groups;
        u32 workgroups;
    };
    GPUDevice device_;
    GPUQueue  queue_;
    Limits    limits_;

    DeviceSession(GPUDevice device, GPUQueue queue, Limits limits)
        : device_(rstd::move(device)), queue_(rstd::move(queue)), limits_(limits) {}

public:
    // The browser owns the device and reports asynchronous errors and loss.
    static auto open(GPUDevice device) -> Result<DeviceSession, JsError> {
        auto         queue  = rstd_try(device.queue());
        auto         limits = rstd_try(device.limits());
        const Limits values { rstd_try(limits.max_texture_dimension2d()),
                              rstd_try(limits.max_texture_array_layers()),
                              rstd_try(limits.max_buffer_size()),
                              rstd_try(limits.max_color_attachments()),
                              rstd_try(limits.max_vertex_buffers()),
                              rstd_try(limits.max_vertex_attributes()),
                              rstd_try(limits.max_vertex_buffer_array_stride()),
                              rstd_try(limits.max_bind_groups()),
                              rstd_try(limits.max_compute_workgroups_per_dimension()) };
        return Ok(DeviceSession(rstd::move(device), rstd::move(queue), values));
    }

    auto same(const GPUDevice& device) const -> bool {
        return device_.value().same_value(device.value());
    }
    auto same(const DeviceSession& session) const -> bool { return same(session.device()); }
    auto device() const -> const GPUDevice& { return device_; }
    auto queue() const -> const GPUQueue& { return queue_; }
    auto max_extent() const -> u32 { return limits_.extent; }
    auto max_texture_array_layers() const -> u32 { return limits_.array_layers; }
    auto max_buffer_size() const -> u64 { return limits_.buffer; }
    auto max_color_attachments() const -> u32 { return limits_.color_attachments; }
    auto max_vertex_buffers() const -> u32 { return limits_.vertex_buffers; }
    auto max_vertex_attributes() const -> u32 { return limits_.vertex_attributes; }
    auto max_vertex_buffer_array_stride() const -> u32 { return limits_.vertex_stride; }
    auto max_bind_groups() const -> u32 { return limits_.bind_groups; }
    auto max_compute_workgroups_per_dimension() const -> u32 { return limits_.workgroups; }
};

class Surface {
    GPUCanvasContext context_;
    GPUTextureFormat format_;
    u32              usage_;

    Surface(GPUCanvasContext context, GPUTextureFormat format, u32 usage)
        : context_(rstd::move(context)), format_(format), usage_(usage) {}

public:
    static auto configure(const DeviceSession& session, GPUCanvasContext context,
                          GPUTextureFormat   format,
                          GPUCanvasAlphaMode alpha = GPUCanvasAlphaMode::Opaque,
                          u32                usage = GPUTextureUsage::RENDER_ATTACHMENT)
        -> Result<Surface, JsError> {
        GPUCanvasConfiguration config;
        config.device(session.device()).format(format).alpha_mode(alpha).usage(usage);
        rstd_try(context.configure(config));
        return Ok(Surface(rstd::move(context), format, usage));
    }
    auto format() const -> GPUTextureFormat { return format_; }
    auto usage() const -> u32 { return usage_; }
    auto acquire_texture() const -> Result<GPUTexture, JsError> {
        return context_.get_current_texture();
    }
    auto acquire() const -> Result<GPUTextureView, JsError> {
        auto texture = rstd_try(acquire_texture());
        return texture.create_view();
    }
    auto close() -> Result<empty, JsError> { return context_.unconfigure(); }
};
} // namespace vrento::webgpu
