import rstd;
import vrento;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace fg  = vrento::fg;
namespace tex = vrento::texture;
namespace vk  = vrento::vulkan;

namespace graph_execution_bench
{
struct ScopeBackend {
    vk::GraphicsScopeCache& cache;
    auto Prepare(const vk::GraphicsDescription& description, const vk::GraphPrepareContext& context)
        -> Result<vk::Preparation<Arc<dyn<vk::PreparedGraphicsScope>>>, vk::GraphExecutionError> {
        return cache.Prepare(description, context);
    }
};
} // namespace graph_execution_bench

namespace rstd
{
template<>
struct Impl<vk::GraphicsScopeBackend, graph_execution_bench::ScopeBackend>
    : ImplBase<graph_execution_bench::ScopeBackend> {
    auto Prepare(const vk::GraphicsDescription& description, const vk::GraphPrepareContext& context)
        -> Result<vk::Preparation<Arc<dyn<vk::PreparedGraphicsScope>>>, vk::GraphExecutionError> {
        return self().Prepare(description, context);
    }
};
} // namespace rstd

namespace graph_execution_bench
{
constexpr unsigned        groups       = 16;
constexpr unsigned        extent       = 16;
constexpr unsigned        large_extent = 32;
constexpr unsigned        warmup       = 32;
constexpr unsigned        sample_count = 256;
constexpr vk::GraphSerial scope        = 1;

using TextureBindings = Vec<Arc<dyn<vk::GraphBinding>>>;
using Samples         = array<u64, sample_count>;

struct TextureSet {
    unsigned        extent;
    TextureBindings bindings;
};

auto compile(vk::DeviceSession session, unsigned group_count = groups) -> vk::CompiledGraph {
    vk::Renderer renderer(session);
    vk::register_graphics_factories(renderer).unwrap();
    vk::register_texture_factories(renderer).unwrap();
    fg::FrameGraphBuilder builder(scope);
    Vec<vk::PassInput>    passes;
    for (unsigned i {}; i < group_count; ++i) {
        const auto input_id  = vk::GraphSerial(2 * i + 1);
        const auto output_id = input_id + 1;
        auto       color =
            builder.create_resource({ .id = { input_id, scope }, .storage = input_id }).unwrap();
        auto output =
            builder.create_resource({ .id = { output_id, scope }, .storage = output_id }).unwrap();
        auto base = vrento::pass::ContentRef::bind(builder, color).unwrap();
        auto first =
            vk::declare_graphics_clear(builder, { 3 * i + 1 }, base, { 1.f, 0.f, 0.f, 1.f })
                .unwrap();
        auto id = builder.add_pass({ 3 * i + 2 }).unwrap();
        auto second =
            vrento::pass::ContentRef::write(builder, id, first.output, true, true).unwrap();
        vk::GraphicsClearDesc load;
        load.resources.attachments.color =
            Some(vk::GraphicsAttachment { .target   = second.clone(),
                                          .previous = Some(first.output.clone()),
                                          .load     = vk::AttachmentLoad::Load });
        auto next = vk::declare_input(builder, id, rstd::move(load)).unwrap();
        auto copy =
            vk::declare_texture_copy(builder, { 3 * i + 3 }, second.version(), output).unwrap();
        builder.export_resource(copy.output).unwrap();
        passes.push(rstd::move(first.description));
        passes.push(rstd::move(next));
        passes.push(rstd::move(copy.description));
    }
    renderer.compile(rstd::move(builder).finish().unwrap(), rstd::move(passes)).unwrap();
    return renderer.compiled().unwrap();
}

auto make_textures(vk::TextureContext& queue, unsigned size) -> TextureSet {
    TextureSet       textures { .extent = size, .bindings = {} };
    tex::TextureDesc desc;
    desc.extent = { size, size };
    desc.usage =
        tex::Usage::ColorAttachment | tex::Usage::TransferSource | tex::Usage::TransferDestination;
    for (unsigned i {}; i < 2 * groups; ++i) {
        auto view = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        textures.bindings.push(
            Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(rstd::move(view))));
    }
    return textures;
}

auto bind(const vk::CompiledGraph& graph, const TextureBindings& textures) -> vk::GraphBindings {
    auto bindings = graph.make_bindings();
    auto versions = graph.description().binding_layout().versions();
    for (usize i {}; i < versions.len(); ++i) {
        if (! versions[i].used) continue;
        // Both graphics passes in a group bind the same color view through its resource ID.
        auto id = versions[i].version.resource.value;
        bindings.bind({ fg::Index(i.to_primitive()) }, textures[usize(id - 1)].clone()).unwrap();
    }
    return bindings;
}

auto elapsed(rstd::time::Instant start) -> u64 {
    return u64(start.elapsed().as_nanos().to_primitive());
}

void sort(Samples& samples) {
    for (usize i(1); i < samples.len(); ++i)
        for (auto j = i; j > usize() && samples[j] < samples[j - usize(1)]; --j)
            rstd::mem::swap(samples[j], samples[j - usize(1)]);
}

