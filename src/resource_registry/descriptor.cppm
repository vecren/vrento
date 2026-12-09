export module vrento:resource_registry.descriptor;
import rstd;
import :resource;
import :vulkan.api;

using rstd::collections::HashMap;
using rstd::sync::Arc;
using namespace rstd::prelude;

export namespace vrento::resource_registry
{

struct DescriptorBindingSchema {
    rstd::uint32_t binding { 0 };
    rstd::uint32_t descriptor_type { 0 };
    rstd::uint32_t descriptor_count { 1 };
    rstd::uint32_t stage_flags { 0 };

    friend bool operator==(const DescriptorBindingSchema&,
                           const DescriptorBindingSchema&) = default;
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<Copy, vrento::resource_registry::DescriptorBindingSchema> {};

} // namespace rstd

export namespace vrento::resource_registry
{

struct DescriptorSetSchema {
    bool                         push_descriptor { false };
    Vec<DescriptorBindingSchema> bindings;

    auto clone() const -> DescriptorSetSchema {
        return DescriptorSetSchema {
            .push_descriptor = push_descriptor,
            .bindings        = bindings.clone(),
        };
    }

    friend bool operator==(const DescriptorSetSchema& lhs, const DescriptorSetSchema& rhs) {
        if (lhs.push_descriptor != rhs.push_descriptor ||
            lhs.bindings.len() != rhs.bindings.len()) {
            return false;
        }
        for (usize index = usize(); index < lhs.bindings.len(); ++index) {
            if (lhs.bindings[index] != rhs.bindings[index]) return false;
        }
        return true;
    }
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::resource_registry::DescriptorSetSchema>
    : ImplBase<vrento::resource_registry::DescriptorSetSchema> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& schema = this->self();
        hash::hash_into(schema.push_descriptor, state);
        hash::hash_into(schema.bindings.len(), state);
        for (const auto& binding : schema.bindings) {
            hash::hash_into(binding.binding, state);
            hash::hash_into(binding.descriptor_type, state);
            hash::hash_into(binding.descriptor_count, state);
            hash::hash_into(binding.stage_flags, state);
        }
    }
};

} // namespace rstd

export namespace vrento::resource_registry
{

struct DescriptorLayoutEntry {
    resource::DescriptorLayoutHandle handle;
    DescriptorSetSchema              schema;
    vvk::DescriptorSetLayout         layout;
    rstd::uint64_t                   allocation_identity {};
};

class DescriptorLayoutRegistry {
public:
    DescriptorLayoutRegistry()                                           = default;
    DescriptorLayoutRegistry(const DescriptorLayoutRegistry&)            = delete;
    DescriptorLayoutRegistry& operator=(const DescriptorLayoutRegistry&) = delete;

    auto Ensure(const vulkan::Device& device, const vulkan::DescriptorSetInfo& info)
        -> Result<resource::DescriptorLayoutHandle, resource::ResourceError>;

    auto Resolve(resource::DescriptorLayoutHandle handle) const
        -> Option<ref<DescriptorLayoutEntry>> {
        return m_entries.get(handle);
    }

    void Reset();

    auto Size() const noexcept -> usize { return m_entries.len(); }

    static auto CanonicalSchema(const vulkan::DescriptorSetInfo& info)
        -> Result<DescriptorSetSchema, resource::ResourceError>;

private:
    using EntryMap    = HashMap<resource::DescriptorLayoutHandle, DescriptorLayoutEntry>;
    using IdentityMap = HashMap<DescriptorSetSchema, resource::DescriptorLayoutHandle>;

    u64         m_generation { 1 };
    u64         m_next_index { 0 };
    EntryMap    m_entries;
    IdentityMap m_handles;
};

struct DescriptorImageBinding {
    rstd::uint32_t          binding { 0 };
    vulkan::ImageParameters image;
    VkImageLayout           layout { VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
};

struct DescriptorTextureBinding {
    rstd::uint32_t             binding {};
    resource::TextureUseHandle texture;
    usize                      slot {};
    friend bool                operator==(const DescriptorTextureBinding&,
                                          const DescriptorTextureBinding&) = default;
};

struct DescriptorBufferBinding {
    rstd::uint32_t   binding { 0 };
    VkBuffer         buffer { VK_NULL_HANDLE };
    VkDeviceSize     offset { 0 };
    VkDeviceSize     size { 0 };
    VkDescriptorType type { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER };
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<Copy, vrento::resource_registry::DescriptorImageBinding> {};

template<>
struct Impl<Copy, vrento::resource_registry::DescriptorBufferBinding> {};

} // namespace rstd

export namespace vrento::resource_registry
{

struct DescriptorSetPacketKey {
    resource::DescriptorLayoutHandle layout;
    Vec<DescriptorBufferBinding>     buffers;

