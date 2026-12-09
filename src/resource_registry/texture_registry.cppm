module;

export module vrento:resource_registry.texture_registry;
import rstd;
import :resource;
import :vulkan.api;
export import :resource_registry.texture;

using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;
using namespace rstd::prelude;
using namespace rstd::literals;

export namespace vrento::resource
{

struct Texture {
    resource::TextureHandle id;
    TextureResourceRef      definition;
    String                  allocation_key;
    bool                    preserve_contents {};
    auto request() const -> const TextureRequest& { return definition.definition(); }
    Option<ImportedTextureContentIdentity> imported_content;
    u64                                    definition_version { 1 };
    u64                                    content_version { 1 };

    auto clone() const -> Texture {
        return Texture {
            .id                = id,
            .definition        = definition.clone(),
            .allocation_key    = allocation_key.clone(),
            .preserve_contents = preserve_contents,
            .imported_content = imported_content.is_some() ? Some(imported_content->clone())
                                                           : None<ImportedTextureContentIdentity>(),
            .definition_version = definition_version,
            .content_version    = content_version,
        };
    }
};

struct TexturePhysical {
    Arc<resource_registry::TextureAllocation> allocation;
    u64                                       generation { 1 };
    u64                                       source_generation { 0 };
    u64                                       definition_version { 0 };
    u64                                       content_version { 0 };
    texture::SubmissionToken                  completion;

    auto clone() const -> TexturePhysical {
        return TexturePhysical {
            .allocation         = allocation.clone(),
            .generation         = generation,
            .source_generation  = source_generation,
            .definition_version = definition_version,
            .content_version    = content_version,
            .completion         = completion,
        };
    }
};

struct PendingTextureUpload {
    TextureHandle   handle;
    TexturePhysical physical;
};

struct TextureRegistryIdentity {
    TextureRequestKind                 kind { TextureRequestKind::Imported };
    String                             key;
    ResourceHandle<TextureResourceTag> logical;

    friend bool operator==(const TextureRegistryIdentity& lhs, const TextureRegistryIdentity& rhs) {
        return lhs.kind == rhs.kind && lhs.key == rhs.key.as_str() && lhs.logical == rhs.logical;
    }

    auto clone() const -> TextureRegistryIdentity {
        return TextureRegistryIdentity {
            .kind    = kind,
            .key     = key.clone(),
            .logical = logical,
        };
    }
};

} // namespace vrento::resource

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::resource::TextureRegistryIdentity>
    : ImplBase<vrento::resource::TextureRegistryIdentity> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(u32(static_cast<uint32_t>(this->self().kind)), state);
        hash::hash_into(this->self().key, state);
        hash::hash_into(this->self().logical, state);
    }
};

template<>
struct Impl<hash::Hash, vrento::resource::ImportedTextureContentIdentity>
    : ImplBase<vrento::resource::ImportedTextureContentIdentity> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().key, state);
        hash::hash_into(this->self().revision, state);
        hash::hash_into(this->self().scope, state);
    }
};

} // namespace rstd

export namespace vrento::resource
{

class TextureRegistry {
public:
    TextureRegistry()                                  = default;
    TextureRegistry(const TextureRegistry&)            = delete;
    TextureRegistry& operator=(const TextureRegistry&) = delete;

    auto Register(TextureRequest request) -> resource::TextureHandle {
        return Register(LegacyDefinition(rstd::move(request)));
    }
    auto Register(TextureResourceRef definition, Option<ref<str>> allocation_key = None())
        -> resource::TextureHandle {
        if (! definition.valid() || definition.definition().kind == TextureRequestKind::Imported)
            return {};
        return RegisterResource(rstd::move(definition), None(), allocation_key).unwrap_or({});
    }
    auto RegisterImported(TextureRequest request, ImportedTextureContentIdentity content)
        -> resource::TextureHandle {
        return RegisterImported(LegacyDefinition(rstd::move(request)), rstd::move(content));
    }
    auto RegisterImported(TextureResourceRef definition, ImportedTextureContentIdentity content,
                          Option<ref<str>> allocation_key = None()) -> resource::TextureHandle {
        if (! definition.valid() || definition.definition().kind != TextureRequestKind::Imported ||
            content.key.is_empty())
            return {};
        return RegisterResource(rstd::move(definition), Some(rstd::move(content)), allocation_key)
            .unwrap_or({});
    }

