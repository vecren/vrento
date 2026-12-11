export module vrento:resource_registry.graphics;
import rstd;
import :resource;
import :texture.core;
import :vulkan.api;
export import :vulkan.driver_cache;

import :resource_registry.descriptor;
import :resource_registry.graphics_probe;
import :resource_registry.resource_key;

using rstd::alloc::SharedAllocator;
using rstd::collections::HashMap;
using rstd::sync::Arc;
using rstd::sync::Weak;
using namespace rstd::prelude;
using namespace vrento::vulkan;

namespace vrento::resource_registry::detail
{
template<typename K, typename V, typename Eq = ::alloc::collections::DefaultHashEqual<K>>
using GraphicsCacheMap = HashMap<K, V, rstd::hash::RandomState, Eq, SharedAllocator>;
}

export namespace vrento::resource_registry
{

struct PipelineLayoutRequest {
    Vec<DescriptorSetInfo>   descriptor_sets;
    Vec<VkPushConstantRange> push_constants;

    auto clone() const -> PipelineLayoutRequest;
};

struct PipelinePushConstantSchema {
    rstd::uint32_t stage_flags {};
    rstd::uint32_t offset {};
    rstd::uint32_t size {};

    friend bool operator==(const PipelinePushConstantSchema&,
                           const PipelinePushConstantSchema&) = default;
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<Copy, vrento::resource_registry::PipelinePushConstantSchema> {};

} // namespace rstd

export namespace vrento::resource_registry
{

struct PipelineLayoutSchema {
    Vec<resource::DescriptorLayoutHandle> descriptor_layouts;
    Vec<PipelinePushConstantSchema>       push_constants;

    auto clone() const -> PipelineLayoutSchema;

    friend bool operator==(const PipelineLayoutSchema&, const PipelineLayoutSchema&) = default;
};

struct PipelineLayoutResourceEntry {
    resource::PipelineLayoutHandle        handle;
    Vec<resource::DescriptorLayoutHandle> descriptor_layouts;
    Vec<PipelinePushConstantSchema>       push_constants;
    rstd::uint64_t                        push_constant_identity {};
    vvk::PipelineLayout                   layout;
};

struct PipelineLayoutResult {
    resource::PipelineLayoutHandle   handle;
    Arc<PipelineLayoutResourceEntry> physical;
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::resource_registry::PipelineLayoutSchema>
    : ImplBase<vrento::resource_registry::PipelineLayoutSchema> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& schema = this->self();
        hash::hash_into(schema.descriptor_layouts.len(), state);
        for (const auto& layout : schema.descriptor_layouts) hash::hash_into(layout, state);
        hash::hash_into(schema.push_constants.len(), state);
        for (const auto& range : schema.push_constants) {
            hash::hash_into(range.stage_flags, state);
            hash::hash_into(range.offset, state);
            hash::hash_into(range.size, state);
        }
    }
};

} // namespace rstd

export namespace vrento::resource_registry
{

class PipelineLayoutRegistry {
public:
    auto Ensure(const Device& device, const PipelineLayoutRequest& request,
                DescriptorLayoutRegistry& descriptor_layouts)
        -> Result<PipelineLayoutResult, resource::ResourceError>;

    auto Resolve(resource::PipelineLayoutHandle handle) const
        -> Option<Arc<PipelineLayoutResourceEntry>>;

    void PruneExpired();

    void Reset();

    auto Size() const noexcept -> usize;

private:
    static auto PushConstantIdentity(slice<PipelinePushConstantSchema> ranges) -> rstd::uint64_t;

    auto NextHandle() -> resource::PipelineLayoutHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    HashMap<PipelineLayoutSchema, resource::PipelineLayoutHandle>             m_handles;
    HashMap<resource::PipelineLayoutHandle, Arc<PipelineLayoutResourceEntry>> m_entries;
    u64                                                                       m_generation { 1 };
    u64                                                                       m_next_index { 0 };
};

struct PipelineResourceEntry {
    u64                              creation_nanoseconds {};
    PipelineParameters               pipeline;
    Arc<PipelineLayoutResourceEntry> layout;
};

struct PipelineResourceResult {
    Arc<PipelineResourceEntry> pipeline;
    resource::PipelineHandle   handle;
    resource::RenderPassHandle render_pass;
    Arc<vvk::RenderPass>       render_pass_physical;
    PipelineVariantKey         cache_key;
    RenderPassCacheKey         render_pass_key;
    bool                       cache_hit { false };
    u64                        cache_observed_count { 0 };
    bool                       render_pass_cache_hit { false };
    u64                        render_pass_cache_observed_count { 0 };
};

struct FramebufferResourceResult {
    Arc<vvk::Framebuffer>       framebuffer;
    resource::FramebufferHandle handle;
    FramebufferCacheKey         cache_key;
    bool                        cache_hit { false };
    u64                         cache_observed_count { 0 };
};

class PipelineCacheDiagnostics {
public:
    PipelineCacheProbe Record(PipelineCacheKey key);

