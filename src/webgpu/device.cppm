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
    GPUDevice device_;
    GPUQueue  queue_;
    u32       extent_limit_;
    u64       buffer_limit_;

    DeviceSession(GPUDevice device, GPUQueue queue, u32 extent, u64 buffer)
        : device_(rstd::move(device)),
          queue_(rstd::move(queue)),
          extent_limit_(extent),
          buffer_limit_(buffer) {}

public:
    // The browser owns the device and reports asynchronous errors and loss.
    static auto open(GPUDevice device) -> Result<DeviceSession, JsError> {
        auto       queue  = rstd_try(device.queue());
        auto       limits = rstd_try(device.limits());
        const auto extent = rstd_try(limits.max_texture_dimension2d());
        const auto buffer = rstd_try(limits.max_buffer_size());
        return Ok(DeviceSession(rstd::move(device), rstd::move(queue), extent, buffer));
    }

    auto device() const -> const GPUDevice& { return device_; }
    auto queue() const -> const GPUQueue& { return queue_; }
    auto max_extent() const -> u32 { return extent_limit_; }
    auto max_buffer_size() const -> u64 { return buffer_limit_; }
};

class Surface {
    GPUCanvasContext context_;
    GPUTextureFormat format_;

    Surface(GPUCanvasContext context, GPUTextureFormat format)
        : context_(rstd::move(context)), format_(format) {}

public:
    static auto configure(const DeviceSession& session, GPUCanvasContext context,
                          GPUTextureFormat   format,
                          GPUCanvasAlphaMode alpha = GPUCanvasAlphaMode::Opaque)
        -> Result<Surface, JsError> {
        GPUCanvasConfiguration config;
        config.device(session.device()).format(format).alpha_mode(alpha);
        rstd_try(context.configure(config));
        return Ok(Surface(rstd::move(context), format));
    }
    auto format() const -> GPUTextureFormat { return format_; }
    auto acquire() const -> Result<GPUTextureView, JsError> {
        auto texture = rstd_try(context_.get_current_texture());
        return texture.create_view();
    }
    auto close() -> Result<empty, JsError> { return context_.unconfigure(); }
};
} // namespace vrento::webgpu
