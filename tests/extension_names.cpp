#include <rstd/macro.hpp>
#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import vrento;

#include "../src/vulkan/impl/ExtensionNames.hpp"
#include "../src/vulkan/impl/IncrementalPresent.hpp"

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::BTreeSet;
using rstd::ffi::CString;
using vrento::vulkan::Extension;
using vrento::vulkan::detail::SelectExtensionNames;

namespace vrento_test::extension_names
{
TEST(ExtensionNames, Selection) {
    auto supported = BTreeSet<String>::make();
    supported.insert("VK_test_b"_Str);
    supported.insert("VK_test_a"_Str);
    Vec<CString> owned;
    {
        auto                dynamic_name = "VK_test_b"_Str;
        array<Extension, 4> requested {
            Extension { true, dynamic_name.as_str() },
            Extension { false, "VK_test_missing"_str },
            Extension { false, "VK_test_a"_str },
            Extension { true, "VK_test_b"_str },
        };
        auto selected = SelectExtensionNames(supported, requested.as_slice()).unwrap();
        rstd_assert(selected.len() == usize(2));
        owned = selected.clone();
    }
    rstd_assert(owned[usize()].as_ref().to_str().unwrap() == "VK_test_a"_str);
    rstd_assert(owned[usize(1)].as_ref().to_str().unwrap() == "VK_test_b"_str);
    rstd_assert(owned[usize()].as_ptr()[9] == '\0');

    array<Extension, 2> missing {
        Extension { true, "VK_test_first_missing"_str },
        Extension { true, "VK_test_second_missing"_str },
    };
    auto rejected = SelectExtensionNames(supported, missing.as_slice());
    rstd_assert(rejected.is_err());
    rstd_assert(rejected.unwrap_err() == "VK_test_first_missing"_str);
    rstd_assert(SelectExtensionNames(supported, {}).unwrap().is_empty());

    supported.insert("invalid\0name"_Str);
    array<Extension, 1> embedded_nul { Extension { true, "invalid\0name"_str } };
    rstd_assert(SelectExtensionNames(supported, embedded_nul.as_slice()).is_err());

    vrento::vulkan::Instance instance;
    vrento::vulkan::Device   device;
    rstd_assert(instance.enabled_extensions().is_empty());
    rstd_assert(device.enabled_instance_extensions().is_empty());
    rstd_assert(device.enabled_device_extensions().is_empty());
    rstd_assert(! instance.supportExt("VK_test_a"_str));
    rstd_assert(! instance.supportLayer("VK_test_a"_str));
    rstd_assert(! device.supportExt("VK_test_a"_str));

    int  calls = 0;
    auto check = [count = 0, &calls](const vvk::PhysicalDevice&) mutable {
        calls = ++count;
        return true;
    };
    auto callback = vrento::vulkan::CheckGpuOp::from_ref(check);
    rstd_assert(callback.as_mut_ref()->operator()(vvk::PhysicalDevice {}));
    rstd_assert(calls == 1);
    rstd_assert(callback.as_mut_ref()->operator()(vvk::PhysicalDevice {}));
    rstd_assert(calls == 2);
}

TEST(ExtensionNames, SwapchainMaintenance) {
    using vrento::vulkan::detail::SelectSwapchainMaintenance;
    rstd_assert(! SelectSwapchainMaintenance(false, false, false, false).unwrap());
    rstd_assert(! SelectSwapchainMaintenance(true, false, false, true).unwrap());
    rstd_assert(! SelectSwapchainMaintenance(true, false, true, false).unwrap());
    rstd_assert(SelectSwapchainMaintenance(true, false, true, true).unwrap());
    rstd_assert(SelectSwapchainMaintenance(true, true, false, true).is_err());
    rstd_assert(SelectSwapchainMaintenance(true, true, true, false).is_err());
    rstd_assert(SelectSwapchainMaintenance(true, true, true, true).unwrap());
}

TEST(ExtensionNames, SurfaceMaintenanceDependencies) {
    using vrento::vulkan::detail::SelectInstanceExtensionNames;
    auto supported = BTreeSet<String>::make();
    supported.insert("VK_KHR_surface"_Str);
    supported.insert("VK_EXT_surface_maintenance1"_Str);
    array<Extension, 3> requested {
        Extension { true, "VK_KHR_surface"_str },
        Extension { false, "VK_KHR_get_surface_capabilities2"_str },
        Extension { false, "VK_EXT_surface_maintenance1"_str },
    };
    auto without_dependency =
        SelectInstanceExtensionNames(supported, requested.as_slice()).unwrap();
    rstd_assert(without_dependency.len() == usize(1));
    requested[usize(2)].required = true;
    rstd_assert(SelectInstanceExtensionNames(supported, requested.as_slice()).is_err());
    supported.insert("VK_KHR_get_surface_capabilities2"_Str);
    rstd_assert(SelectInstanceExtensionNames(supported, requested.as_slice()).unwrap().len() ==
                usize(3));
    array<Extension, 2> no_surface {
        Extension { false, "VK_KHR_get_surface_capabilities2"_str },
        Extension { false, "VK_EXT_surface_maintenance1"_str },
    };
    rstd_assert(SelectInstanceExtensionNames(supported, no_surface.as_slice()).unwrap().is_empty());
    no_surface[usize()].required = true;
    rstd_assert(SelectInstanceExtensionNames(supported, no_surface.as_slice()).is_err());
}

TEST(IncrementalPresent, OptionalDeviceExtension) {
    using vrento::vulkan::detail::SelectDeviceExtensionNames;
    const auto swapchain           = "VK_KHR_swapchain"_str;
    const auto incremental_present = "VK_KHR_incremental_present"_str;
    auto       supported           = BTreeSet<String>::make();
    supported.insert(String::make(swapchain));
    array<Extension, 1> requested { Extension { true, swapchain } };

    auto fallback =
        SelectDeviceExtensionNames(supported, Vec<Extension>::from(requested.as_slice()), true)
            .unwrap();
    rstd_assert(fallback.len() == usize(1));
    rstd_assert(fallback[usize()].as_ref().to_str().unwrap() == swapchain);

    supported.insert(String::make(incremental_present));
    auto enabled =
        SelectDeviceExtensionNames(supported, Vec<Extension>::from(requested.as_slice()), true)
            .unwrap();
    rstd_assert(enabled.len() == usize(2));
    rstd_assert(enabled[usize()].as_ref().to_str().unwrap() == incremental_present);

    auto offscreen =
        SelectDeviceExtensionNames(supported, Vec<Extension>::from(requested.as_slice()), false)
            .unwrap();
    rstd_assert(offscreen.len() == usize(1));
    rstd_assert(offscreen[usize()].as_ref().to_str().unwrap() == swapchain);

    array<Extension, 1> standalone { Extension { false, incremental_present } };
    rstd_assert(
        SelectDeviceExtensionNames(supported, Vec<Extension>::from(standalone.as_slice()), true)
            .unwrap()
            .is_empty());
}

TEST(IncrementalPresent, IdentityTransforms) {
    using vrento::vulkan::detail::CanUseIncrementalPresent;
    constexpr auto identity = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    constexpr auto rotated  = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    rstd_assert(CanUseIncrementalPresent(true, identity, identity));
    rstd_assert(! CanUseIncrementalPresent(false, identity, identity));
    rstd_assert(! CanUseIncrementalPresent(true, identity, rotated));
    rstd_assert(! CanUseIncrementalPresent(true, rotated, identity));
    rstd_assert(! CanUseIncrementalPresent(true, rotated, rotated));
}

TEST(IncrementalPresent, HeadlessSurface) {
    using namespace vrento::vulkan;
    Instance            instance;
    array<Extension, 2> instance_extensions {
        Extension { false, "VK_KHR_surface"_str },
        Extension { false, "VK_EXT_headless_surface"_str },
    };
    if (Instance::TryCreate(instance, instance_extensions.as_slice(), {}).is_err())
        GTEST_SKIP() << "Vulkan unavailable";
    if (! instance.supportExt("VK_EXT_headless_surface"_str))
        GTEST_SKIP() << "VK_EXT_headless_surface unavailable";

    const auto& dispatch       = instance.inst().Dispatch();
    const auto  create_surface = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
        dispatch.resolver(dispatch.instance, "vkCreateHeadlessSurfaceEXT"));
    rstd_assert(create_surface);
    VkHeadlessSurfaceCreateInfoEXT info { VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    VkSurfaceKHR                   surface {};
    rstd_assert(create_surface(*instance.inst(), &info, nullptr, &surface) == VK_SUCCESS);
    instance.setSurface(surface);

    array<Extension, 1> device_extensions { Extension { true, "VK_KHR_swapchain"_str } };
    auto                check = [&](const vvk::PhysicalDevice& gpu) {
        return Device::CheckGPU(gpu, device_extensions.as_slice(), surface);
    };
    auto predicate = CheckGpuOp::from_ref(check);
    if (instance.TryChoosePhysicalDevice(predicate.as_mut_ref()).is_err())
        GTEST_SKIP() << "No GPU supports headless presentation";

    Device device;
    Device::TryCreate(instance, device_extensions.as_slice(), { 32, 32 }, device).unwrap();
    const auto extension  = "VK_KHR_incremental_present"_str;
    const bool advertised = device.supportExt(extension);
    bool       enabled    = false;
    for (const auto& name : device.enabled_device_extensions())
        enabled |= name.as_ref().to_str().unwrap() == extension;
    rstd_assert(enabled == advertised);
    rstd_assert(device.capabilities().incremental_present == advertised);

    VkSurfaceCapabilitiesKHR caps {};
    rstd_assert(instance.gpu().GetSurfaceCapabilitiesKHR(surface, caps) == VK_SUCCESS);
    const bool expected =
        advertised && caps.currentTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    rstd_assert(device.swapchain().supports_incremental_present() == expected);
    rstd_assert(device.recreateSwapchainResult(surface, { 64, 64 }) == VK_SUCCESS);
    rstd_assert(device.swapchain().supports_incremental_present() == expected);
    device.releaseSwapchain();
    rstd_assert(! device.swapchain().supports_incremental_present());
}
} // namespace vrento_test::extension_names

