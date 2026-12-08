module;
#include <vulkan/vk_platform.h>
export module vrento:vulkan.device_session;
export import :vulkan.api;
export import :resource_registry.graphics;
import :vulkan.memory_usage;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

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
    static auto          from(DeviceSessionStage stage, BackendError error) -> DeviceSessionError {
        auto native = error.cause.native();
        return { stage, native, Some(rstd::move(error)) };
    }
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
    // The registries are only accessed by their graphics owner.
    struct GraphicsOwner {
        mutable GraphicsResources resources;
    };
    struct State {
        rstd::uint64_t                    epoch {};
        Atomic<u32>                       errors {};
        // Surface changes require retirement of the previous presentation users.
        mutable Option<Box<dyn<SurfaceLifetime>>> native_surface;
        Option<Box<vvk::HostAllocator>>    host_allocator;
        Instance                          instance;
        vvk::DebugUtilsMessenger          debug;
        Device                            device;
        GraphicsOwner                     graphics;
        rstd::sync::Mutex<empty>          queue_access;
        ~State() {
            if (device.handle()) (void)device.handle().WaitIdle();
        }
        static VKAPI_ATTR VkBool32 VKAPI_CALL
        validation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                   const VkDebugUtilsMessengerCallbackDataEXT*, void* user) {
            if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
                static_cast<State*>(user)->errors.fetch_add(u32(1), Ordering::Relaxed);
            return VK_FALSE;
        }
    };
    rstd::sync::Arc<State> state_;
    Option<rstd::sync::Arc<GraphicsOwner>> graphics_;
    explicit DeviceSession(rstd::sync::Arc<State> state): state_(rstd::move(state)) {}

