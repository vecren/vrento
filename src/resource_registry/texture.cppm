export module vrento:resource_registry.texture;
export import :texture.prepare;
import :texture.video_playback;
import :resource;
import :vulkan.texture;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

export namespace vrento::resource_registry
{

struct TextureSlot {
    texture::TextureViewRef view;
    texture::SamplerRef     sampler;
    texture::TextureViewRef attachment_view;
};

struct TextureProducer {
    using Trait                  = TextureProducer;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TextureProducer;
        auto Pump(vulkan::TextureContext& context, double seconds) const
            -> Result<empty, resource::ResourceError> {
            return rstd::trait_call<0>(this, context, seconds);
        }
    };
    template<typename T>
    using Funcs = TraitFuncs<&T::Pump>;
};

enum class ImageReadiness
{
    Allocated,
    Pending,
    Recorded,
    Submitted,
    Complete,
    Uncertain
};

class TextureAllocation {
public:
    explicit TextureAllocation(Vec<TextureSlot> slots, vulkan::ImageSlotsRef native,
                               Option<Arc<dyn<TextureProducer>>> producer = None());

    auto View() const -> vulkan::ImageSlotsRef { return m_native; }
    auto Slots() const -> slice<TextureSlot> { return m_slots.as_slice(); }
    auto SampledBinding(usize slot = usize()) const
        -> Result<vulkan::SampledImageBinding, texture::Error>;
    auto AttachmentBinding(usize slot = usize()) const
        -> Result<vulkan::SampledImageBinding, texture::Error>;
    auto Completion(usize slot = usize()) const -> texture::SubmissionToken;
    auto UploadCompletion() const -> texture::SubmissionToken;
    void MarkPending() const;
    void MarkRecording(const texture::SubmissionReceipt& receipt) const;
    void MarkRecorded() const;
    auto InitialReadiness(Option<texture::SubmissionReceipt> work = None()) const
        -> Result<ImageReadiness, texture::Error>;
    void MarkSubmitted(texture::SubmissionToken completion) const;
    void CancelPending() const;
    auto Pump(vulkan::TextureContext& context, double seconds) const
        -> Result<empty, resource::ResourceError> {
        return m_producer.is_some() ? (*m_producer)->Pump(context, seconds) : Ok(empty {});
    }

private:
    Vec<TextureSlot>                  m_slots;
    vulkan::ImageSlotsRef             m_native;
    Option<Arc<dyn<TextureProducer>>> m_producer;
    struct UploadState {
        texture::SubmissionToken           completion;
        bool                               pending {}, recorded {};
        Option<texture::SubmissionReceipt> receipt;
    };
    rstd::sync::Mutex<UploadState> m_upload;
};

struct TextureUpdateState {
    Option<texture::SubmissionReceipt> receipt;
    bool                               recorded {};
};
struct PreparedTextureUpdate {
    using SharedState = Arc<rstd::sync::Mutex<TextureUpdateState>>;
    Arc<TextureAllocation>      allocation;
    Vec<texture::TextureUpload> uploads;
    bool                        transparent {}, sampled {};
    SharedState                 state { SharedState::make() };
    auto                        Readiness(Option<texture::SubmissionReceipt> work = None()) const
        -> Result<ImageReadiness, texture::Error>;
    auto clone() const -> PreparedTextureUpdate;
    auto Writes() const -> Vec<texture::TextureAccess>;
    auto Record(texture::Submission& work, const vulkan::DeviceSession& session) const
        -> Result<empty, texture::Error>;
};

struct PreparedImageAllocation {
    Arc<TextureAllocation>            allocation;
    Option<vulkan::ImageUploadTicket> upload;
};

struct ProducedTexture {
    Vec<TextureSlot>                  slots;
    Vec<texture::TextureUpload>       uploads;
    Option<Arc<dyn<TextureProducer>>> producer;
};

