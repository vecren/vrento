module;
#include <rstd/macro.hpp>
export module vrento:webgpu.pass;
export import :webgpu.pipeline;
export import :webgpu.resources;
export import :pass.lifecycle;
export import :pass.graph_builder;
import :frame_graph.graph;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using rstd::sync::Arc;
using wasmto::JsError;

export namespace vrento::webgpu
{
enum class PassKind
{
    Graphics,
    Compute,
    Transfer
};

struct ColorAttachment {
    pass::ContentRef         target;
    GPULoadOp                load { GPULoadOp::Clear };
    GPUStoreOp               store { GPUStoreOp::Store };
    f64                      red {}, green {}, blue {}, alpha {};
    Option<pass::ContentRef> resolve;
    TexturePlane             plane {}, resolve_plane {};
};

struct DepthStencilAttachment {
    pass::ContentRef target;
    GPULoadOp        depth_load { GPULoadOp::Clear }, stencil_load { GPULoadOp::Clear };
    GPUStoreOp       depth_store { GPUStoreOp::Store }, stencil_store { GPUStoreOp::Store };
    f32              clear_depth { 1.0_f32 };
    u32              clear_stencil {};
    TexturePlane     plane {};
};

struct StorageTarget {
    pass::ContentRef target;
    bool             load {};
};

struct PassSpec {
    PassKind                       kind { PassKind::Graphics };
    Vec<ColorAttachment>           colors;
    Option<DepthStencilAttachment> depth;
    Vec<pass::ContentRef>          reads;
    Vec<StorageTarget>             writes;
};

struct PassOutputs {
    fg::PassId                    id;
    Vec<pass::ContentRef>         colors;
    Vec<Option<pass::ContentRef>> resolves;
    Option<pass::ContentRef>      depth;
    Vec<pass::ContentRef>         writes;

    auto clone() const -> PassOutputs {
        return { id, colors.clone(), resolves.clone(), depth.clone(), writes.clone() };
    }
};

struct PassExecutionInfo {
    fg::PassId   id;
    fg::Serial   revision;
    PassSpec     spec;
    PassOutputs  outputs;
    pass::PassIO io;
};

struct RenderSignature {
    Vec<GPUTextureFormat>    colors;
    Option<GPUTextureFormat> depth;
    u32                      samples { 1 };
    auto                     accepts(const Pipeline& pipeline) const -> bool {
        return pipeline.compatible(colors.as_slice(), depth, samples);
    }
};

struct PassCompileContext;

class PassInput {
    Arc<dyn<rstd::any::Any>> value_;

public:
    template<class T>
    explicit PassInput(T value): value_(Arc<dyn<rstd::any::Any>>::make(rstd::move(value))) {}
    auto type() const -> rstd::any::TypeId { return value_->type_id(); }
    template<class T>
    auto get() const -> Option<ref<T>> {
        return rstd::any::downcast_ref<T>(value_.as_ptr().as_ptr().as_ref());
    }
};

struct GraphPrepareContext;
struct GraphRecordContext {
    const PassExecutionInfo&     pass;
    const GPURenderPassEncoder*  render {};
    const GPUComputePassEncoder* compute {};
    const GPUCommandEncoder*     transfer {};
};

struct PassBackend {
    using Error          = JsError;
    using PrepareContext = GraphPrepareContext;
    using RecordContext  = GraphRecordContext;
    using Input          = PassInput;
    using ExecutionInfo  = PassExecutionInfo;
    using CompileContext = PassCompileContext;
    static auto schema(fg::PassId id = {}) -> JsError {
        return operation_error(
            error("Invalid WebGPU pass type, factory or frame binding"_str), id, {});
    }
    static auto prepare_error() -> JsError {
        return error("WebGPU pass requires frame data or Prepare"_str);
    }
    static auto record_error() -> JsError { return error("WebGPU pass has no Record method"_str); }
};

using WebGPUPass  = pass::Pass<PassBackend>;
using PassFactory = pass::PassFactory<PassBackend>;
template<class T, class Factory>
using TypedPassFactory = pass::TypedPassFactory<PassBackend, T, Factory>;
using PassFrameBinding = pass::FrameBinding<PassBackend>;
using PassHandle       = Arc<dyn<WebGPUPass>>;
using PassResult       = Result<Preparation<PassHandle>, JsError>;

struct SampledTexture {
    pass::ContentRef     source;
    GPUSampler           sampler;
    u32                  texture_binding {};
    u32                  sampler_binding { 1 };
    Option<TexturePlane> plane;
};
struct BufferBinding {
    pass::ContentRef source;
    u32              binding;
};
struct TextureBinding {
    pass::ContentRef source;
    u32              binding;
};
struct SamplerBinding {
    GPUSampler sampler;
    u32        binding;
};
struct OutputBinding {
    usize output;
    u32   binding;
};
struct BindGroup {
    u32                 index {};
    Vec<SampledTexture> samples;
    Vec<BufferBinding>  buffers;
    Vec<TextureBinding> textures;
    Vec<SamplerBinding> samplers;
    Vec<OutputBinding>  outputs;
    Vec<u32>            dynamic_offsets;
};
struct VertexStream {
    pass::ContentRef source;
    u32              slot;
};
struct IndexStream {
    pass::ContentRef source;
    GPUIndexFormat   format;
    i32              base_vertex {};
};
struct Indirect {
    pass::ContentRef source;
    u64              offset {};
};
struct Viewport {
    f32 x, y, width, height, min_depth {}, max_depth { 1.0_f32 };
};
struct Scissor {
    u32 x, y, width, height;
};

struct BlendConstant {
    f64 red {}, green {}, blue {}, alpha {};
};
struct Draw {
    Pipeline                 pipeline;
    u32                      vertices;
    u32                      instances { 1 };
    Option<pass::ContentRef> stream;
    Vec<SampledTexture>      samples;
    Vec<BufferBinding>       buffers;
    Vec<BindGroup>           groups;
    Vec<VertexStream>        streams;
    Option<IndexStream>      indices;
    u32                      first {}, first_instance {};
    Option<Indirect>         indirect;
    Option<Viewport>         viewport;
    Option<Scissor>          scissor;
    Option<u32>              stencil_reference;
    Option<BlendConstant>    blend_constant;
};

struct RenderPass {
    Vec<Draw> draws;
    GPULoadOp load { GPULoadOp::Clear };
    f64       red {}, green {}, blue {}, alpha {};
};

struct ComputePass {
    ComputePipeline  pipeline;
    Vec<BindGroup>   groups;
    u32              x { 1 }, y { 1 }, z { 1 };
    Option<Indirect> indirect;
};

struct Copy {
    pass::ContentRef source, target;
    u64              bytes {};
    u32              width {}, height {}, bytes_per_row {};
    u64              source_offset {}, target_offset {};
    bool             preserve {};
    TexturePlane     source_plane {}, target_plane {};
};

struct ClearBuffer {
    pass::ContentRef target;
};

struct GenerateMips {
    pass::ContentRef target;
};

struct FrameBuffer {
    pass::ContentRef source;
    BufferView       view;
};
struct FrameImage {
    pass::ContentRef source;
    GPUTextureView   view;
};
} // namespace vrento::webgpu
