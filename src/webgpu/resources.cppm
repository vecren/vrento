module;
#include <rstd/macro.hpp>
export module vrento:webgpu.resources;
export import :webgpu.device;
import rstd;
import wasmto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace wasmto::web;
using wasmto::JsError;

export namespace vrento::webgpu
{
// Raw WebGPU views do not expose their creating device.
class ResourceDevice {
    Option<GPUDevice> device_;

public:
    ResourceDevice() = default;
    explicit ResourceDevice(const GPUDevice& device): device_(Some(GPUDevice(device))) {}
    ResourceDevice(const ResourceDevice& other): device_(other.device_.clone()) {}
    ResourceDevice(ResourceDevice&&)                    = default;
    auto operator=(ResourceDevice&&) -> ResourceDevice& = default;
    auto operator=(const ResourceDevice& other) -> ResourceDevice& {
        device_ = other.device_.clone();
        return *this;
    }
    auto matches(const DeviceSession& session) const -> bool {
        return ! device_ || session.same(*device_);
    }
};

struct BufferView {
    GPUBuffer      buffer;
    u64            size;
    u64            offset {};
    ResourceDevice device;
};

struct BufferSpec {
    u64         size;
    u32         usage;
    friend bool operator==(const BufferSpec&, const BufferSpec&) = default;

    auto valid() const -> bool {
        if (size == u64 {} || usage == u32 {}) return false;
        if ((usage & GPUBufferUsage::MAP_READ) != u32 {})
            return (usage & ~(GPUBufferUsage::MAP_READ | GPUBufferUsage::COPY_DST)) == u32 {};
        if ((usage & GPUBufferUsage::MAP_WRITE) != u32 {})
            return (usage & ~(GPUBufferUsage::MAP_WRITE | GPUBufferUsage::COPY_SRC)) == u32 {};
        return true;
    }
};

template<class T>
concept UploadElement =
    rstd::mtp::same_as<T, byte> || rstd::mtp::same_as<T, f32> || rstd::mtp::same_as<T, u32>;

class Buffer {
    GPUDevice  device_;
    BufferSpec spec_;
    GPUBuffer  buffer_;

    Buffer(const DeviceSession& session, BufferSpec spec, GPUBuffer buffer)
        : device_(session.device()), spec_(spec), buffer_(rstd::move(buffer)) {}

public:
    using Spec = BufferSpec;

    static auto create(const DeviceSession& session, BufferSpec spec) -> Result<Buffer, JsError> {
        if (! spec.valid() || spec.size > session.max_buffer_size())
            return Err(error("Invalid WebGPU buffer size or usage"_str));
        GPUBufferDescriptor desc;
        desc.size(spec.size).usage(spec.usage);
        auto buffer = rstd_try(session.device().create_buffer(desc));
        return Ok(Buffer(session, spec, rstd::move(buffer)));
    }

    auto spec() const -> BufferSpec { return spec_; }
    auto handle() const -> const GPUBuffer& { return buffer_; }
    auto view() const -> BufferView { return { buffer_, spec_.size, {}, ResourceDevice(device_) }; }
    auto belongs_to(const DeviceSession& session) const -> bool { return session.same(device_); }

    template<UploadElement T>
    auto upload(const DeviceSession& session, slice<T> data, u64 offset = {}) const
        -> Result<empty, JsError> {
        const auto size = data.len().template as_cast<u64>() * u64(sizeof(T));
        if (! belongs_to(session) || (spec_.usage & GPUBufferUsage::COPY_DST) == u32 {} ||
            data.is_empty() || size % 4_u64 != u64 {} || offset % 4_u64 != u64 {} ||
            offset > spec_.size || size > spec_.size - offset)
            return Err(error("Invalid WebGPU buffer upload"_str));
        if constexpr (rstd::mtp::same_as<T, f32>)
            return session.queue().write_buffer_f32(buffer_, offset, data);
        else if constexpr (rstd::mtp::same_as<T, u32>)
            return session.queue().write_buffer_u32(buffer_, offset, data);
        else
            return session.queue().write_buffer_bytes(buffer_, offset, data);
    }

