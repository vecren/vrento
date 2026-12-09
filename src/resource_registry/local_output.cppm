export module vrento:resource_registry.local_output;
import rstd;
import :vulkan.device_session;
import :resource.error;

namespace vrento::vulkan
{
class TextureContext;
} // namespace vrento::vulkan

export namespace vrento::resource_registry
{

using namespace rstd::prelude;

auto CreateSessionHeadlessOutput(vulkan::DeviceSession session, unsigned width, unsigned height)
    -> Result<ExSwapchainOwner, resource::ResourceError>;

auto CreateSessionLocalOutput(vulkan::TextureContext& context, unsigned width, unsigned height,
                              VkImageTiling tiling)
    -> Result<ExSwapchainOwner, resource::ResourceError>;

} // namespace vrento::resource_registry
