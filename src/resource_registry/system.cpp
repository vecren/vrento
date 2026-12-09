module vrento;
import :resource_registry.system;
import rstd;
import :resource;
import :vulkan.api;

import :resource_registry.owner;
import :resource_registry.prepared;
import :resource_registry.state;
import :resource_registry.lifetime;
import :resource_registry.local_output;
import :vulkan.texture;
import :vulkan.pipeline_prepare;
import :vulkan.graph;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace vrento::resource_registry
{

PreparedResourceUploads::PreparedResourceUploads(vulkan::DeviceSession                 session,
                                                 rstd::sync::Arc<FrameSubmissionLease> frame,
                                                 texture::Serial                       recording,
                                                 Vec<PreparedTextureUpdate>            updates)
    : session_(rstd::move(session)),
      frame_(rstd::move(frame)),
      recording_(recording),
      updates_(rstd::move(updates)),
      buffer_writes_(frame_->uploads.lock().unwrap()->recorded_buffers.Snapshot()) {}

auto PreparedResourceUploads::BufferBinding(const vulkan::BufferAllocation& allocation) const
    -> rstd::sync::Arc<dyn<vulkan::GraphBinding>> {
    Vec<vulkan::GraphRange> writes;
    for (const auto& write : buffer_writes_.ranges(allocation.identity()))
        writes.push({ .offset = write.offset, .size = write.size });
    return rstd::sync::Arc<dyn<vulkan::GraphBinding>>::make(vulkan::GraphUploadedBufferBinding(
        session_, allocation.clone(), frame_->receipt, rstd::move(writes)));
}

auto PreparedResourceUploads::Writes() const -> Vec<texture::TextureAccess> {
    Vec<texture::TextureAccess> writes;
    for (const auto& update : updates_)
        for (auto write : update.Writes()) writes.push(rstd::move(write));
    return writes;
}

auto PreparedResourceUploads::Add(PreparedTextureUpdate update) -> Result<empty, texture::Error> {
    if (frame_->uploads.lock().unwrap()->recorded)
        return Err(texture::Error { texture::ErrorKind::Invalid });
    updates_.push(rstd::move(update));
    return Ok(empty {});
}

auto PreparedResourceUploads::Record(texture::Submission& work)
    -> Result<empty, resource::ResourceError> {
    auto recording = vulkan::texture_recording(work, session_);
    if (recording.is_err())
        return Err(resource::ResourceError::texture(recording.unwrap_err(), "record uploads"_Str));
    auto uploads = frame_->uploads.lock().unwrap();
    if (recording.unwrap()->identity != recording_ || uploads->recorded)
        return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Invalid,
                                             .message = "wrong or recorded upload batch"_Str });
    vvk::CommandBuffer command(recording.unwrap()->command, session_.device().handle().Dispatch());
    auto               buffers = frame_->buffer_owner->manager.lock().unwrap()->TryRecordUploads(
        command, uploads->recorded_buffers);
    if (buffers.is_err()) return Err(resource::ResourceError::backend(buffers.unwrap_err()));
    for (const auto& update : updates_) {
        auto result = update.Record(work, session_);
        if (result.is_err())
            return Err(
                resource::ResourceError::texture(result.unwrap_err(), "record texture update"_Str));
    }
    uploads->recorded = true;
    // Staging owns recorded bytes; keep only access descriptions with the frame.
    for (auto& update : updates_)
        for (auto& upload : update.uploads) upload.bytes = {};
    return Ok(empty {});
}

auto PipelinePreparation::clone() const -> PipelinePreparation {
    return { resource,
             render_pass,
             cache_key,
             render_pass_key.clone(),
             cache_hit,
             cache_observed_count,
             render_pass_cache_hit,
             render_pass_cache_observed_count,
             physical.clone() };
}

auto RenderResourceSystem::Statistics() const -> ResourceStatistics {
    if (! Ready()) return {};
    auto manager = m_registries.BufferManager();
    return { m_registries.Buffers().Allocations(),
             manager->statistics(),
             m_registries.Textures().Statistics(),
             manager->uploadCacheStatistics() };
}

RenderResourceSystem::~RenderResourceSystem() {
    m_prepare_session = None();
    ClosePipelinePreparation();
}

auto RenderResourceSystem::SetPipelinePreparationMode(vulkan::PipelinePreparationMode mode)
    -> Result<empty, resource::ResourceError> {
    if (! Ready() || ! m_pipeline_recipes.is_empty() || ! m_pending_pipeline_uses.is_empty())
        return Err(resource::ResourceError { resource::ResourceErrorKind::Busy,
                                             rstd::format("pipeline preparation is busy") });
    auto created = vulkan::PipelinePreparationQueue::create(TextureContext().session(), mode);
    if (created.is_err()) return Err(rstd::move(created).unwrap_err());
    m_pipeline_preparation = Some(created.unwrap());
    return Ok(empty {});
}

auto RenderResourceSystem::TryInitialize(vulkan::DeviceSession session)
    -> Result<empty, resource::ResourceError> {
    auto initialized = m_registries.TryInitialize(rstd::move(session));
    if (initialized.is_err()) return initialized;
    return Ok(empty {});
}

auto RenderResourceSystem::TryPrepareImage(rstd::sync::Arc<Image> image)
    -> Result<bool, resource::ResourceError> {
    if (! Ready()) return Ok(false);
    return m_registries.Textures().TryPrepareImage(rstd::move(image));
}

auto RenderResourceSystem::RenderedTarget(ref<str> name)
    -> Result<Preparation<texture::TextureViewRef>, resource::ResourceError> {
    return RenderedTarget(
        m_registries.TextureEntries().Find(resource::TextureRequestKind::RenderTarget, name));
}