    auto map_read() const -> Result<wasmto::Promise<empty>, JsError> {
        if ((spec_.usage & GPUBufferUsage::MAP_READ) == u32 {} || spec_.size % 4_u64 != u64 {})
            return Err(error("WebGPU buffer is not readable"_str));
        return buffer_.map_async(GPUMapMode::READ, u64 {}, None());
    }

    // Call after map_read resolves. No mapped JavaScript range escapes the copy.
    auto read_mapped(mut_ref<byte[]> destination, u64 offset = {}) const -> Result<empty, JsError> {
        auto range = buffer_.get_mapped_range(u64 {}, None());
        if (range.is_err()) {
            (void)buffer_.unmap();
            return Err(rstd::move(range).unwrap_err());
        }
        auto copied = range->copy_to(rstd::move(destination), offset);
        auto closed = buffer_.unmap();
        rstd_try(rstd::move(copied));
        return closed;
    }
    auto destroy() const -> Result<empty, JsError> { return buffer_.destroy(); }
};

class StreamBuffer {
    Option<Buffer> buffer_;
    u32            usage_;
    u64            uploaded_ {};

public:
    explicit StreamBuffer(u32 usage = GPUBufferUsage::VERTEX): usage_(usage) {}
    StreamBuffer(const StreamBuffer&)               = delete;
    StreamBuffer(StreamBuffer&&)                    = default;
    auto operator=(StreamBuffer&&) -> StreamBuffer& = default;

