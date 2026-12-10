export module vrento:resource_registry.buffer_registry;
import rstd;
import :resource;
import :vulkan.api;

using rstd::collections::HashMap;
using rstd::sync::Arc;
using namespace rstd::prelude;

export namespace vrento::resource_registry
{

struct BufferEntry {
    resource::BufferHandle      handle;
    resource::BufferResourceRef definition;
    auto request() const -> const resource::BufferRequest& { return definition.definition(); }
    u64  definition_version { 1 };
    u64  content_version { 1 };
};

struct BufferPhysical {
    vulkan::BufferAllocation buffer;
    u64                      generation { 1 };
    u64                      definition_generation { 1 };
    struct ContentState {
        u64                  source_generation {}, source_identity {}, submitted_generation {};
        resource::ReadyToken ready;
    };

    BufferPhysical(vulkan::BufferAllocation value, u64 physical_generation, u64 definition_version);

    auto content_state() const -> ContentState;

private:
    friend class BufferRegistry;
    rstd::sync::Mutex<ContentState> content_;
};

struct PendingBufferUpload {
    Arc<BufferPhysical> physical;
    u64                 source_generation { 0 };
};

struct PreparedBuffer {
    resource::BufferHandle      resource;
    Arc<BufferPhysical>         physical;
    resource::BufferResourceRef definition;

    auto clone() const -> PreparedBuffer;
};

class BufferRegistry {
public:
    BufferRegistry();
    BufferRegistry(BufferRegistry&&) noexcept;
    auto operator=(BufferRegistry&&) noexcept -> BufferRegistry&;
    ~BufferRegistry();
    auto Declare(resource::BufferRequest request) -> resource::BufferHandle;

    auto Ensure(resource::BufferRequest request, slice<u8> content,
                mut_ref<dyn<vulkan::BufferBackend>> backend)
        -> Result<PreparedBuffer, resource::ResourceError>;
    auto Ensure(resource::BufferResourceRef                           definition,
                Option<mut_ref<dyn<resource::BufferContentProvider>>> content,
                mut_ref<dyn<vulkan::BufferBackend>>                   backend)
        -> Result<PreparedBuffer, resource::ResourceError>;

    auto Resolve(resource::BufferHandle handle) const -> Option<Arc<BufferPhysical>>;

    auto ResolveBuffer(resource::BufferHandle handle) const -> Option<ref<BufferEntry>>;

    auto Update(resource::BufferHandle handle, slice<u8> content,
                mut_ref<dyn<vulkan::BufferBackend>> backend)
        -> Result<empty, resource::ResourceError>;

    void MarkUploadsSubmitted(slice<vulkan::BufferUploadTicket> tickets,
                              Option<resource::ReadyToken>      ready);

    void EvictUnused();

    void Reset();

    auto Allocations() const -> u64 { return m_allocations; }
    auto Size() const noexcept -> usize;

private:
    u64  m_allocations {};
    auto QueueWrite(Arc<BufferPhysical> physical, slice<u8> content, u64 source_generation,
                    mut_ref<dyn<vulkan::BufferBackend>> backend, u64 source_identity,
                    bool zeroed = false) -> Result<empty, resource::ResourceError>;

    static auto AllocationUsage(resource::BufferUsage usage) -> vulkan::BufferUploadClass;

    auto Register(resource::BufferResourceRef definition) -> resource::BufferHandle;

    template<typename Value>
    using HandleMap = HashMap<resource::BufferHandle, Value>;

    u64                                                       m_generation { 1 };
    u64                                                       m_next_index { 0 };
    HandleMap<BufferEntry>                                    m_entries;
    HandleMap<Arc<BufferPhysical>>                            m_resources;
    HashMap<String, resource::BufferHandle>                   m_names;
    HashMap<resource::BufferIdentity, resource::BufferHandle> m_identities;
    HashMap<u64, PendingBufferUpload>                         m_pending_uploads;
};

} // namespace vrento::resource_registry
