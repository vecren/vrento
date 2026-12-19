module vrento;
import :texture.core;
import :vulkan.error;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

namespace vrento::texture
{

auto Error::from_backend(vulkan::BackendError error) -> Error {
    auto native = error.cause.native();
    return { error.cause.lost() ? ErrorKind::Lost : ErrorKind::Backend,
             static_cast<rstd::int32_t>(native),
             Some(rstd::move(error)) };
}
auto validate_sampler(const SamplerDesc& desc) -> Result<empty, Error> {
    auto& sample = desc.sample;
    if (Count(sample.wrapS) > 3 || Count(sample.wrapT) > 3 || Count(desc.wrap_w) > 3 ||
        Count(sample.magFilter) > 1 || Count(sample.minFilter) > 1 || Count(sample.mipFilter) > 2 ||
        Count(sample.compare_op) > 7 || Count(sample.border_color) > 2 ||
        ! rstd::f32(desc.min_lod).is_finite() || ! rstd::f32(desc.max_lod).is_finite() ||
        ! rstd::f32(desc.lod_bias).is_finite() || ! rstd::f32(desc.max_anisotropy).is_finite() ||
        desc.max_anisotropy < 1 || desc.min_lod < 0 || desc.max_lod < desc.min_lod ||
        (sample.mipFilter == TextureMipmapFilter::None && desc.min_lod != 0))
        return Err(Error { ErrorKind::Invalid });
    return Ok(empty {});
}
auto format_layout(TextureFormat format) -> FormatLayout {
    switch (format) {
    case TextureFormat::BC1:
    case TextureFormat::BC1_SRGB: return { 4, 4, 8 };
    case TextureFormat::BC2:
    case TextureFormat::BC3:
    case TextureFormat::BC3_SRGB: return { 4, 4, 16 };
    case TextureFormat::RGB8: return { 1, 1, 3 };
    case TextureFormat::RGBA8:
    case TextureFormat::RGBA8_SRGB:
    case TextureFormat::BGRA8:
    case TextureFormat::R11G11B10F:
    case TextureFormat::BGRA8_SRGB: return { 1, 1, 4 };
    case TextureFormat::RG8:
    case TextureFormat::R16F: return { 1, 1, 2 };
    case TextureFormat::R32F: return { 1, 1, 4 };
    case TextureFormat::R8: return { 1, 1, 1 };
    case TextureFormat::D32F: return { 1, 1, 4, Aspect::Depth };
    case TextureFormat::S8_UINT: return { 1, 1, 1, Aspect::Stencil, true };
    // The default view and payload select depth on combined formats.
    case TextureFormat::D24S8:
    case TextureFormat::D32FS8: return { 1, 1, 4, Aspect::Depth, true };
    case TextureFormat::RGBA16F: return { 1, 1, 8 };
    case TextureFormat::RGBA32F: return { 1, 1, 16 };
    }
    return {};
}
auto format_aspect(TextureFormat format) -> Aspect {
    const auto layout = format_layout(format);
    return layout.aspect == Aspect::Depth && layout.stencil ? Aspect::DepthStencil : layout.aspect;
}
auto format_layout(TextureFormat format, Aspect aspect) -> FormatLayout {
    if (aspect == Aspect::Stencil)
        return format_layout(format).stencil ? FormatLayout { 1, 1, 1, Aspect::Stencil, true }
                                             : FormatLayout {};
    const auto layout = format_layout(format);
    return aspect == layout.aspect ? layout : FormatLayout {};
}
auto attachment_aspect(const TextureDesc& desc, Aspect aspect) -> Aspect {
    return is_depth_stencil(aspect) && has(desc.usage, Usage::DepthAttachment)
               ? format_aspect(desc.format)
               : aspect;
}
auto validate(const TextureDesc& desc) -> Result<empty, Error> {
    if ((desc.dimension != Dimension::D2 && desc.dimension != Dimension::Array2D &&
         desc.dimension != Dimension::Cube) ||
        ! desc.extent.width || ! desc.extent.height || desc.extent.depth != 1 || ! desc.layers ||
        ! desc.mip_levels || desc.mip_levels > 32 || desc.layers > ~Count {} / desc.mip_levels ||
        ! format_layout(desc.format).block_bytes || ! Count(desc.usage) ||
        (Count(desc.usage) & ~Count(63)))
        return Err(Error { ErrorKind::Invalid });
    if (! desc.samples || desc.samples > 64 || (desc.samples & (desc.samples - 1)))
        return Err(Error { ErrorKind::Invalid });
    if (desc.samples != 1 && (desc.mip_levels != 1 || desc.dimension == Dimension::Cube ||
                              format_layout(desc.format).block_width != 1))
        return Err(Error { ErrorKind::Invalid });
    if ((desc.dimension == Dimension::D2 && desc.layers != 1) ||
        (desc.dimension == Dimension::Cube &&
         (desc.layers % 6 || desc.extent.width != desc.extent.height)))
        return Err(Error { ErrorKind::Invalid });
    Count limit  = desc.extent.width > desc.extent.height ? desc.extent.width : desc.extent.height;
    Count levels = 1;
    while (limit > 1) {
        limit /= 2;
        ++levels;
    }
    if (desc.mip_levels > levels) return Err(Error { ErrorKind::Invalid });
    bool depth = is_depth_stencil(format_aspect(desc.format));
    if ((depth && (has(desc.usage, Usage::ColorAttachment) || has(desc.usage, Usage::Storage))) ||
        (! depth && has(desc.usage, Usage::DepthAttachment)))
        return Err(Error { ErrorKind::Invalid });
    return Ok(empty {});
}
auto normalize(const TextureDesc& texture, ViewDesc view) -> Result<ViewDesc, Error> {
    if (validate(texture).is_err() ||
        (view.dimension != Dimension::D2 && view.dimension != Dimension::Array2D &&
         view.dimension != Dimension::Cube))
        return Err(Error { ErrorKind::Invalid });
    auto&      r      = view.range;
    const auto aspect = aspect_mask(r.aspect);
    if (! aspect || (aspect & ~aspect_mask(format_aspect(texture.format))) ||
        r.first_mip >= texture.mip_levels || r.first_layer >= texture.layers)
        return Err(Error { ErrorKind::Invalid });
    if (! r.mip_count) r.mip_count = texture.mip_levels - r.first_mip;
    if (! r.layer_count) r.layer_count = texture.layers - r.first_layer;
    if (r.mip_count > texture.mip_levels - r.first_mip ||
        r.layer_count > texture.layers - r.first_layer ||
        (view.dimension == Dimension::D2 && r.layer_count != 1) ||
        (view.dimension == Dimension::Cube &&
         (texture.dimension != Dimension::Cube || r.first_layer % 6 || r.layer_count % 6)))
        return Err(Error { ErrorKind::Invalid });
    return Ok(view);
}
auto mip_extent(const TextureDesc& desc, Count mip) -> Extent {
    return { rstd::cmp::max(Count(1), desc.extent.width >> mip),
             rstd::cmp::max(Count(1), desc.extent.height >> mip),
             1 };
}
SubmissionToken::SubmissionToken(const SubmissionToken& other)
    : dependency_(other.dependency_.is_some() ? Some(other.dependency_->clone()) : None()) {}
auto SubmissionToken::operator=(const SubmissionToken& other) -> SubmissionToken& {
    if (this != &other)
        dependency_ = other.dependency_.is_some() ? Some(other.dependency_->clone()) : None();
    return *this;
}
SubmissionToken::SubmissionToken(SubmissionToken&& other): dependency_(other.dependency_.take()) {}
auto SubmissionToken::operator=(SubmissionToken&& other) -> SubmissionToken& {
    if (this != &other) dependency_ = other.dependency_.take();
    return *this;
}
SubmissionToken::SubmissionToken(Arc<dyn<Dependency>> dependency)
    : dependency_(Some(rstd::move(dependency))) {}
auto SubmissionToken::poll() const -> Result<bool, Error> {
    return valid() ? (*dependency_)->Poll() : Ok(true);
}
StorageAccess::StorageAccess(TextureDesc desc, AccessState initial,
                             Option<Box<dyn<rstd::any::Any>>> native)
    : backend(rstd::move(native)) {
    // TextureRef can be constructed with an unchecked descriptor.
    if (desc.mip_levels && desc.layers <= ~Count {} / desc.mip_levels)
        states = SmallVec<AccessState, 1>::with_capacity(usize(desc.layers * desc.mip_levels));
    for (Count layer = 0; layer < desc.layers; ++layer)
        for (Count mip = 0; mip < desc.mip_levels; ++mip) states.push(AccessState(initial));
}
StorageState::StorageState(Identity id, TextureDesc d, Arc<dyn<rstd::any::Any>> owner,
                           Option<Arc<dyn<ResourceStatus>>> status, AccessState initial,
                           Option<Box<dyn<rstd::any::Any>>> native)
    : identity(id),
      desc(d),
      backing(rstd::move(owner)),
      status(rstd::move(status)),
      access(d, initial, rstd::move(native)) {}
TextureRef::TextureRef(const TextureRef& other)
    : state_(other.state_.is_some() ? Some(other.state_->clone()) : None()) {}
auto TextureRef::operator=(const TextureRef& other) -> TextureRef& {
    if (this != &other) {
        state_ = other.state_.is_some() ? Some(other.state_->clone()) : None();
    }
    return *this;
}
TextureRef::TextureRef(TextureRef&& other): state_(other.state_.take()) {}
auto TextureRef::operator=(TextureRef&& other) -> TextureRef& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}
TextureRef::TextureRef(Identity id, TextureDesc desc, Arc<dyn<rstd::any::Any>> owner)
    : state_(Some(Arc<StorageState>::make(id, desc, rstd::move(owner)))) {}