auto RenderResourceSystem::RenderedTarget(Option<resource::TextureHandle> handle)
    -> Result<Preparation<texture::TextureViewRef>, resource::ResourceError> {
    if (! Ready())
        return Err(resource::ResourceError { resource::ResourceErrorKind::Closed,
                                             rstd::format("resources are closed") });
    auto physical = handle ? m_registries.TextureEntries().ResolveCurrent(*handle) : None();
    if (! physical || (**physical).allocation->Slots().is_empty())
        return Err(resource::ResourceError { resource::ResourceErrorKind::MissingContent,
                                             rstd::format("rendered target unavailable") });
    auto view    = (**physical).allocation->Slots()[usize()].view;
    auto checked = view.texture().check();
    if (checked.is_err())
        return Err(
            resource::ResourceError::texture(checked.unwrap_err(), "check rendered target"_Str));
    if (! view.texture().ready().valid()) return Ok(PendingPreparation {});
    texture::ViewDesc selected;
    selected.range = { view.description().range.aspect, 0, 1, 0, 1 };
    auto result    = TextureContext().CreateView(view.texture(), selected);
    if (result.is_err())
        return Err(resource::ResourceError::texture(result.unwrap_err(),
                                                    "create rendered target view"_Str));
    return Ok(result.unwrap());
}

auto RenderResourceSystem::SetTextureProducerFactory(
    rstd::sync::Arc<dyn<TextureProducerFactory>> factory)
    -> Result<empty, resource::ResourceError> {
    if (! Ready())
        return Err(resource::ResourceError { resource::ResourceErrorKind::Closed,
                                             rstd::format("resource system is not initialized") });
    return m_registries.Textures().SetProducerFactory(rstd::move(factory));
}

void RenderResourceSystem::Reset() {
    AbortPreparePlan();
    m_prepare_status = {};
    ClosePipelinePreparation();
    if (Ready()) {
        (void)TextureContext().session().wait_idle();
        (void)m_registries.Textures().Poll();
    }
    m_frame            = None();
    m_prepare_rollback = None();
    m_prepared         = PreparedResourceTable {};
    m_registries.Reset();
}

auto RenderResourceSystem::PreparePlan(
    const resource::ResourcePlan& plan, ResourceContentProviders providers,
    resource::ResourcePlanSections                         sections,
    Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer)
    -> Result<empty, resource::ResourceError> {
    auto started = BeginPreparePlan(plan, rstd::move(providers), sections, texture_observer);
    if (started.is_err()) return Err(rstd::move(started).unwrap_err_unchecked());
    auto session = rstd::move(started).unwrap_unchecked();
    while (true) {
        auto progress = ContinuePreparePlan(session, texture_observer);
        if (progress.is_err()) return Err(rstd::move(progress).unwrap_err_unchecked());
        if (progress.unwrap_unchecked() == ResourcePrepareProgress::Complete) break;
    }
    return CommitPreparePlan(session);
}

auto RenderResourceSystem::PrepareActive() const -> bool {
    return m_prepare_status.state == ResourcePrepareState::Preparing ||
           m_prepare_status.state == ResourcePrepareState::Prepared;
}

auto RenderResourceSystem::CancelPreparePlan(u64 id) -> bool {
    if (id != m_prepare_status.id || ! PrepareActive()) return false;
    AbortPreparePlan();
    return true;
}

void RenderResourceSystem::RemovePreparedGraphics(
    slice<resource::PipelineUseHandle>       pipelines,
    slice<resource::RenderPassUseHandle>     render_passes,
    slice<resource::FramebufferUseHandle>    framebuffers,
    slice<resource::DescriptorBindingHandle> descriptors,
    slice<resource::ExternalUseHandle>       externals) {
    for (usize index {}; index < pipelines.len(); ++index) m_prepared.Remove(pipelines[index]);
    for (usize index {}; index < render_passes.len(); ++index) {
        m_prepared.Remove(render_passes[index]);
    }
    for (usize index {}; index < framebuffers.len(); ++index) {
        m_prepared.Remove(framebuffers[index]);
    }
    for (usize index {}; index < descriptors.len(); ++index) {
        m_prepared.Remove(descriptors[index]);
    }
    for (usize index {}; index < externals.len(); ++index) {
        m_prepared.Remove(externals[index]);
    }
}

auto RenderResourceSystem::PreparePipelineLayout(const vulkan::Device&        device,
                                                 const PipelineLayoutRequest& request)
    -> Result<resource::PipelineLayoutHandle, resource::ResourceError> {
    auto prepared =
        m_registries.PipelineLayouts().Ensure(device, request, m_registries.DescriptorLayouts());
    if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err_unchecked());
    return Ok(rstd::move(prepared).unwrap_unchecked().handle);
}

auto RenderResourceSystem::UpdateDescriptorImages(resource::DescriptorBindingHandle handle,
                                                  slice<DescriptorImageBinding>     images)
    -> Result<empty, resource::ResourceError> {
    auto updated = ReplaceDescriptorImages(handle, images);
    if (updated.is_err()) return updated;
    m_prepared.ForgetDescriptorTextures(handle);
    return Ok(empty {});
}

