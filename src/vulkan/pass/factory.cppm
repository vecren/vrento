export module vrento:vulkan.pass.factory;
export import :vulkan.pass.input;
export import :vulkan.pass.resources;
import rstd;

using rstd::sync::Arc;

export namespace vrento::vulkan
{
struct PassCompileContext {
    const DeviceSession&                  session;
    Option<Arc<GraphicsCompileResources>> graphics;
};

using PassFactory = pass::PassFactory<PassTypes>;
template<typename T, typename Backend>
using TypedPassFactory = pass::TypedPassFactory<PassTypes, T, Backend>;
} // namespace vrento::vulkan