auto TextureRef::check() const -> Result<empty, Error> {
    if (! valid()) return Err(Error { ErrorKind::Invalid });
    return (*state_)->status.is_some() ? (*(*state_)->status)->Check() : Ok(empty {});
}
auto TextureRef::ready() const -> SubmissionToken {
    auto access = (*state_)->access.lock().unwrap();
    return access->last_write;
}
auto TextureRef::content_revision() const -> Serial {
    auto access = (*state_)->access.lock().unwrap();
    return access->content_revision;
}
TextureViewRef::TextureViewRef(const TextureViewRef& other)
    : state_(other.state_.is_some() ? Some(other.state_->clone()) : None()) {
    pin_        = other.pin_.is_some() ? Some(other.pin_->clone()) : None();
    permission_ = other.permission_;
    version_    = other.version_;
}
auto TextureViewRef::operator=(const TextureViewRef& other) -> TextureViewRef& {
    if (this != &other) {
        state_      = other.state_.is_some() ? Some(other.state_->clone()) : None();
        pin_        = other.pin_.is_some() ? Some(other.pin_->clone()) : None();
        permission_ = other.permission_;
        version_    = other.version_;
    }
    return *this;
}
TextureViewRef::TextureViewRef(TextureViewRef&& other)
    : state_(other.state_.take()),
      pin_(other.pin_.take()),
      permission_(other.permission_),
      version_(other.version_) {}
