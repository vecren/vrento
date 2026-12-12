export module vrento:vulkan.pass.execution;
export import :frame_graph;
import rstd;

using namespace rstd::prelude;

export namespace vrento::vulkan
{
using GraphIndex  = rstd::uint32_t;
using GraphSerial = rstd::uint64_t;

using ResourceId        = fg::ResourceId;
using PassId            = fg::PassId;
using GraphResourceKind = fg::ResourceKind;
using GraphAccess       = fg::Access;
using GraphRange        = fg::ResourceRange;
enum class QueueClass : GraphIndex
{
    Graphics,
    Compute,
    Transfer
};
struct LogicalQueue {
    GraphIndex  id {};
    QueueClass  capability { QueueClass::Graphics };
    friend bool operator==(const LogicalQueue&, const LogicalQueue&) = default;
};
enum class PassUsage : GraphIndex
{
    Sampled,
    Storage,
    ColorAttachment,
    DepthAttachment,
    Transfer,
    Vertex,
    Index,
    Indirect,
    Uniform,
    Release
};
enum class PassStages : GraphIndex
{
    Vertex   = 1,
    Fragment = 2,
    Compute  = 4,
    Transfer = 8,
    Color    = 16,
    Depth    = 32,
    Indirect = 64,
    Geometry = 128
};
constexpr auto operator|(PassStages a, PassStages b) -> PassStages {
    return PassStages(GraphIndex(a) | GraphIndex(b));
}
struct GraphBindingRequirement {
    ResourceId        id;
    GraphResourceKind kind { GraphResourceKind::Texture };
    GraphSerial       bytes {};
    GraphIndex        mip_levels { 1 }, layers { 1 }, aspects { 1 };
    bool              imported {};
    GraphSerial       content_revision {};
    bool              check_revision {};
    bool              fixed_storage { true };
};
struct GraphBindingSlot {
    fg::Index   index { fg::invalid_index };
    auto        valid() const -> bool { return index != fg::invalid_index; }
    friend bool operator==(GraphBindingSlot, GraphBindingSlot) = default;
};
struct PassResourceUse {
    ResourceId       resource;
    GraphIndex       version {};
    GraphAccess      access { GraphAccess::Read };
    PassUsage        usage { PassUsage::Sampled };
    PassStages       stages { PassStages::Fragment };
    GraphRange       range;
    GraphSerial      logical_use {};
    GraphBindingSlot binding;
    friend bool      operator==(const PassResourceUse&, const PassResourceUse&) = default;
};
enum class AttachmentLoad : GraphIndex
{
    Load,
    Clear,
    Discard
};
enum class AttachmentStore : GraphIndex
{
    Store,
    Discard
};
struct GraphAttachment {
    ResourceId            resource;
    GraphIndex            version { 1 };
    AttachmentLoad        load { AttachmentLoad::Clear };
    AttachmentStore       store { AttachmentStore::Store };
    rstd::array<float, 4> clear {};
    GraphIndex            stencil {};
    GraphBindingSlot      binding;
    // An omitted stencil operation inherits the corresponding depth operation.
    Option<AttachmentLoad>  stencil_load;
    Option<AttachmentStore> stencil_store;
    auto                    effective_stencil_load() const -> AttachmentLoad {
        return stencil_load ? *stencil_load : load;
    }
    auto effective_stencil_store() const -> AttachmentStore {
        return stencil_store ? *stencil_store : store;
    }
    auto load_aspects(GraphIndex aspects) const -> GraphIndex;
    struct OutputContents {
        bool       available;
        GraphIndex discarded_aspects;
    };
    auto        output_contents(GraphIndex aspects) const -> OutputContents;
    friend bool operator==(const GraphAttachment&, const GraphAttachment&) = default;
};
struct GraphicsDescription {
    Option<GraphAttachment> color, depth, resolve;
    GraphIndex              x {}, y {}, width {}, height {};
    bool                    full_target { true };
    friend bool operator==(const GraphicsDescription&, const GraphicsDescription&) = default;
};
struct PassExecutionInfo {
    PassId                      id;
    GraphSerial                 kind {};
    GraphIndex                  schema_version { 1 };
    LogicalQueue                queue;
    Vec<rstd::uint8_t>          parameters;
    Vec<PassResourceUse>        uses;
    Option<GraphicsDescription> graphics;
    friend bool operator==(const PassExecutionInfo&, const PassExecutionInfo&) = default;
    auto        clone() const -> PassExecutionInfo;
};
using GraphDependency                             = fg::Dependency;
inline constexpr GraphSerial texture_copy_kind    = 0x7672742e74636f70ULL;
inline constexpr GraphSerial texture_mips_kind    = 0x7672742e6d697073ULL;
inline constexpr GraphSerial texture_sampled_kind = 0x7672742e74726561ULL;
struct VulkanPassData {
    GraphSerial                  scope {};
    Vec<GraphBindingRequirement> resources;
    Vec<PassExecutionInfo>       passes;
    Vec<GraphDependency>         dependencies;
};
struct GraphLimits {
    GraphIndex  resources { 16384 }, passes { 4096 }, uses { 65536 }, dependencies { 262144 };
    GraphSerial parameter_bytes { 16 * 1024 * 1024 }, encoded_bytes { 32 * 1024 * 1024 };
};
using GraphError         = fg::Error;
using GraphErrorKind     = fg::ErrorKind;
using GraphExecutionPlan = fg::FrameGraphPlan;
} // namespace vrento::vulkan
namespace vrento::vulkan::detail
{
auto validate_graphics_attachments(const PassExecutionInfo&, const GraphicsDescription&)
    -> Result<empty, GraphError>;
} // namespace vrento::vulkan::detail