    void Reset();

private:
    HashMap<PipelineCacheKey, u64, rstd::hash::RandomState, PipelineCacheKeyEqual> m_seen;
};

class FramebufferCacheDiagnostics {
public:
    struct Probe {
        FramebufferCacheKey key;
        bool                hit { false };
        u64                 observed_count { 0 };
    };

    Probe Record(FramebufferCacheKey key);

    void Reset();

private:
    HashMap<FramebufferCacheKey, u64, rstd::hash::RandomState, FramebufferCacheKeyEqual> m_seen;
};

class FramebufferRegistry {
    friend class GraphicsScopeRegistry;

    static auto CreateFramebuffer(const Device& device, VkRenderPass pass, VkExtent2D extent,
                                  rstd::uint32_t layers, slice<VkImageView> views,
                                  detail::GraphicsProbe* probe)
        -> Result<vvk::Framebuffer, resource::ResourceError>;

public:
    auto TryEnsure(const Device& device, const FramebufferResourceRequest& request,
                   detail::GraphicsProbe* probe = nullptr)
        -> Result<FramebufferResourceResult, resource::ResourceError>;

    auto Ensure(const Device& device, const FramebufferResourceRequest& request,
                detail::GraphicsProbe* probe = nullptr) -> Option<FramebufferResourceResult>;
    void PruneExpired();

    void Reset();

    auto Resolve(resource::FramebufferHandle handle) const -> Option<Arc<vvk::Framebuffer>>;

    usize entryCount() const;

private:
    struct Entry {
        Arc<vvk::Framebuffer>       framebuffer;
        resource::FramebufferHandle handle;
        u64                         observed_count { 0 };
    };

    auto NextHandle() -> resource::FramebufferHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    using HandleMap = HashMap<resource::FramebufferHandle, Weak<vvk::Framebuffer>>;

    HashMap<FramebufferCacheKey, Entry, rstd::hash::RandomState, FramebufferCacheKeyEqual>
              m_entries;
    u64       m_generation { 1 };
    u64       m_next_index { 0 };
    HandleMap m_handles;
};

inline bool HasPipelineResources(const PipelineParameters& pipeline) {
    return static_cast<bool>(pipeline.handle) || pipeline.layout != VK_NULL_HANDLE;
}

inline bool HasPipelineResources(const PipelineResourceEntry& entry) {
    return HasPipelineResources(entry.pipeline);
}

struct RenderPassResourceResult {
    Arc<vvk::RenderPass>       render_pass;
    resource::RenderPassHandle handle;
    RenderPassCacheKey         cache_key;
    bool                       cache_hit { false };
    u64                        cache_observed_count { 0 };
};

class RenderPassRegistry {
    friend class GraphicsScopeRegistry;

    struct KeyMemo {
        RenderPassResourceDesc desc;
        RenderPassCacheKey     key;
    };
    Option<KeyMemo> m_last_key;
    u64             m_key_builds {};

    static bool LoadsUndefinedAttachment(const RenderPassResourceDesc& desc);
    static auto InvalidLoad() -> resource::ResourceError;

public:
    RenderPassRegistry() = default;
    explicit RenderPassRegistry(const SharedAllocator& allocator)
        : m_entries(decltype(m_entries)::make_in(allocator.clone())) {}

    auto key_builds() const -> u64 { return m_key_builds; }
    auto TryEnsure(const Device& device, const RenderPassResourceDesc& desc,
                   detail::GraphicsProbe* probe = nullptr)
        -> Result<RenderPassResourceResult, resource::ResourceError>;