    // The first unchanged elements must match the previous successful upload.
    template<UploadElement T>
    auto upload(const DeviceSession& session, slice<T> data, usize unchanged = {})
        -> Result<BufferView, JsError> {
        const auto size = data.len().template as_cast<u64>() * u64(sizeof(T));
        if (data.is_empty() || size % 4_u64 != u64 {} || size > session.max_buffer_size() ||
            unchanged > data.len())
            return Err(error("Invalid WebGPU buffer upload size"_str));
        const auto capacity = buffer_ ? buffer_->spec().size : u64 {};
        if (size > capacity || ! buffer_->belongs_to(session)) {
            const auto next = size.max((capacity * 2_u64).min(session.max_buffer_size()));
            auto       buffer =
                rstd_try(Buffer::create(session, { next, usage_ | GPUBufferUsage::COPY_DST }));
            if (buffer_) rstd_try(buffer_->destroy());
            buffer_   = Some(rstd::move(buffer));
            uploaded_ = {};
        }
        const auto offset    = unchanged.as_cast<u64>() * u64(sizeof(T));
        const auto available = rstd::exchange(uploaded_, u64 {});
        if (offset > available || offset % 4_u64 != u64 {})
            rstd_try(buffer_->upload(session, data));
        else if (offset < size)
            rstd_try(
                buffer_->upload(session, data.subslice(unchanged, data.len() - unchanged), offset));
        uploaded_ = size;
        auto view = buffer_->view();
        view.size = size;
        return Ok(rstd::move(view));
    }
    auto close() -> Result<empty, JsError> {
        if (buffer_) return buffer_.take().unwrap().destroy();
        return Ok(empty {});
    }
};

constexpr auto has_depth(GPUTextureFormat format) -> bool {
    return format == GPUTextureFormat::Depth16unorm || format == GPUTextureFormat::Depth24plus ||
           format == GPUTextureFormat::Depth24plus_stencil8 ||
           format == GPUTextureFormat::Depth32float ||
           format == GPUTextureFormat::Depth32float_stencil8;
}

constexpr auto has_stencil(GPUTextureFormat format) -> bool {
    return format == GPUTextureFormat::Stencil8 ||
           format == GPUTextureFormat::Depth24plus_stencil8 ||
           format == GPUTextureFormat::Depth32float_stencil8;
}

struct TexelBlock {
    u32 bytes, width { 1 }, height { 1 };
};

constexpr auto linear_format(GPUTextureFormat format) -> GPUTextureFormat {
    using enum GPUTextureFormat;
    switch (format) {
    case Rgba8unorm_srgb: return Rgba8unorm;
    case Bgra8unorm_srgb: return Bgra8unorm;
    case Bc1_rgba_unorm_srgb: return Bc1_rgba_unorm;
    case Bc2_rgba_unorm_srgb: return Bc2_rgba_unorm;
    case Bc3_rgba_unorm_srgb: return Bc3_rgba_unorm;
    case Bc7_rgba_unorm_srgb: return Bc7_rgba_unorm;
    case Etc2_rgb8unorm_srgb: return Etc2_rgb8unorm;
    case Etc2_rgb8a1unorm_srgb: return Etc2_rgb8a1unorm;
    case Etc2_rgba8unorm_srgb: return Etc2_rgba8unorm;
    case Astc_4x4_unorm_srgb: return Astc_4x4_unorm;
    case Astc_5x4_unorm_srgb: return Astc_5x4_unorm;
    case Astc_5x5_unorm_srgb: return Astc_5x5_unorm;
    case Astc_6x5_unorm_srgb: return Astc_6x5_unorm;
    case Astc_6x6_unorm_srgb: return Astc_6x6_unorm;
    case Astc_8x5_unorm_srgb: return Astc_8x5_unorm;
    case Astc_8x6_unorm_srgb: return Astc_8x6_unorm;
    case Astc_8x8_unorm_srgb: return Astc_8x8_unorm;
    case Astc_10x5_unorm_srgb: return Astc_10x5_unorm;
    case Astc_10x6_unorm_srgb: return Astc_10x6_unorm;
    case Astc_10x8_unorm_srgb: return Astc_10x8_unorm;
    case Astc_10x10_unorm_srgb: return Astc_10x10_unorm;
    case Astc_12x10_unorm_srgb: return Astc_12x10_unorm;
    case Astc_12x12_unorm_srgb: return Astc_12x12_unorm;
    default: return format;
    }
}

constexpr auto texel_block(GPUTextureFormat format) -> TexelBlock {
    using enum GPUTextureFormat;
    switch (linear_format(format)) {
    case R8unorm:
    case R8snorm:
    case R8uint:
    case R8sint:
    case Stencil8: return { 1_u32 };
    case R16unorm:
    case R16snorm:
    case R16uint:
    case R16sint:
    case R16float:
    case Rg8unorm:
    case Rg8snorm:
    case Rg8uint:
    case Rg8sint:
    case Depth16unorm: return { 2_u32 };
    case R32uint:
    case R32sint:
    case R32float:
    case Rg16unorm:
    case Rg16snorm:
    case Rg16uint:
    case Rg16sint:
    case Rg16float:
    case Rgba8unorm:
    case Rgba8snorm:
    case Rgba8uint:
    case Rgba8sint:
    case Bgra8unorm:
    case Rgb9e5ufloat:
    case Rgb10a2uint:
    case Rgb10a2unorm:
    case Rg11b10ufloat:
    case Depth32float: return { 4_u32 };
    case Rg32uint:
    case Rg32sint:
    case Rg32float:
    case Rgba16unorm:
    case Rgba16snorm:
    case Rgba16uint:
    case Rgba16sint:
    case Rgba16float: return { 8_u32 };
    case Rgba32uint:
    case Rgba32sint:
    case Rgba32float: return { 16_u32 };
    case Bc1_rgba_unorm:
    case Bc4_r_unorm:
    case Bc4_r_snorm:
    case Etc2_rgb8unorm:
    case Etc2_rgb8a1unorm:
    case Eac_r11unorm:
    case Eac_r11snorm: return { 8_u32, 4_u32, 4_u32 };
    case Bc2_rgba_unorm:
    case Bc3_rgba_unorm:
    case Bc5_rg_unorm:
    case Bc5_rg_snorm:
    case Bc6h_rgb_ufloat:
    case Bc6h_rgb_float:
    case Bc7_rgba_unorm:
    case Etc2_rgba8unorm:
    case Eac_rg11unorm:
    case Eac_rg11snorm: return { 16_u32, 4_u32, 4_u32 };
    case Astc_4x4_unorm: return { 16_u32, 4_u32, 4_u32 };
    case Astc_5x4_unorm: return { 16_u32, 5_u32, 4_u32 };
    case Astc_5x5_unorm: return { 16_u32, 5_u32, 5_u32 };
    case Astc_6x5_unorm: return { 16_u32, 6_u32, 5_u32 };
    case Astc_6x6_unorm: return { 16_u32, 6_u32, 6_u32 };
    case Astc_8x5_unorm: return { 16_u32, 8_u32, 5_u32 };
    case Astc_8x6_unorm: return { 16_u32, 8_u32, 6_u32 };
    case Astc_8x8_unorm: return { 16_u32, 8_u32, 8_u32 };
    case Astc_10x5_unorm: return { 16_u32, 10_u32, 5_u32 };
    case Astc_10x6_unorm: return { 16_u32, 10_u32, 6_u32 };
    case Astc_10x8_unorm: return { 16_u32, 10_u32, 8_u32 };
    case Astc_10x10_unorm: return { 16_u32, 10_u32, 10_u32 };
    case Astc_12x10_unorm: return { 16_u32, 12_u32, 10_u32 };
    case Astc_12x12_unorm: return { 16_u32, 12_u32, 12_u32 };
    default: return {};
    }
}

struct TexturePlane {
    u32         mip {}, layer {};
    friend bool operator==(const TexturePlane&, const TexturePlane&) = default;

