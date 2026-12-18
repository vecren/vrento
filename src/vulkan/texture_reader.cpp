module vrento;
import :vulkan.texture_reader;
import :vulkan.texture;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace vrento::vulkan
{
namespace
{
auto readback_error(const DeviceSession& session, String operation, vvk::MemoryError error)
    -> tex::Error {
    auto cause = BackendCause::Memory(rstd::move(error));
    session.observe_result(cause.native());
    return tex::Error::from_backend({ rstd::move(operation), rstd::move(cause) });
}
} // namespace

auto TextureReader::create(DeviceSession session) -> Result<TextureReader, tex::Error> {
    auto context = TextureContext::create(rstd::move(session));
    if (context.is_err()) return Err(context.unwrap_err());
    return Ok(TextureReader(TextureReadback::Context::make(context.unwrap())));
}

auto TextureReader::acquire(const DeviceSession& session, usize bytes)
    -> Result<Arc<Buffer>, tex::Error> {
    // Both the submission and the ticket retain the buffer. An idle cache entry has neither.
    Option<Arc<Buffer>>* available {};
    const Arc<Buffer>*   best {};
    for (auto& cached : cache_) {
        if (! cached) {
            available = &cached;
            continue;
        }
        if (cached->strong_count() != usize(1)) continue;
        if ((*cached)->capacity >= bytes) {
            if (! best || (*cached)->capacity < (*best)->capacity) best = &*cached;
        } else if (! available || (*available && (*cached)->capacity < (**available)->capacity)) {
            available = &cached;
        }
    }
    if (best) return Ok(best->clone());
    VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size    = bytes.to_primitive();
    info.usage   = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    auto created = session.device().create_buffer(info, vvk::MemoryRequest::Readback());
    if (created.is_err())
        return Err(readback_error(session, "allocate texture readback"_Str, created.unwrap_err()));
    auto buffer = Arc<Buffer>::make(Buffer { session, created.unwrap(), bytes });
    if (available && bytes <= usize(32 * 1024 * 1024)) available->insert(buffer.clone());
    return Ok(rstd::move(buffer));
}

auto TextureReader::readback(const tex::TextureViewRef& view, Option<ReadbackRegion> region)
    -> Result<TextureReadback, tex::Error> {
    if (! context_ || ! view.valid()) return Err(tex::Error { tex::ErrorKind::Invalid });
    const auto& desc  = view.texture().description();
    const auto& range = view.description().range;
    if (range.aspect != tex::Aspect::Color || desc.samples != 1 || range.mip_count != 1 ||
        range.layer_count != 1)
        return Err(tex::Error { tex::ErrorKind::Unsupported });
    auto extent = tex::mip_extent(desc, range.first_mip);
    auto area   = region ? *region : ReadbackRegion { 0, 0, extent.width, extent.height };
    auto layout = tex::transfer_layout(extent, desc.format, range.aspect, area);
    if (layout.is_err()) return Err(layout.unwrap_err());
    if (layout->required_bytes > usize::MAX.to_primitive() || area.x > 0x7fffffffU ||
        area.y > 0x7fffffffU)
        return Err(tex::Error { tex::ErrorKind::Unsupported });
    auto bytes   = usize(layout->required_bytes);
    auto context = context_->lock().unwrap();
    if (! (context->queue().flags & VK_QUEUE_GRAPHICS_BIT))
        return Err(tex::Error { tex::ErrorKind::Unsupported });
    const auto& session = context->session();
    auto        begun   = context->Begin();
    if (begun.is_err()) return Err(begun.unwrap_err());
    auto work     = begun.unwrap();
    auto transfer = work.commands()->UseTexture(
        { view, tex::Access::TransferSource, tex::Stages::Transfer, false, None(), true });
    if (transfer.is_err()) return Err(transfer.unwrap_err());
    auto image = native_texture(view.texture());
    if (image.is_err()) return Err(image.unwrap_err());
    auto recorded = native_recording(work, session);
    if (recorded.is_err()) return Err(recorded.unwrap_err());
    auto command  = recorded.unwrap();
    auto acquired = acquire(session, bytes);
    if (acquired.is_err()) return Err(acquired.unwrap_err());
    auto buffer = acquired.unwrap();
    work.retain(buffer.clone());
    VkBufferImageCopy copy {};
    copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, range.first_mip, range.first_layer, 1 };
    copy.imageOffset      = { rstd::int32_t(area.x), rstd::int32_t(area.y), 0 };
    copy.imageExtent      = { area.width, area.height, 1 };
    const auto& d         = session.device().handle().Dispatch();
    d.vkCmdCopyImageToBuffer(command,
                             image.unwrap(),
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             buffer->allocation.handle(),
                             1,
                             &copy);
    VkBufferMemoryBarrier barrier { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask       = VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer                                            = buffer->allocation.handle();
    barrier.size                                              = bytes.to_primitive();
    d.vkCmdPipelineBarrier(command,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT,
                           0,
                           0,
                           nullptr,
                           1,
                           &barrier,
                           0,
                           nullptr);
    if (tex::has(desc.usage, tex::Usage::Sampled)) {
        auto sampled =
            work.commands()->UseTexture({ view, tex::Access::Sampled, tex::Stages::Fragment });
        if (sampled.is_err()) return Err(sampled.unwrap_err());
    }
    auto submitted = context->Submit(rstd::move(work));
    if (submitted.is_err()) return Err(submitted.unwrap_err());
    return Ok(TextureReadback(
        context_.clone(), rstd::move(buffer), submitted.unwrap(), area, desc.format, bytes));
}

auto TextureReadback::poll() -> Result<bool, tex::Error> {
    if (! context_) return Err(tex::Error { tex::ErrorKind::Invalid });
    if (complete_) return Ok(true);
    auto ready = token_.poll();
    if (ready.is_err() || ! *ready) return ready;
    auto retired = context_->lock().unwrap()->Poll();
    if (retired.is_err()) return Err(retired.unwrap_err());
    complete_ = true;
    return Ok(true);
}

auto TextureReadback::wait(tex::Serial timeout) -> Result<empty, tex::Error> {
    if (! context_) return Err(tex::Error { tex::ErrorKind::Invalid });
    if (complete_) return Ok(empty {});
    auto waited = context_->lock().unwrap()->wait(token_, timeout);
    if (waited.is_ok()) complete_ = true;
    return waited;
}

auto TextureReadback::map() -> Result<vvk::MemoryMapping, tex::Error> {
    auto waited = wait();
    if (waited.is_err()) return Err(waited.unwrap_err());
    auto memory = buffer_->allocation.allocation();
    auto mapped = memory.map();
    if (mapped.is_err())
        return Err(readback_error(buffer_->owner, "map texture readback"_Str, mapped.unwrap_err()));
    auto invalidated = memory.invalidate();
    if (invalidated.is_err())
        return Err(readback_error(
            buffer_->owner, "invalidate texture readback"_Str, invalidated.unwrap_err()));
    return Ok(mapped.unwrap());
}

auto TextureReadback::copy_to(mut_ref<u8[]> destination) -> Result<empty, tex::Error> {
    if (destination.len() < bytes_) return Err(tex::Error { tex::ErrorKind::Invalid });
    auto mapped = map();
    if (mapped.is_err()) return Err(mapped.unwrap_err());
    rstd::mem::memcpy(destination.as_raw_ptr(), mapped->data(), bytes_);
    return Ok(empty {});
}

auto TextureReadback::bytes() -> Result<Vec<unsigned char>, tex::Error> {
    auto mapped = map();
    if (mapped.is_err()) return Err(mapped.unwrap_err());
    Vec<unsigned char> result;
    result.extend_from_slice(slice<unsigned char>::from_raw_parts(
        static_cast<const unsigned char*>(mapped->data()), bytes_));
    return Ok(rstd::move(result));
}
} // namespace vrento::vulkan