struct TextureProducerFactory {
    using Trait                  = TextureProducerFactory;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TextureProducerFactory;
        auto Create(vulkan::TextureContext& context, Arc<Image> image,
                    Option<Arc<dyn<VideoPlayback>>> playback) const
            -> Result<ProducedTexture, resource::ResourceError> {
            return rstd::trait_call<0>(this, context, rstd::move(image), rstd::move(playback));
        }
        // Clear preserves producers retained by allocations and in-flight submissions.
        void Clear() const { rstd::trait_call<1>(this); }
        auto Drain(u64 timeout_ns) const -> Result<empty, resource::ResourceError> {
            return rstd::trait_call<2>(this, timeout_ns);
        }
    };
    template<typename T>
    using Funcs = TraitFuncs<&T::Create, &T::Clear, &T::Drain>;
};

struct TexturePrepareBackend {
    using Trait                  = TexturePrepareBackend;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TexturePrepareBackend;
        auto CreateImportedTexture(Arc<Image> image, Option<Arc<dyn<VideoPlayback>>> playback)
            -> Result<PreparedImageAllocation, resource::ResourceError> {
            return rstd::trait_call<0>(this, rstd::move(image), rstd::move(playback));
        }
        auto AllocateTexture(const resource::TextureDefinition& definition, bool transparent)
            -> Result<PreparedImageAllocation, resource::ResourceError> {
            return rstd::trait_call<1>(this, definition, transparent);
        }
        auto InitializeTexture(Arc<TextureAllocation> allocation)
            -> Result<PreparedImageAllocation, resource::ResourceError> {
            return rstd::trait_call<2>(this, rstd::move(allocation));
        }
    };
    template<typename T>
    using Funcs = TraitFuncs<&T::CreateImportedTexture, &T::AllocateTexture, &T::InitializeTexture>;
};

struct TextureUploadPublisher {
    using Trait                  = TextureUploadPublisher;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = TextureUploadPublisher;
        void Reserve() { rstd::trait_call<0>(this); }
        void Submitted(slice<vulkan::ImageUploadTicket> tickets,
                       texture::SubmissionToken         completion) {
            rstd::trait_call<1>(this, tickets, rstd::move(completion));
        }
    };
    template<typename T>
    using Funcs = TraitFuncs<&T::Reserve, &T::Submitted>;
};

} // namespace vrento::resource_registry

export namespace vrento::resource_registry
{

struct TexturePreparationStatistics {
    u64 image_preparations {}, image_reuses {}, target_allocations {};
    u64 shared_upload_bytes {}, pending_bytes {}, peak_pending_bytes {};
    u64 peak_pending_contents {}, peak_upload_batches {}, window_waits {}, window_wait_ns {};
};
class RegistryTextureContext {
    TexturePreparationStatistics statistics_;

public:
    auto                   Statistics() const -> TexturePreparationStatistics;
    static constexpr usize MaxPendingContents { 4 };
    static constexpr usize MaxUploadBatches { 3 };
    explicit RegistryTextureContext(vulkan::TextureContext context);

    auto Context() -> vulkan::TextureContext& { return m_context; }
    auto Context() const -> const vulkan::TextureContext& { return m_context; }
    auto SetProducerFactory(Arc<dyn<TextureProducerFactory>> factory)
        -> Result<empty, resource::ResourceError>;
    void SetUploadPublisher(mut_ref<dyn<TextureUploadPublisher>> publisher) {
        m_publisher = Some(publisher);
    }
    void ClearProducers() {
        if (m_producers) (*m_producers)->Clear();
    }
    auto DrainProducers(u64 timeout) -> Result<empty, resource::ResourceError>;

    // Pixel contents are immutable; publish a new Image for a new revision.
    auto CreateImportedTexture(Arc<Image> image, Option<Arc<dyn<VideoPlayback>>> playback)
        -> Result<PreparedImageAllocation, resource::ResourceError>;

    auto TryPrepareImage(Arc<Image> image) -> Result<bool, resource::ResourceError>;

    auto AllocateTexture(const resource::TextureDefinition& definition, bool transparent)
        -> Result<PreparedImageAllocation, resource::ResourceError>;

    auto InitializeTexture(Arc<TextureAllocation> allocation)
        -> Result<PreparedImageAllocation, resource::ResourceError>;

