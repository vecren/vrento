export module vrento:vulkan.texture;
export import :texture;
export import :texture.prepare;
export import :vulkan.device_session;
import :vulkan.graph_probe;
import :vulkan.memory_usage;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;
using rstd::sync::Weak;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;
using rstd::vec::SmallVec;

export namespace vrento::vulkan
{
namespace tex = vrento::texture;

inline auto texture_error(VkResult result) -> tex::Error {
    return { result == VK_ERROR_DEVICE_LOST ? tex::ErrorKind::Lost
             : result == VK_TIMEOUT         ? tex::ErrorKind::Timeout
                                            : tex::ErrorKind::Backend,
             rstd::int32_t(result) };
}
inline auto texture_aspects(tex::Aspect aspect) -> VkImageAspectFlags {
    return VkImageAspectFlags(tex::aspect_mask(aspect));
}
inline auto texture_aspects(TextureFormat format) -> VkImageAspectFlags {
    return tex::format_layout(format).block_bytes ? texture_aspects(tex::format_aspect(format)) : 0;
}
auto texture_stages(tex::Stages stages) -> VkPipelineStageFlags;
struct NativeAccess {
    VkImageLayout        layout { VK_IMAGE_LAYOUT_UNDEFINED };
    VkAccessFlags        access {};
    VkPipelineStageFlags stages { VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT };
    rstd::uint32_t       queue_family { VK_QUEUE_FAMILY_IGNORED };
    rstd::uint32_t       released_from { VK_QUEUE_FAMILY_IGNORED };
    VkImageLayout        release_old_layout { VK_IMAGE_LAYOUT_UNDEFINED };
    friend bool          operator==(const NativeAccess&, const NativeAccess&) = default;
};
auto native_access(tex::AccessState state, tex::Aspect aspect = tex::Aspect::Color) -> NativeAccess;
auto image_usage(tex::Usage usage) -> VkImageUsageFlags;
struct NativeTextureStates {
    // The slot belongs to the recording named by the enclosing texture access state.
    SmallVec<NativeAccess, 1> states;
    usize                     recording_slot {};
    NativeTextureStates(tex::Count subresources, NativeAccess initial);
};
inline auto native_states(tex::StorageAccess& access) -> NativeTextureStates& {
    return *rstd::any::downcast_mut<NativeTextureStates>(access.backend->deref_mut()).unwrap();
}
struct NativeTexture {
    DeviceSession                    session;
    vvk::AllocatedImage              image;
    VkImage                          borrowed {};
    Option<Arc<dyn<rstd::any::Any>>> external;
    Atomic<bool>                     uncertain {};
    NativeTexture(DeviceSession s, vvk::AllocatedImage value)
        : session(rstd::move(s)), image(rstd::move(value)) {}
    NativeTexture(DeviceSession s, VkImage value, Arc<dyn<rstd::any::Any>> owner)
        : session(rstd::move(s)), borrowed(value), external(Some(rstd::move(owner))) {}
    bool is_uncertain() const { return uncertain.load(Ordering::Acquire); }
    void mark_uncertain() const { uncertain.store(true, Ordering::Release); }
};
struct TextureDeviceStatus {
    DeviceSession            session;
    Arc<dyn<rstd::any::Any>> texture;
    auto                     Check() const -> Result<empty, tex::Error> {
        if (session.lost()) return Err(tex::Error { tex::ErrorKind::Lost, VK_ERROR_DEVICE_LOST });
        if (rstd::any::downcast_ref<NativeTexture>(texture.deref()).unwrap()->is_uncertain())
            return Err(tex::Error { tex::ErrorKind::Closed });
        return Ok(empty {});
    }
};
struct NativeView {
    DeviceSession         session;
    vvk::ImageView        view, attachment;
    VkExtent2D            extent;
    VkFormat              format;
    VkSampleCountFlagBits samples;
    tex::Aspect           attachment_aspect;
    auto attachment_handle() const -> VkImageView { return attachment ? *attachment : *view; }
};
struct NativeSampler {
    DeviceSession session;
    vvk::Sampler  sampler;
    NativeSampler(DeviceSession s, vvk::Sampler v)
        : session(rstd::move(s)), sampler(rstd::move(v)) {}
};
auto native_texture_status(const tex::TextureRef& texture, const NativeTexture& native)
    -> Result<empty, tex::Error>;
auto checked_native_texture(const tex::TextureRef& texture)
    -> Result<ref<NativeTexture>, tex::Error>;
inline auto native_image(const NativeTexture& texture) -> VkImage {
    return texture.borrowed ? texture.borrowed : texture.image.handle();
}
auto native_texture(const tex::TextureRef& texture) -> Result<VkImage, tex::Error>;
auto checked_native_view(const tex::TextureViewRef& view) -> Result<ref<NativeView>, tex::Error>;
auto native_view(const tex::TextureViewRef& view) -> Result<VkImageView, tex::Error>;
auto native_attachment_view(const tex::TextureViewRef& view) -> Result<VkImageView, tex::Error>;
auto native_sampler(const tex::SamplerRef& sampler) -> Result<VkSampler, tex::Error>;
struct SampledImageBinding {
    ImageParameters       image;
    VkImageLayout         layout;
    tex::TextureViewRef   view;
    tex::SamplerRef       sampler;
    VkFormat              format;
    VkSampleCountFlagBits samples;
};
auto sampled_image(const tex::TextureViewRef& view, const tex::SamplerRef& sampler)
    -> Result<SampledImageBinding, tex::Error>;
auto attachment_image(const tex::TextureViewRef& view) -> Result<SampledImageBinding, tex::Error>;
struct QueueSignal {
    DeviceSession                     session;
    vvk::Semaphore                    semaphore;
    PFN_vkGetSemaphoreCounterValueKHR counter {};
    PFN_vkWaitSemaphoresKHR           wait {};
    tex::Serial                       identity {};
    QueueParameters                   queue;
    vvk::CommandPool                  pool;
    QueueSignal(DeviceSession s, tex::Serial id, QueueParameters selected)
        : session(rstd::move(s)), identity(id), queue(selected) {}
    auto value() const -> Result<tex::Serial, tex::Error>;
};
struct SubmissionFence {
    DeviceSession                    session;
    vvk::Fence                       owned;
    VkFence                          borrowed {};
    Option<Arc<dyn<rstd::any::Any>>> owner;
    Atomic<bool>                     completed {};
    explicit SubmissionFence(DeviceSession value): session(rstd::move(value)) {}
    auto handle() const -> VkFence { return borrowed ? borrowed : *owned; }
    auto Poll() const -> Result<bool, tex::Error>;
    auto Wait(tex::Serial timeout) const -> Result<empty, tex::Error>;
};
struct TextureCompletion {
    Arc<QueueSignal>     signal;
    tex::Serial          value;
    Arc<SubmissionFence> fence;
    auto                 IdentityValue() const -> tex::Identity {
        return { signal->session.epoch(), signal->session.epoch(), signal->identity };
    }
    auto Value() const -> tex::Serial { return value; }
    auto Poll() const -> Result<bool, tex::Error>;
    auto Backend() const -> ref<dyn<rstd::any::Any>>;
};
struct ExternalCompletion {
    DeviceSession                     session;
    PFN_vkGetSemaphoreCounterValueKHR counter;
    VkSemaphore                       semaphore;
    tex::Serial                       value;
    Arc<dyn<rstd::any::Any>>          owner;
    auto                              IdentityValue() const -> tex::Identity {
        return { session.epoch(),
                 session.epoch(),
                 tex::Serial(reinterpret_cast<rstd::uintptr_t>(semaphore)) };
    }
    auto Value() const -> tex::Serial { return value; }
    auto Poll() const -> Result<bool, tex::Error>;
    auto Backend() const -> ref<dyn<rstd::any::Any>>;
};
struct TextureImport {
    VkDevice                 device;
    VkImage                  image;
    tex::TextureDesc         description;
    tex::AccessState         initial;
    rstd::uint32_t           queue_family;
    Arc<dyn<rstd::any::Any>> owner;
    tex::SubmissionToken     ready;
    Option<NativeAccess>     native_initial;
};
enum class NativeSemaphoreKind
{
    Binary,
    Timeline
};
struct NativeSemaphoreWait {
    VkDevice                 device {};
    VkSemaphore              semaphore {};
    NativeSemaphoreKind      kind { NativeSemaphoreKind::Binary };
    tex::Serial              value {};
    VkPipelineStageFlags     stages { VK_PIPELINE_STAGE_ALL_COMMANDS_BIT };
    Arc<dyn<rstd::any::Any>> owner;
};
struct NativeSemaphoreSignal {
    VkDevice                 device {};
    VkSemaphore              semaphore {};
    NativeSemaphoreKind      kind { NativeSemaphoreKind::Binary };
    tex::Serial              value {};
    Arc<dyn<rstd::any::Any>> owner;
};
// Poll the context after host fence completion, before resetting or reusing that fence.
struct NativeFence {
    VkDevice                 device {};
    VkFence                  fence {};
    Arc<dyn<rstd::any::Any>> owner;
};
struct ProducerTarget {
    ImageParameters      image;
    NativeAccess         initial, final;
    tex::SubmissionToken dependency;
};
struct ProducerWriteDesc {
    tex::TextureViewRef      view;
    tex::AccessState         final { tex::Access::Sampled, tex::Stages::Fragment };
    Option<NativeAccess>     native_final;
    Arc<dyn<rstd::any::Any>> owner;
};
struct ProducerReservation {
    DeviceSession            session;
    tex::TextureViewRef      view;
    ProducerTarget           target;
    tex::AccessState         final;
    Arc<dyn<rstd::any::Any>> owner;
    tex::Serial              identity;
    Atomic<bool>             active { true };
    Atomic<bool>             uncertain {};
    ProducerReservation(DeviceSession s, ProducerWriteDesc desc, ProducerTarget value,
                        tex::Serial id)
        : session(rstd::move(s)),
          view(rstd::move(desc.view)),
          target(rstd::move(value)),
          final(desc.final),
          owner(rstd::move(desc.owner)),
          identity(id) {}
    ~ProducerReservation() {
        if (uncertain.load(Ordering::Acquire)) {
            auto result = session.wait_idle();
            if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
                rstd::panic("cannot retire uncertain texture producer");
        }
        release();
    }
    void release_locked(tex::StorageAccess& access) const {
        if (active.exchange(false, Ordering::Relaxed) && access.recording == identity)
            access.recording = 0;
    }
    void release() const {
        auto access = tex::BackendAccess::Lock(view.texture());
        release_locked(*access);
    }
};
class TextureContext;
class ProducerWrite {
    Arc<ProducerReservation> reservation_;
    friend class TextureContext;
    explicit ProducerWrite(Arc<ProducerReservation> value): reservation_(rstd::move(value)) {}

public:
    ProducerWrite(const ProducerWrite&)                    = delete;
    auto operator=(const ProducerWrite&) -> ProducerWrite& = delete;
    ProducerWrite(ProducerWrite&&)                         = default;
    auto operator=(ProducerWrite&&) -> ProducerWrite&      = default;
    auto target() const -> const ProducerTarget& { return reservation_->target; }
    bool active() const {
        if (! reservation_) return false;
        auto lock = tex::BackendAccess::Lock(reservation_->view.texture());
        return reservation_->active.load(Ordering::Relaxed);
    }
    void cancel() {
        if (reservation_) reservation_->release();
    }
    // Use this instead of cancellation if the producer may have submitted work.
    void uncertain() {
        if (! reservation_) return;
        auto lock = tex::BackendAccess::Lock(reservation_->view.texture());
        if (! reservation_->active.load(Ordering::Relaxed)) return;
        reservation_->uncertain.store(true, Ordering::Release);
        auto backing = tex::BackendAccess::Storage(reservation_->view.texture())->backing.deref();
        rstd::any::downcast_ref<NativeTexture>(backing).unwrap()->mark_uncertain();
    }
};
struct NativeSubmission {
    using Trait                  = NativeSubmission;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = NativeSubmission;
        auto AttachWait(tex::Submission& work, NativeSemaphoreWait wait)
            -> Result<empty, tex::Error> {
            return rstd::trait_call<0>(this, work, rstd::move(wait));
        }
        auto AttachSignal(tex::Submission& work, NativeSemaphoreSignal signal)
            -> Result<empty, tex::Error> {
            return rstd::trait_call<1>(this, work, rstd::move(signal));
        }
        auto AttachFence(tex::Submission& work, NativeFence fence) -> Result<empty, tex::Error> {
            return rstd::trait_call<2>(this, work, rstd::move(fence));
        }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::AttachWait, &T::AttachSignal, &T::AttachFence>;
};
struct TextureInterop {
    using Trait                  = TextureInterop;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TextureInterop;
        auto ImportTexture(TextureImport desc) -> Result<tex::TextureRef, tex::Error> {
            return rstd::trait_call<0>(this, rstd::move(desc));
        }
        auto ImportDependency(VkSemaphore semaphore, tex::Serial value,
                              Arc<dyn<rstd::any::Any>> owner)
            -> Result<tex::SubmissionToken, tex::Error> {
            return rstd::trait_call<1>(this, semaphore, value, rstd::move(owner));
        }
        auto BeginProducerWrite(ProducerWriteDesc desc) -> Result<ProducerWrite, tex::Error> {
            return rstd::trait_call<2>(this, rstd::move(desc));
        }
        auto CommitProducerWrite(ProducerWrite& write, tex::SubmissionToken completion)
            -> Result<empty, tex::Error> {
            return rstd::trait_call<3>(this, write, rstd::move(completion));
        }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::ImportTexture, &T::ImportDependency, &T::BeginProducerWrite,
                                   &T::CommitProducerWrite>;
};
inline auto next_texture_identity(const DeviceSession& session) -> tex::Identity {
    static tex::Serial next { 1 };
    auto               resource = __atomic_fetch_add(&next, tex::Serial(1), __ATOMIC_RELAXED);
    if (! resource) rstd::panic("texture identity exhausted");
    return { session.epoch(), session.epoch(), resource };
}
inline auto next_texture_recording() -> tex::Serial {
    static tex::Serial next { 1 };
    auto               result = __atomic_fetch_add(&next, tex::Serial(1), __ATOMIC_RELAXED);
    if (! result) rstd::panic("texture recording identity exhausted");
    return result;
}
struct NativeWait {
    VkSemaphore          semaphore {};
    tex::Serial          value {};
    VkPipelineStageFlags stages {};
};
auto dependency_wait(const DeviceSession& session, const tex::SubmissionToken& token,
                     tex::Stages stages) -> Result<NativeWait, tex::Error>;
class GraphTextureBinding;
class TextureRecording;
struct TextureReadReservation {
    tex::TextureRef texture;
    Atomic<bool>    active { true };
    bool            native_only;
    TextureReadReservation(tex::TextureRef value, bool native, tex::StorageAccess& storage);
    ~TextureReadReservation();
    void release_locked(tex::StorageAccess& storage) const;
    void release() const;

private:
    tex::Serial         revision_;
    mutable tex::Serial attached_recording_ {};
    friend class GraphTextureBinding;
    friend auto attach_prepared_texture_read(TextureRecording&, const Arc<TextureReadReservation>&)
        -> Result<empty, tex::Error>;
    friend auto reserve_texture_read(const DeviceSession&, const tex::TextureViewRef&)
        -> Result<Arc<TextureReadReservation>, tex::Error>;
    static auto reserve(const DeviceSession& session, const tex::TextureViewRef& view,
                        const NativeTexture* native)
        -> Result<Arc<TextureReadReservation>, tex::Error>;
};
auto reserve_texture_read(const DeviceSession& session, const tex::TextureViewRef& view)
    -> Result<Arc<TextureReadReservation>, tex::Error>;
auto import_dependency(const DeviceSession& session, VkSemaphore semaphore, tex::Serial value,
                       Arc<dyn<rstd::any::Any>> owner) -> Result<tex::SubmissionToken, tex::Error>;
struct TextureRead {
    tex::TextureViewRef         view;
    VkImageView                 native {};
    tex::SubmissionToken        dependency;
    tex::Stages                 stages { tex::Stages::Fragment };
    Arc<TextureReadReservation> reservation;
};
auto validate_sampled_texture(const DeviceSession& session, const tex::TextureViewRef& view,
                              tex::Stages stages, bool linear = false)
    -> Result<VkImageView, tex::Error>;
auto prepare_texture_read(const DeviceSession& session, tex::TextureViewRef view,
                          tex::Stages stages, bool linear = false)
    -> Result<TextureRead, tex::Error>;
auto commit_texture_read(const TextureRead& read, const tex::SubmissionToken& completion)
    -> Result<empty, tex::Error>;
void cancel_texture_read(const TextureRead& read);
struct RecordingTexture {
    tex::TextureRef               texture;
    SmallVec<tex::AccessState, 1> states;
    SmallVec<NativeAccess, 1>     native_states;
    Option<usize>                 last_retained_view;
    bool                          last_view_can_write {};
    bool                          written {};
};
struct RecordingDependency {
    tex::SubmissionToken token;
    tex::Stages          stages;
};
struct NativeSubmissionParticipant {
    using Trait                  = NativeSubmissionParticipant;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = NativeSubmissionParticipant;
        void Commit(tex::SubmissionToken token) const {
            rstd::trait_call<0>(this, rstd::move(token));
        }
        void Uncertain() const { rstd::trait_call<1>(this); }
        void Cancel() const { rstd::trait_call<2>(this); }
    };
    template<typename T>
    using Funcs = TraitFuncs<&T::Commit, &T::Uncertain, &T::Cancel>;
};
class GraphBindings;
class TextureRecording {
    friend class GraphBindings;
    friend class PreparedGraphProgram;
    void reserve_graph(usize texture_slots, usize read_slots);
    struct AccessUse {
        const tex::TextureViewRef& view;
        tex::Access                access;
        tex::Stages                stages;
        bool                       discard;
        Option<tex::Range>         range;
        bool                       require_contents;
    };
    Option<usize> last_texture_;

