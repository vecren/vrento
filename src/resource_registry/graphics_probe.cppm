export module vrento:resource_registry.graphics_probe;
import rstd;
import rstd.bench;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace probe = rstd::bench::probe;

export namespace vrento::resource_registry::detail
{
enum class GraphicsWork
{
    Prepare,
    Prune,
    Collect,
    Attachments,
    RenderPassKey,
    RenderPassLookup,
    RenderPassCreate,
    RenderPassStore,
    FramebufferKey,
    FramebufferLookup,
    FramebufferCreate,
    FramebufferStore,
    ScopeResult,
    ScopeSlotLookup,
    Count,
};

enum class GraphicsEvent
{
    ScopeAttempt,
    ScopeReady,
    AttachmentsResolved,
    // Key lookups only; direct slot lookups have their own counters.
    RenderPassHit,
    RenderPassMiss,
    FramebufferHit,
    FramebufferMiss,
    RenderPassEvicted,
    FramebufferEvicted,
    FramebufferExpired,
    RenderPassReset,
    FramebufferReset,
    ScopeSlotHit,
    ScopeSlotMiss,
    Count,
};

class GraphicsProbe {
    static constexpr ref<str> labels_[] {
        "scope.prepare"_str,      "scope.prune"_str,        "scope.collect"_str,
        "scope.attachments"_str,  "render_pass.key"_str,    "render_pass.lookup"_str,
        "render_pass.create"_str, "render_pass.store"_str,  "framebuffer.key"_str,
        "framebuffer.lookup"_str, "framebuffer.create"_str, "framebuffer.store"_str,
        "scope.result"_str,       "scope.slot_lookup"_str,
    };
    static_assert(sizeof(labels_) / sizeof(labels_[0]) == unsigned(GraphicsWork::Count));
    static constexpr ref<str> event_labels_[] {
        "scope.attempt"_str,       "scope.ready"_str,       "attachments.resolved"_str,
        "render_pass.hit"_str,     "render_pass.miss"_str,  "framebuffer.hit"_str,
        "framebuffer.miss"_str,    "render_pass.evict"_str, "framebuffer.evict"_str,
        "framebuffer.expired"_str, "render_pass.reset"_str, "framebuffer.reset"_str,
        "scope.slot_hit"_str,      "scope.slot_miss"_str,
    };
    static_assert(sizeof(event_labels_) / sizeof(event_labels_[0]) ==
                  unsigned(GraphicsEvent::Count));

    struct Totals {
        usize count {};
        u128  ns {}, max_ns {};
    };

    static constexpr unsigned batch_size      = 128;
    static constexpr unsigned sample_capacity = 2048;
    probe::ProbeRecorder      recorder_;
    rstd::time::Instant       started_ { rstd::time::Instant::now() };
    i128                      started_unix_ns_ { unix_ns() };
    u64                       window_ {};
    unsigned                  pending_ {};
    usize                     dropped_ {}, drain_errors_ {};
    u128                      prepare_children_ns_ {};
    Totals                    totals_[unsigned(GraphicsWork::Count)] {};
    usize                     events_[unsigned(GraphicsEvent::Count)] {};

    static auto make_recorder() -> probe::ProbeRecorder {
        static const auto session = [] {
            auto registry = probe::ProbeRegistry::new_();
            for (auto label : labels_) (void)registry.register_probe(label).unwrap();
            return probe::ProbeSession::new_(rstd::move(registry).freeze());
        }();
        return session.recorder(
            { .sample_capacity = usize(sample_capacity), .active_span_capacity = usize(8) });
    }

    static auto unix_ns() -> i128 {
        const auto time = rstd::time::SystemTime::now().as_unix_time();
        return i128(time.seconds.to_primitive()) * i128(1000000000) +
               i128(time.nanoseconds.to_primitive());
    }