export namespace vrento::vulkan
{
auto validate_use(const GraphBindingRequirement& resource, const PassResourceUse& use,
                  LogicalQueue queue) -> Result<empty, GraphError>;

template<typename ResourceAt, typename SlotAt>
inline auto check_pass_execution(const PassExecutionInfo& pass, GraphLimits limits,
                                 ResourceAt resource_at, SlotAt slot_at)
    -> Result<empty, GraphError> {
    if (! pass.id.valid() || ! pass.kind || ! pass.schema_version ||
        GraphIndex(pass.queue.capability) > GraphIndex(QueueClass::Transfer))
        return Err(GraphError { GraphErrorKind::Invalid, pass.id });
    if (pass.uses.len().to_primitive() > limits.uses ||
        pass.parameters.len().to_primitive() > limits.parameter_bytes)
        return Err(GraphError { GraphErrorKind::Limit, pass.id });
    for (usize u {}; u < pass.uses.len(); ++u) {
        const auto& use   = pass.uses[u];
        auto        found = resource_at(use);
        if (! found)
            return Err(GraphError { GraphErrorKind::MissingResource, pass.id, use.resource });
        auto checked = validate_use(*found, use, pass.queue);
        if (checked.is_err()) {
            auto error = checked.unwrap_err();
            error.pass = pass.id;
            return Err(error);
        }
        for (usize v {}; v < u; ++v) {
            const auto& previous = pass.uses[v];
            if (previous.resource != use.resource ||
                ! fg::overlaps(found->kind, previous.range, use.range) ||
                (previous.access == GraphAccess::Read && use.access == GraphAccess::Read))
                continue;
            if (previous.version != use.version) {
                auto previous_slot = slot_at({ previous.resource, previous.version });
                auto current_slot  = slot_at({ use.resource, use.version });
                if (previous_slot != fg::invalid_index && current_slot != fg::invalid_index &&
                    previous_slot != current_slot)
                    continue;
            }
            if (previous.access != use.access && previous.usage == use.usage &&
                (use.usage == PassUsage::Storage || use.usage == PassUsage::ColorAttachment ||
                 use.usage == PassUsage::DepthAttachment ||
                 (use.usage == PassUsage::Transfer && ! found->fixed_storage))) {
                auto read  = previous.access == GraphAccess::Read ? previous.version : use.version;
                auto write = previous.access == GraphAccess::Write ? previous.version : use.version;
                if (write && read == write - 1) continue;
            }
            return Err(GraphError { GraphErrorKind::Conflict, pass.id, use.resource });
        }
    }
    if (pass.graphics.is_some()) return detail::validate_graphics_attachments(pass, *pass.graphics);

    return Ok(empty {});
}

auto validate_pass_execution(const PassExecutionInfo&       pass,
                             slice<GraphBindingRequirement> resources, GraphLimits limits = {},
                             slice<fg::AllocationSlot> allocations = {})
    -> Result<empty, GraphError>;
struct GraphBindingVersion {
    fg::ResourceVersion version;
    fg::Index           resource { fg::invalid_index };
    PassId              first_pass;
    bool                used {}, written {};
};
class GraphBindingLayout {
    struct Data {
        GraphSerial              scope;
        Vec<GraphBindingVersion> versions;
        bool                     mixed_access {};
    };
    rstd::sync::Arc<Data> data_;
    explicit GraphBindingLayout(Data data): data_(rstd::sync::Arc<Data>::make(rstd::move(data))) {}

public:
    GraphBindingLayout(const GraphBindingLayout& other): data_(other.data_.clone()) {}
    GraphBindingLayout(GraphBindingLayout&&) = default;
    auto scope() const -> GraphSerial { return data_->scope; }
    auto versions() const -> slice<GraphBindingVersion> { return data_->versions.as_slice(); }
    bool needs_write_propagation() const { return data_->mixed_access; }
    bool same_layout(const GraphBindingLayout& other) const {
        return rstd::sync::Arc<Data>::ptr_eq(data_, other.data_);
    }
    static auto from_graph(const fg::FrameGraph& graph) -> GraphBindingLayout;
    static auto for_pass(GraphSerial scope, PassExecutionInfo& pass) -> GraphBindingLayout;
};
class VulkanPassSet {
    struct Data {
        VulkanPassData     declarations;
        fg::FrameGraph     graph;
        GraphBindingLayout bindings;
        Data(VulkanPassData values, fg::FrameGraph compiled)
            : declarations(rstd::move(values)),
              graph(rstd::move(compiled)),
              bindings(GraphBindingLayout::from_graph(graph)) {}
    };
    rstd::sync::Arc<Data> data_;
    VulkanPassSet(VulkanPassData declarations, fg::FrameGraph graph)
        : data_(rstd::sync::Arc<Data>::make(rstd::move(declarations), rstd::move(graph))) {}

public:
    VulkanPassSet(const VulkanPassSet& other): data_(other.data_.clone()) {}
    VulkanPassSet(VulkanPassSet&&)                    = default;
    auto operator=(VulkanPassSet&&) -> VulkanPassSet& = default;
    auto operator=(const VulkanPassSet& other) -> VulkanPassSet& {
        if (this != &other) data_ = other.data_.clone();
        return *this;
    }
    static auto associate(fg::FrameGraph graph, Vec<PassExecutionInfo> passes,
                          GraphLimits limits = {}, slice<GraphBindingRequirement> requirements = {})
        -> Result<VulkanPassSet, GraphError>;
    auto same_set(const VulkanPassSet& other) const -> bool {
        return rstd::sync::Arc<Data>::ptr_eq(data_, other.data_);
    }
    auto frame_graph() const -> const fg::FrameGraph& { return data_->graph; }
    auto scope() const -> GraphSerial { return data_->graph.scope(); }
    auto binding_layout() const -> const GraphBindingLayout& { return data_->bindings; }
    auto resources() const -> slice<GraphBindingRequirement> {
        return data_->declarations.resources.as_slice();
    }
    auto passes() const -> slice<PassExecutionInfo> {
        return data_->declarations.passes.as_slice();
    }
    auto dependencies() const -> slice<GraphDependency> {
        return data_->declarations.dependencies.as_slice();
    }
    auto compile(GraphLimits limits = {}) const -> Result<GraphExecutionPlan, GraphError>;
};
} // namespace vrento::vulkan