    bool HasPendingUploads() const { return ! m_pending.is_empty(); }
    auto PendingCount() const -> usize { return m_pending.len(); }
    auto InFlightCount() const -> usize { return m_in_flight.len(); }

    auto PreparePendingUploads(texture::Submission& work)
        -> Result<Vec<PreparedTextureUpdate>, texture::Error>;
    bool RecordPendingUploads(texture::Submission& work);

    bool ConfirmSubmitted(const texture::SubmissionReceipt& receipt,
                          const texture::SubmissionToken&   token);
    void CancelRecording();
    void DiscardPendingUploads();

    auto Poll() -> Result<empty, texture::Error>;

    auto Flush() -> Result<empty, texture::Error>;

    auto WaitWindow() -> Result<empty, texture::Error>;

    auto WaitForUploads(texture::Serial timeout) -> Result<empty, texture::Error>;

private:
    auto PendingBytes() const -> u64;
    struct CachedImage {
        rstd::sync::Weak<Image>           source;
        Arc<TextureAllocation>            allocation;
        Option<vulkan::ImageUploadTicket> ticket;
    };
    Vec<CachedImage> m_images;
    struct Pending {
        vulkan::ImageUploadTicket   ticket;
        Arc<TextureAllocation>      allocation;
        Vec<texture::TextureUpload> uploads;
        bool                        transparent;
    };
    template<rstd::size_t N>
    static auto Failure(const char (&message)[N], Option<texture::Error> source = None())
        -> Result<PreparedImageAllocation, resource::ResourceError> {
        return Err(resource::ResourceError {
            .message = rstd::format("{}", message),
            .source  = source ? Some(resource::ResourceErrorSource::Texture(source.take().unwrap()))
                              : None<resource::ResourceErrorSource>() });
    }
    auto MakeRoom() -> Result<empty, texture::Error>;
    auto Queue(Vec<TextureSlot> slots, Vec<texture::TextureUpload> uploads, bool transparent,
               Option<Arc<dyn<TextureProducer>>> producer = None())
        -> Result<PreparedImageAllocation, resource::ResourceError>;
    auto QueueUpdate(Arc<TextureAllocation> allocation, Vec<texture::TextureUpload> uploads,
                     bool transparent) -> Result<PreparedImageAllocation, resource::ResourceError>;

    vulkan::TextureContext                       m_context;
    Option<Arc<dyn<TextureProducerFactory>>>     m_producers;
    Option<mut_ref<dyn<TextureUploadPublisher>>> m_publisher;
    Vec<Pending>                                 m_pending;
    Vec<texture::SubmissionToken>                m_in_flight;
    Option<texture::SubmissionReceipt>           m_recording;
    Vec<vulkan::ImageUploadTicket>               m_recorded_tickets;
    u64                                          m_next_ticket {};
};
} // namespace vrento::resource_registry

export namespace rstd
{
template<>
struct Impl<vrento::resource_registry::TexturePrepareBackend,
            vrento::resource_registry::RegistryTextureContext>
    : ImplBase<vrento::resource_registry::RegistryTextureContext> {
    auto CreateImportedTexture(sync::Arc<vrento::Image>                      image,
                               Option<sync::Arc<dyn<vrento::VideoPlayback>>> playback)
        -> Result<vrento::resource_registry::PreparedImageAllocation,
                  vrento::resource::ResourceError> {
        return self().CreateImportedTexture(rstd::move(image), rstd::move(playback));
    }
    auto AllocateTexture(const vrento::resource::TextureDefinition& definition, bool transparent)
        -> Result<vrento::resource_registry::PreparedImageAllocation,
                  vrento::resource::ResourceError> {
        return self().AllocateTexture(definition, transparent);
    }
    auto InitializeTexture(sync::Arc<vrento::resource_registry::TextureAllocation> allocation)
        -> Result<vrento::resource_registry::PreparedImageAllocation,
                  vrento::resource::ResourceError> {
        return self().InitializeTexture(rstd::move(allocation));
    }
};
} // namespace rstd
