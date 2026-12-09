module vrento;
import :resource_registry.shader_registry;
import rstd;
import :resource;

using namespace rstd::prelude;
using rstd::sync::Arc;

namespace vrento::resource_registry
{

ShaderPhysical::ShaderPhysical(Arc<resource::ShaderArtifact> value, u64 generation)
    : m_artifact(rstd::move(value)), artifact(*m_artifact), physical_generation(generation) {}

ShaderPhysical::ShaderPhysical(resource::ShaderArtifact value, u64 generation)
    : ShaderPhysical(Arc<resource::ShaderArtifact>::make(rstd::move(value)), generation) {}

auto PreparedShader::clone() const -> PreparedShader {
    return PreparedShader {
        .resource = resource,
        .physical = physical.clone(),
    };
}

ShaderRegistry::ShaderRegistry() = default;

ShaderRegistry::ShaderRegistry(ShaderRegistry&&) noexcept = default;

auto ShaderRegistry::operator=(ShaderRegistry&&) noexcept -> ShaderRegistry& = default;

ShaderRegistry::~ShaderRegistry() = default;

auto ShaderRegistry::Prepare(resource::ShaderRequest                        request,
                             mut_ref<dyn<resource::ShaderArtifactProvider>> provider)
    -> Result<PreparedShader, resource::ResourceError> {
    return Prepare(rstd::move(request), None(), Some(provider));
}

auto ShaderRegistry::Prepare(resource::ShaderRequest                                request,
                             Option<Arc<resource::ShaderArtifact>>                  artifact,
                             Option<mut_ref<dyn<resource::ShaderArtifactProvider>>> provider)
    -> Result<PreparedShader, resource::ResourceError> {
    if (artifact && ((*artifact)->source != request.source ||
                     (*artifact)->content_version != request.content_version)) {
        return Err(resource::ResourceError {
            .kind    = resource::ResourceErrorKind::MissingDefinition,
            .message = rstd::format("shader artifact {} does not match its request", request.name),
        });
    }
    auto existing = m_requests.get(request);
    if (existing.is_some()) {
        auto entry = m_entries.get(**existing);
        if (entry.is_none()) {
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::MissingDefinition,
                .message = rstd::format("shader registry entry is unavailable"),
            });
        }
        return Ok(PreparedShader {
            .resource = (**entry).handle,
            .physical = (**entry).physical.clone(),
        });
    }

    if (! artifact) {
        if (! provider)
            return Err(resource::ResourceError {
                .kind    = resource::ResourceErrorKind::MissingContent,
                .message = rstd::format("shader artifact {} unavailable", request.name),
            });
        auto loaded = (*provider)->LoadShader(request);
        if (loaded.is_err()) return Err(loaded.unwrap_err());
        artifact = Some(Arc<resource::ShaderArtifact>::make(loaded.unwrap()));
    }
    auto handle = NextHandle();
    (void)m_requests.insert(request.clone(), handle);
    auto physical = Arc<ShaderPhysical>::make(artifact.unwrap(), u64(1));
    (void)m_entries.insert(handle,
                           ShaderEntry {
                               .handle   = handle,
                               .request  = rstd::move(request),
                               .physical = physical.clone(),
                           });
    return Ok(PreparedShader {
        .resource = handle,
        .physical = rstd::move(physical),
    });
}

auto ShaderRegistry::Ensure(resource::ShaderRequest                        request,
                            mut_ref<dyn<resource::ShaderArtifactProvider>> provider)
    -> Result<resource::ShaderHandle, resource::ResourceError> {
    auto prepared = Prepare(rstd::move(request), provider);
    if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err_unchecked());
    return Ok(rstd::move(prepared).unwrap_unchecked().resource);
}

auto ShaderRegistry::Resolve(resource::ShaderHandle handle) const noexcept
    -> Option<ref<ShaderEntry>> {
    return m_entries.get(handle);
}

void ShaderRegistry::Reset() {
    m_entries.clear();
    m_requests.clear();
    m_next_index = u64();
    ++m_generation;
    if (m_generation == u64()) ++m_generation;
}

auto ShaderRegistry::Size() const noexcept -> usize { return m_entries.len(); }

auto ShaderRegistry::NextHandle() -> resource::ShaderHandle {
    return { .index = m_next_index++, .generation = m_generation };
}

} // namespace vrento::resource_registry