auto TextureViewRef::operator=(TextureViewRef&& other) -> TextureViewRef& {
    if (this != &other) {
        state_      = other.state_.take();
        pin_        = other.pin_.take();
        permission_ = other.permission_;
        version_    = other.version_;
    }
    return *this;
}
TextureViewRef::TextureViewRef(Arc<ViewState> state): state_(Some(rstd::move(state))) {}
TextureViewRef::TextureViewRef(TextureRef t, ViewDesc d, Arc<dyn<rstd::any::Any>> b)
    : state_(Some(Arc<ViewState>::make(rstd::move(t), d, rstd::move(b)))) {}
auto TextureViewRef::check_access(bool write) const -> Result<empty, Error> {
    if (! valid()) return Err(Error { ErrorKind::Invalid });
    auto access = texture().backend_state()->access.lock().unwrap();
    return check_access_locked(*access, write);
}
struct TextureViewRef::ReadLease {
    TextureRef                       texture;
    Option<Arc<dyn<rstd::any::Any>>> owner;
    ReadLease(TextureRef texture, Option<Arc<dyn<rstd::any::Any>>> owner)
        : texture(rstd::move(texture)), owner(rstd::move(owner)) {}
    ReadLease(const ReadLease&) = delete;
    ReadLease(ReadLease&&)      = default;
    ~ReadLease() {
        if (! texture.valid()) return;
        auto access = texture.backend_state()->access.lock().unwrap();
        --access->published_reads;
    }
};
auto TextureViewRef::share_read() const -> Result<TextureViewRef, Error> {
    if (! valid()) return Err(Error { ErrorKind::Invalid });
    auto access = texture().backend_state()->access.lock().unwrap();
    if (! permits_locked(*access, false) || permission_ == Permission::Write)
        return Err(Error { ErrorKind::Invalid });
    if (access->recording) return Err(Error { ErrorKind::Busy });
    auto result = TextureViewRef(*this);
    ++access->published_reads;
    result.pin_ = Some(Arc<dyn<rstd::any::Any>>::make(ReadLease { texture(), pin_.clone() }));
    result.permission_ = Permission::Read;
    return Ok(rstd::move(result));
}
auto TextureViewRef::check_access_locked(const StorageAccess& storage, bool write) const
    -> Result<empty, Error> {
    if (write && permission_ != Permission::Read && storage.published_reads)
        return Err(Error { ErrorKind::Busy });
    if (! permits_locked(storage, write)) return Err(Error { ErrorKind::Invalid });
    return Ok(empty {});
}
bool TextureViewRef::permits_locked(const StorageAccess& storage, bool write) const {
    if (write && storage.published_reads) return false;
    if (! storage.pool)
        return permission_ == Permission::Ordinary || (! write && permission_ == Permission::Read);
    if (permission_ == Permission::Write) return storage.writer == version_ && version_ != 0;
    return ! write && permission_ == Permission::Read && storage.version == version_ &&
           ! storage.writer;
}
SamplerRef::SamplerRef(const SamplerRef& other)
    : state_(other.state_.is_some() ? Some(other.state_->clone()) : None()) {}