auto RenderResourceSystem::UpdateDescriptorTextures(resource::DescriptorBindingHandle handle,
                                                    slice<DescriptorTextureBinding>   textures)
    -> Result<empty, resource::ResourceError> {
    auto sources = Vec<DescriptorTextureBinding>::from(textures);
    auto images  = ResolveDescriptorTextures(sources.as_slice());
    if (images.is_err()) return Err(images.unwrap_err());
    auto updated = ReplaceDescriptorImages(handle, images->as_slice());
    if (updated.is_err()) return updated;
    if (! m_prepared.TrackDescriptorTextures(handle, sources.as_slice()))
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::InvalidUse,
            .message = rstd::format("descriptor texture bindings invalid") });
    return Ok(empty {});
}

bool RenderResourceSystem::HasPendingUploads() const {
    return m_registries.BufferManager()->HasPendingUploads() ||
           m_registries.Textures().HasPendingUploads();
}

bool RenderResourceSystem::RecordPendingUploads(texture::Submission& work) {
    auto prepared = PreparePendingUploads(work);
    return prepared.is_ok() && prepared->Record(work).is_ok();
}

auto RenderResourceSystem::TryCommitUploads() -> Result<empty, texture::Error> {
    if (! Ready()) return Err(texture::Error { texture::ErrorKind::Closed });
    m_registries.TextureEntries().ReservePublications();
    auto result = m_registries.Textures().Flush();
    m_registries.TextureEntries().PublishSubmitted();
    return result;
}

auto RenderResourceSystem::TryWaitSubmission(const texture::SubmissionToken& token,
                                             texture::Serial                 timeout)
    -> Result<empty, texture::Error> {
    if (! Ready()) return Err(texture::Error { texture::ErrorKind::Closed });
    auto waited = TextureContext().wait(token, timeout);
    if (waited.is_err()) return waited;
    return m_registries.Textures().Poll();
}

auto RenderResourceSystem::TryWaitForUploads(texture::Serial timeout)
    -> Result<empty, texture::Error> {
    auto committed = TryCommitUploads();
    if (committed.is_err()) return committed;
    return m_registries.Textures().WaitForUploads(timeout);
}

bool RenderResourceSystem::UseTexture(texture::Submission& work, resource::TextureUseHandle use,
                                      TextureStateKind target, TextureSubresourceRange range,
                                      bool discard, usize slot, texture::Stages stages) {
    auto prepared = m_prepared.Resolve(use);
    return prepared.is_some() &&
           UsePreparedTexture(work, **prepared, target, range, discard, slot, stages);
}

bool RenderResourceSystem::GenerateMipmaps(texture::Submission&       work,
                                           resource::TextureUseHandle use) {
    auto prepared = m_prepared.Resolve(use);
    if (prepared.is_none()) return false;
    auto selected = (**prepared).ActiveTexture();
    if (selected.is_err()) return false;
    return vulkan::generate_texture_mipmaps(work, TextureContext().session(), selected->view)
        .is_ok();
}

auto RenderResourceSystem::UpdateBuffer(resource::BufferUseHandle use, slice<u8> content)
    -> Result<empty, resource::ResourceError> {
    auto prepared = m_prepared.Resolve(use);
    if (prepared.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("prepared buffer use {} is unavailable", use.index),
        });
    }
    auto manager = m_registries.BufferBackend();
    auto backend = dyn<vulkan::BufferBackend>::from_ref(manager);
    return m_registries.Buffers().Update(
        (**prepared).buffer.resource, content, backend.as_mut_ref());
}

bool RenderResourceSystem::Collect(ref<dyn<vulkan::MemoryBudgetSource>> memory) {
    if (! Ready()) return false;
    auto polled = m_registries.Textures().Poll();
    if (polled.is_err()) return false;
    m_registries.PipelineCache().PruneExpired();
    m_registries.PipelineLayouts().PruneExpired();
    m_registries.RenderPassCache().PruneExpired();
    m_registries.FramebufferCache().PruneExpired();
    m_registries.Memory().Refresh(memory);
    if (m_registries.Memory().ShouldEvictTransient()) {
        m_registries.TextureEntries().EvictUnused();
        m_registries.Buffers().EvictUnused();
        m_registries.BufferManager()->Trim();
    }
    const bool cached =
        m_registries.BufferManager()->CollectUploadCache(m_registries.Memory().upload_cache);
    return cached || TextureContext().hasPendingSubmissions();
}

auto RenderResourceSystem::PrepareRegion(ref<str> key, texture::TextureUpload upload, usize slot)
    -> Result<Option<PreparedTextureUpdate>, resource::ResourceError> {
    return PrepareRegion(
        m_registries.TextureEntries().Find(resource::TextureRequestKind::Imported, key),
        rstd::move(upload),
        slot);
}

auto RenderResourceSystem::PrepareRegion(const resource::TextureResourceRef& definition,
                                         texture::TextureUpload upload, usize slot)
    -> Result<Option<PreparedTextureUpdate>, resource::ResourceError> {
    return PrepareRegion(m_registries.TextureEntries().Find(definition), rstd::move(upload), slot);
}

auto RenderResourceSystem::PrepareRegion(Option<resource::TextureHandle> handle,
                                         texture::TextureUpload upload, usize slot)
    -> Result<Option<PreparedTextureUpdate>, resource::ResourceError> {
    if (! handle) return Ok(None());
    auto physical = m_registries.TextureEntries().ResolveCurrent(*handle);
    if (! physical) return Ok(None());
    auto       allocation = (**physical).allocation.clone();
    const auto slots      = allocation->Slots();
    if (slot >= slots.len())
        return Err(resource::ResourceError { resource::ResourceErrorKind::InvalidUse,
                                             rstd::format("invalid texture slot") });
    upload.target = slots[slot].view;
    if (texture::validate_upload(upload).is_err())
        return Err(resource::ResourceError { resource::ResourceErrorKind::Invalid,
                                             rstd::format("invalid texture region") });
    Vec<texture::TextureUpload> uploads;
    uploads.push(rstd::move(upload));
    return Ok(Some(PreparedTextureUpdate { rstd::move(allocation), rstd::move(uploads) }));
}