    auto copy_location(GPUTexture texture) const -> GPUTexelCopyTextureInfo {
        GPUOrigin3DDict origin;
        origin.z(layer);
        GPUTexelCopyTextureInfo location;
        location.texture(rstd::move(texture))
            .mip_level(mip)
            .origin(GPUTexelCopyTextureInfo::Origin(rstd::move(origin)));
        return location;
    }
};

inline auto plane_view(const GPUTexture& texture, TexturePlane plane)
    -> Result<GPUTextureView, JsError> {
    GPUTextureViewDescriptor desc;
    desc.dimension(GPUTextureViewDimension::Value_2d)
        .base_mip_level(plane.mip)
        .mip_level_count(1_u32)
        .base_array_layer(plane.layer)
        .array_layer_count(1_u32);
    return texture.create_view(desc);
}

struct TextureSpec {
    u32              width, height;
    GPUTextureFormat format;
    u32              samples { 1 };
    u32         usage { GPUTextureUsage::RENDER_ATTACHMENT | GPUTextureUsage::TEXTURE_BINDING };
    u32         mip_levels { 1 }, layers { 1 };
    friend bool operator==(const TextureSpec&, const TextureSpec&) = default;

    static auto inspect(const GPUTexture& texture) -> Result<TextureSpec, JsError> {
        return Ok(TextureSpec { rstd_try(texture.width()),
                                rstd_try(texture.height()),
                                rstd_try(texture.format()),
                                rstd_try(texture.sample_count()),
                                rstd_try(texture.usage()),
                                rstd_try(texture.mip_level_count()),
                                rstd_try(texture.depth_or_array_layers()) });
    }

    auto valid() const -> bool {
        if (width == u32 {} || height == u32 {} || usage == u32 {} || layers == u32 {} ||
            mip_levels == u32 {} || mip_levels > u32::BITS - width.max(height).leading_zeros())
            return false;
        const auto block = texel_block(format);
        if (width % block.width != u32 {} || height % block.height != u32 {}) return false;
        return samples == 1_u32 || (samples == 4_u32 && mip_levels == 1_u32 && layers == 1_u32 &&
                                    (usage & GPUTextureUsage::RENDER_ATTACHMENT) != u32 {} &&
                                    (usage & GPUTextureUsage::STORAGE_BINDING) == u32 {});
    }

