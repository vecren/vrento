export module vrento:frame_graph.graph;
export import :frame_graph.types;
import rstd;

using rstd::collections::HashMap;
using rstd::collections::HashSet;

export namespace vrento::fg
{
struct AnalysisStatistics {
    Serial attempts {}, failures {};
};
namespace frame_graph_detail
{
struct VersionSlots {
    Index      initial { invalid_index }, first_write { invalid_index };
    Vec<Index> later_writes;

    auto get(Index version) const -> Index;
    auto latest() const -> Index;
    void append(Index slot);
    void prepend_write(Index slot);
};

struct Lookup {
    struct ImportedVersions {
        HashMap<ResourceVersion, Index> slots;
        Vec<Index>                      latest;
    };
    HashMap<u64, Index>      resources;
    HashMap<PassId, Index>   passes;
    Vec<VersionSlots>        versions;
    Option<ImportedVersions> imported_versions;
    Vec<Index>               output_ordinals, output_counts;
    Serial                   largest_resource {}, largest_pass {};

    auto        resource(const FrameGraphData& data, ResourceId id) const -> Index;
    auto        pass(const FrameGraphData& data, PassId id) const -> Index;
    auto        version(Index resource_slot, ResourceVersion id) const -> Index;
    auto        version(const FrameGraphData& data, ResourceVersion id) const -> Index;
    auto        latest(Index resource_slot) const -> Index;
    void        add_resource(ResourceId id, Index index);
    void        add_pass(PassId id, Index index);
    void        add_output(Index writer);
    void        add_version(ResourceVersion id, Index resource_slot, Index writer, Index index);
    static auto build(const FrameGraphData& data) -> Lookup;
};
} // namespace frame_graph_detail

class FrameGraph {
    friend class FrameGraphBuilder;
    using Lookup = frame_graph_detail::Lookup;
    struct Data;
    rstd::sync::Arc<Data> data_;
    explicit FrameGraph(FrameGraphData graph, FrameGraphPlan plan, Lookup lookup);
    static auto analyze(const FrameGraphData& data, const Lookup& lookup, Limits limits,
                        bool authored) -> Result<FrameGraphPlan, Error>;
    static auto finish(FrameGraphData data, Lookup lookup, Limits limits, bool authored,
                       AnalysisStatistics* statistics) -> Result<FrameGraph, Error>;

public:
    FrameGraph(const FrameGraph& other);
    FrameGraph(FrameGraph&&) noexcept;
    ~FrameGraph();
    auto        operator=(const FrameGraph& other) -> FrameGraph&;
    auto        operator=(FrameGraph&&) noexcept -> FrameGraph&;
    static auto create(FrameGraphData data, Limits limits = {},
                       AnalysisStatistics* statistics = nullptr) -> Result<FrameGraph, Error>;
    auto        find_resource(ResourceId id) const -> const ResourceDescription*;
    auto        find_version(ResourceVersion id) const -> const VersionNode*;
    auto        version_index(ResourceVersion id) const -> Index;
    auto        find_pass(PassId id) const -> const PassNode*;
    auto        output_ordinal(ResourceVersion id) const -> Index;
    auto        version_access(ResourceVersion id) const -> VersionAccess;
    auto        allocation_slot(ResourceVersion id) const -> Index;
    bool        has_resource_writes(ResourceId id) const;
    auto        pass_slot(PassId id) const -> Index;
    auto        resource_slot(ResourceId id) const -> Index;
    auto        scope() const -> Serial;
    auto        resources() const -> slice<ResourceDescription>;
    auto        versions() const -> slice<VersionNode>;
    auto        passes() const -> slice<PassNode>;
    auto        dependencies() const -> slice<Dependency>;
    auto        exports() const -> slice<ResourceVersion>;
    // Order is part of the description: compiled passes and bindings use graph-local indices.
    bool same_description(const FrameGraph& other) const;
    auto inspect() const -> const FrameGraphPlan&;
    auto clone_data() const -> FrameGraphData;
    auto check_limits(Limits limits = {}) const -> Result<empty, Error>;
    auto compile(Limits limits = {}) const -> Result<FrameGraphPlan, Error>;
};

class FrameGraphBuilder {
    FrameGraphData             data_;
    frame_graph_detail::Lookup lookup_;
    HashSet<u64>               edges_;
    HashSet<ResourceVersion>   exports_;
    Serial                     next_use_ { 1 };
    bool                       authored_ { true };
    auto                       resource_index(ResourceId id) const -> Index;
    auto                       pass_index(PassId id) const -> Index;
    auto                       version_index(ResourceVersion id) const -> Index;
    void                       append_version(VersionNode node, Index resource_slot, Index writer);
    auto                       declare_resource(ResourceDescription desc, bool imported)
        -> Result<ResourceVersion, Error>;

public:
    auto find_resource(ResourceId id) const -> const ResourceDescription*;
    auto find_version(ResourceVersion id) const -> const VersionNode*;
    auto find_pass(PassId id) const -> const PassNode*;
    auto output_ordinal(ResourceVersion id) const -> Index;
    auto next_resource_id() const -> ResourceId;
    auto reserve_pass_id() -> PassId;
    explicit FrameGraphBuilder(Serial scope);
    explicit FrameGraphBuilder(FrameGraphData data);
    auto import_resource(ResourceDescription desc) -> Result<ResourceVersion, Error>;
    auto create_resource(ResourceDescription desc) -> Result<ResourceVersion, Error>;
    auto import_initial(ResourceId id, bool retained = true) -> Result<empty, Error>;
    auto reserve_write(PassId pass, ResourceVersion base, bool same_storage = false,
                       bool inherits = false, bool available = true)
        -> Result<ResourceVersion, Error>;
    auto prepend_write(PassId pass, ResourceId resource) -> Result<ResourceVersion, Error>;
    auto write_range(PassId pass, ResourceVersion output, Option<ResourceRange> selected = None())
        -> Result<Serial, Error>;
    auto set_contents_available(ResourceVersion output, bool available, Index discarded_aspects = 0)
        -> Result<empty, Error>;
    auto reuse_storage(ResourceVersion output) -> Result<empty, Error>;
    auto add_pass(PassId id, LogicalQueueId queue = {}, String name = {}) -> Result<PassId, Error>;
    auto read(PassId pass, ResourceVersion version, Option<ResourceRange> selected = None(),
              bool requires_contents = true) -> Result<Serial, Error>;
    auto write(PassId pass, ResourceVersion base, Option<ResourceRange> selected = None(),
               bool same_storage = false, bool inherits = false, bool available = true)
        -> Result<ResourceVersion, Error>;
    auto depends_on(PassId pass, PassId before) -> Result<empty, Error>;
    auto export_resource(ResourceVersion version) -> Result<empty, Error>;
    auto data() const -> const FrameGraphData&;
    auto finish(Limits              limits     = {},
                AnalysisStatistics* statistics = nullptr) && -> Result<FrameGraph, Error>;
};
} // namespace vrento::fg