    auto Ensure(const Device& device, const RenderPassResourceDesc& desc,
                detail::GraphicsProbe* probe = nullptr) -> Option<RenderPassResourceResult>;
    auto Ensure(const Device& device, const PipelineResourceRequest& request)
        -> Option<RenderPassResourceResult>;

    void PruneExpired();

    void Reset();

    auto Resolve(resource::RenderPassHandle handle) const -> Option<Arc<vvk::RenderPass>>;

    usize entryCount() const;

private:
    struct Entry {
        Arc<vvk::RenderPass>       render_pass;
        resource::RenderPassHandle handle;
        u64                        observed_count { 0 };
    };

    auto NextHandle() -> resource::RenderPassHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    using HandleMap = HashMap<resource::RenderPassHandle, Weak<vvk::RenderPass>>;

    static auto CreateRenderPass(const Device& device, const RenderPassResourceDesc& desc,
                                 detail::GraphicsProbe* probe)
        -> Result<vvk::RenderPass, resource::ResourceError>;

    detail::GraphicsCacheMap<RenderPassCacheKey, Entry, RenderPassCacheKeyEqual> m_entries;
    u64                                                                          m_generation { 1 };
    u64                                                                          m_next_index { 0 };
    HandleMap                                                                    m_handles;
};

namespace detail
{
struct GraphicsSlot {
    unsigned index;
    u64      generation;
};

// Clock eviction keeps hits cheap and leaves every slot available to a stable working set.
template<class Key, class Value, unsigned Capacity, GraphicsEvent Evicted>
class GraphicsWorkingSet {
public:
    struct Entry {
        Key   key;
        Value value;
    };

private:
    struct Slot {
        Option<Entry> entry;
        u64           generation { 1 };
        bool          recent {};

        void release() {
            entry = None();
            if (++generation == u64()) ++generation;
        }
    };

    HashMap<Key, unsigned> indices_;
    Slot                   slots_[Capacity];
    unsigned               next_ {};

    void advance() { next_ = (next_ + 1) % Capacity; }

public:
    struct Found {
        GraphicsSlot handle {};
        const Value* value {};
        explicit     operator bool() const { return value != nullptr; }
    };

    auto get(const Key& key) -> Found {
        auto found = indices_.get(key);
        if (! found) return {};
        const auto index = **found;
        auto&      slot  = slots_[index];
        slot.recent      = true;
        return { { index, slot.generation }, &slot.entry->value };
    }

    auto resolve(GraphicsSlot handle) const -> const Entry* {
        if (handle.index >= Capacity) return nullptr;
        const auto& slot = slots_[handle.index];
        if (! slot.entry || slot.generation != handle.generation) return nullptr;
        return &*slot.entry;
    }

    void touch(GraphicsSlot handle) { slots_[handle.index].recent = true; }

    auto insert(Key key, Value value, GraphicsProbe* probe) -> Found {
        if (indices_.len() == usize(Capacity)) {
            while (slots_[next_].recent) {
                slots_[next_].recent = false;
                advance();
            }
            auto& oldest = slots_[next_];
            (void)indices_.remove(oldest.entry->key);
            oldest.release();
            GraphicsProbe::record(probe, Evicted);
        } else {
            while (slots_[next_].entry) advance();
        }
        auto& slot = slots_[next_];
        (void)indices_.insert(Key(key), unsigned(next_));
        slot.entry  = Some(Entry { rstd::move(key), rstd::move(value) });
        slot.recent = true;
        auto found  = Found { { next_, slot.generation }, &slot.entry->value };
        advance();
        return found;
    }

    auto retain(auto keep) -> usize {
        const auto before = indices_.len();
        indices_.retain([&](const Key&, unsigned& index) {
            auto& slot = slots_[index];
            if (keep(slot.entry->value)) return true;
            slot.release();
            return false;
        });
        return before - indices_.len();
    }

    auto clear() -> usize {
        const auto removed = indices_.len();
        indices_.clear();
        for (auto& slot : slots_)
            if (slot.entry) slot.release();
        next_ = 0;
        return removed;
    }
};
} // namespace detail

class GraphicsScopeRegistry {
    struct PassEntry {
        Arc<vvk::RenderPass>   render_pass;
        RenderPassResourceDesc desc;
    };