    auto plane(TexturePlane selection) const -> Result<TextureSpec, JsError> {
        if (! valid() || selection.mip >= mip_levels || selection.layer >= layers)
            return Err(error("Invalid WebGPU mip level or array layer"_str));
        return Ok(TextureSpec { (width >> selection.mip.as_cast<u64>()).max(1_u32),
                                (height >> selection.mip.as_cast<u64>()).max(1_u32),
                                format,
                                samples,
                                usage });
    }

    // Compressed copies include complete blocks even for the smallest mip levels.
    auto transfer_plane(TexturePlane selection) const -> Result<TextureSpec, JsError> {
        auto       spec  = rstd_try(plane(selection));
        const auto block = texel_block(format);
        spec.width += (block.width - spec.width % block.width) % block.width;
        spec.height += (block.height - spec.height % block.height) % block.height;
        return Ok(rstd::move(spec));
    }

    auto copy_extent(u32 w, u32 h) const -> bool {
        const auto block = texel_block(format);
        if (w == u32 {} || h == u32 {} || w > width || h > height || w % block.width != u32 {} ||
            h % block.height != u32 {})
            return false;
        if (samples != 1_u32 || has_depth(format) || has_stencil(format))
            return w == width && h == height;
        return true;
    }

    auto linear_copy(u32 w, u32 h, u32 row_bytes, u64 offset, u64 available, bool upload,
                     bool aligned, bool preserve = true) const -> bool {
        const auto block = texel_block(format);
        if (samples != 1_u32 || block.bytes == u32 {} || ! copy_extent(w, h) ||
            (upload && format == GPUTextureFormat::Depth32float))
            return false;
        const auto alignment = has_depth(format) || has_stencil(format) ? 4_u32 : block.bytes;
        if (aligned &&
            (offset % alignment.as_cast<u64>() != u64 {} || row_bytes % 256_u32 != u32 {}))
            return false;
        const auto stride = row_bytes.as_cast<u64>();
        const auto rows   = (h / block.height).as_cast<u64>();
        const auto tight  = (w / block.width).as_cast<u64>() * block.bytes.as_cast<u64>();
        if ((rows > 1_u64 || stride != u64 {}) && stride < tight) return false;
        if (tight > available || (rows > 1_u64 && stride > (available - tight) / (rows - 1_u64)))
            return false;
        return preserve || (tight * rows == available && (rows == 1_u64 || stride == tight));
    }

    auto extent() const -> GPUTextureDescriptor::Size {
        GPUExtent3DDict size;
        size.width(width).height(height).depth_or_array_layers(layers);
        return GPUTextureDescriptor::Size(rstd::move(size));
    }
};

class Texture {
    GPUDevice      device_;
    TextureSpec    spec_;
    GPUTexture     texture_;
    GPUTextureView view_;

    Texture(const DeviceSession& session, TextureSpec spec, GPUTexture texture, GPUTextureView view)
        : device_(session.device()),
          spec_(spec),
          texture_(rstd::move(texture)),
          view_(rstd::move(view)) {}

public:
    using Spec = TextureSpec;

