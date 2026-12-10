export module vrento:vulkan.graphics_scope;
import :vulkan.graph;
import :resource_registry.graphics;
import :resource_registry.graphics_probe;
import rstd;

using namespace rstd::prelude;
using vrento::resource_registry::GraphicsScopeRegistry;
using vrento::resource_registry::detail::GraphicsEvent;
using vrento::resource_registry::detail::GraphicsProbe;
using vrento::resource_registry::detail::GraphicsWork;

export namespace vrento::vulkan
{

struct GraphicsScopeResources {
    DeviceSession                           session;
    GraphicsScopeInfo                       info;
    rstd::array<texture::TextureViewRef, 3> views;
    rstd::sync::Arc<vvk::RenderPass>        pass;
    rstd::sync::Arc<vvk::Framebuffer>       framebuffer;
    auto                                    Info() const -> GraphicsScopeInfo { return info; }
};
class GraphicsScopeCache {
    struct State {
        Option<DeviceSession>      session;
        Option<TextureContext>     view_device;
        GraphicsScopeRegistry      registry;
        Option<Box<GraphicsProbe>> probe;
        unsigned                   prepares_since_collect {};
    };
    rstd::sync::Mutex<State> state_;
    auto                     prepare(const GraphPrepareContext&, const detail::GraphicsScopePlan&,
                                     GraphicsScopeRegistry::Lookup) const
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError>;
    static void prune(State& state, GraphicsProbe* probe, GraphicsWork work) {
        auto span                    = GraphicsProbe::span(probe, work);
        state.prepares_since_collect = 0;
        if (state.session && state.session->lost())
            state.registry.Reset(probe);
        else
            state.registry.PruneExpired(probe);
    }

public:
    GraphicsScopeCache() = default;
    GraphicsScopeCache(GraphicsScopeCache&& other)
        : state_(rstd::move(*other.state_.lock().unwrap())) {}
    auto operator=(GraphicsScopeCache&& other) -> GraphicsScopeCache& {
        if (this != &other) {
            auto replacement = State(rstd::move(*other.state_.lock().unwrap()));
            auto state       = state_.lock().unwrap();
            *state           = rstd::move(replacement);
        }
        return *this;
    }
    auto Prepare(const GraphicsDescription&, const GraphPrepareContext&) const
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError>;
    void collect() const {
        auto  state = state_.lock().unwrap();
        auto* probe = state->probe ? &**state->probe : nullptr;
        if (probe) probe->begin_work();
        prune(*state, probe, GraphicsWork::Collect);
    }
};
} // namespace vrento::vulkan
export namespace rstd
{
template<>
struct Impl<vrento::vulkan::PreparedGraphicsScope, vrento::vulkan::GraphicsScopeResources>
    : ImplBase<vrento::vulkan::GraphicsScopeResources> {
    auto Info() const -> vrento::vulkan::GraphicsScopeInfo { return self().Info(); }
};
template<>
struct Impl<vrento::vulkan::GraphicsScopeBackend, vrento::vulkan::GraphicsScopeCache>
    : ImplBase<vrento::vulkan::GraphicsScopeCache> {
    auto Prepare(const vrento::vulkan::GraphicsDescription& description,
                 const vrento::vulkan::GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<
                      rstd::sync::Arc<dyn<vrento::vulkan::PreparedGraphicsScope>>>,
                  vrento::vulkan::GraphExecutionError> {
        return self().Prepare(description, context);
    }
};
} // namespace rstd
namespace vrento::vulkan
{
auto GraphicsScopeCache::Prepare(const GraphicsDescription& description,
                                 const GraphPrepareContext& context) const
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
              GraphExecutionError> {
    const auto& compiled = context.builtin_scope;
    if (compiled.description == &description && compiled.plan)
        return prepare(context, *compiled.plan, GraphicsScopeRegistry::Lookup::SlotHint);
    return prepare(context,
                   detail::GraphicsScopePlan::compile(description),
                   GraphicsScopeRegistry::Lookup::Key);
}
auto GraphicsScopeCache::prepare(const GraphPrepareContext&       context,
                                 const detail::GraphicsScopePlan& plan,
                                 GraphicsScopeRegistry::Lookup    lookup) const
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
              GraphExecutionError> {
    rstd::array<texture::TextureViewRef, 3> views;
    for (usize index {}; index < usize(plan.count); ++index) {
        const auto& declared = plan.attachments[index];
        auto        binding  = context.bindings.resolve(declared.binding);
        if (! binding)
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, declared.resource });
        auto view = (*binding)->Texture();
        if (! view || ! view->valid() ||
            view->texture().identity().device != context.session.epoch())
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, declared.resource });
        views[index] = view.unwrap();
    }
    auto           state = state_.lock().unwrap();
    GraphicsProbe* probe {};
    if (GraphicsProbe::enabled()) {
        if (state->probe.is_none()) state->probe = Some(Box<GraphicsProbe>::make());
        probe = &**state->probe;
        probe->begin_work();
    }
    GraphicsProbe::record(probe, GraphicsEvent::ScopeAttempt);
    auto scope = GraphicsProbe::span(probe, GraphicsWork::Prepare);
    if (state->session.is_none())
        state->session = Some(DeviceSession(context.session));
    else if (state->session->epoch() != context.session.epoch())
        return Err(GraphExecutionError { GraphExecutionStage::Device });
    if (context.session.lost()) {
        prune(*state, probe, GraphicsWork::Prune);
        return Err(GraphExecutionError { GraphExecutionStage::Device,
                                         {},
                                         {},
                                         GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST) });
    }
    if (++state->prepares_since_collect == 64) prune(*state, probe, GraphicsWork::Prune);
    auto              attachments = GraphicsProbe::span(probe, GraphicsWork::Attachments);
    GraphicsScopeInfo info {
        .signature   = plan.signature,
        .clear       = plan.clear,
        .clear_count = plan.count,
    };
    rstd::array<VkImageView, 3>   native_views {};
    Option<VkSampleCountFlagBits> samples;
    for (usize index {}; index < usize(plan.count); ++index) {
        const auto& declared = plan.attachments[index];
        const bool  depth    = declared.role == detail::ScopeAttachmentRole::Depth;
        const bool  resolve  = declared.role == detail::ScopeAttachmentRole::Resolve;
        auto&       view     = views[index];
        const auto  usage =
            depth ? texture::Usage::DepthAttachment : texture::Usage::ColorAttachment;
        if (depth != texture::is_depth_stencil(view.description().range.aspect) ||
            ! texture::has(view.texture().description().usage, usage))
            return Err(
                GraphExecutionError { GraphExecutionStage::Unsupported, {}, declared.resource });
        const bool slice_view =
            view.description().range.mip_count != 1 || view.description().range.layer_count != 1;
        if (slice_view) {
            if (! state->view_device) {
                auto created = TextureContext::create(context.session);
                if (created.is_err())
                    return Err(
                        GraphExecutionError { GraphExecutionStage::Prepare,
                                              {},
                                              declared.resource,
                                              GraphExecutionCause::Texture(created.unwrap_err()) });
                state->view_device = Some(rstd::move(created).unwrap());
            }
            auto selected            = view.description();
            selected.dimension       = texture::Dimension::D2;
            selected.range.mip_count = selected.range.layer_count = 1;
            auto sliced = state->view_device->CreateView(view.texture(), selected);
            if (sliced.is_err())
                return Err(
                    GraphExecutionError { GraphExecutionStage::Prepare,
                                          {},
                                          declared.resource,
                                          GraphExecutionCause::Texture(sliced.unwrap_err()) });
            view = rstd::move(sliced).unwrap();
        }
        auto native = checked_native_view(view);
        if (native.is_err())
            return Err(GraphExecutionError { GraphExecutionStage::Prepare,
                                             {},
                                             declared.resource,
                                             GraphExecutionCause::Texture(native.unwrap_err()) });
        const auto& material = **native;
        const auto  extent   = material.extent;
        if (! info.extent.width) info.extent = extent;
        if (info.extent.width != extent.width || info.extent.height != extent.height ||
            (! resolve && samples.is_some() && *samples != material.samples) ||
            (resolve &&
             (material.samples != VK_SAMPLE_COUNT_1_BIT || samples.is_none() ||
              *samples == VK_SAMPLE_COUNT_1_BIT || material.format != info.signature.color_format)))
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, declared.resource });
        if (! resolve) samples = Some(VkSampleCountFlagBits(material.samples));
        if (depth) {
            info.signature.depth_format = material.format;
            const auto aspects          = texture_aspects(material.attachment_aspect);
            if (! (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)) {
                info.signature.depth_load_op  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                info.signature.depth_store_op = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            }
            if (! (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)) {
                info.signature.depth_stencil_load_op  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                info.signature.depth_stencil_store_op = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            }
        } else if (! resolve) {
            info.signature.color_format = material.format;
        }
        native_views[index] = material.attachment_handle();
    }
    if (! samples) return Err(GraphExecutionError { GraphExecutionStage::Binding });
    info.signature.samples = samples.unwrap();
    info.area              = plan.full_target ? VkRect2D { { 0, 0 }, info.extent } : plan.area;
    const auto x = GraphIndex(plan.area.offset.x), y = GraphIndex(plan.area.offset.y);
    if (x > info.extent.width || y > info.extent.height ||
        info.area.extent.width > info.extent.width - x ||
        info.area.extent.height > info.extent.height - y)
        return Err(GraphExecutionError { GraphExecutionStage::Binding });
    (void)attachments.finish();
    auto count = usize(info.clear_count);
    GraphicsProbe::record(probe, GraphicsEvent::AttachmentsResolved, count);
    auto target = state->registry.TryEnsure(
        context.session.device(),
        info.signature,
        info.extent,
        slice<texture::TextureViewRef>::from_raw_parts(views.data(), count),
        slice<VkImageView>::from_raw_parts(native_views.data(), count),
        probe,
        lookup);
    if (target.is_err()) {
        if (context.session.lost()) {
            prune(*state, probe, GraphicsWork::Prune);
            return Err(GraphExecutionError { GraphExecutionStage::Prepare,
                                             {},
                                             {},
                                             GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST) });
        }
        return Err(
            GraphExecutionError { GraphExecutionStage::Prepare,
                                  {},
                                  {},
                                  GraphExecutionCause::Resource(rstd::move(target).unwrap_err()) });
    }
    auto result      = GraphicsProbe::span(probe, GraphicsWork::ScopeResult);
    auto resources   = rstd::move(target).unwrap();
    info.render_pass = **resources.render_pass;
    info.framebuffer = **resources.framebuffer;
    auto prepared    = rstd::sync::Arc<dyn<PreparedGraphicsScope>>::make(
        GraphicsScopeResources { context.session,
                                 info,
                                 rstd::move(views),
                                 rstd::move(resources.render_pass),
                                 rstd::move(resources.framebuffer) });
    GraphicsProbe::record(probe, GraphicsEvent::ScopeReady);
    return Ok(rstd::move(prepared));
}
} // namespace vrento::vulkan