    struct FramebufferEntry {
        Arc<vvk::Framebuffer>    framebuffer;
        Weak<texture::ViewState> views[3] { Weak<texture::ViewState>::make(),
                                            Weak<texture::ViewState>::make(),
                                            Weak<texture::ViewState>::make() };
        unsigned                 count {};
    };

    struct AttachmentMatch {
        VkExtent2D      extent;
        rstd::uintptr_t views[3] {};
        VkImageView     native_views[3] {};
        unsigned        count;

        bool matches(const ScopeFramebufferKey& key, unsigned key_count) const;
    };

    struct SlotHint {
        rstd::uintptr_t      first_view;
        detail::GraphicsSlot render_pass;
        detail::GraphicsSlot framebuffer;
    };

    struct HintBucket {
        static constexpr unsigned capacity = 4;
        SlotHint                  entries[capacity] {};
        unsigned                  next {};

        void remember(SlotHint hint) {
            entries[next] = hint;
            next          = (next + 1) % capacity;
        }
    };

    struct SlotMatch {
        const PassEntry*        pass {};
        const FramebufferEntry* framebuffer {};
        explicit                operator bool() const { return pass != nullptr; }
    };

    using Passes       = detail::GraphicsWorkingSet<RenderPassRuntimeKey, PassEntry, 16,
                                                    detail::GraphicsEvent::RenderPassEvicted>;
    using Framebuffers = detail::GraphicsWorkingSet<ScopeFramebufferKey, FramebufferEntry, 64,
                                                    detail::GraphicsEvent::FramebufferEvicted>;
    // Keep several rotating attachment sets without scanning the whole working set.
    static constexpr unsigned hint_bucket_bits = 5;

    Passes       passes_;
    Framebuffers framebuffers_;
    HintBucket   hints_[1u << hint_bucket_bits];

    auto BucketFor(const AttachmentMatch& attachments, const RenderPassResourceDesc& desc)
        -> HintBucket&;

    auto FindHint(const HintBucket& bucket, const AttachmentMatch& attachments,
                  const RenderPassResourceDesc& desc) -> SlotMatch;

public:
    enum class Lookup
    {
        Key,
        SlotHint
    };

    struct Resources {
        Arc<vvk::RenderPass>  render_pass;
        Arc<vvk::Framebuffer> framebuffer;
    };

    auto TryEnsure(const Device& device, const RenderPassResourceDesc& desc, VkExtent2D extent,
                   slice<texture::TextureViewRef> views, slice<VkImageView> native_views,
                   detail::GraphicsProbe* probe, Lookup lookup = Lookup::Key)
        -> Result<Resources, resource::ResourceError>;

    void PruneExpired(detail::GraphicsProbe* probe);

    void Reset(detail::GraphicsProbe* probe);

private:
    auto TryEnsureRenderPass(const Device& device, const RenderPassResourceDesc& desc,
                             detail::GraphicsProbe* probe)
        -> Result<Passes::Found, resource::ResourceError>;

