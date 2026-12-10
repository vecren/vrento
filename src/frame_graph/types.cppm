export module vrento:frame_graph.types;
import rstd;
import ligraph;

using namespace rstd::prelude;

export namespace vrento::fg
{
using Index                          = rstd::uint32_t;
using Serial                         = rstd::uint64_t;
inline constexpr Index invalid_index = ~Index {};

struct ResourceId {
    Serial      value {}, generation {};
    bool        valid() const { return value && generation; }
    friend bool operator==(ResourceId, ResourceId) = default;
};
struct PassId {
    Serial      value {};
    bool        valid() const { return value != 0; }
    friend bool operator==(PassId, PassId) = default;
};
struct LogicalQueueId {
    Index       value {};
    friend bool operator==(LogicalQueueId, LogicalQueueId) = default;
};
struct ResourceVersion {
    ResourceId  resource;
    Index       version {};
    friend bool operator==(ResourceVersion, ResourceVersion) = default;
};
enum class ResourceKind : Index
{
    Texture,
    Buffer
};
enum class Access : Index
{
    Read,
    Write
};
struct ResourceRange {
    Serial      offset {}, size {};
    Index       aspect { 1 }, first_mip {}, mip_count { 1 }, first_layer {}, layer_count { 1 };
    friend bool operator==(ResourceRange, ResourceRange) = default;
};
struct ResourceDescription {
    ResourceId   id;
    ResourceKind kind { ResourceKind::Texture };
    Serial       bytes {};
    Index        mip_levels { 1 }, layers { 1 }, aspects { 1 };
    Serial       spec {}, allocation_class {}, storage {};
    bool         imported {}, retained {};
    String       name;
    friend bool  operator==(const ResourceDescription&, const ResourceDescription&) = default;
    auto         clone() const -> ResourceDescription;
};
struct ResourceUse {
    Serial          id {};
    ResourceVersion version;
    Access          access { Access::Read };
    ResourceRange   range;
    bool            requires_contents { true };
    friend bool     operator==(const ResourceUse&, const ResourceUse&) = default;
};
struct VersionNode {
    ResourceVersion         id;
    Option<PassId>          writer;
    Option<ResourceVersion> previous;
    bool                    inherits {}, same_storage {}, available { true };
    Index                   discarded_aspects {};
    friend bool             operator==(const VersionNode&, const VersionNode&) = default;
};
struct PassNode {
    PassId           id;
    LogicalQueueId   queue;
    String           name;
    Vec<ResourceUse> uses;
    auto             clone() const -> PassNode;
};
struct Dependency {
    PassId      before, after;
    friend bool operator==(Dependency, Dependency) = default;
};
struct FrameGraphData {
    Serial                   scope {};
    Vec<ResourceDescription> resources;
    Vec<VersionNode>         versions;
    Vec<PassNode>            passes;
    Vec<Dependency>          dependencies;
    Vec<ResourceVersion>     exports;
    auto                     clone() const -> FrameGraphData;
};
struct Limits {
    Index resources { 16384 }, versions { 65536 }, passes { 4096 }, uses { 65536 },
        dependencies { 262144 };
    Serial name_bytes { 1024 * 1024 }, encoded_bytes { 32 * 1024 * 1024 };
};
enum class ErrorKind
{
    Invalid,
    Limit,
    Duplicate,
    MissingResource,
    MissingPass,
    MissingProducer,
    Range,
    Conflict,
    Cycle,
    Undefined,
    Schema,
    Encoding
};
struct Error {
    ErrorKind  kind;
    PassId     pass {};
    ResourceId resource {};
};
struct ExecutionBatch {
    LogicalQueueId queue;
    Vec<Index>     passes, waits;
    auto           clone() const -> ExecutionBatch;
};
struct VersionLifetime {
    ResourceVersion version;
    Vec<Index>      uses;
    Index           first { invalid_index }, last {};
    bool            retained {};
    auto            clone() const -> VersionLifetime;
};
struct AllocationSlot {
    ResourceVersion version;
    Index           slot {};
};
enum class DependencySource : Index
{
    Explicit = 1,
    Contents = 2,
    Storage  = 4,
    Queue    = 8
};
struct DependencyInfo {
    Index before {}, after {}, sources {};
};
struct VersionAccess {
    bool          read {}, written {};
    ResourceRange bounds;
    bool          used() const { return read || written; }
};
struct FrameGraphPlan {
    Serial               use_count {}, name_bytes {};
    Vec<Index>           order;
    Vec<ExecutionBatch>  batches;
    Vec<VersionLifetime> lifetimes;
    Vec<AllocationSlot>  allocations;
    Vec<VersionAccess>   accesses;
    Vec<bool>            resource_written;
    Vec<DependencyInfo>  dependencies;
    Vec<Vec<Index>>      successors;
    auto                 clone() const -> FrameGraphPlan;
    bool                 precedes(Index before, Index after) const;
    bool precedes(Index before, Index after, ligraph::SearchWorkspace& workspace) const;
};

inline auto full_range(const ResourceDescription& resource) -> ResourceRange {
    if (resource.kind == ResourceKind::Buffer) return { .size = resource.bytes };
    return { .aspect      = resource.aspects,
             .mip_count   = resource.mip_levels,
             .layer_count = resource.layers };
}
inline bool valid_range(const ResourceDescription& resource, ResourceRange range) {
    if (resource.kind == ResourceKind::Buffer)
        return range.size && range.offset <= resource.bytes &&
               range.size <= resource.bytes - range.offset;
    return ! range.offset && ! range.size && range.aspect && ! (range.aspect & ~resource.aspects) &&
           range.mip_count && range.layer_count && range.first_mip < resource.mip_levels &&
           range.mip_count <= resource.mip_levels - range.first_mip &&
           range.first_layer < resource.layers &&
           range.layer_count <= resource.layers - range.first_layer;
}
inline bool overlaps(ResourceKind kind, ResourceRange a, ResourceRange b) {
    if (kind == ResourceKind::Buffer)
        return a.offset < b.offset + b.size && b.offset < a.offset + a.size;
    return (a.aspect & b.aspect) && a.first_mip < b.first_mip + b.mip_count &&
           b.first_mip < a.first_mip + a.mip_count &&
           a.first_layer < b.first_layer + b.layer_count &&
           b.first_layer < a.first_layer + a.layer_count;
}
auto subtract_range(ResourceKind kind, ResourceRange source, ResourceRange written)
    -> Vec<ResourceRange>;
} // namespace vrento::fg

