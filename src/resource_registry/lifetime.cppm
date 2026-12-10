export module vrento:resource_registry.lifetime;
import rstd;
import :vulkan.api;
import :vulkan.device_session;
import :texture.core;

import :resource_registry.prepared;

export namespace vrento::resource_registry
{

using namespace rstd::prelude;

struct RegistryBufferOwner {
    vulkan::DeviceSession                    session;
    rstd::sync::Mutex<vulkan::BufferManager> manager;

    explicit RegistryBufferOwner(vulkan::DeviceSession device_session)
        : session(rstd::move(device_session)), manager(session.device()) {}
};

struct FrameSubmissionLease {
    rstd::sync::Arc<RegistryBufferOwner> buffer_owner;
    PreparedResourceLeases               resources;
    texture::SubmissionReceipt           receipt;
    struct Uploads {
        vulkan::RecordedBufferUploads          recorded_buffers;
        Option<vulkan::BufferUploadBatchLease> buffer_uploads;
        bool                                   prepared {}, recorded {};
    };
    rstd::sync::Mutex<Uploads> uploads;

    FrameSubmissionLease(rstd::sync::Arc<RegistryBufferOwner> owner,
                         PreparedResourceLeases prepared, texture::SubmissionReceipt submitted)
        : buffer_owner(rstd::move(owner)),
          resources(rstd::move(prepared)),
          receipt(rstd::move(submitted)) {}
};

} // namespace vrento::resource_registry

export namespace vrento::resource_registry
{
struct RegistryBufferBackend {
    const RegistryBufferOwner& owner;
};
} // namespace vrento::resource_registry

export namespace rstd
{
template<>
struct Impl<vrento::vulkan::BufferBackend, vrento::resource_registry::RegistryBufferBackend>
    : ImplBase<vrento::resource_registry::RegistryBufferBackend> {
    auto AllocateBuffer(const vrento::vulkan::BufferAllocationRequest& request)
        -> Result<vrento::vulkan::BufferAllocation, vrento::vulkan::BackendError> {
        return self().owner.manager.lock().unwrap()->TryAllocate(request);
    }
    auto QueueBufferWrite(ref<vrento::vulkan::BufferAllocation> allocation, slice<u8> content,
                          VkDeviceSize destination_offset)
        -> Result<vrento::vulkan::BufferUploadTicket, vrento::vulkan::BackendError> {
        auto manager = self().owner.manager.lock().unwrap();
        auto backend = dyn<vrento::vulkan::BufferBackend>::from_ref(*manager);
        return backend.as_mut_ref()->QueueBufferWrite(allocation, content, destination_offset);
    }
    auto QueueBufferZero(ref<vrento::vulkan::BufferAllocation> allocation)
        -> Result<vrento::vulkan::BufferUploadTicket, vrento::vulkan::BackendError> {
        return self().owner.manager.lock().unwrap()->TryQueueZero(*allocation);
    }
};
} // namespace rstd