namespace vrento_test::device_session
{
using namespace vrento::vulkan;

struct NativeWindow {
    int* dropped;

    explicit NativeWindow(int& count): dropped(&count) {}
    NativeWindow(const NativeWindow&) = delete;
    NativeWindow(NativeWindow&& other): dropped(other.dropped) { other.dropped = nullptr; }
    ~NativeWindow() {
        if (dropped) ++*dropped;
    }
};

struct SurfaceFactory {
    VkInstance instance {};
    int        dropped {};
    bool       fail { true };

    auto create(const vvk::Instance& value) -> Result<SessionSurface, DeviceSessionError> {
        instance = *value;
        if (fail)
            return Err(
                DeviceSessionError { DeviceSessionStage::Surface, VK_ERROR_OUT_OF_HOST_MEMORY });
        return Ok(SessionSurface { VK_NULL_HANDLE,
                                   Box<dyn<SurfaceLifetime>>::make(NativeWindow(dropped)) });
    }
};
} // namespace vrento_test::device_session

namespace rstd
{
template<>
struct Impl<vrento::vulkan::SessionSurfaceFactory, vrento_test::device_session::SurfaceFactory>
    : ImplBase<vrento_test::device_session::SurfaceFactory> {
    auto create(const vvk::Instance& instance)
        -> Result<vrento::vulkan::SessionSurface, vrento::vulkan::DeviceSessionError> {
        return this->self().create(instance);
    }
};
} // namespace rstd