FontAtlasUploadStatus RenderResourceSystem::QueueRegion(texture::Submission& work, ref<str> key,
                                                        texture::TextureUpload upload, usize slot) {
    if (! work.valid()) return FontAtlasUploadStatus::Failed;
    auto prepared = PrepareRegion(key, rstd::move(upload), slot);
    if (prepared.is_err()) return FontAtlasUploadStatus::Failed;
    auto region = prepared.unwrap();
    if (! region) return FontAtlasUploadStatus::NotResident;
    return region->Record(work, TextureContext().session()).is_ok()
               ? FontAtlasUploadStatus::Recorded
               : FontAtlasUploadStatus::Failed;
}

auto RenderResourceSystem::TryCreateLocalSwapchain(const vulkan::Device& device, unsigned width,
                                                   unsigned height, VkImageTiling tiling)
    -> Result<ExSwapchainOwner, resource::ResourceError> {
    if (! Ready() || *device.handle() != *TextureContext().session().device().handle())
        return Err(resource::ResourceError::backend(
            { "local output"_Str, vulkan::BackendCause::Closed() }));
    return CreateSessionLocalOutput(TextureContext(), width, height, tiling);
}

auto RenderResourceSystem::TryCreateHeadlessSurface(unsigned width, unsigned height)
    -> Result<ExSwapchainOwner, resource::ResourceError> {
    if (! Ready())
        return Err(resource::ResourceError::backend(
            { "headless output"_Str, vulkan::BackendCause::Closed() }));
    return CreateSessionHeadlessOutput(TextureContext().session(), width, height);
}

void RenderResourceSystem::ClearTextures() {
    AbortPreparePlan();
    m_prepare_status   = {};
    m_prepare_rollback = None();
    m_prepared         = PreparedResourceTable {};
    m_registries.Textures().DiscardPendingUploads();
    m_registries.TextureEntries().Reset();
    m_registries.Textures().ClearProducers();
}

void RenderResourceSystem::ReleasePipelineRecipes() {
    for (const auto& entry : m_pipeline_recipes)
        m_registries.Pipelines().ReleaseRecipe(entry.recipe);
    m_pipeline_recipes.clear();
    m_pending_pipeline_uses.clear();
}

void RenderResourceSystem::ClosePipelinePreparation() {
    if (m_pipeline_preparation) m_pipeline_preparation->close();
    ReleasePipelineRecipes();
    m_pipeline_preparation = None();
}

auto RenderResourceSystem::BeginPreparePlan(const resource::ResourcePlan& plan, ResourceContentProviders providers,
                                            resource::ResourcePlanSections sections,
                                            Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer) -> Result<u64, resource::ResourceError> {
    if (PrepareActive()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::Busy,
            .message = rstd::format("resource prepare transaction is already active"),
        });
    }
    if (! Ready())
        return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Closed,
                                             .message = rstd::format("resources are closed") });
    m_prepare_status = {
        ++m_next_prepare_id, ResourcePrepareState::Preparing, sections, None()
    };
    if (! m_registries.TextureEntries().BeginPrepareTransaction()) {
        auto error = resource::ResourceError {
            .kind    = resource::ResourceErrorKind::Busy,
            .message = rstd::format("texture prepare transaction is already active")
        };
        m_prepare_status.state = ResourcePrepareState::Failed;
        m_prepare_status.error = Some(resource::ResourceErrorSnapshot::capture(error));
        return Err(rstd::move(error));
    }
    auto image_backend  = dyn<TexturePrepareBackend>::from_ref(m_registries.Textures());
    auto manager = m_registries.BufferBackend();
    auto buffer_backend = dyn<vulkan::BufferBackend>::from_ref(manager);
    ResourcePrepareService service(m_registries.TextureEntries(),
                                   Some(image_backend.as_mut_ref()),
                                   m_registries.Buffers(),
                                   buffer_backend.as_mut_ref(),
                                   m_registries.Shaders());
    auto started = service.Begin(plan, rstd::move(providers), sections, texture_observer);
    if (started.is_err()) {
        auto error = rstd::move(started).unwrap_err_unchecked();
        FailPreparePlan(error);
        return Err(rstd::move(error));
    }
    m_prepare_session.insert(rstd::move(started).unwrap_unchecked());
    return Ok(m_prepare_status.id);
}