auto percentile(const Samples& sorted, unsigned percent) -> u64 {
    return sorted[usize((sample_count * percent + 99) / 100 - 1)];
}

void measure_compile(const vk::DeviceSession& session) {
    Samples compile_ns {};
    for (unsigned i {}; i < warmup + sample_count; ++i) {
        auto start = rstd::time::Instant::now();
        auto graph = compile(session, groups - i % 2);
        if (i >= warmup) compile_ns[usize(i - warmup)] = elapsed(start);
    }
    sort(compile_ns);
    rstd::io::println("bindings=dynamic_topology compile_ns p50={} p95={}",
                      percentile(compile_ns, 50),
                      percentile(compile_ns, 95));
}

auto measure(vk::TextureContext& queue, const vk::CompiledGraph& graph, rstd::ref<str> mode,
             const TextureSet& even, const TextureSet& odd, bool merge_scopes = true) -> bool {
    vk::GraphicsScopeCache cache;
    Samples                instantiate_ns {}, record_ns {};
    const auto             expected_scopes = merge_scopes ? groups : 2 * groups;
    for (unsigned i {}; i < warmup + sample_count; ++i) {
        auto bindings = bind(graph, (i % 2 ? odd : even).bindings);
        auto scopes   = Box<dyn<vk::GraphicsScopeBackend>>::make(ScopeBackend { cache });
        auto work     = queue.Begin().unwrap();

        auto start = rstd::time::Instant::now();
        auto instantiated =
            graph.instantiate(rstd::move(bindings), {}, rstd::move(scopes), merge_scopes, &work);
        auto prepare_time = elapsed(start);
        if (instantiated.is_err()) {
            rstd::io::eprintln("{} frame {} instantiate: {}", mode, i, instantiated.unwrap_err());
            return false;
        }
        if (! instantiated->ready()) {
            rstd::io::eprintln("{} frame {} unexpectedly pending", mode, i);
            return false;
        }
        auto program = instantiated->take_ready();
        if (program.scope_count() != usize(expected_scopes)) {
            rstd::io::eprintln("{} frame {} expected {} scopes, got {}",
                               mode,
                               i,
                               expected_scopes,
                               program.scope_count());
            return false;
        }

        start            = rstd::time::Instant::now();
        auto recorded    = program.record(work);
        auto record_time = elapsed(start);
        if (recorded.is_err()) {
            rstd::io::eprintln("{} frame {} record: {}", mode, i, recorded.unwrap_err());
            return false;
        }
        queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
        if (i >= warmup) {
            auto index            = usize(i - warmup);
            instantiate_ns[index] = prepare_time;
            record_ns[index]      = record_time;
        }
    }
    sort(instantiate_ns);
    sort(record_ns);
    rstd::io::println("bindings={} instantiate_ns p50={} p95={} record_ns p50={} p95={} "
                      "scopes={} color_views={} even_extent={}x{} odd_extent={}x{}",
                      mode,
                      percentile(instantiate_ns, 50),
                      percentile(instantiate_ns, 95),
                      percentile(record_ns, 50),
                      percentile(record_ns, 95),
                      expected_scopes,
                      groups,
                      even.extent,
                      even.extent,
                      odd.extent,
                      odd.extent);
    return true;
}
} // namespace graph_execution_bench

int main(int argc, char** argv) {
    using namespace graph_execution_bench;
    const bool validation =
        argc == 2 && rstd::ffi::CStr::from_ptr(argv[1]).to_str().unwrap() == "--validation"_str;
    if (argc != 1 && ! validation) {
        rstd::io::eprintln("usage: graph_execution [--validation]");
        return 2;
    }
    auto created = vk::DeviceSession::create({ .validation = validation });
    if (created.is_err()) {
        auto error = created.unwrap_err();
        rstd::io::eprintln("Vulkan session creation failed: stage={} result={}",
                           int(error.stage),
                           int(error.result));
        return 1;
    }
    auto       session = created.unwrap();
    auto       queue   = vk::TextureContext::create(session).unwrap();
    auto       graph   = compile(session);
    const auto fixed   = make_textures(queue, extent);
    const auto other   = make_textures(queue, extent);
    auto       gpu     = session.device().gpu().GetProperties();
    rstd::io::println("graph_execution device={} driver_version={} validation={} passes={} "
                      "warmup={} samples={} percentiles=nearest_rank",
                      gpu.deviceName,
                      gpu.driverVersion,
                      validation,
                      3 * groups,
                      warmup,
                      sample_count);
    if (! measure(queue, graph, "stable"_str, fixed, fixed) ||
        ! measure(queue, graph, "alternating"_str, fixed, other))
        return 1;
    const auto resized = make_textures(queue, large_extent);
    if (! measure(queue, graph, "alternating_extent"_str, fixed, resized) ||
        ! measure(queue, graph, "same_frame_reuse"_str, fixed, fixed, false))
        return 1;
    measure_compile(session);
    if (auto errors = session.validation_errors()) {
        rstd::io::eprintln("Vulkan validation errors: {}", errors);
        return 1;
    }
    return 0;
}
