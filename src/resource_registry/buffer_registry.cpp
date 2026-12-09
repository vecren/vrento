module vrento;
import :resource_registry.buffer_registry;
import rstd;
import :resource;
import :vulkan.api;

using namespace rstd::prelude;
using rstd::sync::Arc;

namespace vrento::resource_registry
{

BufferRegistry::BufferRegistry() = default;

BufferRegistry::BufferRegistry(BufferRegistry&&) noexcept = default;

auto BufferRegistry::operator=(BufferRegistry&&) noexcept -> BufferRegistry& = default;

BufferRegistry::~BufferRegistry() = default;

BufferPhysical::BufferPhysical(vulkan::BufferAllocation value, u64 physical_generation,
                               u64 definition_version)
    : buffer(rstd::move(value)),
      generation(physical_generation),
      definition_generation(definition_version) {}

auto BufferPhysical::content_state() const -> ContentState { return *content_.lock().unwrap(); }

auto PreparedBuffer::clone() const -> PreparedBuffer {
    return PreparedBuffer {
        .resource   = resource,
        .physical   = physical.clone(),
        .definition = definition.clone(),
    };
}

auto BufferRegistry::Declare(resource::BufferRequest request) -> resource::BufferHandle {
    return Register(resource::BufferResourceRef(rstd::move(request)));
}

auto BufferRegistry::Ensure(resource::BufferRequest request, slice<u8> content,
                            mut_ref<dyn<vulkan::BufferBackend>> backend)
    -> Result<PreparedBuffer, resource::ResourceError> {
    struct Provider {
        slice<u8> bytes;
        auto      LoadBuffer(const resource::BufferResourceRef&)
            -> Result<resource::BufferContent, resource::ResourceError> {
            return Ok(resource::BufferContent::from(bytes));
        }
    } provider { content };
    auto source = dyn<resource::BufferContentProvider>::from_ref(provider);
    return Ensure(
        resource::BufferResourceRef(rstd::move(request)), Some(source.as_mut_ref()), backend);
}

auto BufferRegistry::Ensure(resource::BufferResourceRef                           definition,
                            Option<mut_ref<dyn<resource::BufferContentProvider>>> content,
                            mut_ref<dyn<vulkan::BufferBackend>>                   backend)
    -> Result<PreparedBuffer, resource::ResourceError> {
    if (! definition.valid())
        return Err(
            resource::ResourceError { .kind = resource::ResourceErrorKind::MissingDefinition });
    const auto& request = definition.definition();
    auto        handle  = Register(definition.clone());
    if (! handle.Valid()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("invalid buffer request"),
        });
    }

    auto entry = m_entries.get(handle);
    if (entry.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("buffer definition is unavailable"),
        });
    }

    auto       existing = m_resources.get(handle);
    const bool reuse =
        existing.is_some() && (**existing)->definition_generation == (**entry).definition_version;
    if (reuse) {
        const auto state = (**existing)->content_state();
        if (request.lifetime == resource::BufferLifetimeClass::Dynamic ||
            (state.source_generation == request.content_version &&
             state.source_identity == request.content_identity)) {
            return Ok(PreparedBuffer {
                .resource   = handle,
                .physical   = (**existing).clone(),
                .definition = definition.clone(),
            });
        }
    }

    if (! content)
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingContent,
            .message = rstd::format("buffer content {} unavailable", request.label()),
        });
    auto loaded = (*content)->LoadBuffer(definition);
    if (loaded.is_err()) return Err(loaded.unwrap_err());
    auto bytes = loaded.unwrap();
    if (bytes.len() > request.definition.size ||
        (bytes.is_zeroed() && bytes.len() != request.definition.size))
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingContent,
            .message = rstd::format("invalid buffer content range for {}", request.label()),
        });
    if (reuse) {
        auto queued = QueueWrite((**existing).clone(),
                                 bytes.as_slice(),
                                 request.content_version,
                                 backend,
                                 request.content_identity,
                                 bytes.is_zeroed());
        if (queued.is_err()) return Err(queued.unwrap_err());
        return Ok(PreparedBuffer { handle, (**existing).clone(), definition.clone() });
    }

    auto allocated = backend->AllocateBuffer(vulkan::BufferAllocationRequest {
        .size      = static_cast<VkDeviceSize>(request.definition.size.to_primitive()),
        .alignment = static_cast<VkDeviceSize>(request.definition.alignment.to_primitive()),
        .usage     = AllocationUsage(request.definition.usage),
    });
    if (allocated.is_err()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::BackendFailure,
            .message = rstd::format("allocate buffer {} failed", request.label()),
            .source  = Some(resource::ResourceErrorSource::Backend(allocated.unwrap_err())),
        });
    }

    ++m_allocations;
    u64  physical_generation = existing.is_some() ? (**existing)->generation + u64(1) : u64(1);
    auto physical            = Arc<BufferPhysical>::make(
        rstd::move(*allocated), physical_generation, (**entry).definition_version);
    auto queued = QueueWrite(physical.clone(),
                             bytes.as_slice(),
                             request.content_version,
                             backend,
                             request.content_identity,
                             bytes.is_zeroed());
    if (queued.is_err()) return Err(rstd::move(queued).unwrap_err_unchecked());
    (void)m_resources.insert(handle, physical.clone());
    return Ok(PreparedBuffer {
        .resource   = handle,
        .physical   = rstd::move(physical),
        .definition = definition.clone(),
    });
}