auto RenderResourceSystem::ContinuePreparePlan(
                                               u64 id, Option<mut_ref<dyn<resource::TexturePrepareObserver>>> texture_observer)
    -> Result<ResourcePrepareProgress, resource::ResourceError> {
    if (id != m_prepare_status.id ||
        m_prepare_status.state != ResourcePrepareState::Preparing || ! m_prepare_session) {
        auto error =
            resource::ResourceError { .kind = resource::ResourceErrorKind::StaleTransaction,
                                      .message =
                                          "resource prepare transaction is not active"_Str };
        error.contexts.push(
            resource::ResourceErrorContext::Transaction(id, m_prepare_status.id));
        return Err(rstd::move(error));
    }
    auto& session   = *m_prepare_session;
    auto  committed = TryCommitUploads();
    if (committed.is_err()) {
        auto error = resource::ResourceError::texture(committed.unwrap_err(),
                                                      "submit texture prepare batch"_Str);
        FailPreparePlan(error);
        return Err(rstd::move(error));
    }
    auto image_backend  = dyn<TexturePrepareBackend>::from_ref(m_registries.Textures());
    auto manager = m_registries.BufferBackend();
    auto buffer_backend = dyn<vulkan::BufferBackend>::from_ref(manager);
    ResourcePrepareService service(m_registries.TextureEntries(),
                                   Some(image_backend.as_mut_ref()),
                                   m_registries.Buffers(),
                                   buffer_backend.as_mut_ref(),
                                   m_registries.Shaders());
    auto                   progress = service.Continue(session, texture_observer);
    if (progress.is_err()) {
        auto error = rstd::move(progress).unwrap_err_unchecked();
        FailPreparePlan(error);
        return Err(rstd::move(error));
    }
    if (progress.unwrap_unchecked() == ResourcePrepareProgress::BatchReady) {
        return Ok(ResourcePrepareProgress::BatchReady);
    }

    const auto sections = session.Sections();
    auto       next     = rstd::move(session).TakeTable();
    auto       previous = m_prepared.clone();
    auto       changed  = sections == resource::ResourcePlanTextures
                              ? next.ChangedTextureBindings(m_prepared)
                              : Vec<resource::TextureUseHandle>();
    next.CarryForward(rstd::move(m_prepared), sections);
    next.IndexPhysicalBindings();
    m_prepared             = rstd::move(next);
    m_prepare_rollback     = Some(PrepareRollback {
        .table = rstd::move(previous),
    });
    m_prepare_session      = None();
    m_prepare_status.state = ResourcePrepareState::Prepared;
    auto refreshed         = RefreshTextureDescriptors(changed.as_slice());
    if (refreshed.is_err()) {
        auto error = refreshed.unwrap_err();
        FailPreparePlan(error);
        return Err(rstd::move(error));
    }
    return Ok(ResourcePrepareProgress::Complete);
}

void RenderResourceSystem::AbortPreparePlan() {
    m_prepare_session = None();
    if (PrepareActive()) m_prepare_status.state = ResourcePrepareState::Cancelled;
    ReleasePipelineRecipes();
    if (Ready()) m_registries.Textures().DiscardPendingUploads();
    m_registries.TextureEntries().DiscardPendingUploads();
    m_registries.TextureEntries().AbortPrepareTransaction();
    auto rollback = m_prepare_rollback.take();
    if (rollback.is_none()) return;
    m_prepared = rstd::move(rollback->table);
}

auto RenderResourceSystem::CommitPreparePlan(u64 id) -> Result<empty, resource::ResourceError> {
    if (id != m_prepare_status.id || m_prepare_status.state != ResourcePrepareState::Prepared) {
        auto error =
            resource::ResourceError { .kind = resource::ResourceErrorKind::StaleTransaction,
                                      .message =
                                          "resource prepare transaction is not prepared"_Str };
        error.contexts.push(
            resource::ResourceErrorContext::Transaction(id, m_prepare_status.id));
        return Err(rstd::move(error));
    }
    auto submitted = TryCommitUploads();
    if (submitted.is_err()) {
        auto error = resource::ResourceError {
            .message = rstd::format("submit prepared uploads failed"),
            .source  = Some(resource::ResourceErrorSource::Texture(submitted.unwrap_err()))
        };
        FailPreparePlan(error);
        return Err(rstd::move(error));
    }
    m_prepare_status.state = ResourcePrepareState::Committed;
    m_prepare_rollback     = None();
    m_registries.TextureEntries().CommitPrepareTransaction();
    auto active = m_prepared.TextureResources();
    m_registries.TextureEntries().RetainActive(active.as_slice());
    return Ok(empty {});
}

auto RenderResourceSystem::PreparePipeline(resource::PipelineUseHandle   pipeline_use,
                                           resource::RenderPassUseHandle render_pass_use,
                                           const vulkan::Device& device, vulkan::PipelineResourceRequest request)
    -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError> {
    Option<PipelineResourceResult> result;
    if (m_pipeline_preparation) {
        usize index {};
        for (; index < m_pipeline_recipes.len(); ++index)
            if (m_pipeline_recipes[index].use == pipeline_use) break;
        if (index < m_pipeline_recipes.len() &&
            ! m_registries.Pipelines().MatchesRecipe(m_pipeline_recipes[index].recipe,
                                                     request)) {
            m_registries.Pipelines().ReleaseRecipe(m_pipeline_recipes[index].recipe);
            m_pipeline_recipes.remove(index);
            index = m_pipeline_recipes.len();
        }
        if (index == m_pipeline_recipes.len()) {
            auto signature = vulkan::MakeRenderPassResourceDesc(request);
            auto recipe    = m_registries.Pipelines().RegisterRecipe(
                rstd::move(request), m_registries.PipelineLayouts());
            if (recipe.is_none())
                return Err(resource::ResourceError { resource::ResourceErrorKind::Invalid,
                                                     rstd::format("invalid pipeline recipe") });
            m_pipeline_recipes.push({ pipeline_use, recipe.unwrap(), signature });
        }
        auto& entry    = m_pipeline_recipes[index];
        auto  prepared = m_pipeline_preparation->prepare(entry.recipe, entry.signature);
        if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err());
        auto value = rstd::move(prepared).unwrap();
        if (value.error) return Err(rstd::move(*value.error));
        if (value.status == PipelineReadiness::Pending) return Ok(PendingPreparation {});
        result = value.pipeline.take();
        m_registries.Pipelines().ReleaseRecipe(entry.recipe);
        m_pipeline_recipes.remove(index);
    } else {
        PipelineResourceSystem system(device,
                                      m_registries.PipelineLayouts(),
                                      m_registries.PipelineCache(),
                                      m_registries.RenderPassCache());
        auto                   prepared = system.TryCreateGraphicsPipeline(rstd::move(request));
        if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err());
        if (! prepared->ready()) return Ok(PendingPreparation {});
        result = Some(prepared->take_ready());
    }
    if (result.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingContent,
            .message = rstd::format("prepare graphics pipeline failed"),
        });
    }
    return PublishPipeline(pipeline_use, render_pass_use, result.unwrap());
}