    auto TryEnsureFramebuffer(const Device& device, VkRenderPass pass,
                              const RenderPassResourceDesc&  desc,
                              const AttachmentMatch&         attachments,
                              slice<texture::TextureViewRef> views, slice<VkImageView> native_views,
                              detail::GraphicsProbe* probe)
        -> Result<Framebuffers::Found, resource::ResourceError>;
};

auto create_pipeline_resource(const Device& device, const PipelineResourceDesc& desc,
                              const RenderPassResourceDesc& signature, const vvk::RenderPass& pass,
                              const Arc<PipelineLayoutResourceEntry>& layout, VkPipelineCache cache)
    -> Result<Arc<PipelineResourceEntry>, resource::ResourceError>;

enum class PipelineReadiness
{
    Pending,
    Ready,
    Failed
};
class PipelineBuild {
    struct Outcome {
        PipelineReadiness                       status { PipelineReadiness::Pending };
        Option<Arc<PipelineResourceEntry>>      result;
        bool                                    started {};
        Option<resource::ResourceError>         error;
        Option<resource::ResourceErrorSnapshot> diagnostic;
    };
    Option<PipelineResourceDesc>             desc_;
    Option<Arc<vvk::RenderPass>>             pass_;
    Option<Arc<PipelineLayoutResourceEntry>> layout_;
    Option<Arc<vvk::PipelineCache>>          cache_;
    rstd::sync::Mutex<Outcome>               outcome_;

public:
    PipelineBuild(PipelineResourceDesc desc, Arc<vvk::RenderPass> pass,
                  Arc<PipelineLayoutResourceEntry> layout, Arc<vvk::PipelineCache> cache);
    explicit PipelineBuild(Arc<PipelineResourceEntry> result);
    auto status() const -> PipelineReadiness;
    auto result() const -> Option<Arc<PipelineResourceEntry>>;
    auto error() const -> Option<resource::ResourceErrorSnapshot>;
    auto take_error() const -> Option<resource::ResourceError>;
    void fail(resource::ResourceError error) const;
    void cancel() const;
    void execute(const Device& device) const;
};
struct PipelineBuildRequest {
    Arc<PipelineBuild> build;
    bool               dispatch {};
};
struct PipelineCacheLimits {
    usize max_entries { 512 };
    u64   unused_collections { 120 };
    usize max_states { 4096 };
};
struct PipelineCacheStats {
    u64   hits {}, misses {}, creations {}, evictions {};
    usize entries {};
    usize peak_entries {};
    u64   creation_nanoseconds {};
};

class PipelineRegistry {
    struct Entry;
    struct Recipe;

public:
    PipelineRegistry() = default;
    explicit PipelineRegistry(const SharedAllocator& allocator)
        : m_entries(decltype(m_entries)::make_in(allocator.clone())),
          m_recipes(decltype(m_recipes)::make_in(allocator.clone())),
          m_states(decltype(m_states)::make_in(allocator.clone())) {}

    auto generation() const -> u64 { return m_generation; }
    auto driver_cache() -> DriverPipelineCache& { return m_driver; }
    auto RequestRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                       const RenderPassResourceDesc& render_pass, RenderPassRegistry& passes,
                       bool retry = false) -> Result<PipelineBuildRequest, resource::ResourceError>;
    auto TryEnsure(const Device& device, PipelineResourceRequest request,
                   RenderPassRegistry& render_pass_cache, PipelineLayoutRegistry& pipeline_layouts)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError>;
    auto Ensure(const Device& device, PipelineResourceRequest request, RenderPassRegistry& passes,
                PipelineLayoutRegistry& layouts) -> Option<PipelineResourceResult>;
    auto RegisterRecipe(PipelineResourceRequest request, const PipelineLayoutRegistry& layouts)
        -> Option<resource::PipelineRecipeHandle>;
    auto RegisterStateRecipe(const Device& device, const Arc<PipelineStateRecipe>& source,
                             resource::PipelineLayoutHandle layout_handle,
                             const PipelineLayoutRegistry&  layouts)
        -> Result<resource::PipelineRecipeHandle, resource::ResourceError>;
    auto TryEnsureRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                         const RenderPassResourceDesc& render_pass, RenderPassRegistry& passes,
                         PipelineLayoutRegistry& layouts)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError>;
    auto FindReadyRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                         const RenderPassResourceDesc& signature, RenderPassRegistry& passes)
        -> Result<Option<PipelineResourceResult>, resource::ResourceError>;
    auto EnsureRecipe(const Device& device, resource::PipelineRecipeHandle recipe,
                      const RenderPassResourceDesc& render_pass, RenderPassRegistry& passes,
                      PipelineLayoutRegistry& layouts) -> Option<PipelineResourceResult>;
    auto MatchesRecipe(resource::PipelineRecipeHandle recipe,
                       const PipelineResourceRequest& request) const -> bool;
    auto ReleaseRecipe(resource::PipelineRecipeHandle recipe) -> bool;

private:
    auto CompatibleRecipe(resource::PipelineRecipeHandle handle,
                          const RenderPassResourceDesc&  pass) const -> const Recipe*;
    auto RecordHit(Entry& slot, PipelineVariantKey key, RenderPassResourceResult pass)
        -> PipelineResourceResult;
    auto EnsureDescription(const Device& device, const PipelineResourceDesc& desc,
                           const RenderPassResourceDesc& render_pass_desc, PipelineVariantKey key,
                           RenderPassRegistry&     render_pass_cache,
                           PipelineLayoutRegistry& pipeline_layouts)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError>;