auto SamplerRef::operator=(const SamplerRef& other) -> SamplerRef& {
    if (this != &other) {
        state_ = other.state_.is_some() ? Some(other.state_->clone()) : None();
    }
    return *this;
}
SamplerRef::SamplerRef(SamplerRef&& other): state_(other.state_.take()) {}
auto SamplerRef::operator=(SamplerRef&& other) -> SamplerRef& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}
SamplerRef::SamplerRef(Identity id, SamplerDesc desc, Arc<dyn<rstd::any::Any>> owner)
    : state_(Some(Arc<SamplerState>::make(SamplerState { id, desc, rstd::move(owner) }))) {}
auto BackendAccess::CreateTexture(Identity id, TextureDesc desc, Arc<dyn<rstd::any::Any>> backing,
                                  Arc<dyn<ResourceStatus>> status, AccessState initial,
                                  Box<dyn<rstd::any::Any>> native) -> TextureRef {
    TextureRef result;
    result.state_ = Some(Arc<StorageState>::make(id,
                                                 desc,
                                                 rstd::move(backing),
                                                 Some(rstd::move(status)),
                                                 initial,
                                                 Some(rstd::move(native))));
    return result;
}
bool BackendAccess::SameViewAndLease(const TextureViewRef& a, const TextureViewRef& b) {
    if (! a.state_ || ! b.state_ || ! Arc<ViewState>::ptr_eq(*a.state_, *b.state_) ||
        a.permission_ != b.permission_ || a.version_ != b.version_)
        return false;
    if (! a.pin_) return ! b.pin_;
    return b.pin_ && Arc<dyn<rstd::any::Any>>::ptr_eq(*a.pin_, *b.pin_);
}
TextureUploadPayload::TextureUploadPayload(Arc<ImageView> image): image_(Some(rstd::move(image))) {}
TextureUploadPayload::TextureUploadPayload(rstd::bytes::Bytes bytes): owned_(rstd::move(bytes)) {}
TextureUploadPayload::TextureUploadPayload(Vec<u8> bytes)
    : TextureUploadPayload(rstd::bytes::Bytes::from_vec(rstd::move(bytes))) {}