    friend bool operator==(const DescriptorSetPacketKey& lhs, const DescriptorSetPacketKey& rhs) {
        if (lhs.layout != rhs.layout || lhs.buffers.len() != rhs.buffers.len()) return false;
        for (usize index {}; index < lhs.buffers.len(); ++index) {
            const auto& lhs_buffer = lhs.buffers[index];
            const auto& rhs_buffer = rhs.buffers[index];
            if (lhs_buffer.binding != rhs_buffer.binding ||
                lhs_buffer.buffer != rhs_buffer.buffer || lhs_buffer.offset != rhs_buffer.offset ||
                lhs_buffer.size != rhs_buffer.size || lhs_buffer.type != rhs_buffer.type) {
                return false;
            }
        }
        return true;
    }
};

} // namespace vrento::resource_registry

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::resource_registry::DescriptorSetPacketKey>
    : ImplBase<vrento::resource_registry::DescriptorSetPacketKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& key = this->self();
        hash::hash_into(key.layout, state);
        hash::hash_into(key.buffers.len(), state);
        for (const auto& buffer : key.buffers) {
            hash::hash_into(buffer.binding, state);
            hash::hash_into(reinterpret_cast<rstd::uintptr_t>(buffer.buffer), state);
            hash::hash_into(buffer.offset, state);
            hash::hash_into(buffer.size, state);
            hash::hash_into(u32(static_cast<rstd::uint32_t>(buffer.type)), state);
        }
    }
};

} // namespace rstd

export namespace vrento::resource_registry
{

struct DescriptorBindingRecordState {
    VkPipelineBindPoint bind_point { VK_PIPELINE_BIND_POINT_GRAPHICS };
    void                UseBindPoint(VkPipelineBindPoint point) {
        if (point != bind_point) {
            InvalidateFrom(0);
            bind_point = point;
        }
    }
    struct BoundSet {
        rstd::uint32_t                   set_index { 0 };
        resource::DescriptorLayoutHandle layout;
        VkDescriptorSet                  set { VK_NULL_HANDLE };
    };

    bool BindRequired(rstd::uint32_t set_index, resource::DescriptorLayoutHandle layout,
                      VkDescriptorSet set) {
        for (const auto& bound : m_bound) {
            if (bound.set_index != set_index) continue;
            if (bound.layout == layout && bound.set == set) return false;
            break;
        }
        InvalidateFrom(set_index);
        m_bound.push(BoundSet {
            .set_index = set_index,
            .layout    = layout,
            .set       = set,
        });
        return true;
    }

    void UsePipeline(resource::PipelineLayoutHandle          pipeline,
                     slice<resource::DescriptorLayoutHandle> descriptor_layouts,
                     rstd::uint64_t                          push_constant_identity);

    void Push(rstd::uint32_t set_index) { InvalidateFrom(set_index); }

    void Reset() {
        m_bound.clear();
        m_pipeline = None();
        m_descriptor_layouts.clear();
        m_push_constant_identity = 0;
    }

private:
    void InvalidateFrom(rstd::uint32_t set_index) {
        auto retained = Vec<BoundSet>::with_capacity(m_bound.len());
        for (const auto& bound : m_bound) {
            if (bound.set_index < set_index) {
                retained.push(BoundSet {
                    .set_index = bound.set_index,
                    .layout    = bound.layout,
                    .set       = bound.set,
                });
            }
        }
        m_bound = rstd::move(retained);
    }

    Vec<BoundSet>                          m_bound;
    Option<resource::PipelineLayoutHandle> m_pipeline;
    Vec<resource::DescriptorLayoutHandle>  m_descriptor_layouts;
    rstd::uint64_t                         m_push_constant_identity {};
};

enum class DescriptorBindingBackend
{
    Push,
    Set,
};

enum class DescriptorBindingReuse
{
    Exclusive,
    Shared,
};

struct PreparedDescriptorBinding {
    resource::DescriptorBindingHandle handle;
    resource::DescriptorLayoutHandle  layout;
    rstd::uint32_t                    set_index { 0 };
    DescriptorBindingBackend          backend { DescriptorBindingBackend::Push };
    Vec<DescriptorImageBinding>       images;
    Vec<DescriptorBufferBinding>      buffers;
    Option<vvk::DescriptorSetLease>   set;