    void drain() {
        auto completed = recorder_.drain();
        if (completed.is_err()) {
            ++drain_errors_;
            return;
        }
        pending_ = 0;
        dropped_ += completed->dropped_samples();
        for (const auto& sample : completed->samples()) {
            auto& item = totals_[sample.probe.value.to_primitive()];
            auto  ns   = sample.elapsed.as_nanos();
            ++item.count;
            item.ns += ns;
            if (item.max_ns < ns) item.max_ns = ns;
            // Prepare is the only parent span; standalone prune work has no parent.
            if (sample.parent_sequence) prepare_children_ns_ += ns;
        }
        (void)recorder_.recycle(completed.unwrap());
    }

    void report(rstd::time::Instant now) {
        const auto elapsed     = now.duration_since(started_);
        const auto end_unix_ns = unix_ns();
        if (pending_) drain();
        bool has_data = dropped_ != usize() || drain_errors_ != usize();
        for (const auto& item : totals_) has_data |= item.count != usize();
        for (auto event : events_) has_data |= event != usize();
        if (has_data) {
            const auto id     = recorder_.recorder_id();
            const auto window = ++window_;
            rstd::io::eprintln("Vrento graphics_scope recorder={} window={} start_unix_ns={} "
                               "end_unix_ns={} elapsed_ns={} dropped={} drain_errors={}",
                               id,
                               window,
                               started_unix_ns_,
                               end_unix_ns,
                               elapsed.as_nanos(),
                               rstd::exchange(dropped_, usize()),
                               rstd::exchange(drain_errors_, usize()));
            for (unsigned i {}; i < unsigned(GraphicsWork::Count); ++i) {
                auto item    = rstd::exchange(totals_[i], Totals {});
                auto self_ns = i == unsigned(GraphicsWork::Prepare)
                                   ? item.ns.saturating_sub(prepare_children_ns_)
                                   : item.ns;
                rstd::io::eprintln(
                    "Vrento graphics_scope recorder={} window={} probe={} count={} total_ns={} "
                    "self_ns={} max_ns={}",
                    id,
                    window,
                    labels_[i],
                    item.count,
                    item.ns,
                    self_ns,
                    item.max_ns);
            }
            for (unsigned i {}; i < unsigned(GraphicsEvent::Count); ++i)
                rstd::io::eprintln("Vrento graphics_scope recorder={} window={} event={} count={}",
                                   id,
                                   window,
                                   event_labels_[i],
                                   rstd::exchange(events_[i], usize()));
            prepare_children_ns_ = u128();
        }
        started_         = rstd::time::Instant::now();
        started_unix_ns_ = unix_ns();
    }

public:
    GraphicsProbe(): recorder_(make_recorder()) {}
    ~GraphicsProbe() { report(rstd::time::Instant::now()); }

    static auto enabled() -> bool {
        static const bool enabled = [] {
            auto value = rstd::env::var("VRENTO_GRAPHICS_SCOPE_BENCH"_str);
            return value.is_ok() && value->as_str() == "1"_str;
        }();
        return enabled;
    }

    static auto span(GraphicsProbe* trace, GraphicsWork work) -> probe::SpanGuard {
        return trace ? trace->recorder_.span(probe::ProbeId::from_u32(u32(unsigned(work))))
                     : probe::SpanGuard {};
    }

    static void record(GraphicsProbe* trace, GraphicsEvent event, usize count = usize(1)) {
        if (trace) trace->events_[unsigned(event)] += count;
    }

    void begin_work() {
        const auto now = rstd::time::Instant::now();
        if (now.duration_since(started_) >= rstd::time::Duration::from_secs(u64(1))) report(now);
        // Device loss can trigger a second prune in the same Prepare.
        static_assert(batch_size * (unsigned(GraphicsWork::Count) + 1) <= sample_capacity);
        if (pending_ >= batch_size) drain();
        ++pending_;
    }
};
} // namespace vrento::resource_registry::detail