auto RenderResourceSystem::PreparePipeline(resource::PipelineUseHandle                         pipeline_use,
                                           resource::RenderPassUseHandle                       render_pass_use,
                                           const vulkan::Device&                               device,
                                           const rstd::sync::Arc<vulkan::PipelineStateRecipe>& source,
                                           resource::PipelineLayoutHandle                      layout,
                                           const vulkan::RenderPassResourceDesc&               signature)
    -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError> {
    auto& pipelines = m_registries.Pipelines();
    auto& layouts   = m_registries.PipelineLayouts();
    auto  recipe    = pipelines.RegisterStateRecipe(device, source, layout, layouts);
    if (recipe.is_err()) {
        if (! m_pending_pipeline_uses.is_empty())
            (void)m_pending_pipeline_uses.remove(pipeline_use);
        return Err(recipe.unwrap_err());
    }
    if (m_pipeline_preparation) {
        auto prepared = m_pipeline_preparation->prepare(recipe.unwrap(), signature);
        if (prepared.is_ok() && prepared->status == PipelineReadiness::Pending) {
            (void)m_pending_pipeline_uses.insert(pipeline_use);
            return Ok(PendingPreparation {});
        }
        if (! m_pending_pipeline_uses.is_empty())
            (void)m_pending_pipeline_uses.remove(pipeline_use);
        if (prepared.is_err()) return Err(prepared.unwrap_err());
        auto value = prepared.unwrap();
        if (value.error) return Err(value.error.take().unwrap());
        if (! value.pipeline)
            return Err(
                resource::ResourceError { .kind = resource::ResourceErrorKind::MissingContent,
                                          .message = "prepare graphics pipeline failed"_Str });
        return PublishPipeline(pipeline_use, render_pass_use, value.pipeline.take().unwrap());
    }
    auto prepared = pipelines.TryEnsureRecipe(
        device, recipe.unwrap(), signature, m_registries.RenderPassCache(), layouts);
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    if (! prepared->ready()) return Ok(PendingPreparation {});
    return PublishPipeline(pipeline_use, render_pass_use, prepared->take_ready());
}

auto RenderResourceSystem::PublishPipeline(resource::PipelineUseHandle   pipeline_use,
                                           resource::RenderPassUseHandle render_pass_use,
                                           PipelineResourceResult        result)
    -> Result<vrento::Preparation<PipelinePreparation>, resource::ResourceError> {
    m_prepared.PublishPipeline(
        PreparedPipeline { .use         = pipeline_use,
                           .resource    = result.handle,
                           .render_pass = result.render_pass,
                           .physical    = result.pipeline.clone() },
        PreparedRenderPass { .use       = render_pass_use,
                             .resource  = result.render_pass,
                             .cache_key = result.render_pass_key.clone(),
                             .physical  = result.render_pass_physical.clone() });
    return Ok(PipelinePreparation {
        .resource                         = result.handle,
        .render_pass                      = result.render_pass,
        .cache_key                        = result.cache_key,
        .render_pass_key                  = rstd::move(result.render_pass_key),
        .cache_hit                        = result.cache_hit,
        .cache_observed_count             = result.cache_observed_count,
        .render_pass_cache_hit            = result.render_pass_cache_hit,
        .render_pass_cache_observed_count = result.render_pass_cache_observed_count,
        .physical                         = rstd::move(result.pipeline),
    });
}

auto RenderResourceSystem::PrepareFramebuffer(resource::FramebufferUseHandle         framebuffer_use,
                                              resource::RenderPassUseHandle          render_pass_use,
                                              const vulkan::Device&                  device,
                                              Vec<vulkan::FramebufferAttachmentDesc> attachments, VkExtent2D extent)
    -> Result<FramebufferPreparation, resource::ResourceError> {
    auto render_pass = m_prepared.Resolve(render_pass_use);
    if (render_pass.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("prepared render pass unavailable"),
        });
    }
    FramebufferResourceSystem system(
        device, m_registries.FramebufferCache(), m_registries.FramebufferDiagnostics());
    auto result = system.TryCreateFramebuffer(vulkan::FramebufferResourceRequest {
        .render_pass     = **(**render_pass).physical,
        .render_pass_key = (**render_pass).cache_key.clone(),
        .attachments     = rstd::move(attachments),
        .extent          = extent,
    });
    if (result.is_err()) return Err(rstd::move(result).unwrap_err());
    if (! m_prepared.Insert(PreparedFramebuffer {
            .use      = framebuffer_use,
            .resource = result->handle,
            .physical = result->framebuffer.clone(),
        })) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::DuplicateUse,
            .message = rstd::format("duplicate prepared framebuffer use"),
        });
    }
    return Ok(FramebufferPreparation {
        .resource             = result->handle,
        .cache_key            = rstd::move(result->cache_key),
        .cache_hit            = result->cache_hit,
        .cache_observed_count = result->cache_observed_count,
    });
}

