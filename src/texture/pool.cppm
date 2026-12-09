export module vrento:texture.pool;
export import :texture.core;
import rstd;

export namespace vrento::texture
{
struct PoolStats {
    Count  capacity {}, available {}, writing {}, pending {}, leased {};
    Serial acquired {}, published {}, cancelled {}, busy {};
    bool   closed {}, failed {};
};
// Device creation uses its context owner; published leases may be released on other threads.
class TexturePool {
    struct Slot;
    struct State;
    struct WritePin;
    struct ReadPin;
    using SharedState = Arc<rstd::sync::Mutex<State>>;
    SharedState state_;
    explicit TexturePool(SharedState state);

public:
    class Write {
        Arc<WritePin> pin_;
        explicit Write(Arc<WritePin> pin);
        friend class TexturePool;

    public:
        Write(const Write&)                    = delete;
        auto operator=(const Write&) -> Write& = delete;
        Write(Write&&) noexcept;
        auto operator=(Write&&) noexcept -> Write&;
        ~Write();
        auto view() const -> TextureViewRef;
        void cancel();
        bool valid() const;
    };
    TexturePool(const TexturePool&)                    = delete;
    auto operator=(const TexturePool&) -> TexturePool& = delete;
    TexturePool(TexturePool&&) noexcept;
    auto operator=(TexturePool&& other) -> TexturePool&;
    ~TexturePool();
    static auto create(mut_ref<dyn<TextureDevice>> device, TextureDesc desc, Count capacity = 3)
        -> Result<TexturePool, Error>;
    auto acquire() -> Result<Write, Error>;
    auto publish(Write write, SubmissionToken submitted) -> Result<TextureViewRef, Error>;
    auto stats() const -> PoolStats;
    void close();
};
} // namespace vrento::texture