    auto FindTextureLocked(tex::StorageAccess& storage) const -> Option<usize> {
        return storage.recording == identity ? Some(usize(native_states(storage).recording_slot))
                                             : None();
    }
    bool same_retained_view(const RecordingTexture& entry, const tex::TextureViewRef& view) const {
        return entry.last_retained_view &&
               tex::BackendAccess::SameViewAndLease(views[*entry.last_retained_view], view);
    }

public:
    Arc<QueueSignal>                 signal;
    VkCommandBuffer                  command {};
    tex::Serial                      identity {};
    bool                             submitted {}, uncertain {};
    ImageUploadManager               uploads;
    RecordedImageUploads             recorded_images;
    Vec<RecordingTexture>            textures;
    Vec<tex::TextureViewRef>         views;
    Vec<tex::SamplerRef>             samplers;
    Vec<RecordingDependency>         dependencies;
    Vec<Arc<TextureReadReservation>> prepared_reads;
    Vec<Box<dyn<rstd::any::Any>>>    retained;
    Vec<ImageUploadBatchLease>       upload_leases;
    Vec<NativeSemaphoreWait>         native_waits;
    Vec<NativeSemaphoreSignal>       native_signals;
    Option<NativeFence>              fence;
    Option<Arc<SubmissionFence>>     completion_fence;
    struct SurfaceAccess {
        FrameSurfaceLease        lease;
        NativeAccess             state;
        Arc<dyn<rstd::any::Any>> owner;
        bool                     released {};
    };
    Vec<SurfaceAccess>                         surfaces;
    Vec<Arc<dyn<NativeSubmissionParticipant>>> participants;
    TextureRecording(Arc<QueueSignal> s, tex::Serial id);
    ~TextureRecording();
    auto FlushUploads() -> Result<empty, tex::Error>;

private:
    auto record_access(const AccessUse& use, tex::TextureViewRef* owned_view,
                       const NativeTexture* backing, bool emit_barrier,
                       Option<NativeAccess> final = None(), bool handoff = false)
        -> Result<empty, tex::Error>;

