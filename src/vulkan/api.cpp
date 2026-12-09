module;

#if ! defined(_WIN32)
#    include <unistd.h>
#endif

// Macros only — VVK_CHECK family.
#include "vvk/macros.hpp"

module vrento;
import :vulkan.api;
import rstd;
import rstd.log;
import :types.texture;
import :texture;
import :texture.image;
import :texture.video_playback;
import :vulkan.memory_usage;
import :vulkan.error;
import :vulkan.surface_error;
import :vulkan.shader_compile;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;
using rstd::sync::Weak;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;

namespace vrento::vulkan
{
VkCompareOp ToVkType(CompareOp op) {
    switch (op) {
    case CompareOp::Never: return VK_COMPARE_OP_NEVER;
    case CompareOp::Less: return VK_COMPARE_OP_LESS;
    case CompareOp::LessEqual: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case CompareOp::Greater: return VK_COMPARE_OP_GREATER;
    case CompareOp::GreaterEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case CompareOp::Equal: return VK_COMPARE_OP_EQUAL;
    case CompareOp::NotEqual: return VK_COMPARE_OP_NOT_EQUAL;
    case CompareOp::Always: return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_NEVER;
}

ImageParameters ToImageParameters(const ExImageParameters& o) noexcept {
    ImageParameters out;
    out.handle       = *o.handle;
    out.view         = *o.view;
    out.sampler      = *o.sampler;
    out.extent       = o.extent;
    out.mipmap_level = o.mipmap_level;
    out.generation   = o.generation;
    return out;
}

auto ImageSlotsRef::active_slot() const -> usize {
    return active < 0 || active >= static_cast<rstd::ptrdiff_t>(slots.len().to_primitive())
               ? usize()
               : usize(active);
}

ImageSlotsRef::ImageSlotsRef(const ImageSlotsRef& other)
    : slots(other.slots.clone()), active(other.active) {}

ImageSlotsRef& ImageSlotsRef::operator=(const ImageSlotsRef& other) {
    if (this != &other) {
        slots  = other.slots.clone();
        active = other.active;
    }
    return *this;
}

auto Device::observe_result(VkResult result) const -> VkResult {
    if (result == VK_ERROR_DEVICE_LOST) __atomic_store_n(&m_lost, true, __ATOMIC_RELEASE);
    return result;
}

auto Device::create_buffer(const VkBufferCreateInfo& info, vvk::MemoryRequest request) const
    -> Result<vvk::AllocatedBuffer, vvk::MemoryError> {
    request.usage_tag = buffer_memory_tag;
    return m_allocator.create_buffer(info, request);
}

bool CreateStagingBuffer(const vvk::MemoryAllocator& allocator, VkDeviceSize size,
                         AllocatedBufferParameters& buffer) {
    VkBufferCreateInfo ci {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .size  = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    };
    buffer.req_size = ci.size;

    auto request      = vvk::MemoryRequest::Upload();
    request.usage_tag = buffer_memory_tag;
    auto allocated    = allocator.create_buffer(ci, request);
    if (allocated.is_err()) {
        const auto error = allocated.unwrap_err_unchecked();
        rstd_error("staging allocation failed: kind={}, vk={}",
                   static_cast<int>(error.kind),
                   static_cast<int>(error.api_result));
        return false;
    }
    buffer.handle = allocated.unwrap_unchecked();
    return true;
}

BufferUploadSnapshot::BufferUploadSnapshot(Vec<BufferUploadRange> ranges)
    : ranges_(Some(Arc<Vec<BufferUploadRange>>::make(rstd::move(ranges)))) {}

auto BufferUploadSnapshot::clone() const -> BufferUploadSnapshot {
    BufferUploadSnapshot result;
    result.ranges_ = ranges_.clone();
    return result;
}

auto BufferUploadSnapshot::ranges(rstd::uint64_t allocation) const -> slice<BufferUploadRange> {
    auto  values = writes();
    usize low {}, high = values.len();
    while (low < high) {
        auto middle = low + (high - low) / usize(2);
        if (values[middle].allocation < allocation)
            low = middle + usize(1);
        else
            high = middle;
    }
    auto first = low;
    high       = values.len();
    while (low < high) {
        auto middle = low + (high - low) / usize(2);
        if (values[middle].allocation <= allocation)
            low = middle + usize(1);
        else
            high = middle;
    }
    if (first == low) return {};
    return slice<BufferUploadRange>::from_raw_parts(values.as_raw_ptr() + first.to_primitive(),
                                                    low - first);
}

auto DescriptorSetInfo::clone() const -> DescriptorSetInfo {
    auto cloned = Vec<VkDescriptorSetLayoutBinding>::with_capacity(bindings.len());
    for (const auto& binding : bindings) {
        auto copied = binding;
        cloned.push(rstd::move(copied));
    }
    return DescriptorSetInfo {
        .push_descriptor = push_descriptor,
        .bindings        = rstd::move(cloned),
    };
}

LocalExSwapchain::LocalExSwapchain(rstd::array<LocalExHandle, 3> handles, VkExtent2D ext,
                                   rstd::uint32_t queue_family)
    : m_handles(rstd::move(handles)), m_extent(ext), m_queue_family(queue_family) {
    int index = 0;
    for (auto& h : m_handles) {
        auto& handle         = h.handle;
        handle               = ::vrento::ExHandle(index++);
        handle.width         = (i32)h.image.extent.width;
        handle.height        = (i32)h.image.extent.height;
        handle.fd            = h.image.fd;
        handle.size          = usize(h.image.mem_reqs.size);
        handle.drm_fourcc    = h.image.drm_fourcc;
        handle.drm_modifier  = h.image.drm_modifier;
        handle.plane0_offset = h.image.plane0_offset;
        handle.plane0_stride = h.image.plane0_stride;
    }
    m_presented.store(&m_handles[usize()].handle);
    m_ready.store(&m_handles[usize(1)].handle);
    m_inprogress.store(&m_handles[usize(2)].handle);
}

LocalExSwapchain::~LocalExSwapchain() {
    int fd = m_last_sync_fd.exchange(-1, Ordering::AcqRel);
    if (fd >= 0) ::close(fd);
}

::vrento::FrameSurfaceAcquireResult LocalExSwapchain::acquireRenderTarget() {
    if (m_surface_pending) {
        return { .status = ::vrento::FrameSurfaceAcquireStatus::Busy };
    }
    const u32 slot_index     = rstd::as_cast<u32>(this->getInprogress()->id());
    const u64 acquire_serial = m_next_acquire_serial;
    if (acquire_serial == u64()) {
        return { .status = ::vrento::FrameSurfaceAcquireStatus::ProtocolError,
                 .error  = Some(FrameSurfaceError { FrameSurfaceErrorKind::SerialExhausted }) };
    }
    ++m_next_acquire_serial;
    ::vrento::FrameSurfaceLease lease {
        .identity       = { .owner_generation = u64(1),
                            .image_index      = slot_index,
                            .acquire_serial   = acquire_serial },
        .reuse          = { .kind = ::vrento::FrameSurfaceReuseKind::QueueOrdered },
        .image          = ToImageParameters(m_handles.at(rstd::as_cast<usize>(slot_index)).image),
        .format         = VK_FORMAT_R8G8B8A8_UNORM,
        .initial_layout = VK_IMAGE_LAYOUT_GENERAL,
        .initial_queue_family = m_queue_family,
        .acquire              = { .kind = ::vrento::FrameSurfaceAcquireKind::QueueOrdered },
        .final_layout         = VK_IMAGE_LAYOUT_GENERAL,
        .final_queue_family   = m_queue_family,
        .discard_content      = true,
    };
    if (! lease.valid()) {
        return { .status = ::vrento::FrameSurfaceAcquireStatus::ProtocolError,
                 .error  = Some(FrameSurfaceError { FrameSurfaceErrorKind::InvalidLease }) };
    }
    m_surface_pending  = true;
    m_pending_identity = lease.identity;
    auto completion    = MakeCompletionCapability(lease.identity);
    return { .status     = ::vrento::FrameSurfaceAcquireStatus::Acquired,
             .lease      = rstd::move(lease),
             .completion = rstd::move(completion) };
}

void LocalExSwapchain::setOnReadyChanged(Option<::vrento::ExSwapchainReadyCallback> cb) {
    if (cb) {
        ::vrento::ExSwapchainReadyEvent e {
            .ready  = true,
            .width  = m_extent.width,
            .height = m_extent.height,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
        };
        (*cb)->operator()(e);
    }
}

::vrento::FrameSurfaceCompletionResult
LocalExSwapchain::CompleteRendered(::vrento::FrameSurfaceIdentity identity, int acquire_sync_fd) {
    if (! m_surface_pending) {
        if (acquire_sync_fd >= 0) ::close(acquire_sync_fd);
        return { .status   = ::vrento::FrameSurfaceCompletionStatus::NotPending,
                 .identity = identity };
    }
    if (identity != m_pending_identity) {
        if (acquire_sync_fd >= 0) ::close(acquire_sync_fd);
        return { .status   = ::vrento::FrameSurfaceCompletionStatus::StaleIdentity,
                 .identity = identity };
    }
    m_surface_pending  = false;
    m_pending_identity = {};
    int old            = m_last_sync_fd.exchange(acquire_sync_fd, Ordering::AcqRel);
    if (old >= 0) ::close(old);
    this->renderFrame();
    return { .status = ::vrento::FrameSurfaceCompletionStatus::Submitted, .identity = identity };
}

::vrento::FrameSurfaceCompletionResult
LocalExSwapchain::AbortRenderTarget(::vrento::FrameSurfaceIdentity identity) {
    if (! m_surface_pending) {
        return { .status   = ::vrento::FrameSurfaceCompletionStatus::NotPending,
                 .identity = identity };
    }
    if (identity != m_pending_identity) {
        return { .status   = ::vrento::FrameSurfaceCompletionStatus::StaleIdentity,
                 .identity = identity };
    }
    m_surface_pending  = false;
    m_pending_identity = {};
    return { .status = ::vrento::FrameSurfaceCompletionStatus::Aborted, .identity = identity };
}
} // namespace vrento::vulkan

namespace vrento
{
bool FrameSurfaceLease::valid() const noexcept {
    const bool acquire_matches_reuse =
        (acquire.kind == FrameSurfaceAcquireKind::QueueOrdered &&
         reuse.kind == FrameSurfaceReuseKind::QueueOrdered) ||
        (acquire.kind == FrameSurfaceAcquireKind::BinarySemaphore &&
         reuse.kind == FrameSurfaceReuseKind::PresentationAcquired) ||
        (acquire.kind == FrameSurfaceAcquireKind::ExternalProtocol &&
         (reuse.kind == FrameSurfaceReuseKind::NeverSubmitted ||
          reuse.kind == FrameSurfaceReuseKind::ConsumerReleased));
    return identity.valid() && reuse.valid() && acquire_matches_reuse &&
           image.handle != VK_NULL_HANDLE && image.extent.width != 0 && image.extent.height != 0 &&
           image.extent.depth != 0 && format != VK_FORMAT_UNDEFINED && acquire.valid() &&
           discard_content && final_layout != VK_IMAGE_LAYOUT_UNDEFINED &&
           initial_queue_family != VK_QUEUE_FAMILY_IGNORED &&
           final_queue_family != VK_QUEUE_FAMILY_IGNORED;
}

auto FrameSurfaceCompletionResult::DefaultError(FrameSurfaceCompletionStatus status)
    -> Option<FrameSurfaceError> {
    switch (status) {
    case FrameSurfaceCompletionStatus::Submitted:
    case FrameSurfaceCompletionStatus::Aborted: return None();
    case FrameSurfaceCompletionStatus::NotPending:
        return Some(FrameSurfaceError { FrameSurfaceErrorKind::NotPending });
    case FrameSurfaceCompletionStatus::StaleIdentity:
        return Some(FrameSurfaceError { FrameSurfaceErrorKind::StaleIdentity });
    case FrameSurfaceCompletionStatus::SessionLost:
        return Some(FrameSurfaceError { FrameSurfaceErrorKind::SessionLost });
    case FrameSurfaceCompletionStatus::ProtocolError:
        return Some(FrameSurfaceError { FrameSurfaceErrorKind::ProtocolFailure });
    }
    return Some(FrameSurfaceError { FrameSurfaceErrorKind::ProtocolFailure });
}

bool FrameSurfaceCompletionCapability::valid() const noexcept {
    return m_owner.is_some() && m_identity.valid();
}

FrameSurfaceCompletionCapability::FrameSurfaceCompletionCapability(ExSwapchainOwner     owner,
                                                                   FrameSurfaceIdentity identity)
    : m_owner(Some(rstd::move(owner))), m_identity(identity) {}

auto FrameSurfaceAcquireResult::DefaultError(FrameSurfaceAcquireStatus status)
    -> Option<FrameSurfaceError> {
    if (status == FrameSurfaceAcquireStatus::SessionLost)
        return Some(FrameSurfaceError { FrameSurfaceErrorKind::SessionLost });
    if (status == FrameSurfaceAcquireStatus::ProtocolError)
        return Some(FrameSurfaceError { FrameSurfaceErrorKind::ProtocolFailure });
    return None();
}

bool FrameSurfaceAcquireResult::acquired() const noexcept {
    return (status == FrameSurfaceAcquireStatus::Acquired ||
            status == FrameSurfaceAcquireStatus::Suboptimal) &&
           lease.valid() && completion.valid() && ! error;
}

FrameSurfaceCompletionCapability
ExSwapchain::MakeCompletionCapability(FrameSurfaceIdentity identity) {
    auto owner = m_owner.upgrade();
    if (! owner) return {};
    return FrameSurfaceCompletionCapability(rstd::move(owner), identity);
}

FrameSurfaceCompletionCapability::~FrameSurfaceCompletionCapability() {
    if (valid()) (void)Abort();
}

FrameSurfaceCompletionCapability::FrameSurfaceCompletionCapability(
    FrameSurfaceCompletionCapability&& other) noexcept
    : m_owner(rstd::move(other.m_owner)), m_identity(other.m_identity) {
    other.m_identity = {};
}

FrameSurfaceCompletionCapability&
FrameSurfaceCompletionCapability::operator=(FrameSurfaceCompletionCapability&& other) noexcept {
    if (this == &other) return *this;
    if (valid()) (void)Abort();
    m_owner          = rstd::move(other.m_owner);
    m_identity       = other.m_identity;
    other.m_identity = {};
    return *this;
}

FrameSurfaceCompletionResult FrameSurfaceCompletionCapability::Submit(int producer_sync_fd) {
#if defined(_WIN32)
    if (producer_sync_fd >= 0)
        return { .status = FrameSurfaceCompletionStatus::ProtocolError, .identity = m_identity };
#endif
    if (! valid()) {
#if ! defined(_WIN32)
        if (producer_sync_fd >= 0) ::close(producer_sync_fd);
#endif
        return {};
    }
    auto owner    = m_owner.take().unwrap();
    auto identity = m_identity;
    m_identity    = {};
    return owner->AsSwapchain().CompleteRendered(identity, producer_sync_fd);
}

FrameSurfaceCompletionResult FrameSurfaceCompletionCapability::Abort() {
    if (! valid()) return {};
    auto owner    = m_owner.take().unwrap();
    auto identity = m_identity;
    m_identity    = {};
    return owner->AsSwapchain().AbortRenderTarget(identity);
}
} // namespace vrento
