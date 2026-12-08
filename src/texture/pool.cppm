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
    struct Slot {
        TextureViewRef  view;
        Serial          writer {};
        Count           readers {};
        SubmissionToken pending;
    };
    struct State {
        Vec<Slot>                slots;
        Serial                   version {}, acquired {}, published {}, cancelled {}, busy {};
        bool                     closed {};
    };
    using SharedState = Arc<rstd::sync::Mutex<State>>;
    struct WritePin {
        SharedState owner;
        usize      slot;
        Serial     version;
        WritePin(SharedState s, usize i, Serial v): owner(rstd::move(s)), slot(i), version(v) {}
        ~WritePin() {
            auto state = owner->lock().unwrap();
            auto& entry = state->slots[slot];
            if (entry.writer == version) {
                auto storage = BackendAccess::Lock(entry.view.texture());
                entry.writer = 0;
                storage->writer = 0;
                ++state->cancelled;
            }
        }
    };
    struct ReadPin {
        SharedState owner;
        usize      slot;
        ReadPin(SharedState s, usize i): owner(rstd::move(s)), slot(i) {}
        ~ReadPin() {
            auto state = owner->lock().unwrap();
            --state->slots[slot].readers;
        }
    };
    SharedState state_;
    explicit TexturePool(SharedState state): state_(rstd::move(state)) {}

