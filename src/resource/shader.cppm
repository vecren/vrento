export module vrento:resource.shader;
import rstd;
import :types.shader;
import :resource.handle;

export namespace vrento::resource
{

using namespace rstd::prelude;

struct ShaderDefinitionId {
    u32 index { u32::MAX };
    u64 generation {};

    bool Valid() const noexcept { return index != u32::MAX && generation != u64(); }

    friend bool operator==(const ShaderDefinitionId&, const ShaderDefinitionId&) = default;
};

struct ShaderRequest {
    String             name;
    ShaderDefinitionId source;
    u64                content_version { u64(1) };

    auto clone() const -> ShaderRequest;

    friend bool operator==(const ShaderRequest&, const ShaderRequest&) = default;
};

} // namespace vrento::resource

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::resource::ShaderRequest>
    : ImplBase<vrento::resource::ShaderRequest> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().name, state);
        hash::hash_into(this->self().source.index, state);
        hash::hash_into(this->self().source.generation, state);
        hash::hash_into(this->self().content_version, state);
    }
};

} // namespace rstd

export namespace vrento::resource
{

struct ShaderArtifactStage {
    ShaderType stage { ShaderType::VERTEX };
    String     entry_point;
    ShaderCode code;

    auto clone() const -> ShaderArtifactStage;
};

struct ShaderArtifactUniformMember {
    String            name;
    u32               offset {};
    usize             size {};
    usize             count { usize(1) };
    ShaderScalarKind  scalar_kind { ShaderScalarKind::Unknown };
    u32               scalar_width {};
    u32               vector_components { u32(1) };
    u32               matrix_rows {};
    u32               matrix_columns {};
    u32               matrix_stride {};
    ShaderMatrixMajor matrix_major { ShaderMatrixMajor::None };
    u32               array_stride {};
    Vec<u32>          array_dimensions;

    auto clone() const -> ShaderArtifactUniformMember;
};

struct ShaderArtifactUniformBlock {
    String name;
    usize  size {};
    u32    set {};
    u32    binding {};
    enum class Scope : rstd::uint8_t
    {
        Shared,
        Local,
    } scope { Scope::Local };
    u64                              identity {};
    Vec<ShaderArtifactUniformMember> members;

    auto clone() const -> ShaderArtifactUniformBlock;
};

struct ShaderArtifactDescriptorBinding {
    String name;
    u32    set {};
    u32    binding {};
    u32    descriptor_type {};
    u32    descriptor_count { u32(1) };
    u32    stage_flags {};

    auto clone() const -> ShaderArtifactDescriptorBinding;
};

struct ShaderArtifactDescriptorSet {
    u32                                  set {};
    bool                                 push_descriptor { false };
    u64                                  identity {};
    Vec<ShaderArtifactDescriptorBinding> bindings;

    auto clone() const -> ShaderArtifactDescriptorSet;
};

struct ShaderArtifactVertexInput {
    String name;
    u32    location {};
    u32    format {};

    auto clone() const -> ShaderArtifactVertexInput;
};

struct ShaderArtifact {
    ShaderDefinitionId                   source;
    u64                                  content_version { u64(1) };
    ShaderMatrixConvention               matrix_convention { ShaderMatrixConvention::ColumnVector };
    ShaderMatrixAbi                      matrix_abi { ShaderMatrixAbi::NativeSpirv };
    Vec<ShaderArtifactStage>             stages;
    Vec<ShaderArtifactUniformBlock>      uniform_blocks;
    Vec<ShaderArtifactDescriptorBinding> descriptor_bindings;
    Vec<ShaderArtifactDescriptorSet>     descriptor_sets;
    Vec<ShaderArtifactVertexInput>       vertex_inputs;

    auto clone() const -> ShaderArtifact;
};

} // namespace vrento::resource