public:
    void PruneExpired();
    void SetLimits(PipelineCacheLimits limits);
    auto stats() const -> PipelineCacheStats;

    void Reset();

    auto Resolve(resource::PipelineHandle handle) const -> Option<Arc<PipelineResourceEntry>>;

    usize entryCount() const;

private:
    auto BindDevice(const Device& device) -> bool;
    auto InternState(PipelineCacheKey key) -> Option<u64>;
    auto InsertRecipe(PipelineResourceDesc desc, u64 state, Arc<PipelineLayoutResourceEntry> layout,
                      bool retain_layout) -> resource::PipelineRecipeHandle;
    struct Recipe {
        PipelineResourceDesc                     desc;
        u64                                      state;
        Weak<PipelineLayoutResourceEntry>        layout;
        Option<Arc<PipelineLayoutResourceEntry>> retained_layout;
    };
    struct StateRecipeBinding {
        resource::PipelineLayoutHandle layout;
        resource::PipelineRecipeHandle recipe;
    };
    struct StateRecipes {
        Weak<PipelineStateRecipe> source;
        Vec<StateRecipeBinding>   layouts;
    };
    struct Entry {
        Arc<PipelineResourceEntry> pipeline;
        resource::PipelineHandle   handle;
        resource::RenderPassHandle render_pass;
        Arc<vvk::RenderPass>       render_pass_physical;
        RenderPassCacheKey         render_pass_key;
        u64                        observed_count { 0 };
        u64                        last_used { 0 };
    };

    auto NextHandle() -> resource::PipelineHandle {
        return { .index = m_next_index++, .generation = m_generation };
    }

    using HandleMap = HashMap<resource::PipelineHandle, Weak<PipelineResourceEntry>>;

    detail::GraphicsCacheMap<PipelineVariantKey, Entry>                    m_entries;
    HashMap<PipelineVariantKey, Arc<PipelineBuild>>                        m_pending;
    u64                                                                    m_generation { 1 };
    u64                                                                    m_next_index { 0 };
    HandleMap                                                              m_handles;
    PipelineCacheLimits                                                    m_limits;
    PipelineCacheStats                                                     m_stats;
    DriverPipelineCache                                                    m_driver;
    VkDevice                                                               m_device {};
    u64                                                                    m_collection {};
    detail::GraphicsCacheMap<resource::PipelineRecipeHandle, Recipe>       m_recipes;
    HashMap<const PipelineStateRecipe*, StateRecipes>                      m_state_recipes;
    u64                                                                    m_next_recipe {};
    detail::GraphicsCacheMap<PipelineCacheKey, u64, PipelineCacheKeyEqual> m_states;
    u64                                                                    m_next_state {};
};

using PipelineResourceCache    = PipelineRegistry;
using RenderPassResourceCache  = RenderPassRegistry;
using FramebufferResourceCache = FramebufferRegistry;

class FramebufferResourceSystem {
public:
    explicit FramebufferResourceSystem(const Device& device, FramebufferResourceCache& cache,
                                       FramebufferCacheDiagnostics& diagnostics);

    auto TryCreateFramebuffer(const FramebufferResourceRequest& request)
        -> Result<FramebufferResourceResult, resource::ResourceError>;
    auto CreateFramebuffer(const FramebufferResourceRequest& request)
        -> Option<FramebufferResourceResult>;

private:
    ref<Device>                          m_device;
    mut_ref<FramebufferResourceCache>    m_cache;
    mut_ref<FramebufferCacheDiagnostics> m_diagnostics;
};

class PipelineResourceSystem {
public:
    explicit PipelineResourceSystem(const Device& device, PipelineLayoutRegistry& pipeline_layouts,
                                    PipelineResourceCache&   pipeline_cache,
                                    RenderPassResourceCache& render_pass_cache);

    auto TryCreateGraphicsPipeline(PipelineResourceRequest request)
        -> Result<vrento::Preparation<PipelineResourceResult>, resource::ResourceError>;
    auto CreateGraphicsPipeline(PipelineResourceRequest request) -> Option<PipelineResourceResult>;

private:
    ref<Device>                           m_device;
    rstd::mut_ref<PipelineLayoutRegistry> m_pipeline_layouts;
    mut_ref<PipelineResourceCache>        m_pipeline_cache;
    mut_ref<RenderPassResourceCache>      m_render_pass_cache;
};

} // namespace vrento::resource_registry