auto RenderResourceSystem::PrepareRenderPass(resource::RenderPassUseHandle use, const vulkan::Device& device,
                                             const vulkan::RenderPassResourceDesc& desc)
    -> Result<RenderPassPreparation, resource::ResourceError> {
    auto result = m_registries.RenderPasses().TryEnsure(device, desc);
    if (result.is_err()) return Err(rstd::move(result).unwrap_err());
    if (! m_prepared.Insert(PreparedRenderPass {
            .use       = use,
            .resource  = result->handle,
            .cache_key = result->cache_key.clone(),
            .physical  = result->render_pass.clone(),
        })) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::DuplicateUse,
            .message = rstd::format("duplicate prepared render pass use"),
        });
    }
    return Ok(RenderPassPreparation {
        .resource             = result->handle,
        .cache_key            = rstd::move(result->cache_key),
        .cache_hit            = result->cache_hit,
        .cache_observed_count = result->cache_observed_count,
    });
}

auto RenderResourceSystem::PrepareDescriptor(const vulkan::Device&          device,
                                             resource::PipelineLayoutHandle pipeline_layout, u32 set_index,
                                             slice<DescriptorImageBinding>  images,
                                             slice<DescriptorBufferBinding> buffers, DescriptorBindingReuse reuse)
    -> Result<resource::DescriptorBindingHandle, resource::ResourceError> {
    auto layout_resource = m_registries.PipelineLayouts().Resolve(pipeline_layout);
    if (layout_resource.is_none() ||
        rstd::as_cast<usize>(set_index) >= (**layout_resource).descriptor_layouts.len()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("pipeline descriptor layout unavailable"),
        });
    }
    auto layout = m_registries.DescriptorLayouts().Resolve(
        (**layout_resource).descriptor_layouts[rstd::as_cast<usize>(set_index)]);
    if (layout.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("descriptor layout unavailable"),
        });
    }
    auto prepared = m_registries.Descriptors().Prepare(
        device, set_index.to_primitive(), **layout, images, buffers, reuse);
    if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err_unchecked());
    auto binding = rstd::move(prepared).unwrap_unchecked();
    auto handle  = binding.handle;
    if (! m_prepared.Insert(rstd::move(binding))) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::DuplicateUse,
            .message = rstd::format("duplicate descriptor binding {}", handle.index),
        });
    }
    return Ok(handle);
}

auto RenderResourceSystem::PrepareTextureDescriptor(const vulkan::Device&          device,
                                                    resource::PipelineLayoutHandle layout, u32 set,
                                                    slice<DescriptorTextureBinding> textures,
                                                    slice<DescriptorBufferBinding>  buffers)
    -> Result<resource::DescriptorBindingHandle, resource::ResourceError> {
    auto images = ResolveDescriptorTextures(textures);
    if (images.is_err()) return Err(images.unwrap_err());
    auto descriptor = PrepareDescriptor(
        device, layout, set, images->as_slice(), buffers, DescriptorBindingReuse::Exclusive);
    if (descriptor.is_err()) return descriptor;
    if (! m_prepared.TrackDescriptorTextures(*descriptor, textures)) {
        m_prepared.Remove(*descriptor);
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::InvalidUse,
            .message = rstd::format("descriptor texture bindings invalid") });
    }
    return descriptor;
}

auto RenderResourceSystem::RefreshTextureDescriptors(slice<resource::TextureUseHandle> changed)
    -> Result<empty, resource::ResourceError> {
    auto affected = m_prepared.AffectedTextureDescriptors(changed);
    for (auto descriptor : affected) {
        auto updated =
            UpdateDescriptorTextures(descriptor, m_prepared.DescriptorTextures(descriptor));
        if (updated.is_err()) return updated;
    }
    return Ok(empty {});
}

auto RenderResourceSystem::BeginFrame() -> Result<texture::Submission, texture::Error> {
    if (! Ready()) return Err(texture::Error { texture::ErrorKind::Closed });
    if (m_frame.is_some()) {
        if ((*m_frame)->receipt.uncertain())
            return Err(texture::Error { texture::ErrorKind::Closed });
        if (! (*m_frame)->receipt.cancelled() && ! (*m_frame)->receipt.submitted())
            return Err(texture::Error { texture::ErrorKind::Busy });
        if ((*m_frame)->receipt.cancelled())
            (*m_frame)->uploads.lock().unwrap()->recorded_buffers = vulkan::RecordedBufferUploads {};
        m_frame = None();
        m_registries.Textures().CancelRecording();
    }
    auto window = m_registries.Textures().WaitWindow();
    if (window.is_err()) return Err(window.unwrap_err_unchecked());
    auto begun = TextureContext().Begin();
    if (begun.is_err()) return Err(begun.unwrap_err_unchecked());
    auto work  = rstd::move(begun).unwrap_unchecked();
    auto frame = rstd::sync::Arc<FrameSubmissionLease>::make(
        m_registries.BufferOwner(), m_prepared.Leases(), work.receipt());
    work.retain(frame.clone());
    m_frame = Some(rstd::move(frame));
    return Ok(rstd::move(work));
}

auto RenderResourceSystem::PreparePendingUploads(texture::Submission& work)
    -> Result<PreparedResourceUploads, resource::ResourceError> {
    if (! m_frame || (*m_frame)->uploads.lock().unwrap()->prepared || ! (*m_frame)->receipt.same(work.receipt()))
        return Err(resource::ResourceError { .kind    = resource::ResourceErrorKind::Invalid,
                                             .message = "wrong or prepared upload batch"_Str });
    auto recording = vulkan::texture_recording(work, TextureContext().session());
    if (recording.is_err())
        return Err(
            resource::ResourceError::texture(recording.unwrap_err(), "prepare uploads"_Str));
    m_registries.TextureEntries().ReservePublications();
    auto updates = m_registries.Textures().PreparePendingUploads(work);
    if (updates.is_err())
        return Err(resource::ResourceError::texture(updates.unwrap_err(),
                                                    "prepare texture updates"_Str));
    {
        auto uploads = (*m_frame)->uploads.lock().unwrap();
        auto buffers = m_registries.BufferManager()->TryPreparePendingUploads(uploads->recorded_buffers);
        if (buffers.is_err()) return Err(resource::ResourceError::backend(buffers.unwrap_err()));
        uploads->prepared = true;
    }
    return Ok(PreparedResourceUploads(TextureContext().session(),
                                      m_frame->clone(),
                                      recording.unwrap()->identity,
                                      updates.unwrap()));
}