auto TextureUploadPayload::FromImage(Arc<Image> image, usize slot, usize mip)
    -> Result<TextureUploadPayload, Error> {
    if (! image || image->header.kind != ImageKind::Pixels || slot >= image->slots.len() ||
        mip >= image->slots[slot].mipmaps.len())
        return Err(Error { ErrorKind::Invalid });
    const auto& data = image->slots[slot].mipmaps[mip];
    if (! data.data || data.size <= isize()) return Err(Error { ErrorKind::Invalid });
    return Ok(
        TextureUploadPayload(Arc<ImageView>::make(ImageView { rstd::move(image), slot, mip })));
}
auto TextureUploadPayload::clone() const -> TextureUploadPayload {
    return image_ ? TextureUploadPayload(image_->clone()) : TextureUploadPayload(owned_.clone());
}
auto TextureUpload::clone() const -> TextureUpload {
    return { target, mip, layer, x, y, width, height, row_pitch, slice_pitch, bytes.clone() };
}
auto transfer_layout(Extent size, TextureFormat format, Aspect aspect, TransferRegion region,
                     Serial row_pitch) -> Result<TransferLayout, Error> {
    if (! region.width || ! region.height || region.x >= size.width || region.y >= size.height ||
        region.width > size.width - region.x || region.height > size.height - region.y)
        return Err(Error { ErrorKind::Invalid });
    auto f = format_layout(format, aspect);
    if (! f.block_bytes) return Err(Error { ErrorKind::Invalid });
    if (region.x % f.block_width || region.y % f.block_height ||
        (region.width % f.block_width && region.x + region.width != size.width) ||
        (region.height % f.block_height && region.y + region.height != size.height))
        return Err(Error { ErrorKind::Invalid });
    Serial row   = ((Serial(region.width) + f.block_width - 1) / f.block_width) * f.block_bytes;
    Serial rows  = (Serial(region.height) + f.block_height - 1) / f.block_height;
    Serial pitch = row_pitch ? row_pitch : row;
    if (pitch < row || (rows > 1 && pitch > (~Serial {} - row) / (rows - 1)))
        return Err(Error { ErrorKind::Invalid });
    Serial required = pitch * (rows - 1) + row;
    return Ok(TransferLayout { row, rows, pitch, required });
}
auto validate_upload(const TextureUpload& upload) -> Result<UploadLayout, Error> {
    auto access = upload.target.check_access(true);
    if (access.is_err()) return Err(access.unwrap_err());
    auto& desc  = upload.target.texture().description();
    auto  range = upload.target.description().range;
    if (range.aspect == Aspect::DepthStencil || desc.samples != 1 ||
        ! has(desc.usage, Usage::TransferDestination) || upload.mip >= desc.mip_levels ||
        upload.layer >= desc.layers || upload.mip < range.first_mip ||
        upload.mip - range.first_mip >= range.mip_count || upload.layer < range.first_layer ||
        upload.layer - range.first_layer >= range.layer_count)
        return Err(Error { ErrorKind::Invalid });
    auto layout = transfer_layout(mip_extent(desc, upload.mip),
                                  desc.format,
                                  range.aspect,
                                  { upload.x, upload.y, upload.width, upload.height },
                                  upload.row_pitch);
    if (layout.is_err()) return layout;
    auto required = layout->required_bytes;
    if (required > upload.bytes.len().to_primitive() ||
        (upload.slice_pitch && upload.slice_pitch < required))
        return Err(Error { ErrorKind::Invalid });
    return layout;
}
auto normalize_access(const TextureViewRef& view, Access access, Stages stages, bool discard,
                      const Option<Range>& selection) -> Result<Range, Error> {
    if (! view.valid() || ! Count(stages) || (Count(stages) & ~Count(Stages::All)) ||
        (discard && ! writes(access)))
        return Err(Error { ErrorKind::Invalid });
    Usage required;
    switch (access) {
    case Access::Sampled: required = Usage::Sampled; break;
    case Access::ColorAttachment: required = Usage::ColorAttachment; break;
    case Access::DepthAttachment: required = Usage::DepthAttachment; break;
    case Access::TransferSource: required = Usage::TransferSource; break;
    case Access::TransferDestination: required = Usage::TransferDestination; break;
    case Access::StorageRead:
    case Access::StorageWrite: required = Usage::Storage; break;
    default: return Err(Error { ErrorKind::Invalid });
    }
    if (! has(view.texture().description().usage, required) ||
        ((access == Access::Sampled || access == Access::StorageRead ||
          access == Access::StorageWrite) &&
         (Count(stages) & ~Count(Stages::Shaders))))
        return Err(Error { ErrorKind::Invalid });
    auto range = selection.is_some() ? *selection : view.description().range;
    auto normalized =
        normalize(view.texture().description(),
                  { range.layer_count == 1 ? Dimension::D2 : Dimension::Array2D, range });
    if (normalized.is_err()) return Err(normalized.unwrap_err());
    range                = normalized.unwrap().range;
    auto       visible   = view.description().range;
    const auto supported = access == Access::DepthAttachment
                               ? attachment_aspect(view.texture().description(), visible.aspect)
                               : visible.aspect;
    if ((aspect_mask(range.aspect) & ~aspect_mask(supported)) ||
        (access == Access::Sampled && visible.aspect == Aspect::DepthStencil) ||
        range.first_mip < visible.first_mip || range.first_layer < visible.first_layer ||
        range.first_mip + range.mip_count > visible.first_mip + visible.mip_count ||
        range.first_layer + range.layer_count > visible.first_layer + visible.layer_count)
        return Err(Error { ErrorKind::Invalid });
    return Ok(range);
}
auto normalize_access(const TextureAccess& use) -> Result<Range, Error> {
    return normalize_access(use.view, use.access, use.stages, use.discard, use.range);
}
auto validate_access(const TextureAccess& use) -> Result<Range, Error> {
    auto allowed = use.view.check_access(writes(use.access));
    if (allowed.is_err()) return Err(allowed.unwrap_err());
    return normalize_access(use);
}
SubmissionReceipt::SubmissionReceipt(SharedSubmissionState state): state_(rstd::move(state)) {}
SubmissionReceipt::SubmissionReceipt(const SubmissionReceipt& other)
    : state_(other.state_.clone()) {}