    auto RegisterResource(TextureResourceRef                     definition,
                          Option<ImportedTextureContentIdentity> content = None(),
                          Option<ref<str>> allocation_key = None(), bool preserve_contents = false)
        -> Result<TextureHandle, ResourceError>;

public:
    auto Publish(resource::TextureHandle                   handle,
                 Arc<resource_registry::TextureAllocation> allocation,
                 Option<vulkan::ImageUploadTicket>         upload = None()) -> Option<u64>;

    void MarkUploadsSubmitted(slice<vulkan::ImageUploadTicket> tickets,
                              texture::SubmissionToken         completion);

    void ReservePublications();

    void PublishSubmitted();

    auto Pump(vulkan::TextureContext& context, double seconds)
        -> Result<empty, resource::ResourceError>;

    void DiscardPendingUploads() { m_pending_uploads.clear(); }

    auto ResolveTexture(resource::TextureHandle handle) const noexcept -> Option<ref<Texture>> {
        return m_textures.get(handle);
    }

    auto ResolveTextureState(resource::TextureHandle handle) const noexcept
        -> Option<TextureLogicalState> {
        auto texture = ResolveTexture(handle);
        if (texture.is_none()) return None();
        return Some(TextureLogicalState {
            .handle             = handle,
            .definition_version = (**texture).definition_version,
            .content_version    = (**texture).content_version,
        });
    }

    auto Resolve(resource::TextureHandle handle) const noexcept -> Option<ref<TexturePhysical>> {
        return m_resources.get(handle);
    }

    auto ResolveCurrent(resource::TextureHandle handle) const noexcept
        -> Option<ref<TexturePhysical>> {
        auto logical  = ResolveTexture(handle);
        auto physical = Resolve(handle);
        if (logical.is_none() || physical.is_none()) return None();
        if ((**logical).definition_version != (**physical).definition_version ||
            (**logical).content_version != (**physical).content_version) {
            return None();
        }
        return physical;
    }

    auto ResolvePending(resource::TextureHandle handle) const noexcept
        -> Option<ref<TexturePhysical>> {
        auto logical = ResolveTexture(handle);
        if (logical.is_none()) return None();
        auto batches = m_pending_uploads.values();
        for (auto batch = batches.next(); batch.is_some(); batch = batches.next()) {
            for (const auto& item : **batch) {
                if (item.handle != handle) continue;
                if ((**logical).definition_version != item.physical.definition_version ||
                    (**logical).content_version != item.physical.content_version) {
                    continue;
                }
                return Some(ref<TexturePhysical>::from_raw_parts(rstd::addressof(item.physical)));
            }
        }
        return None();
    }

    auto Find(TextureRequestKind kind, ref<str> key) const -> Option<TextureHandle> {
        Option<TextureHandle> selected;
        for (const auto& [handle, texture] : m_textures.iter()) {
            if (texture->request().kind != kind || texture->request().name != key) continue;
            if (selected) return None();
            selected = Some(TextureHandle(*handle));
        }
        return selected;
    }

    auto Find(const TextureResourceRef& definition) const -> Option<TextureHandle> {
        if (! definition.valid()) return None();
        Option<TextureHandle> selected;
        for (const auto& [handle, texture] : m_textures.iter()) {
            if (texture->definition.id() != definition.id() ||
                texture->definition.revision() != definition.revision())
                continue;
            if (selected) return None();
            selected = Some(TextureHandle(*handle));
        }
        return selected;
    }