public:
    class QueueAccess {
        rstd::sync::Arc<State> owner_;
        rstd::sync::MutexGuard<empty> guard_;
        friend class DeviceSession;
        QueueAccess(rstd::sync::Arc<State> owner, rstd::sync::MutexGuard<empty> guard)
            : owner_(rstd::move(owner)), guard_(rstd::move(guard)) {}

    public:
        QueueAccess(const QueueAccess&) = delete;
        QueueAccess(QueueAccess&&) = default;
        auto operator=(const QueueAccess&) -> QueueAccess& = delete;
        auto operator=(QueueAccess&&) -> QueueAccess& = delete;
    };
    DeviceSession(const DeviceSession& other)
        : state_(other.state_.clone()), graphics_(other.graphics_.clone()) {}
    auto operator=(const DeviceSession& other) -> DeviceSession& {
        if (this != &other) {
            graphics_ = other.graphics_.clone();
            state_ = other.state_.clone();
        }
        return *this;
    }
    DeviceSession(DeviceSession&&)                    = default;
    auto operator=(DeviceSession&& other) -> DeviceSession& {
        if (this != &other) {
            graphics_ = rstd::move(other.graphics_);
            state_ = rstd::move(other.state_);
        }
        return *this;
    }

    static auto create(DeviceSessionOptions                        options = {},
                       Option<mut_ref<dyn<SessionSurfaceFactory>>> surface = None(),
                       Option<rstd::alloc::SharedAllocator> host_allocator = {})
        -> Result<DeviceSession, DeviceSessionError> {
        if (! options.extent.width || ! options.extent.height ||
            (! options.physical_device_uuid.is_empty() &&
             options.physical_device_uuid.len() != usize(VK_UUID_SIZE)))
            return Err(DeviceSessionError { DeviceSessionStage::Invalid });
        auto owner = rstd::sync::Arc<State>::make();
        auto state = owner.get_mut().unwrap();
        InstanceLayer layer { true, VALIDATION_LAYER_NAME };
        auto layers   = options.validation ? slice<InstanceLayer>::from_raw_parts(&layer, usize(1))
                                           : slice<InstanceLayer> {};
        Vec<Extension> requested_extensions;
        auto           instance_extensions = options.instance_extensions;
        const bool     present_timing = surface && options.swapchain.enable_present_timing;
        if (present_timing || options.validation) {
            requested_extensions.extend_from_slice(instance_extensions);
            if (present_timing)
                requested_extensions.push({ false, "VK_KHR_get_surface_capabilities2"_str });
            if (options.validation)
                requested_extensions.push({ true, "VK_EXT_debug_utils"_str });
            instance_extensions = requested_extensions.as_slice();
        }
        auto instance = Instance::TryCreate(
            state->instance, instance_extensions, layers, options.api_version);
        if (instance.is_err())
            return Err(
                DeviceSessionError::from(DeviceSessionStage::Instance, instance.unwrap_err()));
        if (options.validation) {
            VkDebugUtilsMessengerCreateInfoEXT info {
                VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT
            };
            info.messageSeverity              = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            info.messageType                  = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                                VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
            info.pfnUserCallback              = State::validation;
            info.pUserData                    = &*state;
            const auto&              instance = state->instance.inst();
            VkDebugUtilsMessengerEXT handle {};
            auto                     result = instance.Dispatch().vkCreateDebugUtilsMessengerEXT(
                *instance, &info, nullptr, &handle);
            if (result != VK_SUCCESS)
                return Err(DeviceSessionError::from(
                    DeviceSessionStage::Instance,
                    { "create validation messenger"_Str, BackendCause::Native(result) }));
            state->debug = vvk::DebugUtilsMessenger(handle, *instance, instance.Dispatch());
        }
        if (surface) {
            auto created = (*surface)->create(state->instance.inst());
            if (created.is_err()) return Err(created.unwrap_err());
            auto native = created.unwrap();
            if (! native.handle) return Err(DeviceSessionError { DeviceSessionStage::Surface });
            state->native_surface = Some(rstd::move(native.lifetime));
            state->instance.setSurface(native.handle);
        }
        Vec<Extension> extensions;
        extensions.push({ false, "VK_EXT_shader_demote_to_helper_invocation"_str });
        extensions.push({ false, "VK_KHR_shader_float_controls"_str });
        for (const auto& extension : options.device_extensions)
            extensions.push(Extension(extension));
        Option<BackendError> rejected;
        auto                 check = [&](const vvk::PhysicalDevice& gpu) {
            auto result =
                Device::ValidateGPU(gpu, extensions.as_slice(), *state->instance.surface());
            if (result.is_err()) {
                rejected = Some(result.unwrap_err());
                return false;
            }
            return true;
        };
        auto predicate = CheckGpuOp::from_ref(check);
        auto selected  = state->instance.TryChoosePhysicalDevice(predicate.as_mut_ref(),
                                                                 options.physical_device_uuid);
        if (selected.is_err()) {
            if (rejected)
                return Err(
                    DeviceSessionError::from(DeviceSessionStage::Device, rejected.take().unwrap()));
            return Err(DeviceSessionError::from(DeviceSessionStage::Device, selected.unwrap_err()));
        }
        if (state->instance.gpu().EffectiveApiVersion() >= VK_API_VERSION_1_1)
            extensions.push({ false, "VK_EXT_memory_budget"_str });
        Option<VkAllocationCallbacks> callbacks;
        if (host_allocator) {
            state->host_allocator = Some(Box<vvk::HostAllocator>::make(host_allocator.take().unwrap()));
            callbacks = Some((*state->host_allocator)->callbacks());
        }
        auto created = Device::TryCreate(state->instance,
                                         extensions.as_slice(),
                                         options.extent,
                                         state->device,
                                         options.swapchain,
                                         callbacks ? &*callbacks : nullptr);
        if (created.is_err())
            return Err(DeviceSessionError::from(DeviceSessionStage::Device, created.unwrap_err()));
        static rstd::uint64_t next_epoch = 1;
        state->epoch                     = __atomic_fetch_add(&next_epoch, 1, __ATOMIC_RELAXED);
        if (! state->epoch) rstd::panic("device session identity exhausted");
        auto cache = state->graphics.resources.pipelines.driver_cache().initialize(
            state->device, options.pipeline_cache_data);
        if (cache.is_err())
            return Err(DeviceSessionError { DeviceSessionStage::Device,
                                            cache.as_ref().unwrap_err().native,
                                            cache.unwrap_err().cause });
        return Ok(DeviceSession(rstd::move(owner)));
    }
    auto valid() const -> bool { return bool(state_); }
    auto lost() const -> bool { return valid() && state_->device.lost(); }
    // Driver estimates cover this process on device-local heaps. Fallback measures
    // this session's allocator blocks, including retained capacity.
    auto gpu_memory_usage() const -> Option<GpuMemoryUsage> {
        if (! valid() || lost()) return None();
        const auto& allocator = state_->device.memory_allocator();
        auto        usage     = allocator.device_local_memory_usage();
        if (! usage) return None();
        GpuMemoryUsage result { usage->usage_bytes, usage->budget_bytes };
        if (usage->source == vvk::MemoryBudgetSource::Driver)
            result.source = GpuMemorySource::Driver;
        result.swapchain_pixel_bytes = state_->device.swapchain_image_pixel_bytes();
        if (auto memory = allocator.device_local_memory_breakdown()) {
            const auto&        tags = memory->occupied_bytes_by_tag;
            GpuMemoryBreakdown breakdown { .block_bytes = memory->block_bytes,
                                           .images_bytes = tags[image_memory_tag],
                                           .glyph_atlas_bytes = tags[glyph_atlas_memory_tag],
                                           .render_targets_bytes = tags[render_target_memory_tag],
                                           .main_render_targets_bytes = tags[main_render_target_memory_tag],
                                           .buffers_bytes = tags[buffer_memory_tag] };
            VkDeviceSize       occupied {};
            for (auto bytes : tags) occupied += bytes;
            breakdown.unclassified_bytes = occupied - breakdown.images_bytes -
                                           breakdown.glyph_atlas_bytes -
                                           breakdown.render_targets_bytes -
                                           breakdown.main_render_targets_bytes - breakdown.buffers_bytes;
            breakdown.pool_free_bytes    = breakdown.block_bytes - occupied;
            if (result.source == GpuMemorySource::Allocator)
                result.usage_bytes = breakdown.block_bytes;
            result.breakdown = Some(breakdown);
        }
        return Some(result);
    }
    // Pass only results observed from operations on this logical device.
    auto observe_result(VkResult result) const -> VkResult {
        return valid() ? state_->device.observe_result(result) : result;
    }
    // Native queue users must hold this guard during queue operations.
    auto queue_access() const -> QueueAccess {
        return QueueAccess(state_.clone(), state_->queue_access.lock().unwrap());
    }
    auto wait_idle() const -> VkResult {
        if (! valid()) return VK_ERROR_INITIALIZATION_FAILED;
        auto access = queue_access();
        return observe_result(device().handle().WaitIdle());
    }
    auto device() const -> const Device& { return state_->device; }
    auto graphics_resources() const -> GraphicsResources& {
        return (graphics_ ? **graphics_ : state_->graphics).resources;
    }
    // Each registry remains thread-confined; the device, textures and queue guard remain shared.
    auto with_isolated_graphics() const -> Result<DeviceSession, DeviceSessionError> {
        if (! valid()) return Err(DeviceSessionError { DeviceSessionStage::Invalid });
        if (lost()) return Err(DeviceSessionError { DeviceSessionStage::Lost, VK_ERROR_DEVICE_LOST });
        DeviceSession copy(state_.clone());
        copy.graphics_ = Some(rstd::sync::Arc<GraphicsOwner>::make());
        auto initialized = copy.graphics_resources().pipelines.driver_cache().initialize(device(), {});
        if (initialized.is_err())
            return Err(DeviceSessionError { DeviceSessionStage::Device,
                                            initialized.as_ref().unwrap_err().native,
                                            initialized.unwrap_err().cause });
        return Ok(rstd::move(copy));
    }
    auto instance_owner() const -> const Instance& { return state_->instance; }
    auto instance() const -> VkInstance { return *state_->instance.inst(); }
    auto epoch() const -> rstd::uint64_t { return state_->epoch; }
    auto has_surface() const -> bool { return valid() && bool(state_->instance.surface()); }
    // The surface owner must first retire every swapchain and presentation user.
    void release_surface() {
        if (! valid()) return;
        state_->device.clear_swapchain();
        state_->instance.replace_surface(VK_NULL_HANDLE);
        // Shared sessions retain the native window after swapchain retirement.
    }
    // The caller must retire every swapchain and presentation user first.
    void detach_surface() {
        if (! valid()) return;
        state_->device.clear_swapchain();
        state_->instance.replace_surface(VK_NULL_HANDLE);
        state_->native_surface = None();
    }
    auto attach_surface(mut_ref<dyn<SessionSurfaceFactory>> factory, VkExtent2D extent,
                        SwapchainOptions options = {}) -> Result<empty, DeviceSessionError> {
        if (lost())
            return Err(DeviceSessionError { DeviceSessionStage::Lost, VK_ERROR_DEVICE_LOST });
        if (! valid() || has_surface() || ! extent.width || ! extent.height)
            return Err(DeviceSessionError { DeviceSessionStage::Invalid });
        if (! state_->instance.inst().Dispatch().capabilities.surface ||
            ! state_->device.handle().Dispatch().capabilities.swapchain)
            return Err(DeviceSessionError::from(
                DeviceSessionStage::Surface,
                { "attach surface"_Str, BackendCause::Unsupported("surface/swapchain"_Str) }));
        auto created = factory->create(state_->instance.inst());
        if (created.is_err()) return Err(created.unwrap_err());
        auto native = created.unwrap();
        if (! native.handle) return Err(DeviceSessionError { DeviceSessionStage::Surface });
        state_->native_surface = Some(rstd::move(native.lifetime));
        state_->instance.replace_surface(native.handle);
        bool supported {};
        auto result = observe_result(state_->device.gpu().GetSurfaceSupportKHR(
            state_->device.present_queue().family_index, native.handle, supported));
        if (result == VK_SUCCESS && supported)
            result = observe_result(
                state_->device.replace_swapchain(native.handle, extent, options));
        else if (result == VK_SUCCESS)
            result = VK_ERROR_FEATURE_NOT_PRESENT;
        if (result != VK_SUCCESS) {
            detach_surface();
            return Err(DeviceSessionError { result == VK_ERROR_DEVICE_LOST
                                                ? DeviceSessionStage::Lost
                                                : DeviceSessionStage::Surface,
                                            result });
        }
        return Ok(empty {});
    }
    auto validation_errors() const -> unsigned {
        return state_->errors.load(Ordering::Relaxed).to_primitive();
    }
    auto surface_extent(VkExtent2D requested) const -> Result<VkExtent2D, DeviceSessionError> {
        if (lost())
            return Err(DeviceSessionError{DeviceSessionStage::Lost, VK_ERROR_DEVICE_LOST});
        if (!has_surface())
            return Err(DeviceSessionError{DeviceSessionStage::Invalid});
        auto extent = Swapchain::SurfaceExtent(device().gpu(), *state_->instance.surface(), requested);
        if (extent.is_err()) {
            auto result = observe_result(extent.unwrap_err());
            return Err(DeviceSessionError{result == VK_ERROR_DEVICE_LOST ? DeviceSessionStage::Lost
                                                                         : DeviceSessionStage::Surface,
                                          result});
        }
        return Ok(extent.unwrap());
    }
    // The surface owner must retire all swapchain users before calling this method.
    auto resize_surface(VkExtent2D extent, SwapchainOptions options)
        -> Result<empty, DeviceSessionError> {
        if (lost())
            return Err(DeviceSessionError { DeviceSessionStage::Lost, VK_ERROR_DEVICE_LOST });
        if (! valid() || ! has_surface() || ! extent.width || ! extent.height)
            return Err(DeviceSessionError { DeviceSessionStage::Invalid });
        auto result = observe_result(
            state_->device.replace_swapchain(*state_->instance.surface(), extent, options));
        if (result != VK_SUCCESS)
            return Err(DeviceSessionError { result == VK_ERROR_DEVICE_LOST
                                                ? DeviceSessionStage::Lost
                                                : DeviceSessionStage::Surface,
                                            result });
        return Ok(empty {});
    }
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