    auto clone() const -> PreparedDescriptorBinding {
        return PreparedDescriptorBinding {
            .handle    = handle,
            .layout    = layout,
            .set_index = set_index,
            .backend   = backend,
            .images    = images.clone(),
            .buffers   = buffers.clone(),
            .set       = set.is_some() ? Some(set->clone()) : None(),
        };
    }

    auto MatchesImages(slice<DescriptorImageBinding> next) const -> bool {
        if (images.len() != next.len()) return false;
        for (const auto& current : images) {
            bool found {};
            for (const auto& value : next)
                if (current.binding == value.binding && current.image.view == value.image.view &&
                    current.image.sampler == value.image.sampler && current.layout == value.layout)
                    found = true;
            if (! found) return false;
        }
        return true;
    }

    auto UpdateImages(slice<DescriptorImageBinding> next)
        -> Result<empty, resource::ResourceError>;

    void Record(vvk::CommandBuffer& command, VkPipelineLayout pipeline_layout,
                DescriptorBindingRecordState& state,
                VkPipelineBindPoint           point = VK_PIPELINE_BIND_POINT_GRAPHICS) const;
};

class DescriptorBindingVersion {
public:
    auto clone() const -> DescriptorBindingVersion {
        return DescriptorBindingVersion(binding_.clone());
    }
    auto handle() const -> resource::DescriptorBindingHandle { return binding_->handle; }
    auto images() const -> slice<DescriptorImageBinding> { return binding_->images.as_slice(); }
    auto set_handle() const -> VkDescriptorSet {
        return binding_->set ? binding_->set->handle : VK_NULL_HANDLE;
    }
    void Record(vvk::CommandBuffer& command, VkPipelineLayout layout,
                DescriptorBindingRecordState& state) const {
        binding_->Record(command, layout, state);
    }
    friend bool operator==(const DescriptorBindingVersion& a, const DescriptorBindingVersion& b) {
        return Arc<PreparedDescriptorBinding>::ptr_eq(a.binding_, b.binding_);
    }

private:
    friend class PreparedResourceTable;
    friend class DescriptorSystem;
    explicit DescriptorBindingVersion(PreparedDescriptorBinding binding)
        : binding_(Arc<PreparedDescriptorBinding>::make(rstd::move(binding))) {}
    explicit DescriptorBindingVersion(Arc<PreparedDescriptorBinding> binding)
        : binding_(rstd::move(binding)) {}

    Arc<PreparedDescriptorBinding> binding_;
};

class DescriptorSystem {
public:
    auto ReplaceImages(const vulkan::Device& device, const DescriptorBindingVersion& version,
                       slice<DescriptorImageBinding>   images,
                       const DescriptorLayoutRegistry& layouts)
        -> Result<DescriptorBindingVersion, resource::ResourceError>;
    auto Snapshot(const vulkan::Device& device, const PreparedDescriptorBinding& source,
                  const DescriptorLayoutRegistry& layouts)
        -> Result<PreparedDescriptorBinding, resource::ResourceError>;
    auto PreparePush(rstd::uint32_t set_index, rstd::slice<DescriptorImageBinding> images,
                     rstd::slice<DescriptorBufferBinding> buffers) -> PreparedDescriptorBinding;

    auto Prepare(const vulkan::Device& device, rstd::uint32_t set_index,
                 const DescriptorLayoutEntry& layout, rstd::slice<DescriptorImageBinding> images,
                 rstd::slice<DescriptorBufferBinding> buffers, DescriptorBindingReuse reuse)
        -> Result<PreparedDescriptorBinding, resource::ResourceError>;

    void Reset();

private:
    static bool HasBinding(const DescriptorSetSchema& schema, rstd::uint32_t binding,
                           VkDescriptorType type) {
        for (const auto& candidate : schema.bindings) {
            if (candidate.binding != binding) continue;
            return candidate.descriptor_type == static_cast<rstd::uint32_t>(type) &&
                   candidate.descriptor_count > 0;
        }
        return false;
    }

    auto AllocateSet(const vulkan::Device& device, VkDescriptorSetLayout layout)
        -> Result<vvk::DescriptorSetLease, resource::ResourceError>;

    vvk::DescriptorLeaseAllocator                            m_allocator;
    HashMap<DescriptorSetPacketKey, vvk::DescriptorSetLease> m_packets;
    u64                                                      m_generation { 1 };
    u64                                                      m_next_index { 0 };
};

} // namespace vrento::resource_registry