public:
    class Write {
        Arc<WritePin> pin_;
        explicit Write(Arc<WritePin> pin): pin_(rstd::move(pin)) {}
        friend class TexturePool;

    public:
        Write(const Write&)                    = delete;
        auto operator=(const Write&) -> Write& = delete;
        Write(Write&&)                         = default;
        auto operator=(Write&&) -> Write&      = default;
        auto view() const -> TextureViewRef {
            auto state         = pin_->owner->lock().unwrap();
            auto result        = state->slots[pin_->slot].view;
            result.permission_ = Permission::Write;
            result.version_    = pin_->version;
            result.pin_        = Some(Arc<dyn<rstd::any::Any>>::make(pin_.clone()));
            return result;
        }
        void cancel() { pin_.reset(); }
        bool valid() const {
            if (! pin_) return false;
            auto state = pin_->owner->lock().unwrap();
            return state->slots[pin_->slot].writer == pin_->version;
        }
    };
    TexturePool(const TexturePool&)                    = delete;
    auto operator=(const TexturePool&) -> TexturePool& = delete;
    TexturePool(TexturePool&&)                         = default;
    auto operator=(TexturePool&& other) -> TexturePool& {
        if (this != &other) {
            close();
            state_ = rstd::move(other.state_);
        }
        return *this;
    }
    ~TexturePool() { close(); }
    static auto create(mut_ref<dyn<TextureDevice>> device, TextureDesc desc, Count capacity = 3)
        -> Result<TexturePool, Error> {
        if (! capacity || capacity > 64) return Err(Error { ErrorKind::Invalid });
        auto checked = validate(desc);
        if (checked.is_err()) return Err(checked.unwrap_err());
        State state;
        for (Count i = 0; i < capacity; ++i) {
            auto allocated = device->CreateTexture(desc);
            if (allocated.is_err()) return Err(allocated.unwrap_err());
            ViewDesc definition { desc.dimension, { format_layout(desc.format).aspect } };
            auto     view = device->CreateView(allocated.unwrap(), definition);
            if (view.is_err()) return Err(view.unwrap_err());
            auto result = view.unwrap();
            {
                auto storage = BackendAccess::Lock(result.texture());
                storage->pool = 1;
            }
            state.slots.push(Slot { rstd::move(result) });
        }
        return Ok(TexturePool(SharedState::make(rstd::move(state))));
    }
    auto acquire() -> Result<Write, Error> {
        if (! state_) return Err(Error { ErrorKind::Closed });
        for (usize i {};; ++i) {
            SubmissionToken pending;
            TextureViewRef  view;
            {
                auto state = state_->lock().unwrap();
                if (state->closed) return Err(Error { ErrorKind::Closed });
                if (i >= state->slots.len()) {
                    ++state->busy;
                    return Err(Error { ErrorKind::Busy });
                }
                const auto& slot = state->slots[i];
                if (slot.writer || slot.readers) continue;
                view    = slot.view;
                pending = slot.pending;
            }
            auto checked = view.texture().check();
            if (checked.is_err()) return Err(checked.unwrap_err());
            auto completed = pending.poll();
            if (completed.is_err()) return Err(completed.unwrap_err());
            if (! completed.unwrap()) continue;
            auto state = state_->lock().unwrap();
            if (state->closed) return Err(Error { ErrorKind::Closed });
            auto& slot = state->slots[i];
            if (slot.writer || slot.readers || ! (slot.pending == pending)) continue;
            auto storage = BackendAccess::Lock(slot.view.texture());
            if (storage->recording || storage->published_reads || storage->prepared_reads) continue;
            if (state->version == ~Serial {}) return Err(Error { ErrorKind::Invalid });
            auto pin        = Arc<WritePin>::make(state_.clone(), i, ++state->version);
            slot.writer     = pin->version;
            pending         = rstd::exchange(slot.pending, SubmissionToken {});
            storage->writer = pin->version;
            ++state->acquired;
            return Ok(Write(rstd::move(pin)));
        }
    }
    auto publish(Write write, SubmissionToken submitted) -> Result<TextureViewRef, Error> {
        if (! state_) return Err(Error { ErrorKind::Closed });
        if (! write.pin_ || ! SharedState::ptr_eq(write.pin_->owner, state_) || ! submitted.valid())
            return Err(Error { ErrorKind::Invalid });
        TextureRef texture;
        {
            auto state = state_->lock().unwrap();
            const auto& slot = state->slots[write.pin_->slot];
            if (slot.writer != write.pin_->version) return Err(Error { ErrorKind::Invalid });
            texture = slot.view.texture();
        }
        auto checked = texture.check();
        if (checked.is_err()) return Err(checked.unwrap_err());
        auto state = state_->lock().unwrap();
        if (state->closed) return Err(Error { ErrorKind::Closed });
        auto& slot   = state->slots[write.pin_->slot];
        auto storage = BackendAccess::Lock(texture);
        if (! (storage->last_write == submitted) || storage->recording)
            return Err(Error { ErrorKind::Invalid });
        slot.pending       = submitted;
        slot.writer        = 0;
        storage->writer    = 0;
        storage->version   = write.pin_->version;
        ++slot.readers;
        auto result        = slot.view;
        result.permission_ = Permission::Read;
        result.version_    = storage->version;
        result.pin_        = Some(
            Arc<dyn<rstd::any::Any>>::make(Arc<ReadPin>::make(state_.clone(), write.pin_->slot)));
        ++state->published;
        return Ok(rstd::move(result));
    }
    auto stats() const -> PoolStats {
        PoolStats result;
        if (! state_) {
            result.closed = true;
            return result;
        }
        Vec<Slot> slots;
        {
            auto state       = state_->lock().unwrap();
            result.capacity  = Count(state->slots.len().to_primitive());
            result.acquired  = state->acquired;
            result.published = state->published;
            result.cancelled = state->cancelled;
            result.busy      = state->busy;
            result.closed    = state->closed;
            for (const auto& slot : state->slots)
                slots.push(Slot { slot.view, slot.writer, slot.readers, slot.pending });
        }
        for (const auto& slot : slots) {
            auto checked = slot.view.texture().check();
            if (checked.is_err()) result.failed = true;
            result.writing += slot.writer != 0;
            result.leased += slot.readers != 0;
            auto complete = slot.pending.poll();
            if (complete.is_err()) result.failed = true;
            bool pending = complete.is_err() || ! complete.unwrap();
            result.pending += pending;
            result.available +=
                ! slot.writer && ! slot.readers && ! pending && ! result.closed && checked.is_ok();
        }
        return result;
    }
    void close() {
        if (state_) {
            auto state    = state_->lock().unwrap();
            state->closed = true;
        }
    }
};
} // namespace vrento::texture
