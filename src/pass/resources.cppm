export module vrento:pass.resources;
import rstd;
import :frame_graph;
export import :pass.content;
import :resource;
import :texture.core;

using namespace rstd::prelude;

export namespace vrento::pass
{
namespace fg       = vrento::fg;
namespace resource = vrento::resource;

struct TextureSpec {
    String                       key;
    bool                         imported {};
    resource::TextureResourceRef definition;
    auto request() const -> const resource::TextureRequest& { return definition.definition(); }
    Option<String>                        allocation_family;
    Option<vrento::texture::TextureDesc>  metadata;
    Option<resource::TextureDefinitionId> source;
    bool                                  initialize_history_transparent {};
    usize                                 sample_image_count { 1 };
    auto                                  source_request() const -> resource::TextureRequest;
    auto                                  clone() const -> TextureSpec;
};
struct TextureUse {
    fg::ResourceVersion        version;
    resource::TextureUseHandle handle;
};
struct GraphTexture {
    fg::ResourceId id;
    TextureSpec    spec;
};
struct BufferUse {
    resource::BufferUseHandle use;
    fg::ResourceVersion       version;
};
struct GraphBuffer {
    BufferUse                   resource;
    resource::BufferResourceRef definition;
};
struct TextureBinding {
    TextureUse                   resource;
    fg::ResourceRange            range;
    resource::TextureResourceRef definition;
    fg::Index                    version_index;
};
struct BufferBinding {
    BufferUse                   resource;
    fg::ResourceRange           range;
    resource::BufferResourceRef definition;
    fg::Index                   version_index;
};
struct ExternalBinding {
    fg::ResourceVersion version;
    fg::Index           version_index;
    friend bool         operator==(ExternalBinding, ExternalBinding) = default;
};
struct GraphResourceMap {
    fg::Serial           scope {};
    Vec<TextureBinding>  textures;
    Vec<BufferBinding>   buffers;
    Vec<ExternalBinding> externals;
    auto                 same_bindings(const GraphResourceMap& other) const -> bool;
};
class GraphResources {
    struct BufferRange {
        fg::Serial first {};
        usize      offset {};
        usize      count {};
    };
    u64                                 generation_;
    Vec<GraphTexture>                   textures_;
    Vec<TextureUse>                     uses_;
    Vec<GraphBuffer>                    buffers_;
    HashMap<fg::ResourceId, usize>      textures_by_id_;
    HashMap<fg::ResourceVersion, usize> uses_by_version_;
    Vec<BufferRange>                    buffer_ranges_;
    HashMap<u64, usize>                 sparse_buffers_;

    auto buffer(fg::ResourceId id) const -> const GraphBuffer*;

public:
    explicit GraphResources(u64 generation);
    auto content(const fg::FrameGraphBuilder& graph, fg::ResourceVersion version) const
        -> Result<ContentRef, fg::Error>;
    auto initial(fg::FrameGraphBuilder& graph, TextureSpec spec) -> Result<ContentRef, fg::Error>;
    auto output(fg::FrameGraphBuilder& graph, fg::PassId pass, const ContentRef& previous,
                bool reuse = false, bool inherits = false) -> Result<ContentRef, fg::Error>;
    auto handle(const ContentRef& content) -> Result<resource::TextureUseHandle, fg::Error>;
    auto content(const fg::FrameGraphBuilder& graph, resource::TextureUseHandle use) const
        -> Result<ContentRef, fg::Error>;
    auto find(const ContentRef& content) const -> const GraphTexture*;
    auto shape(const fg::FrameGraphBuilder& graph, const ContentRef& content) const
        -> const fg::ResourceDescription*;
    auto import_history(fg::FrameGraphBuilder& graph, const ContentRef& content)
        -> Result<empty, fg::Error>;
    auto reuse_storage(fg::FrameGraphBuilder& graph, const ContentRef& content)
        -> Result<empty, fg::Error>;
    auto buffers() const -> slice<GraphBuffer> { return buffers_.as_slice(); }
    auto declare_buffers(fg::FrameGraphBuilder& graph, slice<resource::BufferPlanEntry> entries)
        -> Result<empty, fg::Error>;
    auto buffer(resource::BufferUseHandle handle) const -> const GraphBuffer*;
    auto version(resource::BufferUseHandle handle) const -> Option<fg::ResourceVersion>;
    auto buffer_label(fg::ResourceId id) const -> String;
    auto generation() const -> u64 { return generation_; }
    auto textures() const -> slice<GraphTexture> { return textures_.as_slice(); }
    auto uses() const -> slice<TextureUse> { return uses_.as_slice(); }
    auto find(fg::ResourceId id) const -> const GraphTexture*;
    auto find(ref<str> name) const -> const GraphTexture*;
    auto logical(fg::ResourceId id) const -> Option<resource::TextureResourceRef>;
    auto handle(fg::ResourceVersion version) -> Result<resource::TextureUseHandle, fg::Error>;
    auto version(resource::TextureUseHandle handle) const -> Option<fg::ResourceVersion>;
    auto declare(fg::FrameGraphBuilder& graph, TextureSpec spec)
        -> Result<fg::ResourceVersion, fg::Error>;
    auto import_sampled_view(fg::FrameGraphBuilder& graph, const ContentRef& source)
        -> Result<ContentRef, fg::Error>;

private:
    auto register_texture(fg::FrameGraphBuilder& graph, TextureSpec spec)
        -> Result<fg::ResourceVersion, fg::Error>;

public:
    auto bindings(const fg::FrameGraph& graph, const resource::ResourcePlan& plan) const
        -> Result<GraphResourceMap, fg::Error>;
    auto resourcePlan(const fg::FrameGraph& graph) const
        -> Result<resource::ResourcePlan, fg::Error>;
};
} // namespace vrento::pass
