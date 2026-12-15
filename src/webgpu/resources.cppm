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
struct BufferView {
    GPUBuffer buffer;
    u64       size;
};

class StreamBuffer {
    Option<GPUBuffer> buffer_;
    u64               capacity_ {};
    u32               usage_;

public:
    explicit StreamBuffer(u32 usage = GPUBufferUsage::VERTEX): usage_(usage) {}
    StreamBuffer(const StreamBuffer&)               = delete;
    StreamBuffer(StreamBuffer&&)                    = default;
    auto operator=(StreamBuffer&&) -> StreamBuffer& = default;

    template<class T>
        requires(rstd::mtp::same_as<T, byte> || rstd::mtp::same_as<T, f32> ||
                 rstd::mtp::same_as<T, u32>)
    auto upload(const DeviceSession& session, slice<T> data) -> Result<BufferView, JsError> {
        const auto size = data.len().template as_cast<u64>() * u64(sizeof(T));
        if (data.is_empty() || size % 4_u64 != u64 {} || size > session.max_buffer_size())
            return Err(error("Invalid WebGPU buffer upload size"_str));
        if (size > capacity_) {
            const auto capacity = size.max((capacity_ * 2_u64).min(session.max_buffer_size()));
            GPUBufferDescriptor desc;
            desc.size(capacity).usage(usage_ | GPUBufferUsage::COPY_DST);
            auto buffer = rstd_try(session.device().create_buffer(desc));
            if (buffer_) rstd_try(buffer_->destroy());
            buffer_   = Some(rstd::move(buffer));
            capacity_ = capacity;
        }
        if constexpr (rstd::mtp::same_as<T, f32>)
            rstd_try(session.queue().write_buffer_f32(*buffer_, u64 {}, data));
        else if constexpr (rstd::mtp::same_as<T, u32>)
            rstd_try(session.queue().write_buffer_u32(*buffer_, u64 {}, data));
        else
            rstd_try(session.queue().write_buffer_bytes(*buffer_, u64 {}, data));
        return Ok(BufferView { *buffer_, size });
    }
    auto close() -> Result<empty, JsError> {
        capacity_ = u64 {};
        if (buffer_) return buffer_.take().unwrap().destroy();
        return Ok(empty {});
    }
};

struct TextureSpec {
    u32              width, height;
    GPUTextureFormat format;
    friend bool      operator==(const TextureSpec&, const TextureSpec&) = default;

    auto extent() const -> GPUTextureDescriptor::Size {
        GPUExtent3DDict size;
        size.width(width).height(height);
        return GPUTextureDescriptor::Size(rstd::move(size));
    }
};

class Texture {
    TextureSpec    spec_;
    GPUTexture     texture_;
    GPUTextureView view_;

    Texture(TextureSpec spec, GPUTexture texture, GPUTextureView view)
        : spec_(spec), texture_(rstd::move(texture)), view_(rstd::move(view)) {}

public:
    static auto create(const DeviceSession& session, TextureSpec spec, u32 usage)
        -> Result<Texture, JsError> {
        if (spec.width == u32 {} || spec.height == u32 {} ||
            spec.width.max(spec.height) > session.max_extent())
            return Err(error("Invalid WebGPU texture extent"_str));
        GPUTextureDescriptor desc;
        desc.size(spec.extent()).format(spec.format).usage(usage);
        auto texture = rstd_try(session.device().create_texture(desc));
        auto view    = rstd_try(texture.create_view());
        return Ok(Texture(spec, rstd::move(texture), rstd::move(view)));
    }
    auto spec() const -> TextureSpec { return spec_; }
    auto view() const -> const GPUTextureView& { return view_; }

    auto upload(const DeviceSession& session, slice<byte> data, u32 bytes_per_row) const
        -> Result<empty, JsError> {
        GPUTexelCopyTextureInfo dest;
        dest.texture(texture_);
        GPUTexelCopyBufferLayout layout;
        layout.bytes_per_row(bytes_per_row);
        return session.queue().write_texture_bytes(dest, data, layout, spec_.extent());
    }
    auto destroy() -> Result<empty, JsError> { return texture_.destroy(); }
};
} // namespace vrento::webgpu

export namespace rstd
{
template<>
struct Impl<hash::Hash, vrento::webgpu::TextureSpec> : ImplBase<vrento::webgpu::TextureSpec> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        const auto& spec = this->self();
        hash::hash_into(spec.width, state);
        hash::hash_into(spec.height, state);
        hash::hash_into(u32(static_cast<rstd::uint32_t>(spec.format)), state);
    }
};
} // namespace rstd