export namespace rstd
{
template<>
struct Impl<hash::Hash, vrento::fg::ResourceId> : ImplBase<vrento::fg::ResourceId> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(u64(this->self().value), state);
        hash::hash_into(u64(this->self().generation), state);
    }
};
template<>
struct Impl<hash::Hash, vrento::fg::ResourceVersion> : ImplBase<vrento::fg::ResourceVersion> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().resource, state);
        hash::hash_into(u32(this->self().version), state);
    }
};
template<>
struct Impl<Copy, vrento::fg::PassId> {};
template<>
struct Impl<hash::Hash, vrento::fg::PassId> : ImplBase<vrento::fg::PassId> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(u64(this->self().value), state);
    }
};
} // namespace rstd

export namespace rstd
{
template<>
struct Impl<fmt::Display, vrento::fg::Error> : ImplBase<vrento::fg::Error> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        const auto& value = this->self();
        return formatter.write_str((rstd::format("frame graph error kind={} pass={} resource={}",
                                                 int(value.kind),
                                                 value.pass.value,
                                                 value.resource.value))
                                       .as_str());
    }
};
template<>
struct Impl<fmt::Debug, vrento::fg::Error> : ImplBase<vrento::fg::Error> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return as<fmt::Display>(this->self()).fmt(formatter);
    }
};
template<>
struct Impl<error::Error, vrento::fg::Error> : DefaultInImpl<error::Error, vrento::fg::Error> {};
} // namespace rstd