auto BufferRegistry::Resolve(resource::BufferHandle handle) const -> Option<Arc<BufferPhysical>> {
    auto physical = m_resources.get(handle);
    if (physical.is_none()) return None();
    return Some((**physical).clone());
}

auto BufferRegistry::ResolveBuffer(resource::BufferHandle handle) const
    -> Option<ref<BufferEntry>> {
    return m_entries.get(handle);
}

auto BufferRegistry::Update(resource::BufferHandle handle, slice<u8> content,
                            mut_ref<dyn<vulkan::BufferBackend>> backend)
    -> Result<empty, resource::ResourceError> {
    auto entry    = m_entries.get_mut(handle);
    auto physical = m_resources.get_mut(handle);
    if (entry.is_none() || physical.is_none()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("buffer is unavailable"),
        });
    }
    const auto state             = (**physical)->content_state();
    auto       source_generation = state.source_generation + u64(1);
    if (source_generation == u64()) source_generation = u64(1);
    auto queued = QueueWrite(
        (**physical).clone(), content, source_generation, backend, state.source_identity);
    if (queued.is_err()) return queued;
    ++(**entry).content_version;
    if ((**entry).content_version == u64()) (**entry).content_version = u64(1);
    return Ok(empty {});
}

void BufferRegistry::MarkUploadsSubmitted(slice<vulkan::BufferUploadTicket> tickets,
                                          Option<resource::ReadyToken>      ready) {
    for (const auto& ticket : tickets) {
        auto pending = m_pending_uploads.remove(ticket.value);
        if (pending.is_none()) continue;
        auto state                  = pending->physical->content_.lock().unwrap();
        state->submitted_generation = pending->source_generation;
        if (ready.is_some()) state->ready = *ready;
    }
}

void BufferRegistry::EvictUnused() {
    m_resources.retain([](const resource::BufferHandle&, Arc<BufferPhysical>& value) {
        return value.strong_count() > usize(1);
    });
}

void BufferRegistry::Reset() {
    m_allocations = u64();
    m_resources.clear();
    m_pending_uploads.clear();
    m_entries.clear();
    m_names.clear();
    m_identities.clear();
    m_next_index = u64();
    ++m_generation;
    if (m_generation == u64()) ++m_generation;
}

auto BufferRegistry::Size() const noexcept -> usize { return m_entries.len(); }

auto BufferRegistry::QueueWrite(Arc<BufferPhysical> physical, slice<u8> content,
                                u64 source_generation, mut_ref<dyn<vulkan::BufferBackend>> backend,
                                u64 source_identity, bool zeroed)
    -> Result<empty, resource::ResourceError> {
    const auto state = physical->content_state();
    if (state.source_generation == source_generation && state.source_identity == source_identity)
        return Ok(empty {});
    auto allocation =
        ref<vulkan::BufferAllocation>::from_raw_parts(rstd::addressof(physical->buffer));
    auto ticket = zeroed ? backend->QueueBufferZero(allocation)
                         : backend->QueueBufferWrite(allocation, content);
    if (ticket.is_err()) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::BackendFailure,
            .message = rstd::format("queue {} buffer bytes into {} byte allocation failed",
                                    content.len(),
                                    physical->buffer.size()),
            .source  = Some(resource::ResourceErrorSource::Backend(ticket.unwrap_err())),
        });
    }
    auto published               = physical->content_.lock().unwrap();
    published->source_generation = source_generation;
    published->source_identity   = source_identity;
    if (ticket->Valid()) {
        (void)m_pending_uploads.insert(ticket->value,
                                       PendingBufferUpload {
                                           .physical          = physical.clone(),
                                           .source_generation = source_generation,
                                       });
    } else {
        published->submitted_generation = source_generation;
    }
    return Ok(empty {});
}

auto BufferRegistry::AllocationUsage(resource::BufferUsage usage) -> vulkan::BufferUploadClass {
    switch (usage) {
    case resource::BufferUsage::Vertex: return vulkan::BufferUploadClass::Vertex;
    case resource::BufferUsage::Index: return vulkan::BufferUploadClass::Index;
    case resource::BufferUsage::Uniform: return vulkan::BufferUploadClass::Uniform;
    case resource::BufferUsage::Storage: return vulkan::BufferUploadClass::Storage;
    case resource::BufferUsage::Transfer: return vulkan::BufferUploadClass::Transfer;
    }
    return vulkan::BufferUploadClass::Vertex;
}

auto BufferRegistry::Register(resource::BufferResourceRef definition) -> resource::BufferHandle {
    const auto& request = definition.definition();
    if ((! request.identity && request.name.is_empty()) || request.definition.size == usize())
        return {};
    auto existing =
        request.identity ? m_identities.get(*request.identity) : m_names.get(request.name);
    if (existing.is_some()) {
        auto entry = m_entries.get_mut(**existing);
        if (entry.is_none()) return {};
        if ((**entry).request().definition != request.definition) {
            ++(**entry).definition_version;
        }
        if ((**entry).request().content_version != request.content_version ||
            (**entry).request().content_identity != request.content_identity) {
            ++(**entry).content_version;
        }
        (**entry).definition = rstd::move(definition);
        return (**entry).handle;
    }

    auto handle = resource::BufferHandle {
        .index      = m_next_index++,
        .generation = m_generation,
    };
    if (request.identity)
        (void)m_identities.insert(*request.identity, handle);
    else
        (void)m_names.insert(request.name.clone(), handle);
    (void)m_entries.insert(handle,
                           BufferEntry {
                               .handle     = handle,
                               .definition = rstd::move(definition),
                           });
    return handle;
}

} // namespace vrento::resource_registry