    static auto create(const DeviceSession& session, TextureSpec spec) -> Result<Texture, JsError> {
        if (! spec.valid() || spec.width.max(spec.height) > session.max_extent() ||
            spec.layers > session.max_texture_array_layers())
            return Err(error("Invalid WebGPU texture extent, samples or usage"_str));
        GPUTextureDescriptor desc;
        desc.size(spec.extent())
            .format(spec.format)
            .usage(spec.usage)
            .sample_count(spec.samples)
            .mip_level_count(spec.mip_levels);
        auto texture = rstd_try(session.device().create_texture(desc));
        auto view    = texture.create_view();
        if (view.is_err()) {
            (void)texture.destroy();
            return Err(rstd::move(view).unwrap_err());
        }
        return Ok(Texture(session, spec, rstd::move(texture), rstd::move(view).unwrap()));
    }
    static auto create(const DeviceSession& session, TextureSpec spec, u32 usage)
        -> Result<Texture, JsError> {
        spec.usage = usage;
        return create(session, spec);
    }
    auto spec() const -> TextureSpec { return spec_; }
    auto owner() const -> ResourceDevice { return ResourceDevice(device_); }
    auto handle() const -> const GPUTexture& { return texture_; }
    auto view() const -> const GPUTextureView& { return view_; }
    auto belongs_to(const DeviceSession& session) const -> bool { return session.same(device_); }

    auto upload(const DeviceSession& session, slice<byte> data, u32 bytes_per_row,
                TexturePlane plane = {}) const -> Result<empty, JsError> {
        const auto spec = rstd_try(spec_.transfer_plane(plane));
        if (! belongs_to(session) || spec_.samples != 1_u32 ||
            (spec_.usage & GPUTextureUsage::COPY_DST) == u32 {} || data.is_empty() ||
            bytes_per_row == u32 {} ||
            ! spec.linear_copy(
                spec.width, spec.height, bytes_per_row, {}, data.len().as_cast<u64>(), true, false))
            return Err(error("Invalid WebGPU texture upload"_str));
        const auto               dest = plane.copy_location(texture_);
        GPUTexelCopyBufferLayout layout;
        layout.bytes_per_row(bytes_per_row);
        return session.queue().write_texture_bytes(dest, data, layout, spec.extent());
    }
    auto destroy() const -> Result<empty, JsError> { return texture_.destroy(); }
};

template<class Resource>
class ResourcePool {
    // A frame may retain references to earlier slots while this vector grows.
    Vec<Option<Box<Resource>>> slots_;

public:
    auto acquire(const DeviceSession& session, usize index, typename Resource::Spec spec)
        -> Result<ref<Resource>, JsError> {
        while (slots_.len() <= index) slots_.push(None());
        auto& slot = slots_[index];
        if (! slot || (*slot)->spec() != spec || ! (*slot)->belongs_to(session)) {
            auto resource = rstd_try(Resource::create(session, spec));
            rstd_try(release(index));
            slot = Some(Box<Resource>::make(rstd::move(resource)));
        }
        return Ok(ref<Resource>::from_ref(**slot));
    }

    auto release(usize index) -> Result<empty, JsError> {
        if (index < slots_.len() && slots_[index]) {
            rstd_try((*slots_[index])->destroy());
            slots_[index] = None();
        }
        return Ok(empty {});
    }

    auto trim(usize size) -> Result<empty, JsError> {
        while (slots_.len() > size) {
            rstd_try(release(slots_.len() - usize(1)));
            (void)slots_.pop();
        }
        return Ok(empty {});
    }
};

using TexturePool = ResourcePool<Texture>;
using BufferPool  = ResourcePool<Buffer>;
} // namespace vrento::webgpu

export namespace rstd
{
template<>
struct Impl<hash::Hash, vrento::webgpu::BufferSpec> : ImplBase<vrento::webgpu::BufferSpec> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().size, state);
        hash::hash_into(this->self().usage, state);
    }
};

template<>
struct Impl<hash::Hash, vrento::webgpu::TextureSpec> : ImplBase<vrento::webgpu::TextureSpec> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& spec = this->self();
        hash::hash_into(spec.width, state);
        hash::hash_into(spec.height, state);
        hash::hash_into(u32(static_cast<rstd::uint32_t>(spec.format)), state);
        hash::hash_into(spec.samples, state);
        hash::hash_into(spec.usage, state);
        hash::hash_into(spec.mip_levels, state);
        hash::hash_into(spec.layers, state);
    }
};
} // namespace rstd
