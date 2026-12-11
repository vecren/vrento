export module vrento:vulkan.device_session;
export import :vulkan.api;
export import :resource_registry.graphics;
import rstd;

using namespace rstd::prelude;

export namespace vrento::vulkan
{

enum class DeviceSessionStage
{
    Invalid,
    Instance,
    Surface,
    Device,
    Lost
};
struct DeviceSessionError {
    DeviceSessionStage   stage;
    VkResult             result { VK_SUCCESS };
    Option<BackendError> cause;
    static auto          from(DeviceSessionStage stage, BackendError error) -> DeviceSessionError;
};
using SurfaceLifetime = rstd::any::Any;
struct GraphicsResources {
    resource_registry::DescriptorLayoutRegistry descriptors;
    resource_registry::DescriptorSystem         descriptor_snapshots;
    resource_registry::PipelineLayoutRegistry   layouts;
    resource_registry::RenderPassRegistry       passes;
    resource_registry::PipelineRegistry         pipelines;
    rstd::sync::Mutex<vvk::DescriptorRecycler>  transient_descriptors;
};
struct SessionSurface {
    VkSurfaceKHR handle { VK_NULL_HANDLE };
    // Instance owns the VkSurfaceKHR; this owner retains its native window.
    Box<dyn<SurfaceLifetime>> lifetime;
};
struct SessionSurfaceFactory {
    using Trait                  = SessionSurfaceFactory;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = SessionSurfaceFactory;

        auto create(const vvk::Instance& instance) -> Result<SessionSurface, DeviceSessionError> {
            return rstd::trait_call<0>(this, instance);
        }
    };

    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::create>;
};
struct DeviceSessionOptions {
    slice<Extension>     instance_extensions;
    slice<Extension>     device_extensions;
    slice<rstd::uint8_t> physical_device_uuid;
    rstd::uint32_t       api_version { WP_VULKAN_VERSION };
    VkExtent2D           extent { 1, 1 };
    SwapchainOptions     swapchain {};
    bool                 validation {};
    slice<u8>            pipeline_cache_data {};
};

enum class GpuMemorySource
{
    Driver,
    Allocator
};
struct GpuMemoryBreakdown {
    VkDeviceSize block_bytes {}, images_bytes {}, glyph_atlas_bytes {}, render_targets_bytes {};
    VkDeviceSize main_render_targets_bytes {};
    VkDeviceSize buffers_bytes {}, unclassified_bytes {}, pool_free_bytes {};
};
struct GpuMemoryUsage {
    VkDeviceSize         usage_bytes {};
    Option<VkDeviceSize> budget_bytes;
    GpuMemorySource      source { GpuMemorySource::Allocator };
    // Device-local blocks owned by the session allocator.
    Option<GpuMemoryBreakdown> breakdown;
    // Swapchain image payload, excluding layout padding and driver overhead.
    VkDeviceSize swapchain_pixel_bytes {};
};

class DeviceSession {
    struct GraphicsOwner;
    struct State;
    rstd::sync::Arc<State>                 state_;
    Option<rstd::sync::Arc<GraphicsOwner>> graphics_;
    explicit DeviceSession(rstd::sync::Arc<State> state);

public:
    class QueueAccess {
        rstd::sync::Arc<State>        owner_;
        rstd::sync::MutexGuard<empty> guard_;
        friend class DeviceSession;
        QueueAccess(rstd::sync::Arc<State> owner, rstd::sync::MutexGuard<empty> guard);

    public:
        QueueAccess(const QueueAccess&) = delete;
        QueueAccess(QueueAccess&&) noexcept;
        ~QueueAccess();
        auto operator=(const QueueAccess&) -> QueueAccess& = delete;
        auto operator=(QueueAccess&&) -> QueueAccess&      = delete;
    };
    DeviceSession(const DeviceSession& other);
    auto operator=(const DeviceSession& other) -> DeviceSession&;
    DeviceSession(DeviceSession&&) noexcept;
    ~DeviceSession();
    auto operator=(DeviceSession&& other) -> DeviceSession&;

    static auto create(DeviceSessionOptions                        options            = {},
                       Option<mut_ref<dyn<SessionSurfaceFactory>>> surface            = None(),
                       Option<rstd::alloc::SharedAllocator>        host_allocator     = {},
                       rstd::alloc::SharedAllocator                graphics_allocator = {})
        -> Result<DeviceSession, DeviceSessionError>;
    auto valid() const -> bool { return bool(state_); }
    auto lost() const -> bool;
    // Driver estimates cover this process on device-local heaps. Fallback measures
    // this session's allocator blocks, including retained capacity.
    auto gpu_memory_usage() const -> Option<GpuMemoryUsage>;
    // Pass only results observed from operations on this logical device.
    auto observe_result(VkResult result) const -> VkResult;
    // Native queue users must hold this guard during queue operations.
    auto queue_access() const -> QueueAccess;
    auto wait_idle() const -> VkResult;
    auto device() const -> const Device&;
    auto graphics_resources() const -> GraphicsResources&;
    // Each registry remains thread-confined; the device, textures and queue guard remain shared.
    auto with_isolated_graphics() const -> Result<DeviceSession, DeviceSessionError>;
    auto instance_owner() const -> const Instance&;
    auto instance() const -> VkInstance;
    auto epoch() const -> rstd::uint64_t;
    auto has_surface() const -> bool;
    // The surface owner must first retire every swapchain and presentation user.
    void release_surface();
    // The caller must retire every swapchain and presentation user first.
    void detach_surface();
    auto attach_surface(mut_ref<dyn<SessionSurfaceFactory>> factory, VkExtent2D extent,
                        SwapchainOptions options = {}) -> Result<empty, DeviceSessionError>;
    auto validation_errors() const -> unsigned;
    auto surface_extent(VkExtent2D requested) const -> Result<VkExtent2D, DeviceSessionError>;
    // The surface owner must retire all swapchain users before calling this method.
    auto resize_surface(VkExtent2D extent, SwapchainOptions options)
        -> Result<empty, DeviceSessionError>;
};
} // namespace vrento::vulkan

export namespace rstd
{
template<>
struct Impl<fmt::Display, vrento::vulkan::DeviceSessionError>
    : ImplBase<vrento::vulkan::DeviceSessionError> {
    auto fmt(fmt::Formatter& f) const -> bool {
        return f.write_fmt(fmt::Arguments::make("device session stage={} result={}",
                                                int(this->self().stage),
                                                int(this->self().result)));
    }
};
template<>
struct Impl<fmt::Debug, vrento::vulkan::DeviceSessionError>
    : ImplBase<vrento::vulkan::DeviceSessionError> {
    auto fmt(fmt::Formatter& f) const -> bool { return as<fmt::Display>(this->self()).fmt(f); }
};
template<>
struct Impl<error::Error, vrento::vulkan::DeviceSessionError>
    : ImplBase<vrento::vulkan::DeviceSessionError> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        const auto& e = this->self();
        return e.cause ? Some(dyn<error::Error>::from_ref(*e.cause)) : None<error::ErrorRef>();
    }
};
} // namespace rstd