auto SubmissionReceipt::operator=(const SubmissionReceipt& other) -> SubmissionReceipt& {
    if (this != &other) state_ = other.state_.clone();
    return *this;
}
auto SubmissionReceipt::token() const -> Option<SubmissionToken> {
    if (! state_) return None();
    auto state = state_->lock().unwrap();
    return state->status == SubmissionStatus::Submitted && state->token
               ? Some(SubmissionToken(*state->token))
               : None();
}
bool Submission::cancel() {
    if (! valid_ || ! state_) return false;
    auto state = state_->lock().unwrap();
    if (state->status != SubmissionStatus::Recording) return false;
    state->status = SubmissionStatus::Cancelled;
    return true;
}
Submission::Submission(Box<dyn<TextureCommands>> commands)
    : commands_(Some(rstd::move(commands))), state_(SharedSubmissionState::make()) {}
Submission::Submission(Submission&& other)
    : commands_(rstd::move(other.commands_)),
      state_(rstd::move(other.state_)),
      valid_(rstd::exchange(other.valid_, false)) {}
auto Submission::operator=(Submission&& other) -> Submission& {
    if (this != &other) {
        cancel();
        commands_ = rstd::move(other.commands_);
        state_    = rstd::move(other.state_);
        valid_    = rstd::exchange(other.valid_, false);
    }
    return *this;
}
Submission::~Submission() { cancel(); }
void Submission::discard() {
    if (! cancel()) return;
    valid_    = false;
    commands_ = None();
}
auto Submission::receipt() const -> SubmissionReceipt { return SubmissionReceipt(state_.clone()); }
void BackendAccess::Submitted(Submission& work, const SubmissionToken& token) {
    auto state    = work.state_->lock().unwrap();
    state->token  = token.valid() ? Some(SubmissionToken(token)) : None();
    state->status = SubmissionStatus::Submitted;
}
void BackendAccess::Uncertain(Submission& work) {
    work.state_->lock().unwrap()->status = SubmissionStatus::Uncertain;
}
auto ErrorSnapshot::capture(const Error& error) -> ErrorSnapshot {
    return { error.kind, error.native, ErrorDiagnostic::capture(error) };
}

} // namespace vrento::texture