    bool ReusePhysical(TextureHandle handle) {
        auto target = ResolveTexture(handle);
        if (! target) return false;
        for (const auto& [other, texture] : m_textures.iter()) {
            if (*other == handle || texture->request().kind != (*target)->request().kind ||
                texture->request().definition != (*target)->request().definition ||
                texture->request().content != (*target)->request().content ||
                texture->request().lifetime != (*target)->request().lifetime)
                continue;
            if ((*target)->imported_content) {
                if (texture->imported_content != (*target)->imported_content) continue;
            } else if ((*target)->allocation_key.is_empty() ||
                       texture->allocation_key != (*target)->allocation_key.as_str() ||
                       texture->preserve_contents || (*target)->preserve_contents)
                continue;
            auto source = ResolveCurrent(*other);
            if (source) {
                auto physical               = (*source)->clone();
                physical.definition_version = (*target)->definition_version;
                physical.content_version    = (*target)->content_version;
                (void)m_resources.insert(handle, rstd::move(physical));
                return true;
            }
            for (auto [ticket, batch] : m_pending_uploads.iter_mut()) {
                for (usize i {}; i < batch->len(); ++i) {
                    const auto& pending = (*batch)[i];
                    if (pending.handle != *other ||
                        pending.physical.definition_version != texture->definition_version ||
                        pending.physical.content_version != texture->content_version)
                        continue;
                    auto physical               = pending.physical.clone();
                    physical.definition_version = (*target)->definition_version;
                    physical.content_version    = (*target)->content_version;
                    batch->push({ handle, rstd::move(physical) });
                    return true;
                }
            }
        }
        return false;
    }

    bool Unbind(resource::TextureHandle handle) { return m_resources.remove(handle).is_some(); }

    bool BeginPrepareTransaction();

    void CommitPrepareTransaction() { (void)m_transaction.take(); }

    void AbortPrepareTransaction();

    void RetainActive(slice<resource::TextureHandle> handles);

    void EvictUnused(bool transient_only = false);

    void ClearGraphResources();

    void Reset();

    auto Generation() const noexcept -> u64 { return m_generation; }
    auto Size() const noexcept -> usize { return m_textures.len(); }

private:
    auto LegacyDefinition(TextureRequest request) -> TextureResourceRef;
    template<typename Value>
    using HandleMap = HashMap<resource::TextureHandle, Value>;

    struct Snapshot {
        HandleMap<Texture>                                        textures;
        HandleMap<TexturePhysical>                                resources;
        HashMap<TextureRegistryIdentity, resource::TextureHandle> handles;
        HashMap<TextureRegistryIdentity, TextureResourceRef>      legacy_definitions;
    };

    auto CloneSnapshot() const -> Snapshot;

    u64                                                       m_generation { 1 };
    u64                                                       m_next_index { 0 };
    HandleMap<Texture>                                        m_textures;
    HandleMap<TexturePhysical>                                m_resources;
    HashMap<TextureRegistryIdentity, resource::TextureHandle> m_handles;
    HashMap<u64, Vec<PendingTextureUpload>>                   m_pending_uploads;
    Option<Box<Snapshot>>                                     m_transaction;
    HashMap<TextureRegistryIdentity, TextureResourceRef>      m_legacy_definitions;
};

} // namespace vrento::resource

export namespace rstd
{

template<>
struct Impl<vrento::resource::TextureLogicalRegistryView, vrento::resource::TextureRegistry>
    : ImplBase<vrento::resource::TextureRegistry> {
    auto ResolveTextureState(vrento::resource::TextureHandle handle) const
        -> Option<vrento::resource::TextureLogicalState> {
        return this->self().ResolveTextureState(handle);
    }
};

template<>
struct Impl<vrento::resource_registry::TextureUploadPublisher, vrento::resource::TextureRegistry>
    : ImplBase<vrento::resource::TextureRegistry> {
    void Reserve() { self().ReservePublications(); }
    void Submitted(slice<vrento::vulkan::ImageUploadTicket> tickets,
                   vrento::texture::SubmissionToken         completion) {
        self().MarkUploadsSubmitted(tickets, rstd::move(completion));
    }
};

} // namespace rstd