namespace vrento_test::device_session
{
TEST(DeviceSession, InvalidOptions) {
    rstd_assert(DeviceSession::create({ .extent = { 0, 1 } }).unwrap_err().stage ==
                DeviceSessionStage::Invalid);
    rstd_assert(DeviceSession::create({ .extent = { 1, 0 } }).unwrap_err().stage ==
                DeviceSessionStage::Invalid);
    array<rstd::uint8_t, VK_UUID_SIZE - 1> uuid {};
    rstd_assert(
        DeviceSession::create({ .physical_device_uuid = uuid.as_slice() }).unwrap_err().stage ==
        DeviceSessionStage::Invalid);
}

TEST(DeviceSession, DefaultsAndSharedOwner) {
    Option<DeviceSession> retained;
    VkDevice              handle {};
    rstd::uint64_t        epoch {};
    {
        auto session = DeviceSession::create().unwrap();
        rstd_assert(session.valid() && ! session.has_surface());
        rstd_assert(! session.device().capabilities().incremental_present);
        rstd_assert(! session.device().swapchain().supports_incremental_present());
        for (const auto& name : session.device().enabled_device_extensions())
            rstd_assert(name.as_ref().to_str().unwrap() != "VK_KHR_incremental_present"_str);
        rstd_assert(session.instance_owner().api_version() == WP_VULKAN_VERSION);
        rstd_assert(session.instance() == *session.instance_owner().inst());
        rstd_assert(session.device().instance_handle() == session.instance());
        rstd_assert(session.device().instance_api_version() == WP_VULKAN_VERSION);
        handle     = *session.device().handle();
        epoch      = session.epoch();
        auto moved = rstd::move(session);
        rstd_assert(! session.valid() && moved.valid());
        auto copied = moved;
        copied      = moved;
        rstd_assert(&copied.device() == &moved.device());
        rstd_assert(&copied.instance_owner() == &moved.instance_owner());
        rstd_assert(copied.epoch() == epoch);
        retained = Some(rstd::move(copied));
    }
    rstd_assert(*retained->device().handle() == handle && retained->epoch() == epoch);
    rstd_assert(retained->wait_idle() == VK_SUCCESS);
    retained->release_surface();
    rstd_assert(retained->valid() && ! retained->has_surface());
}

TEST(DeviceSession, OptionalSwapchainMaintenanceWithoutSurface) {
    array<Extension, 1> extensions {
        Extension { false, "VK_EXT_swapchain_maintenance1"_str },
    };
    auto session = DeviceSession::create({ .device_extensions = extensions.as_slice() }).unwrap();
    rstd_assert(! session.device().capabilities().swapchain_maintenance1);
    for (const auto& name : session.device().enabled_device_extensions())
        rstd_assert(name.as_ref().to_str().unwrap() != "VK_EXT_swapchain_maintenance1"_str);
}

TEST(DeviceSession, SharedQueueAccess) {
    using Ordering                                  = rstd::sync::atomic::Ordering;
    using Entered                                   = rstd::sync::atomic::Atomic<u32>;
    auto                                    session = DeviceSession::create().unwrap();
    auto                                    entered = rstd::sync::Arc<Entered>::make(u32());
    Option<rstd::thread::JoinHandle<empty>> worker;
    {
        auto access = session.queue_access();
        worker =
            Some(rstd::thread::spawn([shared = DeviceSession(session), entered = entered.clone()] {
                     entered->store(u32(1), Ordering::Release);
                     auto access = shared.queue_access();
                     entered->store(u32(2), Ordering::Release);
                     return empty {};
                 }).unwrap());
        auto start = rstd::time::Instant::now();
        while (entered->load(Ordering::Acquire) == u32() &&
               start.elapsed().as_millis().to_primitive() < 5000)
            rstd::thread::yield_now();
        rstd_assert(entered->load(Ordering::Acquire) == u32(1));
    }
    rstd_assert(rstd::move(worker.take().unwrap()).join().is_ok());
    rstd_assert(entered->load(Ordering::Acquire) == u32(2));
}

TEST(DeviceSession, UuidAndApiVersion) {
    Instance probe;
    Instance::TryCreate(probe, {}, {}).unwrap();
    array<Extension, 1> extensions { Extension { true, "VK_KHR_timeline_semaphore"_str } };
    array<rstd::uint8_t, VK_UUID_SIZE> uuid {};
    auto                               api_version = WP_VULKAN_VERSION;
    bool                               found {};
    for (const auto& gpu : probe.inst().EnumeratePhysicalDevices()) {
        if (! Device::CheckGPU(gpu, extensions.as_slice(), VK_NULL_HANDLE)) continue;
        VkPhysicalDeviceIDProperties id { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2  properties { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                                  &id };
        gpu.GetProperties2KHR(properties);
        for (unsigned i = 0; i < VK_UUID_SIZE; ++i) uuid[usize(i)] = id.deviceUUID[i];
        api_version = properties.properties.apiVersion >= VK_API_VERSION_1_2 ? VK_API_VERSION_1_2
                                                                             : WP_VULKAN_VERSION;
        found       = true;
    }
    rstd_assert(found);
    auto session = DeviceSession::create({ .physical_device_uuid = uuid.as_slice(),
                                           .api_version          = api_version,
                                           .extent               = { 4, 8 },
                                           .validation           = true })
                       .unwrap();
    VkPhysicalDeviceIDProperties id { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
    VkPhysicalDeviceProperties2  properties { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
    session.device().gpu().GetProperties2KHR(properties);
    rstd_assert(uuid.as_slice() ==
                slice<rstd::uint8_t>::from_raw_parts(id.deviceUUID, usize(VK_UUID_SIZE)));
    rstd_assert(session.instance_owner().api_version() == api_version);
    rstd_assert(session.device().instance_api_version() == api_version);
    rstd_assert(session.device().out_extent().width == 4 &&
                session.device().out_extent().height == 8);
    rstd_assert(session.validation_errors() == 0);

    array<Extension, 1> unavailable { Extension { true, "VK_test_missing"_str } };
    rstd_assert(DeviceSession::create({ .device_extensions    = unavailable.as_slice(),
                                        .physical_device_uuid = uuid.as_slice() })
                    .unwrap_err()
                    .stage == DeviceSessionStage::Device);
}

TEST(DeviceSession, SurfaceFactoryFailures) {
    SurfaceFactory factory;
    auto           surface = dyn<SessionSurfaceFactory>::from_ref(factory);
    auto           failed  = DeviceSession::create({}, Some(surface.as_mut_ref())).unwrap_err();
    rstd_assert(factory.instance != VK_NULL_HANDLE);
    rstd_assert(failed.stage == DeviceSessionStage::Surface &&
                failed.result == VK_ERROR_OUT_OF_HOST_MEMORY);
    factory.fail = false;
    auto invalid = DeviceSession::create({}, Some(surface.as_mut_ref())).unwrap_err();
    rstd_assert(invalid.stage == DeviceSessionStage::Surface);
    rstd_assert(factory.dropped == 1);
}
} // namespace vrento_test::device_session
