module vrento;
import :resource_registry.texture_registry;
import rstd;
import :resource;
import :vulkan.api;
import :resource_registry.texture;

using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;
using namespace rstd::prelude;
using namespace rstd::literals;

namespace vrento::resource
{
auto TextureRegistry::RegisterResource(TextureResourceRef                     definition,
                                       Option<ImportedTextureContentIdentity> content,
                                       Option<ref<str>> allocation_key, bool preserve_contents)
    -> Result<TextureHandle, ResourceError> {
    if (! definition.valid() || definition.definition().name.is_empty() ||
        (definition.definition().kind == TextureRequestKind::Imported &&
         (! content || content->key.is_empty())))
        return Err(ResourceError { ResourceErrorKind::MissingDefinition });
    const auto& request = definition.definition();
    for (const auto& [handle, texture] : m_textures.iter()) {
        if (texture->definition.id() != definition.id()) continue;
        if (texture->definition.revision() > definition.revision() ||
            (texture->definition.revision() == definition.revision() &&
             ! SameTextureRequest(texture->request(), request)))
            return Err(ResourceError { ResourceErrorKind::RevisionMismatch,
                                       "conflicting texture definition revision"_Str });
    }
    TextureRegistryIdentity identity {
        .kind    = request.kind,
        .key     = allocation_key ? String::make(*allocation_key) : String {},
        .logical = definition.id(),
    };
    auto existing = m_handles.get(identity);
    if (existing.is_some()) {
        auto handle  = **existing;
        auto texture = m_textures.get_mut(handle);
        if (texture.is_none())
            return Err(ResourceError { ResourceErrorKind::MissingDefinition });
        if (! SameTextureRequest((**texture).request(), request)) {
            if ((**texture).request().definition != request.definition ||
                (**texture).request().kind != request.kind ||
                (**texture).request().lifetime != request.lifetime ||
                (**texture).request().content != request.content) {
                ++(**texture).definition_version;
            }
            if (request.kind != TextureRequestKind::Imported &&
                (**texture).request().source != request.source) {
                ++(**texture).content_version;
            }
            (**texture).definition = definition.clone();
        }
        if ((**texture).imported_content != content) {
            ++(**texture).content_version;
            (**texture).imported_content = rstd::move(content);
        }
        (**texture).definition        = definition.clone();
        (**texture).preserve_contents = preserve_contents;
        return Ok(handle);
    }

    resource::TextureHandle handle {
        .index      = m_next_index++,
        .generation = m_generation,
    };
    (void)m_textures.insert(handle,
                            Texture {
                                .id                = handle,
                                .definition        = rstd::move(definition),
                                .allocation_key    = identity.key.clone(),
                                .preserve_contents = preserve_contents,
                                .imported_content  = rstd::move(content),
                            });
    (void)m_handles.insert(rstd::move(identity), handle);
    return Ok(handle);
}

auto TextureRegistry::Publish(resource::TextureHandle                   handle,
                              Arc<resource_registry::TextureAllocation> allocation,
                              Option<vulkan::ImageUploadTicket>         upload) -> Option<u64> {
    auto image = allocation->View();
    if (ResolveTexture(handle).is_none() || image.slots.is_empty()) return None();

    auto logical = ResolveTexture(handle);
    if (logical.is_none()) return None();
    auto source_generation   = image.getActive().generation;
    auto current             = m_resources.get(handle);
    u64  physical_generation = current.is_some() ? (**current).generation : u64(1);
    if (current.is_some() && (**current).source_generation != source_generation) {
        ++physical_generation;
    }
    auto completion =
        upload.is_some() ? allocation->UploadCompletion() : allocation->Completion();
    TexturePhysical physical {
        .allocation         = rstd::move(allocation),
        .generation         = physical_generation,
        .source_generation  = source_generation,
        .definition_version = (**logical).definition_version,
        .content_version    = (**logical).content_version,
        .completion         = completion,
    };
    if (upload.is_some() && upload->Valid() && ! completion.valid()) {
        auto pending = m_pending_uploads.get_mut(upload->value);
        if (pending.is_none()) {
            (void)m_pending_uploads.insert(upload->value, Vec<PendingTextureUpload>::make());
            pending = m_pending_uploads.get_mut(upload->value);
        }
        if (pending.is_some()) {
            for (auto& item : **pending) {
                if (item.handle != handle) continue;
                item.physical = rstd::move(physical);
                return Some(physical_generation);
            }
            (*pending)->push(
                PendingTextureUpload { .handle = handle, .physical = rstd::move(physical) });
        }
    } else {
        (void)m_resources.insert(handle, rstd::move(physical));
    }
    return Some(physical_generation);
}

void TextureRegistry::MarkUploadsSubmitted(slice<vulkan::ImageUploadTicket> tickets,
                                           texture::SubmissionToken         completion) {
    if (! completion.valid()) return;
    for (const auto& ticket : tickets) {
        auto pending = m_pending_uploads.remove(ticket.value);
        if (pending.is_none()) continue;
        for (auto& item : *pending) {
            auto logical = ResolveTexture(item.handle);
            if (logical.is_none() ||
                (**logical).definition_version != item.physical.definition_version ||
                (**logical).content_version != item.physical.content_version)
                continue;
            item.physical.completion = completion;
            (void)m_resources.insert(item.handle, rstd::move(item.physical));
        }
    }
}

void TextureRegistry::ReservePublications() {
    auto count   = m_resources.len();
    auto batches = m_pending_uploads.values();
    for (auto batch = batches.next(); batch.is_some(); batch = batches.next())
        count += (*batch)->len();
    m_resources.reserve(count);
}

void TextureRegistry::PublishSubmitted() {
    m_pending_uploads.retain([&](const u64&, Vec<PendingTextureUpload>& batch) {
        if (batch.is_empty() ||
            ! batch[usize()].physical.allocation->UploadCompletion().valid())
            return true;
        for (auto& item : batch) {
            auto logical = ResolveTexture(item.handle);
            if (logical.is_none() ||
                (**logical).definition_version != item.physical.definition_version ||
                (**logical).content_version != item.physical.content_version)
                continue;
            item.physical.completion = item.physical.allocation->UploadCompletion();
            (void)m_resources.insert(item.handle, rstd::move(item.physical));
        }
        return false;
    });
}

auto TextureRegistry::Pump(vulkan::TextureContext& context, double seconds)
    -> Result<empty, resource::ResourceError> {
    rstd::collections::HashSet<texture::Serial> pumped;
    for (const auto& [handle, physical] : m_resources.iter()) {
        auto slots = physical->allocation->Slots();
        if (slots.is_empty()) continue;
        auto identity = slots[usize()].view.texture().identity().resource;
        if (! pumped.insert(identity)) continue;
        auto result = physical->allocation->Pump(context, seconds);
        if (result.is_err()) {
            auto error = result.unwrap_err();
            for (const auto& [logical_handle, shared] : m_resources.iter()) {
                if (! Arc<resource_registry::TextureAllocation>::ptr_eq(physical->allocation,
                                                                        shared->allocation))
                    continue;
                auto logical = m_textures.get(*logical_handle);
                if (logical && (**logical).definition.valid()) {
                    const auto& definition = (**logical).definition;
                    error.textures.push({ definition.id(),
                                          definition.revision(),
                                          {},
                                          definition.definition().name.clone() });
                }
            }
            return Err(rstd::move(error));
        }
    }
    return Ok(empty {});
}

bool TextureRegistry::BeginPrepareTransaction() {
    if (m_transaction.is_some() || ! m_pending_uploads.is_empty()) return false;
    m_transaction = Some(Box<Snapshot>::make(CloneSnapshot()));
    return true;
}

void TextureRegistry::AbortPrepareTransaction() {
    auto snapshot = m_transaction.take();
    if (snapshot.is_none()) return;
    m_textures  = rstd::move((*snapshot)->textures);
    m_resources = rstd::move((*snapshot)->resources);
    m_handles   = rstd::move((*snapshot)->handles);

    m_legacy_definitions = rstd::move((*snapshot)->legacy_definitions);
    m_pending_uploads.clear();
}

void TextureRegistry::RetainActive(slice<resource::TextureHandle> handles) {
    auto active = HashSet<resource::TextureHandle>::with_capacity(handles.len());
    for (usize index {}; index < handles.len(); ++index) {
        (void)active.insert(handles[index]);
    }
    m_resources.retain([&](const resource::TextureHandle& handle, TexturePhysical&) {
        return active.contains(handle);
    });
    m_textures.retain([&](const TextureHandle& handle, Texture&) {
        return active.contains(handle);
    });
    m_handles.retain([&](const TextureRegistryIdentity&, TextureHandle& handle) {
        return active.contains(handle);
    });
    m_legacy_definitions.retain(
        [&](const TextureRegistryIdentity&, TextureResourceRef& definition) {
            for (const auto& [handle, texture] : m_textures.iter())
                if (texture->definition.id() == definition.id()) return true;
            return false;
        });
}

void TextureRegistry::EvictUnused(bool transient_only) {
    m_resources.retain([&](const resource::TextureHandle& handle, TexturePhysical& physical) {
        if (physical.allocation.strong_count() > usize(1)) return true;
        if (! transient_only) return false;
        auto texture = m_textures.get(handle);
        return texture.is_none() ||
               (**texture).request().lifetime != TextureLifetimeClass::FrameLocal;
    });
}

void TextureRegistry::ClearGraphResources() {
    m_resources.retain([&](const resource::TextureHandle& handle, TexturePhysical&) {
        auto texture = m_textures.get(handle);
        return texture.is_some() &&
               ((**texture).request().kind == TextureRequestKind::Imported ||
                (**texture).preserve_contents);
    });
}

void TextureRegistry::Reset() {
    m_transaction = None();
    m_resources.clear();
    m_pending_uploads.clear();
    m_textures.clear();
    m_handles.clear();
    m_legacy_definitions.clear();
    m_next_index = u64();
    ++m_generation;
    if (m_generation == u64()) ++m_generation;
}

auto TextureRegistry::LegacyDefinition(TextureRequest request) -> TextureResourceRef {
    TextureRegistryIdentity identity { .kind = request.kind, .key = request.name.clone() };
    auto                    previous = m_legacy_definitions.get_mut(identity);
    if (previous) {
        if (! SameTextureRequest((*previous)->definition(), request))
            **previous = (*previous)->with_definition(rstd::move(request));
        return (*previous)->clone();
    }
    TextureResourceRef definition(rstd::move(request));
    (void)m_legacy_definitions.insert(rstd::move(identity), definition.clone());
    return definition;
}

auto TextureRegistry::CloneSnapshot() const -> Snapshot {
    Snapshot snapshot;
    snapshot.textures.reserve(m_textures.len());
    auto textures = m_textures.iter();
    for (auto item = textures.next(); item.is_some(); item = textures.next()) {
        (void)snapshot.textures.insert(*item->template get<0>(),
                                       item->template get<1>()->clone());
    }
    snapshot.resources.reserve(m_resources.len());
    auto resources = m_resources.iter();
    for (auto item = resources.next(); item.is_some(); item = resources.next()) {
        (void)snapshot.resources.insert(*item->template get<0>(),
                                        item->template get<1>()->clone());
    }
    snapshot.handles.reserve(m_handles.len());
    auto handles = m_handles.iter();
    for (auto item = handles.next(); item.is_some(); item = handles.next()) {
        (void)snapshot.handles.insert(item->template get<0>()->clone(),
                                      *item->template get<1>());
    }
    for (const auto& [key, definition] : m_legacy_definitions.iter())
        (void)snapshot.legacy_definitions.insert(key->clone(), definition->clone());
    return snapshot;
}
} // namespace vrento::resource