    auto record_graph_access(const tex::TextureViewRef& view, const NativeTexture& native,
                             tex::AccessState target, tex::Range range, bool require_contents)
        -> Result<empty, tex::Error>;

public:
    auto RecordAccess(tex::TextureAccess use, bool emit_barrier,
                      Option<NativeAccess> final = None(), bool handoff = false)
        -> Result<empty, tex::Error>;
    auto UseTexture(tex::TextureAccess use) -> Result<empty, tex::Error>;
    auto DiscardContents(const tex::TextureViewRef& view) -> Result<empty, tex::Error>;
    auto RecordFinalState(tex::TextureAccess use) -> Result<empty, tex::Error>;
    auto RecordNativeAccess(tex::TextureAccess use, NativeAccess state)
        -> Result<empty, tex::Error>;
    auto Upload(tex::TextureUpload upload) -> Result<empty, tex::Error>;
    auto UseSampledView(tex::TextureViewRef view, tex::SamplerRef sampler, tex::Stages stages)
        -> Result<empty, tex::Error>;
    auto Wait(tex::SubmissionToken token, tex::Stages stages) -> Result<empty, tex::Error>;
    void Retain(Box<dyn<rstd::any::Any>> owner);
    auto Backend() -> mut_ref<dyn<rstd::any::Any>>;
};
struct NativeQueueSubmit {
    using Trait                  = NativeQueueSubmit;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = NativeQueueSubmit;
        auto Submit(const vvk::Queue& queue, const VkSubmitInfo& info, VkFence fence) const
            -> VkResult {
            return rstd::trait_call<0>(this, queue, info, fence);
        }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::Submit>;
};
struct TextureRecordingReceiver {
    Box<TextureRecording> state;
};
// Context and recording operations stay on one owner; resource references may cross threads.
class TextureContext {
    Arc<QueueSignal>                    signal_;
    Option<Box<dyn<NativeQueueSubmit>>> submitter_;
    Vec<tex::Submission>                pending_;
    Vec<tex::Serial>                    pending_values_;
    Vec<Weak<tex::ViewState>>           views_;
    Vec<tex::SamplerRef>                samplers_;
    struct ProducerPending {
        Arc<ProducerReservation> reservation;
        tex::SubmissionToken     completion;
    };
    Vec<ProducerPending> producers_;
    Vec<bool>            ready_producers_;
    tex::Serial          next_submission_ {};
    bool                 failed_ {};
    explicit TextureContext(Arc<QueueSignal> signal, Option<Box<dyn<NativeQueueSubmit>>> submitter)
        : signal_(rstd::move(signal)), submitter_(rstd::move(submitter)) {}

public:
    TextureContext(const TextureContext&)                    = delete;
    auto operator=(const TextureContext&) -> TextureContext& = delete;
    TextureContext(TextureContext&&)                         = default;
    auto operator=(TextureContext&&) -> TextureContext&      = delete;
    ~TextureContext();
    static auto create(DeviceSession                       session,
                       Option<Box<dyn<NativeQueueSubmit>>> submitter = None())
        -> Result<TextureContext, tex::Error>;
    static auto create_on_queue(DeviceSession session, QueueParameters queue,
                                Option<Box<dyn<NativeQueueSubmit>>> submitter = None())
        -> Result<TextureContext, tex::Error>;
    auto session() const -> const DeviceSession& { return signal_->session; }
    auto queue() const -> const QueueParameters& { return signal_->queue; }
    auto QuerySupport(const tex::TextureDesc& desc) const -> Result<empty, tex::Error>;
    auto CreateTexture(const tex::TextureDesc& desc) -> Result<tex::TextureRef, tex::Error>;
    auto SetMemoryPurpose(const tex::TextureRef& texture, tex::TextureMemoryPurpose purpose) const
        -> Result<empty, tex::Error>;
    auto CreateView(const tex::TextureRef& texture, tex::ViewDesc desc)
        -> Result<tex::TextureViewRef, tex::Error>;
    auto CreateSampler(const tex::SamplerDesc& desc) -> Result<tex::SamplerRef, tex::Error>;
    auto ImportTexture(TextureImport desc) -> Result<tex::TextureRef, tex::Error>;
    auto ImportDependency(VkSemaphore semaphore, tex::Serial value, Arc<dyn<rstd::any::Any>> owner)
        -> Result<tex::SubmissionToken, tex::Error>;
    auto AttachWait(tex::Submission& work, NativeSemaphoreWait wait) -> Result<empty, tex::Error>;
    auto AttachSignal(tex::Submission& work, NativeSemaphoreSignal signal)
        -> Result<empty, tex::Error>;
    auto AttachFence(tex::Submission& work, NativeFence fence) -> Result<empty, tex::Error>;
    auto BeginProducerWrite(ProducerWriteDesc desc) -> Result<ProducerWrite, tex::Error>;
    auto CommitProducerWrite(ProducerWrite& write, tex::SubmissionToken completion)
        -> Result<empty, tex::Error>;
    auto Begin() -> Result<tex::Submission, tex::Error>;
    auto Submit(tex::Submission work) -> Result<tex::SubmissionToken, tex::Error>;
    auto Poll() -> Result<empty, tex::Error>;
    bool hasPendingSubmissions() const { return ! pending_.is_empty() || ! producers_.is_empty(); }
    auto wait(const tex::SubmissionToken& token, tex::Serial timeout = 5'000'000'000)
        -> Result<empty, tex::Error>;
};
auto texture_recording(tex::Submission& work, const DeviceSession& session)
    -> Result<mut_ref<TextureRecording>, tex::Error>;
auto texture_recorded_in(tex::Submission& work, const DeviceSession& session,
                         const tex::TextureViewRef& view) -> Result<bool, tex::Error>;
auto native_recording(tex::Submission& work, const DeviceSession& session)
    -> Result<VkCommandBuffer, tex::Error>;
auto native_queue(tex::Submission& work, const DeviceSession& session)
    -> Result<QueueParameters, tex::Error>;
auto release_texture(tex::Submission& work, const DeviceSession& session, tex::TextureAccess use,
                     rstd::uint32_t destination) -> Result<empty, tex::Error>;
auto discard_texture_contents(tex::Submission& work, const DeviceSession& session,
                              const tex::TextureViewRef& view) -> Result<empty, tex::Error>;
auto attach_prepared_texture_read(TextureRecording&                  recording,
                                  const Arc<TextureReadReservation>& reservation)
    -> Result<empty, tex::Error>;
auto attach_prepared_texture_read(tex::Submission& work, const DeviceSession& session,
                                  const Arc<TextureReadReservation>& reservation)
    -> Result<empty, tex::Error>;
auto native_command_recording(tex::Submission& work, const DeviceSession& session)
    -> Result<vvk::CommandBuffer, tex::Error>;
class TextureMipmapProgram {
    DeviceSession       session_;
    tex::TextureViewRef view_;
    tex::Range          range_;
    VkImage             image_;
    TextureMipmapProgram(DeviceSession session, tex::TextureViewRef view, tex::Range range,
                         VkImage image)
        : session_(rstd::move(session)), view_(rstd::move(view)), range_(range), image_(image) {}

public:
    static auto prepare(DeviceSession session, tex::TextureViewRef view,
                        Option<tex::Range> selection = None())
        -> Result<TextureMipmapProgram, tex::Error>;
    auto record(tex::Submission& work) const -> Result<empty, tex::Error>;
};
auto generate_texture_mipmaps(tex::Submission& work, const DeviceSession& session,
                              tex::TextureViewRef view, Option<tex::Range> selection = None())
    -> Result<empty, tex::Error>;
auto RecordFinalState(tex::Submission& work, const DeviceSession& session,
                      tex::TextureAccess access) -> Result<empty, tex::Error>;
auto RecordNativeAccess(tex::Submission& work, const DeviceSession& session,
                        tex::TextureAccess access, NativeAccess state) -> Result<empty, tex::Error>;
auto AcquireTexture(tex::Submission& work, const DeviceSession& session, tex::TextureAccess access)
    -> Result<empty, tex::Error>;
auto ReleaseTexture(tex::Submission& work, const DeviceSession& session, tex::TextureAccess access,
                    NativeAccess external) -> Result<empty, tex::Error>;
void record_surface_barrier(TextureRecording& recording, const FrameSurfaceLease& lease,
                            NativeAccess source, NativeAccess destination);
auto recordAcquire(tex::Submission& work, const DeviceSession& session,
                   const FrameSurfaceLease& lease, Arc<dyn<rstd::any::Any>> owner,
                   NativeAccess target = native_access({ tex::Access::ColorAttachment,
                                                         tex::Stages::Color }))
    -> Result<empty, tex::Error>;
auto recordSurfaceDependency(tex::Submission& work, const DeviceSession& session,
                             const FrameSurfaceLease& lease) -> Result<empty, tex::Error>;
auto recordSurfaceAccess(tex::Submission& work, const DeviceSession& session,
                         const FrameSurfaceLease& lease, Arc<dyn<rstd::any::Any>> owner,
                         NativeAccess target) -> Result<empty, tex::Error>;
auto recordSurfaceFinalState(tex::Submission& work, const DeviceSession& session,
                             const FrameSurfaceLease& lease, NativeAccess state)
    -> Result<empty, tex::Error>;
auto recordRelease(tex::Submission& work, const DeviceSession& session,
                   const FrameSurfaceLease& lease) -> Result<empty, tex::Error>;
} // namespace vrento::vulkan

