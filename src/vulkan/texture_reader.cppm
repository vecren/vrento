export module vrento:vulkan.texture_reader;
import :vulkan.texture;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

export namespace vrento::vulkan
{
using ReadbackRegion = tex::TransferRegion;

class TextureReader;
class TextureReadback {
    friend class TextureReader;
    using Context = Arc<rstd::sync::Mutex<TextureContext>>;
    struct Buffer {
        DeviceSession        owner;
        vvk::AllocatedBuffer allocation;
        usize                capacity;
    };
    Context              context_;
    Arc<Buffer>          buffer_;
    tex::SubmissionToken token_;
    ReadbackRegion       region_;
    TextureFormat        format_;
    usize                bytes_;
    bool                 complete_ {};

    TextureReadback(Context context, Arc<Buffer> buffer, tex::SubmissionToken token,
                    ReadbackRegion region, TextureFormat format, usize bytes)
        : context_(rstd::move(context)),
          buffer_(rstd::move(buffer)),
          token_(rstd::move(token)),
          region_(region),
          format_(format),
          bytes_(bytes) {}
    auto map() -> Result<vvk::MemoryMapping, tex::Error>;

public:
    auto width() const -> unsigned { return region_.width; }
    auto height() const -> unsigned { return region_.height; }
    auto format() const -> TextureFormat { return format_; }
    auto size_bytes() const -> usize { return bytes_; }
    auto poll() -> Result<bool, tex::Error>;
    auto wait(tex::Serial timeout = 5'000'000'000) -> Result<empty, tex::Error>;
    // Both copies wait if necessary. Rows are tightly packed in the texture's native encoding.
    auto copy_to(mut_ref<u8[]> destination) -> Result<empty, tex::Error>;
    auto bytes() -> Result<Vec<unsigned char>, tex::Error>;
};

class TextureReader {
    using Buffer = TextureReadback::Buffer;
    TextureReadback::Context context_;
    Option<Arc<Buffer>>      cache_[3];

    auto acquire(const DeviceSession& session, usize bytes) -> Result<Arc<Buffer>, tex::Error>;

public:
    explicit TextureReader(Arc<rstd::sync::Mutex<TextureContext>> context)
        : context_(rstd::move(context)) {}
    static auto create(DeviceSession session) -> Result<TextureReader, tex::Error>;
    // One 2D color subresource. A sampled texture returns to shader-read layout.
    auto readback(const tex::TextureViewRef& view, Option<ReadbackRegion> region = None())
        -> Result<TextureReadback, tex::Error>;
};
} // namespace vrento::vulkan
