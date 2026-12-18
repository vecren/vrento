export module vrento:texture.core;
export import :types.texture;
export import :texture.image;
export import :error_diagnostic;
import rstd;
import :vulkan.error;

using namespace rstd::prelude;
using rstd::sync::Arc;
using rstd::vec::SmallVec;

export namespace vrento::texture
{

using Serial = rstd::uint64_t;
using Count  = rstd::uint32_t;

enum class ErrorKind
{
    Invalid,
    Unsupported,
    DeviceMismatch,
    Stale,
    Busy,
    Closed,
    Lost,
    Backend,
    Timeout
};
struct Error {
    ErrorKind                    kind;
    rstd::int32_t                native {};
    Option<vulkan::BackendError> backend;
    static auto                  from_backend(vulkan::BackendError error) -> Error;
};
struct ErrorSnapshot {
    ErrorKind       kind;
    rstd::int32_t   native {};
    ErrorDiagnostic diagnostic;
    auto            clone() const -> ErrorSnapshot { return *this; }
    static auto     capture(const Error&) -> ErrorSnapshot;
};
enum class Dimension
{
    D2,
    Array2D,
    Cube
};
enum class Aspect : Count
{
    Color        = 1,
    Depth        = 2,
    Stencil      = 4,
    DepthStencil = 6
};
constexpr auto aspect_mask(Aspect aspect) -> Count { return Count(aspect); }
constexpr bool is_depth_stencil(Aspect aspect) {
    return aspect == Aspect::Depth || aspect == Aspect::Stencil || aspect == Aspect::DepthStencil;
}
enum class Usage : Count
{
    None                = 0,
    Sampled             = 1,
    ColorAttachment     = 2,
    DepthAttachment     = 4,
    TransferSource      = 8,
    TransferDestination = 16,
    Storage             = 32
};
constexpr auto operator|(Usage a, Usage b) -> Usage { return Usage(Count(a) | Count(b)); }
constexpr bool has(Usage a, Usage b) { return (Count(a) & Count(b)) == Count(b); }
enum class Stages : Count
{
    None     = 0,
    Vertex   = 1,
    Fragment = 2,
    Compute  = 4,
    Transfer = 8,
    Color    = 16,
    Depth    = 32,
    Geometry = 64,
    Shaders  = Vertex | Fragment | Compute | Geometry,
    All      = 127
};
constexpr auto operator|(Stages a, Stages b) -> Stages { return Stages(Count(a) | Count(b)); }
enum class Access
{
    Undefined,
    Sampled,
    ColorAttachment,
    DepthAttachment,
    TransferSource,
    TransferDestination,
    StorageRead,
    StorageWrite
};
struct Extent {
    Count       width {}, height {}, depth { 1 };
    friend bool operator==(const Extent&, const Extent&) = default;
};
struct Identity {
    Serial      device {}, epoch {}, resource {};
    friend bool operator==(const Identity&, const Identity&) = default;
};
enum class TextureMemoryPurpose
{
    Unspecified,
    Image,
    GlyphAtlas,
    RenderTarget,
    MainRenderTarget
};
struct TextureDesc {
    Dimension     dimension { Dimension::D2 };
    Extent        extent;
    Count         mip_levels { 1 }, layers { 1 }, samples { 1 };
    TextureFormat format { TextureFormat::RGBA8 };
    Usage         usage { Usage::Sampled | Usage::TransferDestination };
    // Initial allocation accounting. Unspecified uses Vulkan attachment usage when present.
    TextureMemoryPurpose memory_purpose { TextureMemoryPurpose::Unspecified };
    friend bool          operator==(const TextureDesc&, const TextureDesc&) = default;
};
struct Range {
    Aspect      aspect { Aspect::Color };
    Count       first_mip {}, mip_count {}, first_layer {}, layer_count {};
    friend bool operator==(const Range&, const Range&) = default;
};
struct ViewDesc {
    Dimension   dimension { Dimension::D2 };
    Range       range;
    friend bool operator==(const ViewDesc&, const ViewDesc&) = default;
};
struct SamplerDesc {
    TextureSample sample;
    TextureWrap   wrap_w { TextureWrap::REPEAT };
    float         min_lod {}, max_lod { 1000 }, lod_bias {};
    float         max_anisotropy { 1 };
};
auto validate_sampler(const SamplerDesc& desc) -> Result<empty, Error>;
struct FormatLayout {
    Count  block_width { 1 }, block_height { 1 }, block_bytes {};
    Aspect aspect { Aspect::Color };
    bool   stencil {};
};
auto format_layout(TextureFormat format) -> FormatLayout;
auto format_aspect(TextureFormat format) -> Aspect;
auto format_layout(TextureFormat format, Aspect aspect) -> FormatLayout;
auto attachment_aspect(const TextureDesc& desc, Aspect aspect) -> Aspect;
auto validate(const TextureDesc& desc) -> Result<empty, Error>;
auto normalize(const TextureDesc& texture, ViewDesc view) -> Result<ViewDesc, Error>;
auto mip_extent(const TextureDesc& desc, Count mip) -> Extent;
// Shared dependencies support concurrent const queries and reference release.
struct Dependency {
    using Trait                  = Dependency;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = Dependency;
        auto IdentityValue() const -> Identity { return rstd::trait_call<0>(this); }
        auto Value() const -> Serial { return rstd::trait_call<1>(this); }
        auto Poll() const -> Result<bool, Error> { return rstd::trait_call<2>(this); }
        auto Backend() const -> ref<dyn<rstd::any::Any>> { return rstd::trait_call<3>(this); }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::IdentityValue, &T::Value, &T::Poll, &T::Backend>;
};
class SubmissionToken {
    Option<Arc<dyn<Dependency>>> dependency_;

public:
    SubmissionToken() = default;
    SubmissionToken(const SubmissionToken& other);
    auto operator=(const SubmissionToken& other) -> SubmissionToken&;
    SubmissionToken(SubmissionToken&& other);
    auto operator=(SubmissionToken&& other) -> SubmissionToken&;
    explicit SubmissionToken(Arc<dyn<Dependency>> dependency);
    bool        valid() const { return dependency_.is_some() && bool(*dependency_); }
    auto        identity() const -> Identity { return (*dependency_)->IdentityValue(); }
    auto        value() const -> Serial { return (*dependency_)->Value(); }
    auto        poll() const -> Result<bool, Error>;
    auto        backend() const -> ref<dyn<rstd::any::Any>> { return (*dependency_)->Backend(); }
    friend bool operator==(const SubmissionToken& a, const SubmissionToken& b) {
        return a.valid() == b.valid() &&
               (! a.valid() || (a.identity() == b.identity() && a.value() == b.value()));
    }
};
// Shared resource status implementations support concurrent Check calls.
struct ResourceStatus {
    using Trait                  = ResourceStatus;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = ResourceStatus;
        auto Check() const -> Result<empty, Error> { return rstd::trait_call<0>(this); }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::Check>;
};
struct AccessState {
    Access access { Access::Undefined };
    Stages stages { Stages::None };
};
struct StorageAccess {
    SmallVec<AccessState, 1>         states;
    Option<Box<dyn<rstd::any::Any>>> backend;
    Serial                           recording {}, pool {}, writer {}, version {};
    Serial                           content_revision {};
    Count                            published_reads {};
    Count                            prepared_reads {};
    Count                            prepared_native_reads {};
    SubmissionToken                  last_write, last_use;
    StorageAccess(TextureDesc desc, AccessState initial, Option<Box<dyn<rstd::any::Any>>> native);
};
struct StorageState {
    Identity                         identity;
    TextureDesc                      desc;
    Arc<dyn<rstd::any::Any>>         backing;
    Option<Arc<dyn<ResourceStatus>>> status;
    rstd::sync::Mutex<StorageAccess> access;

