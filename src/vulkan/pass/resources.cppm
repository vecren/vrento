export module vrento:vulkan.pass.resources;
import rstd;
import :resource_registry.system;
import :vulkan.pipeline_layout;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

export namespace vrento::vulkan
{
class GraphicsCompileResources {
    DeviceSession                                session_;
    Arc<rstd::sync::Mutex<resource_registry::RenderResourceSystem>> owner_;
    PipelineLayoutAssignments                    layouts_;
    struct Prepared {
        resource::PipelineUseHandle            use;
        resource_registry::PipelinePreparation value;
    };
    rstd::sync::Mutex<Vec<Prepared>> prepared_;

public:
    GraphicsCompileResources(DeviceSession                                session,
                             Arc<rstd::sync::Mutex<resource_registry::RenderResourceSystem>> owner,
                             PipelineLayoutAssignments                    layouts)
        : session_(rstd::move(session)), owner_(rstd::move(owner)), layouts_(rstd::move(layouts)) {}
    auto session() const -> const DeviceSession& { return session_; }
    auto prepared(resource::PipelineUseHandle use) const
        -> Option<resource_registry::PipelinePreparation> {
        auto prepared = prepared_.lock().unwrap();
        for (const auto& entry : *prepared)
            if (entry.use == use)
                return Some(entry.value.clone());
        return None();
    }
    auto Prepare(resource::PipelineUseHandle pipeline, resource::RenderPassUseHandle render_pass,
                 const PipelineResourceRequest& recipe, const DeviceSession& session,
                 const Option<Arc<PipelineStateRecipe>>& state = None()) const
        -> Result<vrento::Preparation<resource_registry::PipelinePreparation>,
                  resource::ResourceError> {
        auto layout = layouts_.Resolve(pipeline);
        if (! layout)
            return Err(
                resource::ResourceError { .kind    = resource::ResourceErrorKind::MissingDefinition,
                                          .message = "pipeline layout unavailable"_Str });
        auto result = [&] {
            auto resources = owner_->lock().unwrap();
            if (state)
                return resources->PreparePipeline(pipeline,
                                               render_pass,
                                               session.device(),
                                               *state,
                                               *layout,
                                               MakeRenderPassResourceDesc(recipe));
            auto request            = recipe.clone();
            request.pipeline_layout = *layout;
            request.raster.depthClampEnable &= session.device().capabilities().depth_clamp;
            return resources->PreparePipeline(
                pipeline, render_pass, session.device(), rstd::move(request));
        }();
        if (result.is_err()) {
            auto error = result.unwrap_err();
            error.contexts.push(resource::ResourceErrorContext::Pipeline(pipeline, render_pass));
            return Err(rstd::move(error));
        }
        if (! result->ready()) return Ok(PendingPreparation {});
        auto value = result->take_ready();
        auto prepared = prepared_.lock().unwrap();
        prepared->retain([&](const Prepared& entry) {
            return entry.use != pipeline;
        });
        prepared->push({ pipeline, value.clone() });
        return Ok(rstd::move(value));
    }
};
} // namespace vrento::vulkan
