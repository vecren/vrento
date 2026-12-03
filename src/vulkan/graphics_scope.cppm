export module vrento:vulkan.graphics_scope;
export import :vulkan.graph;
import :resource_registry.graphics;
import :resource_registry.graphics_probe;
import rstd;

using namespace rstd::prelude;
using vrento::resource_registry::detail::GraphicsProbe;
using vrento::resource_registry::detail::GraphicsWork;

export namespace vrento::vulkan
{

struct GraphicsScopeResources {
    DeviceSession                       session;
    GraphicsScopeInfo                   info;
    rstd::array<texture::TextureViewRef, 3> views;
    rstd::sync::Arc<vvk::RenderPass>     pass;
    rstd::sync::Arc<vvk::Framebuffer>    framebuffer;
    auto Info() const -> GraphicsScopeInfo { return info; }
};
class GraphicsScopeCache {
    Option<DeviceSession>                   session_;
    Option<TextureContext>                  view_device_;
    resource_registry::GraphicsScopeRegistry registry_;
    Option<Box<GraphicsProbe>>              probe_;
    unsigned                                prepares_since_collect_ {};

public:
    auto Prepare(const GraphicsDescription&, const GraphPrepareContext&)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
                  GraphExecutionError>;
    void collect() {
        auto* probe = probe_ ? &**probe_ : nullptr;
        auto prune  = GraphicsProbe::span(probe, GraphicsWork::Prune);
        prepares_since_collect_ = 0;
        if (session_ && session_->lost()) registry_.Reset(probe);
        else registry_.PruneExpired(probe);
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
inline auto attachment_load(AttachmentLoad load) -> VkAttachmentLoadOp {
    return load == AttachmentLoad::Load    ? VK_ATTACHMENT_LOAD_OP_LOAD
           : load == AttachmentLoad::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                           : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}
inline auto attachment_store(AttachmentStore store) -> VkAttachmentStoreOp {
    return store == AttachmentStore::Store ? VK_ATTACHMENT_STORE_OP_STORE
                                           : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}
auto GraphicsScopeCache::Prepare(const GraphicsDescription& description,
                                 const GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<PreparedGraphicsScope>>>,
              GraphExecutionError> {
    GraphicsProbe* probe {};
    if (GraphicsProbe::enabled()) {
        if (probe_.is_none()) probe_ = Some(Box<GraphicsProbe>::make());
        probe = &**probe_;
        probe->report_if_due();
    }
    auto prepare = GraphicsProbe::span(probe, GraphicsWork::Prepare);
    if (session_.is_none())
        session_ = Some(DeviceSession(context.session));
    else if (session_->epoch() != context.session.epoch())
        return Err(GraphExecutionError { GraphExecutionStage::Device });
    if (context.session.lost()) {
        collect();
        return Err(GraphExecutionError { GraphExecutionStage::Device, {}, {},
                                         GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST) });
    }
    if (++prepares_since_collect_ == 64) collect();
    auto attachments = GraphicsProbe::span(probe, GraphicsWork::Attachments);
    GraphicsScopeInfo info;
    info.signature.has_color_attachment   = description.color.is_some();
    info.signature.has_depth_attachment   = description.depth.is_some();
    info.signature.has_resolve_attachment = description.resolve.is_some();
    rstd::array<texture::TextureViewRef, 3> views;
    rstd::array<VkImageView, 3>             native_views {};
    Option<texture::Count>                samples;
    auto attachment = [&](const GraphAttachment& declared,
                          bool                   depth,
                          bool                   resolve) -> Result<empty, GraphExecutionError> {
        auto binding = context.bindings.resolve(declared.binding);
        if (binding.is_none())
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, declared.resource });
        auto view = (*binding)->Texture();
        if (view.is_none() || !view->valid() ||
            view->texture().identity().device != context.session.epoch())
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, declared.resource });
        if (! view->permits(true) ||
            (depth != (view->description().range.aspect == texture::Aspect::Depth)))
            return Err(
                GraphExecutionError { GraphExecutionStage::Unsupported, {}, declared.resource });
        if (view->description().range.mip_count != 1 ||
            view->description().range.layer_count != 1) {
            if (! view_device_) {
                auto created = TextureContext::create(context.session);
                if (created.is_err())
                    return Err(GraphExecutionError { GraphExecutionStage::Prepare, {},
                                                     declared.resource,
                                                     GraphExecutionCause::Texture(created.unwrap_err()) });
                view_device_ = Some(rstd::move(created).unwrap());
            }
            auto selected            = view->description();
            selected.dimension       = texture::Dimension::D2;
            selected.range.mip_count = selected.range.layer_count = 1;
            auto sliced = view_device_->CreateView(view->texture(), selected);
            if (sliced.is_err())
                return Err(GraphExecutionError { GraphExecutionStage::Prepare, {},
                                                 declared.resource,
                                                 GraphExecutionCause::Texture(sliced.unwrap_err()) });
            view = Some(rstd::move(sliced).unwrap());
        }
        const auto& range  = view->description().range;
        const auto& desc   = view->texture().description();
        auto        extent = texture::mip_extent(desc, range.first_mip);
        if (! info.extent.width) info.extent = { extent.width, extent.height };
        if (info.extent.width != extent.width || info.extent.height != extent.height ||
            (! resolve && samples.is_some() && *samples != desc.samples) ||
            (resolve && (desc.samples != 1 || samples.is_none() || *samples == 1 ||
                         ToVkType(desc.format) != info.signature.color_format)))
            return Err(GraphExecutionError { GraphExecutionStage::Binding, {}, declared.resource });
        if (! resolve) samples = Some(texture::Count(desc.samples));
        if (depth) {
            info.signature.depth_format         = ToVkType(desc.format);
            info.signature.depth_load_op        = attachment_load(declared.load);
            info.signature.depth_store_op       = attachment_store(declared.store);
            if (texture::format_layout(desc.format).stencil) {
                info.signature.depth_stencil_load_op = attachment_load(declared.load);
                info.signature.depth_stencil_store_op = attachment_store(declared.store);
            }
            info.signature.depth_initial_layout = info.signature.depth_final_layout =
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        } else if (! resolve) {
            info.signature.color_format         = ToVkType(desc.format);
            info.signature.color_load_op        = attachment_load(declared.load);
            info.signature.color_store_op       = attachment_store(declared.store);
            info.signature.color_initial_layout = info.signature.color_final_layout =
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        } else {
            info.signature.resolve_initial_layout = info.signature.resolve_final_layout =
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            info.signature.resolve_store_op = attachment_store(declared.store);
        }
        VkClearValue clear {};
        if (depth)
            clear.depthStencil = { declared.clear[usize()], declared.stencil };
        else
            for (unsigned i {}; i < 4; ++i) clear.color.float32[i] = declared.clear[usize(i)];
        auto native_work = GraphicsProbe::span(probe, GraphicsWork::AttachmentKey);
        auto native      = native_view(*view);
        (void)native_work.finish();
        if (native.is_err())
            return Err(GraphExecutionError { GraphExecutionStage::Prepare, {}, declared.resource,
                                             GraphExecutionCause::Texture(native.unwrap_err()) });
        auto index = usize(info.clear_count++);
        info.clear[index]   = clear;
        native_views[index] = native.unwrap();
        views[index]        = rstd::move(view).unwrap();
        return Ok(empty {});
    };
    if (description.color) {
        auto added = attachment(*description.color, false, false);
        if (added.is_err()) return Err(added.unwrap_err());
    }
    if (description.resolve) {
        auto added = attachment(*description.resolve, false, true);
        if (added.is_err()) return Err(added.unwrap_err());
    }
    if (description.depth) {
        auto added = attachment(*description.depth, true, false);
        if (added.is_err()) return Err(added.unwrap_err());
    }
    if (! samples) return Err(GraphExecutionError { GraphExecutionStage::Binding });
    info.signature.samples = VkSampleCountFlagBits(samples.unwrap());
    info.area = description.full_target
                    ? VkRect2D { { 0, 0 }, info.extent }
                    : VkRect2D { { rstd::int32_t(description.x), rstd::int32_t(description.y) },
                                 { description.width, description.height } };
    if (description.x > info.extent.width || description.y > info.extent.height ||
        info.area.extent.width > info.extent.width - description.x ||
        info.area.extent.height > info.extent.height - description.y)
        return Err(GraphExecutionError { GraphExecutionStage::Binding });
    (void)attachments.finish();
    auto count = usize(info.clear_count);
    auto target = registry_.TryEnsure(
        context.session.device(), info.signature, info.extent,
        slice<texture::TextureViewRef>::from_raw_parts(views.data(), count),
        slice<VkImageView>::from_raw_parts(native_views.data(), count), probe);
    if (target.is_err()) {
        if (context.session.lost()) {
            collect();
            return Err(GraphExecutionError { GraphExecutionStage::Prepare, {}, {},
                                             GraphExecutionCause::Native(VK_ERROR_DEVICE_LOST) });
        }
        return Err(GraphExecutionError { GraphExecutionStage::Prepare, {}, {},
                                         GraphExecutionCause::Resource(rstd::move(target).unwrap_err()) });
    }
    auto result = GraphicsProbe::span(probe, GraphicsWork::ScopeResult);
    auto resources   = rstd::move(target).unwrap();
    info.render_pass  = **resources.render_pass;
    info.framebuffer  = **resources.framebuffer;
    return Ok(rstd::sync::Arc<dyn<PreparedGraphicsScope>>::make(GraphicsScopeResources {
        context.session, info, rstd::move(views), rstd::move(resources.render_pass),
        rstd::move(resources.framebuffer) }));
}
} // namespace vrento::vulkan