auto RenderResourceSystem::SubmitFrame(texture::Submission work) -> Result<texture::SubmissionToken, texture::Error> {
    if (m_frame.is_none() || ! (*m_frame)->receipt.same(work.receipt()))
        return Err(texture::Error { texture::ErrorKind::Invalid });
    auto frame = m_frame->clone();
    auto uploads = frame->uploads.lock().unwrap();
    if (! uploads->recorded && (uploads->prepared || HasPendingUploads()))
        return Err(texture::Error { texture::ErrorKind::Invalid });
    if (uploads->recorded_buffers.Valid()) {
        auto committed = m_registries.BufferManager()->CommitRecordedUploads(
            rstd::move(uploads->recorded_buffers));
        if (committed.is_none()) return Err(texture::Error { texture::ErrorKind::Backend });
        uploads->buffer_uploads = Some(rstd::move(*committed));
    }
    auto submitted = TextureContext().Submit(rstd::move(work));
    if (submitted.is_err()) {
        if (frame->receipt.cancelled()) {
            auto buffers = uploads->buffer_uploads.take();
            if (buffers.is_some() &&
                ! m_registries.BufferManager()->RestoreUploads(rstd::move(*buffers)))
                return Err(texture::Error { texture::ErrorKind::Backend });
            m_registries.Textures().CancelRecording();
            m_frame = None();
        }
        return Err(submitted.unwrap_err_unchecked());
    }
    auto token = rstd::move(submitted).unwrap_unchecked();
    if (! frame->receipt.submitted())
        return Err(texture::Error { texture::ErrorKind::Backend });
    if (uploads->recorded &&
        ! m_registries.Textures().ConfirmSubmitted(frame->receipt, token))
        return Err(texture::Error { texture::ErrorKind::Backend });
    if (uploads->buffer_uploads.is_some())
        m_registries.Buffers().MarkUploadsSubmitted(uploads->buffer_uploads->Tickets(), None());
    m_registries.TextureEntries().PublishSubmitted();
    m_frame = None();
    return Ok(rstd::move(token));
}

auto RenderResourceSystem::PrepareExternal(resource::ExternalUseHandle       external_use,
                                           resource::TextureUseHandle        source_use,
                                           const vulkan::DeviceCapabilities& capabilities, FrameSurfaceLease lease,
                                           rstd::uint32_t graphics_queue_family)
    -> Result<empty, resource::ResourceError> {
    auto source = m_prepared.Resolve(source_use);
    if (source.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("prepared external source unavailable"),
        });
    }
    auto prepared =
        m_registries.External().Prepare(capabilities, rstd::move(lease), graphics_queue_family);
    if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err_unchecked());
    m_prepared.Insert(PreparedExternalUse {
        .use   = external_use,
        .frame = rstd::move(prepared).unwrap_unchecked(),
    });
    return Ok(empty {});
}

auto RenderResourceSystem::ResolveDescriptorTextures(slice<DescriptorTextureBinding> textures) const
    -> Result<Vec<DescriptorImageBinding>, resource::ResourceError> {
    auto images = Vec<DescriptorImageBinding>::with_capacity(textures.len());
    for (const auto& source : textures) {
        auto prepared = m_prepared.Resolve(source.texture);
        if (! prepared)
            return Err(resource::ResourceError {
                .kind = resource::ResourceErrorKind::MissingDefinition,
                .message =
                    rstd::format("descriptor texture {} unavailable", source.texture.index) });
        auto sampled = (*prepared)->physical->SampledBinding(source.slot);
        if (sampled.is_err())
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::InvalidUse,
                .message = rstd::format("descriptor texture slot unavailable") });
        images.push({ source.binding, sampled->image, sampled->layout });
    }
    return Ok(rstd::move(images));
}

auto RenderResourceSystem::ReplaceDescriptorImages(resource::DescriptorBindingHandle handle,
                                                   slice<DescriptorImageBinding>     images)
    -> Result<empty, resource::ResourceError> {
    auto prepared = m_prepared.Resolve(handle);
    if (! prepared)
        return Err(resource::ResourceError {
            .kind = resource::ResourceErrorKind::MissingDefinition,
            .message =
                rstd::format("prepared descriptor binding {} unavailable", handle.index) });
    auto replacement =
        m_registries.Descriptors().ReplaceImages(TextureContext().session().device(),
                                                 **prepared,
                                                 images,
                                                 m_registries.DescriptorLayouts());
    if (replacement.is_err()) return Err(replacement.unwrap_err());
    if (*replacement != **prepared) (void)m_prepared.Insert(replacement.unwrap());
    return Ok(empty {});
}

void RenderResourceSystem::FailPreparePlan(const resource::ResourceError& error) {
    AbortPreparePlan();
    m_prepare_status.state = ResourcePrepareState::Failed;
    m_prepare_status.error = Some(resource::ResourceErrorSnapshot::capture(error));
}
} // namespace vrento::resource_registry
