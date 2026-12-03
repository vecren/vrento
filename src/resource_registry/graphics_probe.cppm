export module vrento:resource_registry.graphics_probe;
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
    Attachments,
    RenderPassLookup,
    RenderPassCreate,
    FramebufferLookup,
    FramebufferCreate,
    AttachmentKey,
    RenderPassKey,
    FramebufferKey,
    ScopeResult,
    Count,
};

enum class GraphicsEvent
{
    RenderPassHit,
    RenderPassMiss,
    FramebufferHit,
    FramebufferMiss,
    RenderPassEvicted,
    FramebufferEvicted,
    FramebufferExpired,
    RenderPassReset,
    FramebufferReset,
    Count,
};

class GraphicsProbe {
    static constexpr ref<str> labels_[] {
        "scope.prepare"_str,      "scope.prune"_str,        "scope.attachments"_str,
        "render_pass.lookup"_str, "render_pass.create"_str, "framebuffer.lookup"_str,
        "framebuffer.create"_str, "attachment.key"_str,     "render_pass.key"_str,
        "framebuffer.key"_str,    "scope.result"_str,
    };
    static_assert(sizeof(labels_) / sizeof(labels_[0]) == unsigned(GraphicsWork::Count));
    static constexpr ref<str> event_labels_[] {
        "render_pass.hit"_str,     "render_pass.miss"_str,   "framebuffer.hit"_str,
        "framebuffer.miss"_str,    "render_pass.evict"_str,  "framebuffer.evict"_str,
        "framebuffer.expired"_str, "render_pass.reset"_str, "framebuffer.reset"_str,
    };
    static_assert(sizeof(event_labels_) / sizeof(event_labels_[0]) == unsigned(GraphicsEvent::Count));

    probe::ProbeRecorder recorder_;
    rstd::time::Instant  started_ { rstd::time::Instant::now() };
    usize                events_[unsigned(GraphicsEvent::Count)] {};

    static auto make_recorder() -> probe::ProbeRecorder {
        auto registry = probe::ProbeRegistry::new_();
        for (auto label : labels_) (void)registry.register_probe(label).unwrap();
        auto session = probe::ProbeSession::new_(rstd::move(registry).freeze());
        return session.recorder(
            { .sample_capacity = usize(8192), .active_span_capacity = usize(8) });
    }

public:
    GraphicsProbe(): recorder_(make_recorder()) {}
    ~GraphicsProbe() { report_if_due(true); }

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

    void report_if_due(bool flush = false) {
        auto now     = rstd::time::Instant::now();
        auto elapsed = now.duration_since(started_);
        if (!flush && elapsed < rstd::time::Duration::from_secs(u64(1))) return;
        started_       = now;
        auto completed = recorder_.drain();
        if (completed.is_err()) {
            rstd::io::eprintln("Vrento graphics_scope probe_error=drain_failed");
            return;
        }
        if (completed->samples().is_empty() && completed->dropped_samples() == usize()) {
            (void)recorder_.recycle(completed.unwrap());
            return;
        }
        struct Totals {
            usize count {};
            u128  ns {}, max_ns {};
        };
        Totals stats[unsigned(GraphicsWork::Count)] {};
        for (const auto& sample : completed->samples()) {
            auto& item = stats[sample.probe.value.to_primitive()];
            auto  ns   = sample.elapsed.as_nanos();
            ++item.count;
            item.ns += ns;
            if (item.max_ns < ns) item.max_ns = ns;
        }
        const auto id = reinterpret_cast<rstd::uintptr_t>(this);
        rstd::io::eprintln("Vrento graphics_scope recorder={} elapsed_ns={} dropped={}",
                           id,
                           elapsed.as_nanos(),
                           completed->dropped_samples());
        for (unsigned i {}; i < unsigned(GraphicsWork::Count); ++i)
            rstd::io::eprintln(
                "Vrento graphics_scope recorder={} probe={} count={} total_ns={} max_ns={}",
                id,
                labels_[i],
                stats[i].count,
                stats[i].ns,
                stats[i].max_ns);
        for (unsigned i {}; i < unsigned(GraphicsEvent::Count); ++i)
            rstd::io::eprintln("Vrento graphics_scope recorder={} event={} count={}",
                               id, event_labels_[i], rstd::exchange(events_[i], usize()));
        (void)recorder_.recycle(completed.unwrap());
    }
};
} // namespace vrento::resource_registry::detail