namespace vrento::vulkan::detail
{
auto flushed_recording(tex::Submission& work, const DeviceSession& session)
    -> Result<mut_ref<TextureRecording>, tex::Error>;
}

export namespace rstd
{

template<>
struct Impl<vrento::texture::ResourceStatus, vrento::vulkan::TextureDeviceStatus>
    : ImplBase<vrento::vulkan::TextureDeviceStatus> {
    auto Check() const -> Result<empty, vrento::texture::Error> { return self().Check(); }
};
template<>
struct Impl<vrento::texture::Dependency, vrento::vulkan::TextureCompletion>
    : ImplBase<vrento::vulkan::TextureCompletion> {
    auto IdentityValue() const -> vrento::texture::Identity { return self().IdentityValue(); }
    auto Value() const -> vrento::texture::Serial { return self().Value(); }
    auto Poll() const -> Result<bool, vrento::texture::Error> { return self().Poll(); }
    auto Backend() const -> ref<dyn<rstd::any::Any>> { return self().Backend(); }
};
template<>
struct Impl<vrento::texture::Dependency, vrento::vulkan::ExternalCompletion>
    : ImplBase<vrento::vulkan::ExternalCompletion> {
    auto IdentityValue() const -> vrento::texture::Identity { return self().IdentityValue(); }
    auto Value() const -> vrento::texture::Serial { return self().Value(); }
    auto Poll() const -> Result<bool, vrento::texture::Error> { return self().Poll(); }
    auto Backend() const -> ref<dyn<rstd::any::Any>> { return self().Backend(); }
};
template<>
struct Impl<vrento::texture::TextureCommands, vrento::vulkan::TextureRecordingReceiver>
    : ImplBase<vrento::vulkan::TextureRecordingReceiver> {
    auto Upload(vrento::texture::TextureUpload u) -> Result<empty, vrento::texture::Error> {
        return self().state->Upload(rstd::move(u));
    }
    auto UseTexture(vrento::texture::TextureAccess a) -> Result<empty, vrento::texture::Error> {
        return self().state->UseTexture(rstd::move(a));
    }
    auto UseSampledView(vrento::texture::TextureViewRef v, vrento::texture::SamplerRef s,
                        vrento::texture::Stages stages) -> Result<empty, vrento::texture::Error> {
        return self().state->UseSampledView(rstd::move(v), rstd::move(s), stages);
    }
    void Retain(Box<dyn<rstd::any::Any>> owner) { self().state->Retain(rstd::move(owner)); }
    auto Wait(vrento::texture::SubmissionToken token, vrento::texture::Stages stages)
        -> Result<empty, vrento::texture::Error> {
        return self().state->Wait(rstd::move(token), stages);
    }
    auto Backend() -> mut_ref<dyn<rstd::any::Any>> { return self().state->Backend(); }
};
template<>
struct Impl<vrento::vulkan::TextureInterop, vrento::vulkan::TextureContext>
    : ImplBase<vrento::vulkan::TextureContext> {
    auto ImportTexture(vrento::vulkan::TextureImport desc)
        -> Result<vrento::texture::TextureRef, vrento::texture::Error> {
        return self().ImportTexture(rstd::move(desc));
    }
    auto ImportDependency(VkSemaphore semaphore, vrento::texture::Serial value,
                          rstd::sync::Arc<dyn<rstd::any::Any>> owner)
        -> Result<vrento::texture::SubmissionToken, vrento::texture::Error> {
        return self().ImportDependency(semaphore, value, rstd::move(owner));
    }
    auto BeginProducerWrite(vrento::vulkan::ProducerWriteDesc desc)
        -> Result<vrento::vulkan::ProducerWrite, vrento::texture::Error> {
        return self().BeginProducerWrite(rstd::move(desc));
    }
    auto CommitProducerWrite(vrento::vulkan::ProducerWrite&   write,
                             vrento::texture::SubmissionToken completion)
        -> Result<empty, vrento::texture::Error> {
        return self().CommitProducerWrite(write, rstd::move(completion));
    }
};
template<>
struct Impl<vrento::texture::TextureDevice, vrento::vulkan::TextureContext>
    : ImplBase<vrento::vulkan::TextureContext> {
    auto QuerySupport(const vrento::texture::TextureDesc& d) const
        -> Result<empty, vrento::texture::Error> {
        return self().QuerySupport(d);
    }
    auto CreateTexture(const vrento::texture::TextureDesc& d)
        -> Result<vrento::texture::TextureRef, vrento::texture::Error> {
        return self().CreateTexture(d);
    }
    auto CreateView(const vrento::texture::TextureRef& t, vrento::texture::ViewDesc d)
        -> Result<vrento::texture::TextureViewRef, vrento::texture::Error> {
        return self().CreateView(t, d);
    }
    auto CreateSampler(const vrento::texture::SamplerDesc& d)
        -> Result<vrento::texture::SamplerRef, vrento::texture::Error> {
        return self().CreateSampler(d);
    }
};
template<>
struct Impl<vrento::vulkan::NativeSubmission, vrento::vulkan::TextureContext>
    : ImplBase<vrento::vulkan::TextureContext> {
    auto AttachWait(vrento::texture::Submission& work, vrento::vulkan::NativeSemaphoreWait wait)
        -> Result<empty, vrento::texture::Error> {
        return self().AttachWait(work, rstd::move(wait));
    }
    auto AttachSignal(vrento::texture::Submission&          work,
                      vrento::vulkan::NativeSemaphoreSignal signal)
        -> Result<empty, vrento::texture::Error> {
        return self().AttachSignal(work, rstd::move(signal));
    }
    auto AttachFence(vrento::texture::Submission& work, vrento::vulkan::NativeFence fence)
        -> Result<empty, vrento::texture::Error> {
        return self().AttachFence(work, rstd::move(fence));
    }
};
template<>
struct Impl<vrento::texture::SubmissionQueue, vrento::vulkan::TextureContext>
    : ImplBase<vrento::vulkan::TextureContext> {
    auto Begin() -> Result<vrento::texture::Submission, vrento::texture::Error> {
        return self().Begin();
    }
    auto Submit(vrento::texture::Submission work)
        -> Result<vrento::texture::SubmissionToken, vrento::texture::Error> {
        return self().Submit(rstd::move(work));
    }
    auto Poll() -> Result<empty, vrento::texture::Error> { return self().Poll(); }
};
} // namespace rstd
