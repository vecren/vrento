export module vrento:resource_registry.shader_registry;
import rstd;
import :resource;

using rstd::collections::HashMap;
using rstd::sync::Arc;
using namespace rstd::prelude;

export namespace vrento::resource_registry
{

struct ShaderPhysical {
private:
    Arc<resource::ShaderArtifact> m_artifact;

public:
    const resource::ShaderArtifact& artifact;
    u64                             physical_generation { 1 };

    ShaderPhysical(Arc<resource::ShaderArtifact> value, u64 generation);
    ShaderPhysical(resource::ShaderArtifact value, u64 generation);
};

struct ShaderEntry {
    resource::ShaderHandle  handle;
    resource::ShaderRequest request;
    Arc<ShaderPhysical>     physical;
};

struct PreparedShader {
    resource::ShaderHandle resource;
    Arc<ShaderPhysical>    physical;

    auto clone() const -> PreparedShader;
};

class ShaderRegistry {
public:
    ShaderRegistry();
    ShaderRegistry(ShaderRegistry&&) noexcept;
    auto operator=(ShaderRegistry&&) noexcept -> ShaderRegistry&;
    ~ShaderRegistry();

    auto Prepare(resource::ShaderRequest                        request,
                 mut_ref<dyn<resource::ShaderArtifactProvider>> provider)
        -> Result<PreparedShader, resource::ResourceError>;

    auto Prepare(resource::ShaderRequest request, Option<Arc<resource::ShaderArtifact>> artifact,
                 Option<mut_ref<dyn<resource::ShaderArtifactProvider>>> provider = None())
        -> Result<PreparedShader, resource::ResourceError>;

    auto Ensure(resource::ShaderRequest                        request,
                mut_ref<dyn<resource::ShaderArtifactProvider>> provider)
        -> Result<resource::ShaderHandle, resource::ResourceError>;

    auto Resolve(resource::ShaderHandle handle) const noexcept -> Option<ref<ShaderEntry>>;

    void Reset();

    auto Generation() const noexcept -> u64 { return m_generation; }
    auto Size() const noexcept -> usize;

private:
    auto NextHandle() -> resource::ShaderHandle;

    using EntryMap = HashMap<resource::ShaderHandle, ShaderEntry>;

    u64                                                      m_generation { 1 };
    u64                                                      m_next_index { 0 };
    EntryMap                                                 m_entries;
    HashMap<resource::ShaderRequest, resource::ShaderHandle> m_requests;
};

} // namespace vrento::resource_registry
