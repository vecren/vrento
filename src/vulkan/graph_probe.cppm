export module vrento:vulkan.graph_probe;
import rstd;
import rstd.bench;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace probe = rstd::bench::probe;

export namespace vrento::vulkan::detail
{
enum class GraphWork
{
    Instantiate,
    Inputs,
    ValidateBindings,
    ClassifyAliases,
    FreezeBindings,
    PrepareScope,
    PreparePass,
    PassCallback,
    WrapPass,
    Record,
    PassAccess,
    BindingUse,
    TextureAccess,
    AccessUploads,
    AccessState,
    AccessBarriers,
    FrameSetup,
    StoreProgram,
    PackFrame,
    Dispatch,
    PrepareGroup,
    PackPass,
    Finish,
    Count,
};

enum class GraphEvent
{
    FrozenSlots,
    PhysicalUses,
    FirstTextureUse,
    RepeatedTextureUse,
    ImageBarrier,
    RetainedView,
    ReusedView,
    PhysicalSlotsHit,
    PhysicalSlotsMiss,
    Count,
};

class GraphProbe {
    static constexpr ref<str> work_labels_[] {
        "instantiate"_str,         "prepare.inputs"_str,
        "freeze.validate"_str,     "freeze.aliases"_str,
        "freeze.bindings"_str,     "prepare.scope"_str,
        "prepare.pass"_str,        "prepare.callback"_str,
        "prepare.wrap_pass"_str,   "record"_str,
        "record.pass_access"_str,  "record.binding_use"_str,
        "access.texture"_str,      "access.uploads"_str,
        "access.state"_str,        "access.barriers"_str,
        "prepare.frame_setup"_str, "prepare.store_program"_str,
        "prepare.pack_frame"_str,  "prepare.dispatch"_str,
        "prepare.group"_str,       "prepare.pack_pass"_str,
        "prepare.finish"_str,
    };
    static constexpr ref<str> event_labels_[] {
        "freeze.slots"_str,
        "record.uses"_str,
        "access.first_texture"_str,
        "access.repeated_texture"_str,
        "access.image_barriers"_str,
        "access.retained_views"_str,
        "access.reused_views"_str,
        "freeze.physical_slots_hit"_str,
        "freeze.physical_slots_miss"_str,
    };
    static_assert(sizeof(work_labels_) / sizeof(work_labels_[0]) == unsigned(GraphWork::Count));
    static_assert(sizeof(event_labels_) / sizeof(event_labels_[0]) == unsigned(GraphEvent::Count));

    probe::ProbeRecorder recorder_;
    rstd::time::Instant  started_ { rstd::time::Instant::now() };
    usize                events_[unsigned(GraphEvent::Count)] {};
    unsigned             frames_ {};

    static auto make_recorder() -> probe::ProbeRecorder {
        auto registry = probe::ProbeRegistry::new_();
        for (auto label : work_labels_) (void)registry.register_probe(label).unwrap();
        auto session = probe::ProbeSession::new_(rstd::move(registry).freeze());
        return session.recorder(
            { .sample_capacity = usize(65536), .active_span_capacity = usize(16) });
    }

    GraphProbe(): recorder_(make_recorder()) {}
    ~GraphProbe() { report(true); }

public:
    static auto current() -> GraphProbe* {
        static const bool enabled = [] {
            auto value = rstd::env::var("VRENTO_GRAPH_BENCH"_str);
            return value.is_ok() && value->as_str() == "1"_str;
        }();
        if (! enabled) return nullptr;
        static thread_local GraphProbe active;
        return &active;
    }
    auto span(GraphWork work) -> probe::SpanGuard {
        return recorder_.span(probe::ProbeId::from_u32(u32(unsigned(work))));
    }
    static auto span(GraphProbe* trace, GraphWork work) -> probe::SpanGuard {
        return trace ? trace->span(work) : probe::SpanGuard {};
    }
    void count(GraphEvent event) { ++events_[unsigned(event)]; }

    void report(bool flush = false) {
        auto now     = rstd::time::Instant::now();
        auto elapsed = now.duration_since(started_);
        if (! flush && ++frames_ < 32 && elapsed < rstd::time::Duration::from_secs(u64(1))) return;
        frames_        = 0;
        started_       = now;
        auto completed = recorder_.drain();
        if (completed.is_err()) return;
        struct Total {
            usize count {};
            u128  ns {};
            u128  self_ns {};
        };
        // A drain contains completed spans from one recorder. Subtract direct children only.
        rstd::collections::HashMap<u64, u128> child_times;
        for (const auto& sample : completed->samples()) {
            if (! sample.parent_sequence) continue;
            auto parent  = *sample.parent_sequence;
            auto elapsed = sample.elapsed.as_nanos();
            if (auto total = child_times.get_mut(parent))
                **total += elapsed;
            else
                child_times.insert(parent, elapsed);
        }
        Total totals[unsigned(GraphWork::Count)] {};
        for (const auto& sample : completed->samples()) {
            auto& item     = totals[sample.probe.value.to_primitive()];
            auto  elapsed  = sample.elapsed.as_nanos();
            auto  children = child_times.get(sample.sequence);
            ++item.count;
            item.ns += elapsed;
            item.self_ns += elapsed.saturating_sub(children ? **children : u128());
        }
        const auto id = reinterpret_cast<rstd::uintptr_t>(this);
        if (! completed->samples().is_empty() || completed->dropped_samples() != usize()) {
            rstd::io::eprintln("Vrento graph recorder={} elapsed_ns={} dropped={}",
                               id,
                               elapsed.as_nanos(),
                               completed->dropped_samples());
            for (unsigned i {}; i < unsigned(GraphWork::Count); ++i)
                if (totals[i].count != usize())
                    rstd::io::eprintln(
                        "Vrento graph recorder={} probe={} count={} total_ns={} self_ns={}",
                        id,
                        work_labels_[i],
                        totals[i].count,
                        totals[i].ns,
                        totals[i].self_ns);
        }
        for (unsigned i {}; i < unsigned(GraphEvent::Count); ++i)
            if (events_[i] != usize())
                rstd::io::eprintln("Vrento graph recorder={} event={} count={}",
                                   id,
                                   event_labels_[i],
                                   rstd::exchange(events_[i], usize()));
        (void)recorder_.recycle(completed.unwrap());
    }
};
} // namespace vrento::vulkan::detail
