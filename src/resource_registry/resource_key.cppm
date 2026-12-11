module;

#include <vulkan/vulkan_core.h>

export module vrento:resource_registry.resource_key;
import rstd;
import :resource;
import :types.shader;
import :vulkan.api;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace vrento::vulkan
{

struct PipelineResourceRequest {
    resource::PipelineLayoutHandle         pipeline_layout;
    Vec<VkVertexInputBindingDescription>   vertex_bindings;
    Vec<VkVertexInputAttributeDescription> vertex_attrs;
    Vec<Uni_ShaderSpv>                     shader_stages;
    VkPipelineColorBlendAttachmentState    color_blend {};
    VkPipelineColorBlendStateCreateFlags   color_blend_flags { 0 };
    rstd::array<float, 4>                  blend_constants { 0.0f, 0.0f, 0.0f, 0.0f };
    VkPipelineDepthStencilStateCreateInfo  depth {};
    VkPipelineRasterizationStateCreateInfo raster {};
    Option<bool>                           depth_clip;
    VkPipelineMultisampleStateCreateInfo   multisample {};
    VkPipelineCreateFlags                  create_flags { 0 };
    VkPrimitiveTopology                    topology { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP };
    rstd::uint32_t                         subpass { 0 };
    bool                                   primitive_restart_enable { false };
    rstd::uint32_t                         viewport_count { 1 };
    rstd::uint32_t                         scissor_count { 1 };
    bool                                   logic_op_enable { false };
    VkLogicOp                              logic_op { VK_LOGIC_OP_COPY };
    Vec<VkDynamicState>                    dynamic_states = Vec<VkDynamicState>::from(
        rstd::array<VkDynamicState, 2> { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR }
            .as_slice());
    VkFormat            color_format { VK_FORMAT_R8G8B8A8_UNORM };
    VkImageLayout       color_initial_layout { VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageLayout       color_final_layout { VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkAttachmentLoadOp  color_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentLoadOp  depth_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp depth_store_op { VK_ATTACHMENT_STORE_OP_STORE };
    VkImageLayout       depth_initial_layout { VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageLayout       depth_final_layout { VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    bool                has_color_attachment { true };
    bool                has_depth_attachment { false };
    auto                clone() const -> PipelineResourceRequest;
};

using CacheKeyBytes   = Vec<u8, rstd::alloc::SharedAllocator>;
using CacheKeyShaders = Vec<ShaderCode, rstd::alloc::SharedAllocator>;

struct PipelineCacheKey {
    rstd::size_t    value { 0 };
    CacheKeyBytes   bytes;
    CacheKeyShaders shader_codes;

    PipelineCacheKey clone() const {
        return { .value = value, .bytes = bytes.clone(), .shader_codes = shader_codes.clone() };
    }
    void clone_from(const PipelineCacheKey& other) {
        value = other.value;
        bytes.clone_from(other.bytes);
        shader_codes.clone_from(other.shader_codes);
    }
};

struct PipelineVariantKey {
    u64                   state {};
    u64                   generation {};
    VkFormat              color { VK_FORMAT_UNDEFINED };
    VkFormat              depth { VK_FORMAT_UNDEFINED };
    VkSampleCountFlagBits samples {};
    rstd::uint32_t        attachments {};

    bool operator==(const PipelineVariantKey&) const = default;
};

struct RenderPassCacheKey {
    rstd::size_t  value { 0 };
    CacheKeyBytes bytes;

    RenderPassCacheKey clone() const { return { .value = value, .bytes = bytes.clone() }; }
    void               clone_from(const RenderPassCacheKey& other) {
        value = other.value;
        bytes.clone_from(other.bytes);
    }
};

struct FramebufferCacheKey {
    rstd::size_t  value { 0 };
    CacheKeyBytes bytes;

    FramebufferCacheKey clone() const { return { .value = value, .bytes = bytes.clone() }; }
    void                clone_from(const FramebufferCacheKey& other) {
        value = other.value;
        bytes.clone_from(other.bytes);
    }
};

struct FramebufferAttachmentIdentity {
    rstd::size_t  value { 0 };
    CacheKeyBytes bytes;

    FramebufferAttachmentIdentity clone() const {
        return { .value = value, .bytes = bytes.clone() };
    }
    void clone_from(const FramebufferAttachmentIdentity& other) {
        value = other.value;
        bytes.clone_from(other.bytes);
    }
};

struct FramebufferAttachmentDesc {
    VkImageView                   view { VK_NULL_HANDLE };
    FramebufferAttachmentIdentity identity;

    FramebufferAttachmentDesc clone() const;
    void                      clone_from(const FramebufferAttachmentDesc& other);
};

struct FramebufferResourceRequest {
    VkRenderPass                   render_pass { VK_NULL_HANDLE };
    RenderPassCacheKey             render_pass_key;
    Vec<FramebufferAttachmentDesc> attachments;
    VkExtent2D                     extent { 0, 0 };
    rstd::uint32_t                 layers { 1 };
};

struct RenderPassResourceDesc {
    VkFormat              color_format { VK_FORMAT_R8G8B8A8_UNORM };
    VkFormat              depth_format { VK_FORMAT_D32_SFLOAT };
    VkSampleCountFlagBits samples { VK_SAMPLE_COUNT_1_BIT };
    VkImageLayout         color_initial_layout { VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageLayout         color_final_layout { VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkAttachmentLoadOp    color_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp   color_store_op { VK_ATTACHMENT_STORE_OP_STORE };
    VkAttachmentLoadOp    color_stencil_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp   color_stencil_store_op { VK_ATTACHMENT_STORE_OP_DONT_CARE };
    VkImageLayout         color_attachment_layout { VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkImageLayout         resolve_initial_layout { VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageLayout         resolve_final_layout { VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkAttachmentLoadOp    resolve_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp   resolve_store_op { VK_ATTACHMENT_STORE_OP_STORE };
    VkAttachmentLoadOp    resolve_stencil_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp   resolve_stencil_store_op { VK_ATTACHMENT_STORE_OP_DONT_CARE };
    VkImageLayout         resolve_attachment_layout { VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkImageLayout         depth_initial_layout { VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageLayout         depth_final_layout { VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkAttachmentLoadOp    depth_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp   depth_store_op { VK_ATTACHMENT_STORE_OP_STORE };
    VkAttachmentLoadOp    depth_stencil_load_op { VK_ATTACHMENT_LOAD_OP_DONT_CARE };
    VkAttachmentStoreOp   depth_stencil_store_op { VK_ATTACHMENT_STORE_OP_DONT_CARE };
    VkImageLayout depth_attachment_layout { VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    bool          has_color_attachment { true };
    bool          has_resolve_attachment { false };
    bool          has_depth_attachment { false };
    bool          operator==(const RenderPassResourceDesc&) const = default;
};

struct PipelineResourceDesc {
    resource::PipelineLayoutHandle         pipeline_layout;
    Vec<VkVertexInputBindingDescription>   vertex_bindings;
    Vec<VkVertexInputAttributeDescription> vertex_attrs;
    Vec<ShaderSpv>                         shader_stages;
    VkPipelineColorBlendAttachmentState    color_blend {};
    VkPipelineColorBlendStateCreateFlags   color_blend_flags { 0 };
    rstd::array<float, 4>                  blend_constants { 0.0f, 0.0f, 0.0f, 0.0f };
    VkPipelineDepthStencilStateCreateInfo  depth {};
    VkPipelineRasterizationStateCreateInfo raster {};
    Option<bool>                           depth_clip;
    VkPipelineMultisampleStateCreateInfo   multisample {};
    VkPipelineCreateFlags                  create_flags { 0 };
    VkPrimitiveTopology                    topology { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP };
    rstd::uint32_t                         subpass { 0 };
    bool                                   primitive_restart_enable { false };
    rstd::uint32_t                         viewport_count { 1 };
    rstd::uint32_t                         scissor_count { 1 };
    bool                                   logic_op_enable { false };
    VkLogicOp                              logic_op { VK_LOGIC_OP_COPY };
    Vec<VkDynamicState>                    dynamic_states = Vec<VkDynamicState>::from(
        rstd::array<VkDynamicState, 2> { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR }
            .as_slice());
    RenderPassResourceDesc render_pass;
    auto                   clone() const -> PipelineResourceDesc;
};

struct FramebufferResourceDesc {
    VkRenderPass                   render_pass { VK_NULL_HANDLE };
    RenderPassCacheKey             render_pass_key;
    Vec<FramebufferAttachmentDesc> attachments;
    VkExtent2D                     extent { 0, 0 };
    rstd::uint32_t                 layers { 1 };
};

struct PipelineCacheProbe {
    PipelineCacheKey key;
    bool             hit { false };
    u64              observed_count { 0 };
};

bool SamePipelineCacheKey(const PipelineCacheKey& lhs, const PipelineCacheKey& rhs);

bool SameRenderPassCacheKey(const RenderPassCacheKey& lhs, const RenderPassCacheKey& rhs);

bool SameFramebufferCacheKey(const FramebufferCacheKey& lhs, const FramebufferCacheKey& rhs);

struct CanonicalCacheKeyData {
    rstd::size_t  value { 0 };
    CacheKeyBytes bytes;
};

class PipelineKeyWriter {
public:
    explicit PipelineKeyWriter(rstd::alloc::SharedAllocator allocator = {})
        : m_bytes(rstd::move(allocator)) {}

    void writeArraySize(rstd::size_t value);

    void writeBool(bool value);

    void writeU32(rstd::uint32_t value);

    void writeU64(rstd::uint64_t value);

    void writeF32(float value);

    void writeString(ref<str> value);

    void writeBytes(slice<u8> value);

    CanonicalCacheKeyData finish() &&;
    auto allocator() const -> const rstd::alloc::SharedAllocator& { return m_bytes.allocator(); }

private:
    enum class ValueType : rstd::uint8_t
    {
        U32       = 1,
        U64       = 2,
        Bool      = 3,
        F32       = 4,
        String    = 5,
        ArraySize = 6,
        Bytes     = 7,
    };

    static rstd::size_t HashCanonicalBytes(slice<u8> bytes);

    void writeType(ValueType type);

    void writeRawU8(rstd::uint8_t value);

    void writeRawU32(rstd::uint32_t value);

    void writeRawU64(rstd::uint64_t value);

    CacheKeyBytes m_bytes;
};

struct PipelineCacheKeyEqual {
    bool operator()(const PipelineCacheKey& lhs, const PipelineCacheKey& rhs) const {
        return SamePipelineCacheKey(lhs, rhs);
    }
};

struct RenderPassCacheKeyEqual {
    bool operator()(const RenderPassCacheKey& lhs, const RenderPassCacheKey& rhs) const {
        return SameRenderPassCacheKey(lhs, rhs);
    }
};

struct FramebufferCacheKeyEqual {
    bool operator()(const FramebufferCacheKey& lhs, const FramebufferCacheKey& rhs) const {
        return SameFramebufferCacheKey(lhs, rhs);
    }
};

template<typename T>
inline void WritePipelineScalar(PipelineKeyWriter& writer, T value) {
    writer.writeU64(static_cast<rstd::uint64_t>(value));
}

void WriteCacheKey(PipelineKeyWriter& writer, const RenderPassCacheKey& key);

auto WritePipelineShaderStages(PipelineKeyWriter& writer, slice<ShaderSpv> stages)
    -> CacheKeyShaders;

void WritePipelineVertexInput(PipelineKeyWriter&                       writer,
                              slice<VkVertexInputBindingDescription>   bindings,
                              slice<VkVertexInputAttributeDescription> attrs);

void WritePipelineColorBlend(PipelineKeyWriter&                         writer,
                             const VkPipelineColorBlendAttachmentState& state);

void WritePipelineColorBlendState(PipelineKeyWriter& writer, const PipelineResourceDesc& desc);

void WritePipelineInputAssembly(PipelineKeyWriter& writer, const PipelineResourceDesc& desc);

void WritePipelineViewportState(PipelineKeyWriter& writer, const PipelineResourceDesc& desc);

void WritePipelineDynamicStates(PipelineKeyWriter& writer, slice<VkDynamicState> states);

template<typename T>
inline void WritePipelineStencil(PipelineKeyWriter& writer, const T& state) {
    WritePipelineScalar(writer, state.failOp);
    WritePipelineScalar(writer, state.passOp);
    WritePipelineScalar(writer, state.depthFailOp);
    WritePipelineScalar(writer, state.compareOp);
    writer.writeU32(state.compareMask);
    writer.writeU32(state.writeMask);
    writer.writeU32(state.reference);
}

void WritePipelineDepthStencil(PipelineKeyWriter&                           writer,
                               const VkPipelineDepthStencilStateCreateInfo& state);

void WritePipelineRaster(PipelineKeyWriter&                            writer,
                         const VkPipelineRasterizationStateCreateInfo& state);

inline rstd::uint32_t SampleMaskWordCount(VkSampleCountFlagBits samples) {
    auto count = static_cast<rstd::uint32_t>(samples);
    return (count + 31u) / 32u;
}

void WritePipelineMultisample(PipelineKeyWriter&                          writer,
                              const VkPipelineMultisampleStateCreateInfo& state);

RenderPassResourceDesc MakeRenderPassResourceDesc(const PipelineResourceRequest& request);

PipelineResourceDesc MakePipelineResourceDesc(const PipelineResourceRequest& request);

class PipelineStateRecipe {
public:
    explicit PipelineStateRecipe(PipelineResourceRequest request): request_(rstd::move(request)) {}
    auto state() const -> const PipelineResourceRequest& { return request_; }

private:
    const PipelineResourceRequest request_;
};

FramebufferResourceDesc MakeFramebufferResourceDesc(const FramebufferResourceRequest& request);

inline void WriteRenderPassDesc(auto& writer, const RenderPassResourceDesc& desc) {
    auto scalar = [&](auto value) {
        writer.writeU64(static_cast<rstd::uint64_t>(value));
    };
    const bool has_resolve = desc.has_resolve_attachment;
    writer.writeBool(desc.has_color_attachment);
    scalar(desc.depth_format);
    scalar(desc.samples);
    if (desc.has_color_attachment) {
        scalar(desc.color_format);
        scalar(desc.color_initial_layout);
        scalar(desc.color_final_layout);
        scalar(desc.color_load_op);
        scalar(desc.color_store_op);
        scalar(desc.color_stencil_load_op);
        scalar(desc.color_stencil_store_op);
        scalar(desc.color_attachment_layout);
        writer.writeBool(has_resolve);
        if (has_resolve) {
            scalar(desc.resolve_initial_layout);
            scalar(desc.resolve_final_layout);
            scalar(desc.resolve_load_op);
            scalar(desc.resolve_store_op);
            scalar(desc.resolve_stencil_load_op);
            scalar(desc.resolve_stencil_store_op);
            scalar(desc.resolve_attachment_layout);
        }
    }
    writer.writeBool(desc.has_depth_attachment);
    if (desc.has_depth_attachment) {
        scalar(desc.depth_initial_layout);
        scalar(desc.depth_final_layout);
        scalar(desc.depth_load_op);
        scalar(desc.depth_store_op);
        scalar(desc.depth_stencil_load_op);
        scalar(desc.depth_stencil_store_op);
        scalar(desc.depth_attachment_layout);
    }
}

class RenderPassRuntimeKey {
    rstd::uint32_t fields_[27] {};
    unsigned       count_ {};
    rstd::uint64_t hash_ { 14695981039346656037ULL };

    void writeU64(rstd::uint64_t value) {
        fields_[count_++] = static_cast<rstd::uint32_t>(value);
        hash_             = (hash_ ^ value) * 1099511628211ULL;
    }
    void        writeBool(bool value) { writeU64(value); }
    friend void WriteRenderPassDesc<>(RenderPassRuntimeKey&, const RenderPassResourceDesc&);

public:
    explicit RenderPassRuntimeKey(const RenderPassResourceDesc& desc);
    auto hash() const -> rstd::uint64_t { return hash_; }
    bool operator==(const RenderPassRuntimeKey& other) const;
};

PipelineCacheKey ToPipelineCacheKey(CanonicalCacheKeyData data);

RenderPassCacheKey ToRenderPassCacheKey(CanonicalCacheKeyData data);

FramebufferCacheKey ToFramebufferCacheKey(CanonicalCacheKeyData data);

FramebufferAttachmentIdentity ToFramebufferAttachmentIdentity(CanonicalCacheKeyData data);

PipelineCacheKey MakePipelineStateKey(const PipelineResourceDesc&         desc,
                                      const rstd::alloc::SharedAllocator& allocator = {});

PipelineCacheKey MakePipelineVariantKey(const PipelineCacheKey&       state,
                                        const RenderPassResourceDesc& render_pass);

struct PipelinePassSignature {
    VkFormat              color, depth;
    VkSampleCountFlagBits samples;
    rstd::uint32_t        attachments;
    bool                  operator==(const PipelinePassSignature&) const = default;
};

auto MakePipelinePassSignature(const RenderPassResourceDesc& pass) -> PipelinePassSignature;

struct ScopeFramebufferKey {
    PipelinePassSignature pass;
    rstd::uint32_t        width, height;
    rstd::uintptr_t       views[3] {};
    VkImageView           native_views[3] {};
    bool                  operator==(const ScopeFramebufferKey&) const = default;
};

auto MakePipelineVariantKey(u64 state, u64 generation, const RenderPassResourceDesc& pass)
    -> PipelineVariantKey;

PipelineCacheKey MakePipelineCacheKey(const PipelineResourceDesc& desc);

PipelineCacheKey MakePipelineCacheKey(const PipelineResourceRequest& request);

RenderPassCacheKey MakeRenderPassCacheKey(const RenderPassResourceDesc&       desc,
                                          const rstd::alloc::SharedAllocator& allocator = {});

RenderPassCacheKey MakeRenderPassCacheKey(const PipelineResourceRequest& request);

FramebufferCacheKey MakeFramebufferCacheKey(const FramebufferResourceDesc& desc);

FramebufferCacheKey MakeFramebufferCacheKey(const FramebufferResourceRequest& request);

} // namespace vrento::vulkan

export namespace rstd
{

template<>
struct Impl<hash::Hash, vrento::vulkan::RenderPassRuntimeKey>
    : ImplBase<vrento::vulkan::RenderPassRuntimeKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().hash(), state);
    }
};

template<>
struct Impl<hash::Hash, vrento::vulkan::ScopeFramebufferKey>
    : ImplBase<vrento::vulkan::ScopeFramebufferKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& key = this->self();
        hash::hash_into((rstd::uint64_t(key.pass.color) << 32) | rstd::uint32_t(key.pass.depth),
                        state);
        hash::hash_into((rstd::uint32_t(key.pass.samples) << 3) | key.pass.attachments, state);
        hash::hash_into((rstd::uint64_t(key.width) << 32) | key.height, state);
        for (auto view : key.views) hash::hash_into(view, state);
    }
};

template<>
struct Impl<hash::Hash, vrento::vulkan::PipelineVariantKey>
    : ImplBase<vrento::vulkan::PipelineVariantKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& key = this->self();
        hash::hash_into(key.state, state);
        hash::hash_into(key.generation, state);
        hash::hash_into((rstd::uint64_t(key.color) << 32) | rstd::uint32_t(key.depth), state);
        hash::hash_into((rstd::uint32_t(key.samples) << 3) | key.attachments, state);
    }
};

template<>
struct Impl<hash::Hash, vrento::vulkan::PipelineCacheKey>
    : ImplBase<vrento::vulkan::PipelineCacheKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().value, state);
    }
};

template<>
struct Impl<hash::Hash, vrento::vulkan::RenderPassCacheKey>
    : ImplBase<vrento::vulkan::RenderPassCacheKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().value, state);
    }
};

template<>
struct Impl<hash::Hash, vrento::vulkan::FramebufferCacheKey>
    : ImplBase<vrento::vulkan::FramebufferCacheKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().value, state);
    }
};

} // namespace rstd
