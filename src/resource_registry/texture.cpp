module vrento;
import :resource_registry.texture;
import :texture.prepare;
import :texture.video_playback;
import :resource;
import :vulkan.texture;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace vrento::resource_registry
{
TextureAllocation::TextureAllocation(Vec<TextureSlot> slots, vulkan::ImageSlotsRef native,
                                     Option<Arc<dyn<TextureProducer>>> producer)
    : m_slots(rstd::move(slots)), m_native(rstd::move(native)), m_producer(rstd::move(producer)) {}

auto TextureAllocation::SampledBinding(usize slot) const
    -> Result<vulkan::SampledImageBinding, texture::Error> {
    if (slot >= m_slots.len()) return Err(texture::Error { texture::ErrorKind::Invalid });
    return vulkan::sampled_image(m_slots[slot].view, m_slots[slot].sampler);
}

auto TextureAllocation::AttachmentBinding(usize slot) const
    -> Result<vulkan::SampledImageBinding, texture::Error> {
    if (slot >= m_slots.len() || ! m_slots[slot].attachment_view.valid())
        return Err(texture::Error { texture::ErrorKind::Invalid });
    return vulkan::attachment_image(m_slots[slot].attachment_view);
}

auto TextureAllocation::Completion(usize slot) const -> texture::SubmissionToken {
    if (slot < m_slots.len()) {
        auto completion = m_slots[slot].view.texture().ready();
        if (completion.valid()) return completion;
    }
    return UploadCompletion();
}

auto TextureAllocation::UploadCompletion() const -> texture::SubmissionToken {
    auto state = m_upload.lock().unwrap();
    return state->completion;
}

void TextureAllocation::MarkPending() const {
    auto state     = m_upload.lock().unwrap();
    state->pending = true;
}

void TextureAllocation::MarkRecording(const texture::SubmissionReceipt& receipt) const {
    Option<texture::SubmissionReceipt> retired;
    auto                               state = m_upload.lock().unwrap();
    if (state->pending) {
        retired         = rstd::exchange(state->receipt, Some(texture::SubmissionReceipt(receipt)));
        state->recorded = false;
    }
}

void TextureAllocation::MarkRecorded() const {
    auto state = m_upload.lock().unwrap();
    if (state->pending) state->recorded = true;
}

auto TextureAllocation::InitialReadiness(Option<texture::SubmissionReceipt> work) const
    -> Result<ImageReadiness, texture::Error> {
    texture::SubmissionToken completion;
    {
        auto       state = m_upload.lock().unwrap();
        const auto status =
            state->receipt ? state->receipt->status() : texture::SubmissionStatus::Cancelled;
        if (status == texture::SubmissionStatus::Uncertain) return Ok(ImageReadiness::Uncertain);
        if (state->pending) {
            if (state->recorded && status == texture::SubmissionStatus::Submitted)
                return Ok(ImageReadiness::Submitted);
            if (state->recorded && status == texture::SubmissionStatus::Recording && work &&
                state->receipt->same(*work))
                return Ok(ImageReadiness::Recorded);
            return Ok(ImageReadiness::Pending);
        }
        completion = state->completion;
    }
    if (! completion.valid()) return Ok(ImageReadiness::Allocated);
    auto polled = completion.poll();
    if (polled.is_err()) return Err(polled.unwrap_err());
    return Ok(polled.unwrap() ? ImageReadiness::Complete : ImageReadiness::Submitted);
}

void TextureAllocation::MarkSubmitted(texture::SubmissionToken completion) const {
    texture::SubmissionToken retired;
    auto                     state = m_upload.lock().unwrap();
    state->pending                 = false;
    retired                        = rstd::exchange(state->completion, rstd::move(completion));
}

void TextureAllocation::CancelPending() const {
    Option<texture::SubmissionReceipt> retired;
    auto                               state = m_upload.lock().unwrap();
    state->pending = state->recorded = false;
    retired                          = state->receipt.take();
}

auto PreparedTextureUpdate::Readiness(Option<texture::SubmissionReceipt> work) const
    -> Result<ImageReadiness, texture::Error> {
    {
        auto progress = state->lock().unwrap();
        if (! progress->receipt) return Ok(ImageReadiness::Pending);
        const auto status = progress->receipt->status();
        if (status == texture::SubmissionStatus::Cancelled) return Ok(ImageReadiness::Pending);
        if (status == texture::SubmissionStatus::Uncertain) return Ok(ImageReadiness::Uncertain);
        if (status == texture::SubmissionStatus::Recording)
            return Ok(progress->recorded && work && progress->receipt->same(*work)
                          ? ImageReadiness::Recorded
                          : ImageReadiness::Pending);
        if (! progress->recorded) return Err(texture::Error { texture::ErrorKind::Invalid });
    }
    bool complete = true;
    for (usize slot {}; slot < allocation->Slots().len(); ++slot) {
        auto token = allocation->Completion(slot);
        if (! token.valid()) return Err(texture::Error { texture::ErrorKind::Invalid });
        auto polled = token.poll();
        if (polled.is_err()) return Err(polled.unwrap_err());
        complete &= polled.unwrap();
    }
    return Ok(complete ? ImageReadiness::Complete : ImageReadiness::Submitted);
}

auto PreparedTextureUpdate::clone() const -> PreparedTextureUpdate {
    Vec<texture::TextureUpload> copy;
    for (const auto& upload : uploads) copy.push(upload.clone());
    return { allocation.clone(), rstd::move(copy), transparent, sampled, state.clone() };
}

auto PreparedTextureUpdate::Writes() const -> Vec<texture::TextureAccess> {
    Vec<texture::TextureAccess> writes;
    if (transparent)
        for (const auto& slot : allocation->Slots())
            writes.push({ slot.view,
                          texture::Access::TransferDestination,
                          texture::Stages::Transfer,
                          true });
    for (const auto& upload : uploads)
        writes.push(
            { upload.target,
              texture::Access::TransferDestination,
              texture::Stages::Transfer,
              false,
              Some(texture::Range {
                  upload.target.description().range.aspect, upload.mip, 1, upload.layer, 1 }) });
    return writes;
}

auto PreparedTextureUpdate::Record(texture::Submission&         work,
                                   const vulkan::DeviceSession& session) const
    -> Result<empty, texture::Error> {
    {
        auto progress = state->lock().unwrap();
        if (progress->receipt && ! progress->receipt->cancelled())
            return Err(texture::Error { texture::ErrorKind::Busy });
        progress->recorded = false;
        progress->receipt  = Some(work.receipt());
    }
    allocation->MarkRecording(work.receipt());
    work.retain(allocation.clone());
    auto commands = work.commands();
    for (const auto& upload : uploads) {
        auto result = commands->Upload(upload.clone());
        if (result.is_err()) return result;
    }
    if (transparent)
        for (const auto& slot : allocation->Slots()) {
            auto used = commands->UseTexture({ slot.view,
                                               texture::Access::TransferDestination,
                                               texture::Stages::Transfer,
                                               true });
            if (used.is_err()) return used;
            auto command = vulkan::native_recording(work, session);
            auto image   = vulkan::native_texture(slot.view.texture());
            if (command.is_err()) return Err(command.unwrap_err());
            if (image.is_err()) return Err(image.unwrap_err());
            auto                    range = slot.view.description().range;
            VkImageSubresourceRange native { VK_IMAGE_ASPECT_COLOR_BIT,
                                             range.first_mip,
                                             range.mip_count,
                                             range.first_layer,
                                             range.layer_count };
            VkClearColorValue       color {};
            session.device().handle().Dispatch().vkCmdClearColorImage(
                command.unwrap(),
                image.unwrap(),
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                &color,
                1,
                &native);
        }
    if (sampled)
        for (const auto& slot : allocation->Slots())
            if (texture::has(slot.view.texture().description().usage, texture::Usage::Sampled)) {
                auto used =
                    commands->UseSampledView(slot.view, slot.sampler, texture::Stages::Fragment);
                if (used.is_err()) return used;
            }
    {
        auto progress      = state->lock().unwrap();
        progress->recorded = true;
    }
    allocation->MarkRecorded();
    return Ok(empty {});
}

auto RegistryTextureContext::Statistics() const -> TexturePreparationStatistics {
    auto result          = statistics_;
    result.pending_bytes = PendingBytes();
    return result;
}

RegistryTextureContext::RegistryTextureContext(vulkan::TextureContext context)
    : m_context(rstd::move(context)) {}

auto RegistryTextureContext::SetProducerFactory(Arc<dyn<TextureProducerFactory>> factory)
    -> Result<empty, resource::ResourceError> {
    if (m_producers)
        return Err(resource::ResourceError {
            resource::ResourceErrorKind::Busy,
            rstd::format("texture producer factory already registered") });
    m_producers = Some(rstd::move(factory));
    return Ok(empty {});
}

auto RegistryTextureContext::DrainProducers(u64 timeout) -> Result<empty, resource::ResourceError> {
    if (m_producers) return (*m_producers)->Drain(timeout);
    return Ok(empty {});
}

auto RegistryTextureContext::CreateImportedTexture(Arc<Image>                      image,
                                                   Option<Arc<dyn<VideoPlayback>>> playback)
    -> Result<PreparedImageAllocation, resource::ResourceError> {
    if (image->header.kind != ImageKind::Pixels) {
        if (! m_producers)
            return Err(resource::ResourceError {
                resource::ResourceErrorKind::Unsupported,
                rstd::format("{} texture requires a texture producer factory",
                             image->header.kind == ImageKind::Video ? "video"_str
                                                                    : "dynamic"_str) });
        auto window = MakeRoom();
        if (window.is_err())
            return Failure("texture upload window failed", Some(window.unwrap_err()));
        auto result = (*m_producers)->Create(m_context, rstd::move(image), rstd::move(playback));
        if (result.is_err()) return Err(rstd::move(result).unwrap_err_unchecked());
        auto prepared = rstd::move(result).unwrap_unchecked();
        return Queue(rstd::move(prepared.slots),
                     rstd::move(prepared.uploads),
                     false,
                     rstd::move(prepared.producer));
    }
    m_images.retain([](const CachedImage& cached) {
        return cached.source.strong_count() != usize();
    });
    for (const auto& cached : m_images) {
        auto source = cached.source.upgrade();
        if (source && Arc<Image>::ptr_eq(source, image)) {
            ++statistics_.image_reuses;
            return Ok(PreparedImageAllocation { cached.allocation.clone(),
                                                cached.allocation->UploadCompletion().valid()
                                                    ? None<vulkan::ImageUploadTicket>()
                                                    : cached.ticket });
        }
    }
    auto window = MakeRoom();
    if (window.is_err()) return Failure("texture upload window failed", Some(window.unwrap_err()));
    auto                         device = dyn<texture::TextureDevice>::from_ref(m_context);
    texture::ImagePrepareContext preparer(device.as_mut_ref());
    auto                         content = dyn<texture::TextureContentPreparer>::from_ref(preparer);
    auto                         result  = content->PrepareImage(image.clone());
    if (result.is_err()) return Failure("prepare texture pixels failed", Some(result.unwrap_err()));
    ++statistics_.image_preparations;
    auto                        prepared = rstd::move(result).unwrap_unchecked();
    Vec<TextureSlot>            slots;
    Vec<texture::TextureUpload> uploads;
    for (auto& item : prepared) {
        slots.push({ rstd::move(item.view), rstd::move(item.sampler) });
        for (const auto& upload : item.uploads)
            statistics_.shared_upload_bytes += u64(upload.bytes.len().to_primitive());
        uploads.append(item.uploads);
    }
    auto queued = Queue(rstd::move(slots), rstd::move(uploads), false);
    if (queued.is_ok())
        m_images.push({ image.downgrade(), queued->allocation.clone(), queued->upload });
    return queued;
}

auto RegistryTextureContext::TryPrepareImage(Arc<Image> image)
    -> Result<bool, resource::ResourceError> {
    if (image->header.kind != ImageKind::Pixels) return Ok(false);
    if (m_recording && ! m_recording->cancelled()) return Ok(false);
    auto polled = Poll();
    if (polled.is_err())
        return Err(resource::ResourceError {
            .message = rstd::format("poll image uploads failed"),
            .source  = Some(resource::ResourceErrorSource::Texture(polled.unwrap_err())) });
    if (m_in_flight.len() >= MaxUploadBatches || m_pending.len() >= MaxPendingContents)
        return Ok(false);
    auto prepared = CreateImportedTexture(rstd::move(image), None());
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    auto flushed = Flush();
    if (flushed.is_err())
        return Err(resource::ResourceError {
            .message = rstd::format("submit image uploads failed"),
            .source  = Some(resource::ResourceErrorSource::Texture(flushed.unwrap_err())) });
    return Ok(true);
}

auto RegistryTextureContext::AllocateTexture(const resource::TextureDefinition& definition,
                                             bool                               transparent)
    -> Result<PreparedImageAllocation, resource::ResourceError> {
    if (definition.width <= i32() || definition.height <= i32())
        return Failure("invalid texture extent");
    auto window = MakeRoom();
    if (window.is_err()) return Failure("texture upload window failed", Some(window.unwrap_err()));
    texture::TextureDesc desc;
    desc.extent     = { texture::Count(definition.width.to_primitive()),
                        texture::Count(definition.height.to_primitive()) };
    desc.mip_levels = definition.mip_levels.to_primitive();
    desc.samples    = definition.samples.to_primitive();
    desc.format     = definition.format;
    desc.usage      = texture::Usage::None;
    if (resource::HasTextureUsage(definition.usage, resource::TextureUsage::Sampled))
        desc.usage = desc.usage | texture::Usage::Sampled;
    if (resource::HasTextureUsage(definition.usage, resource::TextureUsage::ColorAttachment))
        desc.usage = desc.usage | texture::Usage::ColorAttachment;
    if (resource::HasTextureUsage(definition.usage, resource::TextureUsage::DepthAttachment))
        desc.usage = desc.usage | texture::Usage::DepthAttachment;
    if (resource::HasTextureUsage(definition.usage, resource::TextureUsage::TransferSource))
        desc.usage = desc.usage | texture::Usage::TransferSource;
    if (resource::HasTextureUsage(definition.usage, resource::TextureUsage::TransferDestination))
        desc.usage = desc.usage | texture::Usage::TransferDestination;
    if (transparent && (texture::format_layout(desc.format).aspect != texture::Aspect::Color ||
                        ! texture::has(desc.usage, texture::Usage::TransferDestination)))
        return Failure("texture cannot be initialized transparent");
    auto support = m_context.QuerySupport(desc);
    if (support.is_err())
        return Failure("texture definition unsupported", Some(support.unwrap_err()));
    auto allocated = m_context.CreateTexture(desc);
    if (allocated.is_err()) return Failure("allocate texture failed", Some(allocated.unwrap_err()));
    ++statistics_.target_allocations;
    auto storage = rstd::move(allocated).unwrap_unchecked();
    auto view    = m_context.CreateView(
        storage, { texture::Dimension::D2, { texture::format_layout(desc.format).aspect } });
    if (view.is_err()) return Failure("create texture view failed", Some(view.unwrap_err()));
    auto sampler = m_context.CreateSampler({ definition.sample });
    if (sampler.is_err())
        return Failure("create texture sampler failed", Some(sampler.unwrap_err()));
    texture::TextureViewRef attachment;
    if (texture::has(desc.usage, texture::Usage::ColorAttachment) ||
        texture::has(desc.usage, texture::Usage::DepthAttachment)) {
        auto bound = m_context.CreateView(
            storage,
            { texture::Dimension::D2, { texture::format_layout(desc.format).aspect, 0, 1, 0, 1 } });
        if (bound.is_err())
            return Failure("create texture attachment view failed", Some(bound.unwrap_err()));
        attachment = rstd::move(bound).unwrap_unchecked();
    }
    Vec<TextureSlot> slots;
    slots.push({ rstd::move(view).unwrap_unchecked(),
                 rstd::move(sampler).unwrap_unchecked(),
                 rstd::move(attachment) });
    return Queue(rstd::move(slots), {}, transparent);
}

auto RegistryTextureContext::InitializeTexture(Arc<TextureAllocation> allocation)
    -> Result<PreparedImageAllocation, resource::ResourceError> {
    auto readiness = allocation->InitialReadiness();
    if (readiness.is_err())
        return Failure("texture readiness unavailable", Some(readiness.unwrap_err()));
    if (readiness.unwrap() == ImageReadiness::Uncertain)
        return Failure("texture initialization uncertain");
    if (readiness.unwrap() != ImageReadiness::Allocated)
        return Ok(PreparedImageAllocation { rstd::move(allocation), None() });
    // Only bootstrap an allocation that has never received a submitted write.
    for (const auto& slot : allocation->Slots())
        if (slot.view.texture().content_revision() != 0)
            return Ok(PreparedImageAllocation { rstd::move(allocation), None() });
    if (allocation->Slots().is_empty()) return Failure("texture slots unavailable");
    for (const auto& slot : allocation->Slots()) {
        const auto& desc = slot.view.texture().description();
        if (texture::format_layout(desc.format).aspect != texture::Aspect::Color ||
            ! texture::has(desc.usage, texture::Usage::TransferDestination))
            return Failure("texture cannot be initialized transparent");
    }
    auto window = MakeRoom();
    if (window.is_err()) return Failure("texture upload window failed", Some(window.unwrap_err()));
    return QueueUpdate(rstd::move(allocation), {}, true);
}

auto RegistryTextureContext::PreparePendingUploads(texture::Submission& work)
    -> Result<Vec<PreparedTextureUpdate>, texture::Error> {
    if (m_recording || ! work.valid()) return Err(texture::Error { texture::ErrorKind::Busy });
    m_in_flight.reserve(m_in_flight.len() + usize(1));
    if (m_publisher) (*m_publisher)->Reserve();
    m_recorded_tickets.clear();
    m_recorded_tickets.reserve(m_pending.len());
    Vec<PreparedTextureUpdate> updates;
    for (const auto& pending : m_pending) {
        m_recorded_tickets.push(vulkan::ImageUploadTicket(pending.ticket));
        PreparedTextureUpdate update { pending.allocation.clone(), {}, pending.transparent, true };
        for (const auto& upload : pending.uploads) update.uploads.push(upload.clone());
        updates.push(rstd::move(update));
    }
    m_recording = Some(work.receipt());
    return Ok(rstd::move(updates));
}

bool RegistryTextureContext::RecordPendingUploads(texture::Submission& work) {
    auto updates = PreparePendingUploads(work);
    if (updates.is_err()) return false;
    for (const auto& update : updates.unwrap())
        if (update.Record(work, m_context.session()).is_err()) return false;
    return true;
}

bool RegistryTextureContext::ConfirmSubmitted(const texture::SubmissionReceipt& receipt,
                                              const texture::SubmissionToken&   token) {
    if (! m_recording || ! m_recording->same(receipt) || ! receipt.submitted() || ! token.valid())
        return false;
    m_pending.retain([&](const Pending& pending) {
        for (const auto& ticket : m_recorded_tickets)
            if (ticket.value == pending.ticket.value) {
                pending.allocation->MarkSubmitted(token);
                return false;
            }
        return true;
    });
    if (m_publisher.is_some()) (*m_publisher)->Submitted(m_recorded_tickets.as_slice(), token);
    m_recorded_tickets.clear();
    m_recording = None();
    m_in_flight.push(texture::SubmissionToken(token));
    statistics_.peak_upload_batches =
        rstd::cmp::max(statistics_.peak_upload_batches, u64(m_in_flight.len().to_primitive()));
    return true;
}

void RegistryTextureContext::CancelRecording() {
    if (m_recording && m_recording->uncertain()) return;
    m_recording = None();
    m_recorded_tickets.clear();
}

void RegistryTextureContext::DiscardPendingUploads() {
    if (m_recording && m_recording->uncertain()) return;
    m_images.retain([](const CachedImage& cached) {
        return cached.allocation->UploadCompletion().valid();
    });
    for (const auto& pending : m_pending) pending.allocation->CancelPending();
    m_pending.clear();
    CancelRecording();
}

auto RegistryTextureContext::Poll() -> Result<empty, texture::Error> {
    m_images.retain([](const CachedImage& cached) {
        return cached.source.strong_count() != usize();
    });
    auto polled = m_context.Poll();
    if (polled.is_err()) return polled;
    for (usize index {}; index < m_in_flight.len();) {
        auto ready = m_in_flight[index].poll();
        if (ready.is_err()) return Err(ready.unwrap_err_unchecked());
        if (ready.unwrap_unchecked())
            (void)m_in_flight.remove(index);
        else
            ++index;
    }
    return Ok(empty {});
}

auto RegistryTextureContext::Flush() -> Result<empty, texture::Error> {
    if (m_pending.is_empty()) return Ok(empty {});
    auto window = WaitWindow();
    if (window.is_err()) return window;
    auto begun = m_context.Begin();
    if (begun.is_err()) return Err(begun.unwrap_err_unchecked());
    auto work = rstd::move(begun).unwrap_unchecked();
    if (! RecordPendingUploads(work)) {
        CancelRecording();
        return Err(texture::Error { texture::ErrorKind::Backend });
    }
    auto receipt   = work.receipt();
    auto submitted = m_context.Submit(rstd::move(work));
    if (submitted.is_err()) {
        CancelRecording();
        return Err(submitted.unwrap_err_unchecked());
    }
    if (! ConfirmSubmitted(receipt, submitted.unwrap_unchecked()))
        return Err(texture::Error { texture::ErrorKind::Backend });
    return Ok(empty {});
}

auto RegistryTextureContext::WaitWindow() -> Result<empty, texture::Error> {
    auto polled = Poll();
    if (polled.is_err()) return polled;
    if (m_in_flight.len() < MaxUploadBatches) return Ok(empty {});
    ++statistics_.window_waits;
    auto start  = rstd::time::Instant::now();
    auto waited = m_context.wait(m_in_flight[usize()]);
    statistics_.window_wait_ns += u64(rstd::uint64_t(start.elapsed().as_nanos().to_primitive()));
    if (waited.is_err()) return waited;
    return Poll();
}

auto RegistryTextureContext::WaitForUploads(texture::Serial timeout)
    -> Result<empty, texture::Error> {
    for (const auto& token : m_in_flight) {
        auto waited = m_context.wait(token, timeout);
        if (waited.is_err()) return waited;
    }
    return Poll();
}

auto RegistryTextureContext::PendingBytes() const -> u64 {
    u64 bytes {};
    for (const auto& pending : m_pending)
        for (const auto& upload : pending.uploads) bytes += u64(upload.bytes.len().to_primitive());
    return bytes;
}

auto RegistryTextureContext::MakeRoom() -> Result<empty, texture::Error> {
    if (m_recording.is_some()) {
        if (! m_recording->cancelled()) return Err(texture::Error { texture::ErrorKind::Busy });
        CancelRecording();
    }
    if (m_pending.len() >= MaxPendingContents) return Flush();
    return WaitWindow();
}

auto RegistryTextureContext::Queue(Vec<TextureSlot> slots, Vec<texture::TextureUpload> uploads,
                                   bool transparent, Option<Arc<dyn<TextureProducer>>> producer)
    -> Result<PreparedImageAllocation, resource::ResourceError> {
    vulkan::ImageSlotsRef native;
    if (slots.is_empty()) return Failure("texture slots unavailable");
    for (const auto& slot : slots) {
        if (! slot.view.valid() || ! slot.sampler.valid()) return Failure("invalid texture slot");
        const auto identity = slot.view.texture().identity();
        if (identity.device != m_context.session().epoch() ||
            identity.epoch != m_context.session().epoch() ||
            slot.sampler.identity().device != identity.device ||
            slot.sampler.identity().epoch != identity.epoch ||
            (slot.attachment_view.valid() && slot.attachment_view.texture().identity() != identity))
            return Failure("texture slot device mismatch");
        auto image = vulkan::native_texture(slot.view.texture());
        auto view =
            vulkan::native_view(slot.attachment_view.valid() ? slot.attachment_view : slot.view);
        auto sampler = vulkan::native_sampler(slot.sampler);
        if (image.is_err() || view.is_err() || sampler.is_err())
            return Failure("native texture binding unavailable");
        auto extent = texture::mip_extent(slot.view.texture().description(),
                                          slot.view.description().range.first_mip);
        vulkan::ImageParameters binding;
        binding.handle       = image.unwrap_unchecked();
        binding.view         = view.unwrap_unchecked();
        binding.sampler      = sampler.unwrap_unchecked();
        binding.extent       = { extent.width, extent.height, 1 };
        binding.mipmap_level = slot.view.description().range.mip_count;
        binding.generation   = u64(slot.view.texture().identity().resource);
        native.slots.push(rstd::move(binding));
    }
    for (const auto& upload : uploads) {
        if (texture::validate_upload(upload).is_err()) return Failure("invalid texture upload");
        bool target_found {};
        for (const auto& slot : slots) {
            if (slot.view.texture().identity() == upload.target.texture().identity()) {
                target_found = true;
                break;
            }
        }
        if (! target_found) return Failure("texture upload target mismatch");
    }
    auto allocation =
        Arc<TextureAllocation>::make(rstd::move(slots), rstd::move(native), rstd::move(producer));
    return QueueUpdate(rstd::move(allocation), rstd::move(uploads), transparent);
}

auto RegistryTextureContext::QueueUpdate(Arc<TextureAllocation>      allocation,
                                         Vec<texture::TextureUpload> uploads, bool transparent)
    -> Result<PreparedImageAllocation, resource::ResourceError> {
    Option<vulkan::ImageUploadTicket> ticket;
    if (! uploads.is_empty() || transparent) {
        ++m_next_ticket;
        if (m_next_ticket == u64()) ++m_next_ticket;
        ticket = Some(vulkan::ImageUploadTicket { .value = m_next_ticket });
        allocation->MarkPending();
        m_pending.push({ *ticket, allocation.clone(), rstd::move(uploads), transparent });
        statistics_.peak_pending_contents =
            rstd::cmp::max(statistics_.peak_pending_contents, u64(m_pending.len().to_primitive()));
        statistics_.peak_pending_bytes =
            rstd::cmp::max(statistics_.peak_pending_bytes, PendingBytes());
    }
    return Ok(PreparedImageAllocation { rstd::move(allocation), ticket });
}
} // namespace vrento::resource_registry