    StorageState(Identity id, TextureDesc d, Arc<dyn<rstd::any::Any>> owner,
                 Option<Arc<dyn<ResourceStatus>>> status = {}, AccessState initial = {},
                 Option<Box<dyn<rstd::any::Any>>> native = {});
};
class TexturePool;
class TextureViewRef;
struct BackendAccess;
class TextureRef {
    Option<Arc<StorageState>> state_;
    friend class TexturePool;
    friend class TextureViewRef;
    friend struct BackendAccess;

public:
    TextureRef() = default;
    TextureRef(const TextureRef& other);
    auto operator=(const TextureRef& other) -> TextureRef&;
    TextureRef(TextureRef&& other);
    auto operator=(TextureRef&& other) -> TextureRef&;
    TextureRef(Identity id, TextureDesc desc, Arc<dyn<rstd::any::Any>> owner);
    bool valid() const { return bool(state_); }
    auto identity() const -> Identity { return (*state_)->identity; }
    auto description() const -> const TextureDesc& { return (*state_)->desc; }
    auto check() const -> Result<empty, Error>;
    auto ready() const -> SubmissionToken;
    auto content_revision() const -> Serial;

private:
    auto backend_state() const -> const Arc<StorageState>& { return *state_; }
};
struct ViewState {
    TextureRef               texture;
    ViewDesc                 desc;
    Arc<dyn<rstd::any::Any>> backing;
    ViewState(TextureRef t, ViewDesc d, Arc<dyn<rstd::any::Any>> b)
        : texture(rstd::move(t)), desc(d), backing(rstd::move(b)) {}
};
enum class Permission
{
    Ordinary,
    Read,
    Write
};
class TexturePool;
class TextureViewRef {
    Option<Arc<ViewState>>           state_;
    Option<Arc<dyn<rstd::any::Any>>> pin_;
    Permission                       permission_ { Permission::Ordinary };
    Serial                           version_ {};
    friend class TexturePool;
    friend struct BackendAccess;

public:
    TextureViewRef() = default;
    TextureViewRef(const TextureViewRef& other);
    auto operator=(const TextureViewRef& other) -> TextureViewRef&;
    TextureViewRef(TextureViewRef&& other);
    auto operator=(TextureViewRef&& other) -> TextureViewRef&;
    explicit TextureViewRef(Arc<ViewState> state);
    TextureViewRef(TextureRef t, ViewDesc d, Arc<dyn<rstd::any::Any>> b);
    bool valid() const { return bool(state_); }
    auto texture() const -> const TextureRef& { return (*state_)->texture; }
    auto description() const -> const ViewDesc& { return (*state_)->desc; }
    auto check_access(bool write) const -> Result<empty, Error>;
    bool permits(bool write) const { return check_access(write).is_ok(); }
    // Pins the published version; conflicting writers return Busy until every copy is released.
    auto share_read() const -> Result<TextureViewRef, Error>;

private:
    struct ReadLease;
    auto check_access_locked(const StorageAccess& storage, bool write) const
        -> Result<empty, Error>;
    bool permits_locked(const StorageAccess& storage, bool write) const;
    auto backend() const -> ref<dyn<rstd::any::Any>> { return (*state_)->backing.deref(); }
    auto backend_state() const -> const Arc<ViewState>& { return *state_; }
};
struct SamplerState {
    Identity                 identity;
    SamplerDesc              desc;
    Arc<dyn<rstd::any::Any>> backing;
};
class SamplerRef {
    Option<Arc<SamplerState>> state_;
    friend struct BackendAccess;

public:
    SamplerRef() = default;
    SamplerRef(const SamplerRef& other);
    auto operator=(const SamplerRef& other) -> SamplerRef&;
    SamplerRef(SamplerRef&& other);
    auto operator=(SamplerRef&& other) -> SamplerRef&;
    SamplerRef(Identity id, SamplerDesc desc, Arc<dyn<rstd::any::Any>> owner);
    bool valid() const { return bool(state_); }
    auto identity() const -> Identity { return (*state_)->identity; }
    auto description() const -> const SamplerDesc& { return (*state_)->desc; }

private:
    auto backend() const -> ref<dyn<rstd::any::Any>> { return (*state_)->backing.deref(); }
};
class Submission;
// Mutable backend metadata requires Lock; immutable descriptions and backing are shared.
// Consumers use resource references and traits.
struct BackendAccess {
    static void Submitted(Submission& work, const SubmissionToken& token = {});
    static void Uncertain(Submission& work);
    static auto CreateTexture(Identity id, TextureDesc desc, Arc<dyn<rstd::any::Any>> backing,
                              Arc<dyn<ResourceStatus>> status, AccessState initial,
                              Box<dyn<rstd::any::Any>> native) -> TextureRef;
    static auto Storage(const TextureRef& value) -> const Arc<StorageState>& {
        return value.backend_state();
    }
    static auto Lock(const TextureRef& value) -> rstd::sync::MutexGuard<StorageAccess> {
        return Storage(value)->access.lock().unwrap();
    }
    static bool Permits(const TextureViewRef& value, const StorageAccess& access, bool write) {
        return value.permits_locked(access, write);
    }
    static auto CheckAccessLocked(const TextureViewRef& value, const StorageAccess& access,
                                  bool write) -> Result<empty, Error> {
        return value.check_access_locked(access, write);
    }
    static auto View(const TextureViewRef& value) -> ref<dyn<rstd::any::Any>> {
        return value.backend();
    }
    static auto ViewStorage(const TextureViewRef& value) -> const Arc<ViewState>& {
        return value.backend_state();
    }
    static bool SameViewAndLease(const TextureViewRef& a, const TextureViewRef& b);
    static auto Sampler(const SamplerRef& value) -> ref<dyn<rstd::any::Any>> {
        return value.backend();
    }
};
class TextureUploadPayload {
    struct ImageView {
        Arc<Image> image;
        usize      slot, mip;
        auto       bytes() const -> slice<u8> {
            const auto& data = image->slots[slot].mipmaps[mip];
            return slice<u8>::from_raw_parts(reinterpret_cast<const byte*>(data.data.get()),
                                             usize(data.size.to_primitive()));
        }
    };
    rstd::bytes::Bytes     owned_;
    Option<Arc<ImageView>> image_;
    explicit TextureUploadPayload(Arc<ImageView> image);

public:
    TextureUploadPayload() = default;
    TextureUploadPayload(rstd::bytes::Bytes bytes);
    TextureUploadPayload(Vec<u8> bytes);
    TextureUploadPayload(const TextureUploadPayload&)                    = delete;
    auto operator=(const TextureUploadPayload&) -> TextureUploadPayload& = delete;
    TextureUploadPayload(TextureUploadPayload&&)                         = default;
    auto operator=(TextureUploadPayload&&) -> TextureUploadPayload&      = default;
    // Published image contents must remain immutable while uploads share them.
    static auto FromImage(Arc<Image> image, usize slot, usize mip)
        -> Result<TextureUploadPayload, Error>;
    auto as_slice() const -> slice<u8> { return image_ ? (*image_)->bytes() : owned_.as_slice(); }
    auto len() const -> usize { return as_slice().len(); }
    bool is_empty() const { return len() == usize(); }
    auto operator[](usize index) const -> u8 { return as_slice()[index]; }
    auto clone() const -> TextureUploadPayload;
};
struct TextureUpload {
    TextureViewRef       target;
    Count                mip {}, layer {}, x {}, y {}, width {}, height {};
    Serial               row_pitch {}, slice_pitch {};
    TextureUploadPayload bytes;
    auto                 clone() const -> TextureUpload;
};
struct TransferRegion {
    Count x {}, y {}, width {}, height {};
};
struct TransferLayout {
    Serial row_bytes {}, rows {}, source_pitch {}, required_bytes {};
};
auto transfer_layout(Extent extent, TextureFormat format, Aspect aspect, TransferRegion region,
                     Serial row_pitch = 0) -> Result<TransferLayout, Error>;
using UploadLayout = TransferLayout;
auto validate_upload(const TextureUpload& upload) -> Result<UploadLayout, Error>;
struct TextureAccess {
    TextureViewRef view;
    Access         access { Access::Sampled };
    Stages         stages { Stages::Fragment };
    bool           discard {};
    Option<Range>  range;
    bool           require_contents {};
};
inline bool writes(Access access) {
    return access == Access::ColorAttachment || access == Access::DepthAttachment ||
           access == Access::TransferDestination || access == Access::StorageWrite;
}
auto normalize_access(const TextureViewRef& view, Access access, Stages stages, bool discard,
                      const Option<Range>& selection) -> Result<Range, Error>;
auto normalize_access(const TextureAccess& use) -> Result<Range, Error>;
auto validate_access(const TextureAccess& use) -> Result<Range, Error>;
struct TextureDevice {
    using Trait                  = TextureDevice;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TextureDevice;
        auto QuerySupport(const TextureDesc& desc) const -> Result<empty, Error> {
            return rstd::trait_call<0>(this, desc);
        }
        auto CreateTexture(const TextureDesc& desc) -> Result<TextureRef, Error> {
            return rstd::trait_call<1>(this, desc);
        }
        auto CreateView(const TextureRef& t, ViewDesc desc) -> Result<TextureViewRef, Error> {
            return rstd::trait_call<2>(this, t, desc);
        }
        auto CreateSampler(const SamplerDesc& desc) -> Result<SamplerRef, Error> {
            return rstd::trait_call<3>(this, desc);
        }
    };
    template<typename T>
    using Funcs =
        rstd::TraitFuncs<&T::QuerySupport, &T::CreateTexture, &T::CreateView, &T::CreateSampler>;
};
struct TextureCommands {
    using Trait                  = TextureCommands;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TextureCommands;
        auto Upload(TextureUpload upload) -> Result<empty, Error> {
            return rstd::trait_call<0>(this, rstd::move(upload));
        }
        auto UseTexture(TextureAccess access) -> Result<empty, Error> {
            return rstd::trait_call<1>(this, rstd::move(access));
        }
        auto UseSampledView(TextureViewRef view, SamplerRef sampler, Stages stages)
            -> Result<empty, Error> {
            return rstd::trait_call<2>(this, rstd::move(view), rstd::move(sampler), stages);
        }
        void Retain(Box<dyn<rstd::any::Any>> owner) {
            rstd::trait_call<3>(this, rstd::move(owner));
        }
        auto Backend() -> mut_ref<dyn<rstd::any::Any>> { return rstd::trait_call<4>(this); }
        auto Wait(SubmissionToken token, Stages stages) -> Result<empty, Error> {
            return rstd::trait_call<5>(this, rstd::move(token), stages);
        }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::Upload, &T::UseTexture, &T::UseSampledView, &T::Retain,
                                   &T::Backend, &T::Wait>;
};
struct SubmissionState {
    enum class Status
    {
        Recording,
        Submitted,
        Cancelled,
        Uncertain
    };
    Status                  status { Status::Recording };
    Option<SubmissionToken> token;
};
using SubmissionStatus      = SubmissionState::Status;
using SharedSubmissionState = Arc<rstd::sync::Mutex<SubmissionState>>;
class SubmissionReceipt {
    SharedSubmissionState state_;
    friend class Submission;
    explicit SubmissionReceipt(SharedSubmissionState state);

public:
    SubmissionReceipt(const SubmissionReceipt& other);
    auto operator=(const SubmissionReceipt& other) -> SubmissionReceipt&;
    SubmissionReceipt(SubmissionReceipt&&)                    = default;
    auto operator=(SubmissionReceipt&&) -> SubmissionReceipt& = default;
    auto status() const -> SubmissionStatus {
        return state_ ? state_->lock().unwrap()->status : SubmissionStatus::Cancelled;
    }
    bool submitted() const { return status() == SubmissionStatus::Submitted; }
    bool cancelled() const { return status() == SubmissionStatus::Cancelled; }
    bool uncertain() const { return status() == SubmissionStatus::Uncertain; }
    auto token() const -> Option<SubmissionToken>;
    bool same(const SubmissionReceipt& other) const {
        return SharedSubmissionState::ptr_eq(state_, other.state_);
    }
};
class Submission {
    Option<Box<dyn<TextureCommands>>> commands_;
    SharedSubmissionState             state_;
    friend struct BackendAccess;
    bool valid_ { true };
    bool cancel();

public:
    explicit Submission(Box<dyn<TextureCommands>> commands);
    Submission(const Submission&)                    = delete;
    auto operator=(const Submission&) -> Submission& = delete;
    Submission(Submission&& other);
    auto operator=(Submission&& other) -> Submission&;
    ~Submission();
    bool valid() const { return valid_; }
    void discard();
    auto receipt() const -> SubmissionReceipt;
    auto commands() -> mut_ref<dyn<TextureCommands>> { return (*commands_).deref_mut(); }
    auto backend() -> mut_ref<dyn<rstd::any::Any>> { return (*commands_)->Backend(); }
    template<typename T>
    void retain(T value) {
        (*commands_)->Retain(Box<dyn<rstd::any::Any>>::make(rstd::move(value)));
    }
};
struct SubmissionQueue {
    using Trait                  = SubmissionQueue;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = SubmissionQueue;
        auto Begin() -> Result<Submission, Error> { return rstd::trait_call<0>(this); }
        auto Submit(Submission work) -> Result<SubmissionToken, Error> {
            return rstd::trait_call<1>(this, rstd::move(work));
        }
        auto Poll() -> Result<empty, Error> { return rstd::trait_call<2>(this); }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::Begin, &T::Submit, &T::Poll>;
};
} // namespace vrento::texture

export namespace rstd
{
template<>
struct Impl<hash::Hash, vrento::texture::Identity> : ImplBase<vrento::texture::Identity> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(u64(this->self().device), state);
        hash::hash_into(u64(this->self().epoch), state);
        hash::hash_into(u64(this->self().resource), state);
    }
};
template<>
struct Impl<fmt::Display, vrento::texture::Error> : ImplBase<vrento::texture::Error> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        const auto& value = this->self();
        return formatter.write_str(
            (rstd::format("texture error kind={} native={}", int(value.kind), value.native))
                .as_str());
    }
};
template<>
struct Impl<fmt::Debug, vrento::texture::Error> : ImplBase<vrento::texture::Error> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return as<fmt::Display>(this->self()).fmt(formatter);
    }
};
template<>
struct Impl<error::Error, vrento::texture::Error> : ImplBase<vrento::texture::Error> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        const auto& value = this->self();
        if (value.backend) return Some(dyn<error::Error>::from_ref(*value.backend));
        return None();
    }
};
} // namespace rstd

export template class rstd::option::Option<vrento::texture::SubmissionReceipt>;
