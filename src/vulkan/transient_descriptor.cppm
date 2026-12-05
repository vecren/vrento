export module vrento:vulkan.transient_descriptor;
import rstd;
import :vulkan.device_session;

using namespace rstd::prelude;

export namespace vrento::vulkan
{

class TransientDescriptorBatch;
inline auto acquire_transient_descriptors(const DeviceSession&, vvk::DescriptorPoolDemand)
    -> TransientDescriptorBatch;
inline void retain_transient_descriptors(texture::Submission&, TransientDescriptorBatch);

class TransientDescriptorBatch {
    DeviceSession        session_;
    vvk::DescriptorBatch batch_;

    TransientDescriptorBatch(DeviceSession session, vvk::DescriptorBatch batch)
        : session_(rstd::move(session)), batch_(rstd::move(batch)) {}

    static void release(const DeviceSession& session, vvk::DescriptorBatch batch, bool reusable) {
        auto recycler = session.graphics_resources().transient_descriptors.lock().unwrap();
        recycler->release(rstd::move(batch), reusable && ! session.lost());
    }

    friend auto acquire_transient_descriptors(const DeviceSession&, vvk::DescriptorPoolDemand)
        -> TransientDescriptorBatch;
    friend void retain_transient_descriptors(texture::Submission&, TransientDescriptorBatch);

    struct Retained;

public:
    TransientDescriptorBatch(TransientDescriptorBatch&&) = default;
    // Before any recording uses a set, transfer ownership to that submission.
    ~TransientDescriptorBatch() {
        if (session_.valid()) release(session_, rstd::move(batch_), true);
    }
    auto operator=(TransientDescriptorBatch&& other) -> TransientDescriptorBatch& {
        if (this != &other) {
            if (session_.valid()) release(session_, rstd::move(batch_), true);
            batch_   = rstd::move(other.batch_);
            session_ = rstd::move(other.session_);
        }
        return *this;
    }

    auto allocate(vvk::DescriptorSetKey key, VkDescriptorSet& set,
                  vvk::DescriptorAllocationCounts& counts) -> VkResult {
        const auto result = batch_.allocate(key, set, counts);
        if (result == VK_SUCCESS) return result;
        return session_.lost() ? VK_ERROR_DEVICE_LOST : session_.observe_result(result);
    }
};

inline auto transient_descriptor_layout(const resource_registry::DescriptorLayoutEntry& entry)
    -> vvk::DescriptorSetKey {
    return { *entry.layout, entry.handle.index.to_primitive(), entry.allocation_identity };
}

inline auto acquire_transient_descriptors(const DeviceSession&      session,
                                          vvk::DescriptorPoolDemand demand)
    -> TransientDescriptorBatch {
    if (! session.valid() || session.lost()) return TransientDescriptorBatch(session, {});
    const auto& device   = session.device().handle();
    auto        recycler = session.graphics_resources().transient_descriptors.lock().unwrap();
    return TransientDescriptorBatch(
        session,
        recycler->acquire(
            *device, vvk::DescriptorDeviceDispatch::FromDispatch(device.Dispatch()), demand));
}

} // namespace vrento::vulkan

namespace vrento::vulkan
{

struct TransientDescriptorBatch::Retained {
    DeviceSession              session;
    vvk::DescriptorBatch       batch;
    texture::SubmissionReceipt receipt;

    Retained(DeviceSession owner, vvk::DescriptorBatch sets, texture::SubmissionReceipt submission)
        : session(rstd::move(owner)), batch(rstd::move(sets)), receipt(rstd::move(submission)) {}
    Retained(Retained&&) = default;
    ~Retained() {
        if (! session.valid()) return;
        // TextureRecording destroys retained owners after freeing its command buffer.
        release(session, rstd::move(batch), receipt.cancelled() || receipt.submitted());
    }
};

} // namespace vrento::vulkan

export namespace vrento::vulkan
{

// Transfer before recording descriptor use, to a native submission on the same device.
inline void retain_transient_descriptors(texture::Submission&     work,
                                         TransientDescriptorBatch batch) {
    work.retain(TransientDescriptorBatch::Retained(
        rstd::move(batch.session_), rstd::move(batch.batch_), work.receipt()));
}

inline void clear_transient_descriptors(const DeviceSession& session) {
    if (! session.valid()) return;
    auto recycler = session.graphics_resources().transient_descriptors.lock().unwrap();
    recycler->clear();
}

} // namespace vrento::vulkan
