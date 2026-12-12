#include <rstd/macro.hpp>
#include <rstd/test/gtest.hpp>
import rstd;
import rstd.test;
import vrento;
import vrento.tests.shaders;

import vrento.tests.pass_set;

using namespace rstd::prelude;

namespace vk  = vrento::vulkan;
namespace tex = vrento::texture;
namespace rg  = vrento::vulkan;
namespace vrento_test::texture_vulkan
{
auto read(vk::TextureContext&, tex::TextureViewRef, unsigned, unsigned) -> Vec<u8>;
}
namespace vrento_test::graph_vulkan
{
struct Assets {
    // The test thread owns all frame preparation and recording in this fixture.
    mutable Option<tex::SubmissionToken>                        gate;
    vk::DeviceSession                                           session;
    mutable vrento::resource_registry::DescriptorLayoutRegistry descriptors;
    mutable vrento::resource_registry::PipelineLayoutRegistry   layouts;
    mutable vrento::resource_registry::RenderPassRegistry       render_passes;
    mutable vrento::resource_registry::PipelineRegistry         pipelines;
    tex::SamplerRef                                             sampler;
    Option<vrento::resource_registry::PipelineLayoutResult>     layout;
    mutable Option<vrento::resource::PipelineRecipeHandle>      recipe;
    mutable unsigned                                            live {}, prepares {};
    mutable bool                  fail_prepare {}, fail_record {}, pending {}, green {};
    mutable VkColorComponentFlags write_mask { 15 };
    mutable bool                  freeze_descriptor {};
    mutable rg::GraphSerial       fail_pass {};
    mutable Option<vrento::resource_registry::PreparedDescriptorBinding> descriptor_source;
    Assets(vk::DeviceSession device, tex::SamplerRef sample)
        : session(rstd::move(device)), sampler(rstd::move(sample)) {
        vrento::resource_registry::PipelineLayoutRequest request;
        vk::DescriptorSetInfo                            set;
        set.bindings.push(
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT });
        request.descriptor_sets.push(rstd::move(set));
        layout = Some(layouts.Ensure(session.device(), request, descriptors).unwrap());
    }
};
struct Prepared {
    rstd::sync::Arc<Assets>                                      assets;
    rg::GraphSerial                                              kind;
    Option<vrento::resource_registry::PipelineResourceResult>    pipeline;
    vvk::Framebuffer                                             framebuffer;
    Option<vrento::resource_registry::PreparedDescriptorBinding> descriptor;
    Prepared(rstd::sync::Arc<Assets> owner, rg::GraphSerial type)
        : assets(rstd::move(owner)), kind(type) {
        ++assets->live;
    }
    Prepared(const Prepared&) = delete;
    Prepared(Prepared&& other)
        : assets(other.assets.clone()),
          kind(other.kind),
          pipeline(rstd::move(other.pipeline)),
          framebuffer(rstd::move(other.framebuffer)),
          descriptor(rstd::move(other.descriptor)) {
        ++assets->live;
    }
    ~Prepared() { --assets->live; }
    auto Record(vk::GraphRecordContext&) const -> Result<empty, vk::GraphExecutionError>;
};
struct SurfaceImage {
    vk::DeviceSession   session;
    vvk::AllocatedImage image;
    vvk::ImageView      view;
    explicit SurfaceImage(vk::DeviceSession device): session(rstd::move(device)) {}
};
struct SurfaceClearDraw {
    auto Record(vk::GraphRecordContext&) const -> Result<empty, vk::GraphExecutionError> {
        return Ok(empty {});
    }
};
struct SurfaceClearBackend {
    auto Prepare(const rg::PassExecutionInfo&, const vk::GraphPrepareContext&)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<vk::VulkanPass>>>,
                  vk::GraphExecutionError>;
};
struct UncertainSubmit {
    using Ordering = rstd::sync::atomic::Ordering;
    rstd::sync::atomic::Atomic<u32> calls;
    unsigned                        fail_at;
    explicit UncertainSubmit(unsigned count = 0, unsigned failure = 1)
        : calls(u32(count)), fail_at(failure) {}
    UncertainSubmit(UncertainSubmit&& other)
        : calls(other.calls.load(Ordering::Relaxed)), fail_at(other.fail_at) {}
    auto Submit(const vvk::Queue& queue, const VkSubmitInfo& info, VkFence fence) const
        -> VkResult {
        auto result = queue.Submit(info, fence);
        auto call   = calls.fetch_add(u32(1), Ordering::Relaxed) + u32(1);
        return result == VK_SUCCESS && call == u32(fail_at) ? VK_ERROR_UNKNOWN : result;
    }
};
struct Backend {
    rstd::sync::Arc<Assets> assets;
    auto                    Prepare(const rg::PassExecutionInfo&, const vk::GraphPrepareContext&)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<vk::VulkanPass>>>,
                  vk::GraphExecutionError>;
};
struct ScopeCalls {
    mutable unsigned                   count {};
    mutable bool                       pending {};
    bool                               rewrite_second_clear {};
    mutable Vec<rstd::array<float, 4>> clear_colors;
};
struct RecordingTextureBinding {
    vk::GraphTextureBinding                                      texture;
    rstd::sync::Arc<rstd::sync::Mutex<Vec<vk::PassResourceUse>>> calls;
};
struct CountingScopes {
    rstd::sync::Arc<ScopeCalls> calls;
    vk::GraphicsScopeCache      cache;
    auto Prepare(const rg::GraphicsDescription& description, const vk::GraphPrepareContext& context)
        -> Result<vk::Preparation<rstd::sync::Arc<dyn<vk::PreparedGraphicsScope>>>,
                  vk::GraphExecutionError> {
        ++calls->count;
        if (calls->pending) {
            calls->pending = false;
            return Ok(vk::PendingPreparation {});
        }
        if (description.color) {
            calls->clear_colors.push(rstd::array<float, 4>(description.color->clear));
            if (calls->rewrite_second_clear && calls->clear_colors.len() == usize(2)) {
                auto rewritten         = description;
                rewritten.color->clear = { 0.f, 0.f, 1.f, 1.f };
                return cache.Prepare(rewritten, context);
            }
        }
        return cache.Prepare(description, context);
    }
};
} // namespace vrento_test::graph_vulkan
namespace rstd
{

template<>
struct Impl<vk::GraphBinding, vrento_test::graph_vulkan::RecordingTextureBinding>
    : ImplBase<vrento_test::graph_vulkan::RecordingTextureBinding> {
    auto Info() const -> vk::GraphBindingInfo { return self().texture.Info(); }
    auto Texture() const -> Option<tex::TextureViewRef> { return self().texture.Texture(); }
    auto Use(tex::Submission& work, const vk::PassResourceUse& use,
             const vk::GraphBindingFrame& frame) const -> Result<empty, vk::GraphExecutionError> {
        self().calls->lock().unwrap()->push(vk::PassResourceUse(use));
        return self().texture.Use(work, use, frame);
    }
    auto Freeze(bool read_only, vk::GraphBindingFrame& frame) const
        -> vk::GraphBinding::FreezeResult {
        auto frozen = self().texture.Freeze(read_only, frame);
        if (frozen.is_err()) return Err(frozen.unwrap_err());
        return Ok(None());
    }
    auto Release(tex::Submission& work, rstd::uint32_t family,
                 const vk::PassResourceUse& next) const -> Result<empty, vk::GraphExecutionError> {
        return self().texture.Release(work, family, next);
    }
};

template<>
struct Impl<vk::GraphicsScopeBackend, vrento_test::graph_vulkan::CountingScopes>
    : ImplBase<vrento_test::graph_vulkan::CountingScopes> {
    auto Prepare(const rg::GraphicsDescription& description, const vk::GraphPrepareContext& context)
        -> Result<vk::Preparation<sync::Arc<dyn<vk::PreparedGraphicsScope>>>,
                  vk::GraphExecutionError> {
        return self().Prepare(description, context);
    }
};

template<>
struct Impl<vk::VulkanPassBackend, vrento_test::graph_vulkan::SurfaceClearBackend>
    : ImplBase<vrento_test::graph_vulkan::SurfaceClearBackend> {
    auto Prepare(const rg::PassExecutionInfo& pass, const vk::GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<sync::Arc<dyn<vk::VulkanPass>>>,
                  vk::GraphExecutionError> {
        return self().Prepare(pass, context);
    }
};
template<>
struct Impl<vk::NativeQueueSubmit, vrento_test::graph_vulkan::UncertainSubmit>
    : ImplBase<vrento_test::graph_vulkan::UncertainSubmit> {
    auto Submit(const vvk::Queue& queue, const VkSubmitInfo& info, VkFence fence) const
        -> VkResult {
        return self().Submit(queue, info, fence);
    }
};

template<>
struct Impl<vk::VulkanPassBackend, vrento_test::graph_vulkan::Backend>
    : ImplBase<vrento_test::graph_vulkan::Backend> {
    auto Prepare(const rg::PassExecutionInfo& pass, const vk::GraphPrepareContext& context)
        -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<vk::VulkanPass>>>,
                  vk::GraphExecutionError> {
        return self().Prepare(pass, context);
    }
};
template<>
struct Impl<vk::VulkanPass, rstd::sync::Arc<vrento_test::graph_vulkan::Prepared>>
    : VulkanPassImplementation<rstd::sync::Arc<vrento_test::graph_vulkan::Prepared>> {
    auto Record(vk::GraphRecordContext& context) const -> Result<empty, vk::GraphExecutionError> {
        return self()->Record(context);
    }
};
} // namespace rstd
namespace vrento_test::graph_vulkan
{
auto SurfaceClearBackend::Prepare(const rg::PassExecutionInfo&, const vk::GraphPrepareContext&)
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<vk::VulkanPass>>>,
              vk::GraphExecutionError> {
    return Ok(rstd::sync::Arc<dyn<vk::VulkanPass>>::make(SurfaceClearDraw {}));
}
template<rstd::size_t N>
auto shader(const unsigned (&words)[N], vrento::ShaderType stage) -> vk::Uni_ShaderSpv {
    auto value   = Box<vk::ShaderSpv>::make();
    value->stage = stage;
    value->spirv = vrento::ShaderCode::from(slice<rstd::uint32_t>::from_raw_parts(words, usize(N)));
    return value;
}
auto Backend::Prepare(const rg::PassExecutionInfo& pass, const vk::GraphPrepareContext& context)
    -> Result<vrento::vulkan::Preparation<rstd::sync::Arc<dyn<vk::VulkanPass>>>,
              vk::GraphExecutionError> {
    ++assets->prepares;
    if (assets->pending && pass.kind == 2) return Ok(vrento::vulkan::PendingPreparation {});
    if (assets->fail_prepare && pass.kind == 2)
        return Err(vk::GraphExecutionError { vk::GraphExecutionStage::Prepare });
    auto prepared = rstd::sync::Arc<Prepared>::make(assets.clone(), pass.kind);
    if (pass.kind == 2) {
        vk::GraphicsPipeline defaults;
        defaults.toDefault();
        vk::PipelineResourceRequest request;
        request.pipeline_layout                  = assets->layout->handle;
        request.topology                         = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        request.depth                            = defaults.depth;
        request.raster                           = defaults.raster;
        request.multisample                      = defaults.multisample;
        request.color_blend.colorWriteMask       = assets->write_mask;
        auto scope                               = (*context.scope)->Info();
        request.multisample.rasterizationSamples = scope.signature.samples;
        request.color_load_op                    = VK_ATTACHMENT_LOAD_OP_CLEAR;
        request.color_initial_layout             = request.color_final_layout =
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        request.shader_stages.push(shader(shaders::vertex.words, vrento::ShaderType::VERTEX));
        request.shader_stages.push(
            assets->green ? shader(shaders::fragment.words, vrento::ShaderType::FRAGMENT)
                          : shader(shaders::graph_fragment.words, vrento::ShaderType::FRAGMENT));
        if (assets->recipe.is_none())
            assets->recipe = assets->pipelines.RegisterRecipe(rstd::move(request), assets->layouts);
        prepared.get_mut().unwrap()->pipeline = Some(assets->pipelines
                                                         .EnsureRecipe(context.session.device(),
                                                                       *assets->recipe,
                                                                       scope.signature,
                                                                       assets->render_passes,
                                                                       assets->layouts)
                                                         .unwrap());
        auto source =
            context.bindings.resolve(pass.uses[usize()].binding).unwrap()->Texture().unwrap();
        auto target =
            context.bindings.resolve(pass.uses[usize(1)].binding).unwrap()->Texture().unwrap();
        auto  view   = vk::native_view(target).unwrap();
        auto& device = context.session.device().handle();
        rstd_assert(view && scope.extent.width == 4 && scope.extent.height == 4);
        const auto layout =
            assets->descriptors.Resolve(assets->layout->physical->descriptor_layouts[usize()])
                .unwrap();
        auto sampled = vk::sampled_image(source, assets->sampler).unwrap();
        vrento::resource_registry::DescriptorImageBinding binding { 0,
                                                                    sampled.image,
                                                                    sampled.layout };
        auto& owner = assets->session.graphics_resources().descriptor_snapshots;
        auto  original =
            owner
                .Prepare(context.session.device(),
                         0,
                         *layout,
                         slice<vrento::resource_registry::DescriptorImageBinding>::from_raw_parts(
                             &binding, usize(1)),
                         {},
                         vrento::resource_registry::DescriptorBindingReuse::Exclusive)
                .unwrap();
        assets->descriptor_source = Some(original.clone());
        prepared.get_mut().unwrap()->descriptor =
            assets->freeze_descriptor
                ? Some(owner.Snapshot(context.session.device(), original, assets->descriptors)
                           .unwrap())
                : Some(rstd::move(original));
    }
    return Ok(rstd::sync::Arc<dyn<vk::VulkanPass>>::make(rstd::move(prepared)));
}
auto Prepared::Record(vk::GraphRecordContext& context) const
    -> Result<empty, vk::GraphExecutionError> {
    if ((assets->fail_record && kind == 2) || context.pass.id.value == assets->fail_pass)
        return Err(vk::GraphExecutionError { vk::GraphExecutionStage::Record });
    auto        command = vk::native_recording(context.submission, context.session).unwrap();
    const auto& d       = context.session.device().handle().Dispatch();
    if (kind == 5) {
        auto waited = context.submission.commands()->Wait(*assets->gate, tex::Stages::All);
        if (waited.is_err())
            return Err(vk::GraphExecutionError {
                vk::GraphExecutionStage::Access,
                {},
                {},
                vrento::vulkan::GraphExecutionCause::Texture(waited.unwrap_err()) });
        return Ok(empty {});
    }
    if (kind == 1) {
        tex::TextureUpload upload;
        upload.target = context.texture(context.pass.uses[usize()].binding).unwrap();
        upload.width = upload.height = 4;
        Vec<u8> bytes;
        bytes.resize(usize(64), u8(41));
        for (usize alpha(3); alpha < bytes.len(); alpha += usize(4)) bytes[alpha] = u8(255);
        upload.bytes = rstd::move(bytes);
        auto result  = context.submission.commands()->Upload(rstd::move(upload));
        if (result.is_err())
            return Err(vk::GraphExecutionError {
                vk::GraphExecutionStage::Record,
                {},
                {},
                vrento::vulkan::GraphExecutionCause::Texture(result.unwrap_err()) });
    } else if (kind == 2) {
        d.vkCmdBindPipeline(
            command, VK_PIPELINE_BIND_POINT_GRAPHICS, *pipeline->pipeline->pipeline.handle);
        vvk::CommandBuffer                                      cmd(command, d);
        vrento::resource_registry::DescriptorBindingRecordState state;
        descriptor->Record(cmd, pipeline->pipeline->pipeline.layout, state);
        d.vkCmdDraw(command, 3, 1, 0, 0);
    } else {
        auto        source = context.texture(context.pass.uses[usize()].binding).unwrap();
        auto        target = context.texture(context.pass.uses[usize(1)].binding).unwrap();
        VkImageCopy region {};
        region.srcSubresource = region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.extent                                 = { 4, 4, 1 };
        d.vkCmdCopyImage(command,
                         vk::native_texture(source.texture()).unwrap(),
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         vk::native_texture(target.texture()).unwrap(),
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1,
                         &region);
    }
    return Ok(empty {});
}
auto graph() -> rg::VulkanPassSet {
    rg::VulkanPassData data { .scope = 77 };
    for (unsigned i = 1; i <= 3; ++i) data.resources.push({ .id = { i, 1 } });
    rg::PassExecutionInfo upload { .id    = { 10 },
                                   .kind  = 1,
                                   .queue = { 1, rg::QueueClass::Transfer } };
    upload.uses.push(
        { { 1, 1 }, 1, rg::GraphAccess::Write, rg::PassUsage::Transfer, rg::PassStages::Transfer });
    rg::PassExecutionInfo draw { .id = { 20 }, .kind = 2 };
    draw.uses.push({ { 1, 1 }, 1 });
    draw.uses.push({ { 2, 1 },
                     1,
                     rg::GraphAccess::Write,
                     rg::PassUsage::ColorAttachment,
                     rg::PassStages::Color });
    draw.graphics =
        Some(rg::GraphicsDescription { .color = Some(rg::GraphAttachment { { 2, 1 } }) });
    rg::PassExecutionInfo copy { .id    = { 30 },
                                 .kind  = 3,
                                 .queue = { 1, rg::QueueClass::Transfer } };
    copy.uses.push(
        { { 2, 1 }, 1, rg::GraphAccess::Read, rg::PassUsage::Transfer, rg::PassStages::Transfer });
    copy.uses.push(
        { { 3, 1 }, 1, rg::GraphAccess::Write, rg::PassUsage::Transfer, rg::PassStages::Transfer });
    data.passes.push(rstd::move(copy));
    data.passes.push(rstd::move(draw));
    data.passes.push(rstd::move(upload));
    return vrento_test::make_pass_set(rstd::move(data)).unwrap();
}
auto queue_graph() -> rg::VulkanPassSet {
    auto               original = graph();
    rg::VulkanPassData data { .scope = original.scope() };
    for (const auto& resource : original.resources())
        data.resources.push(rg::GraphBindingRequirement(resource));
    for (const auto& pass : original.passes()) data.passes.push(pass.clone());
    rg::PassExecutionInfo consumer { .id = { 40 }, .kind = 4 };
    consumer.uses.push(
        { { 3, 1 }, 1, rg::GraphAccess::Read, rg::PassUsage::Transfer, rg::PassStages::Transfer });
    data.passes.push(rstd::move(consumer));
    return vrento_test::make_pass_set(rstd::move(data)).unwrap();
}
void queue_output(vk::DeviceSession session, vk::QueueParameters transfer, bool fail = false,
                  bool uncertain = false) {
    auto queue          = vk::TextureContext::create(session).unwrap();
    auto assets         = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    assets->fail_record = fail;
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned i = 1; i <= 3; ++i)
        backends.bind(i, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    backends.bind(4, 1, Box<dyn<vk::VulkanPassBackend>>::make(SurfaceClearBackend {})).unwrap();
    auto                        description = queue_graph();
    vrento_test::BindingSources bindings;
    Vec<tex::TextureViewRef>    views;
    for (unsigned i = 1; i <= 3; ++i) {
        tex::TextureDesc desc;
        desc.extent = { 4, 4 };
        desc.usage  = tex::Usage::Sampled | tex::Usage::ColorAttachment |
                      tex::Usage::TransferDestination | tex::Usage::TransferSource;
        auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        bindings.add({ i, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
        views.push(rstd::move(view));
    }
    vk::GraphQueueAssignment assignments[] { { { 0, rg::QueueClass::Graphics },
                                               session.device().graphics_queue() },
                                             { { 1, rg::QueueClass::Transfer }, transfer } };
    Option<rstd::sync::Arc<dyn<vk::NativeQueueSubmit>>> submitter;
    if (uncertain)
        submitter =
            Some(rstd::sync::Arc<dyn<vk::NativeQueueSubmit>>::make(UncertainSubmit { 0, 2 }));
    auto program   = vk::GraphQueueProgram::prepare(
                         session,
                         description,
                         bindings.for_layout(description.binding_layout()),
                         backends,
                         slice<vk::GraphQueueAssignment>::from_raw_parts(assignments, usize(2)),
                         rstd::move(submitter))
                         .unwrap();
    auto submitted = program.execute();
    if (submitted.error() && ! fail && ! uncertain) {
        const auto& error = *submitted.error();
        rstd::io::eprintln("queue graph stage={} resource={} native={}",
                           unsigned(error.stage),
                           error.resource.value,
                           error.texture_error() ? int((*error.texture_error())->kind)
                                                 : int(error.native_result()));
    }
    if (uncertain) {
        rstd_assert(submitted.status() == vk::GraphSubmissionStatus::Uncertain);
        rstd_assert(submitted.accepted().len() == usize(1));
        rstd_assert(submitted.poll().is_err() && ! submitted.ready().unwrap());
        rstd_assert(views[usize(1)].texture().content_revision() == 0);
        rstd_assert(views[usize(2)].texture().content_revision() == 0);
        rstd_assert(session.wait_idle() == VK_SUCCESS);
        rstd_assert(session.validation_errors() == 0);
        return;
    }
    rstd_assert(submitted.status() ==
                (fail ? vk::GraphSubmissionStatus::Partial : vk::GraphSubmissionStatus::Submitted));
    rstd_assert(submitted.accepted().len() == usize(fail ? 1 : 4));
    if (fail) rstd_assert(! submitted.ready().unwrap());
    submitted.wait().unwrap();
    if (fail) {
        auto diagnostic = submitted.failure();
        ASSERT_TRUE(diagnostic);
        auto error = submitted.take_error();
        ASSERT_TRUE(error);
        EXPECT_EQ(error->stage, diagnostic->stage);
        EXPECT_FALSE(submitted.take_error());
        EXPECT_FALSE(submitted.error());
        EXPECT_EQ(submitted.status(), vk::GraphSubmissionStatus::Partial);
        error = None();
        EXPECT_EQ(submitted.failure()->diagnostic.message.as_str(),
                  diagnostic->diagnostic.message.as_str());
        rstd_assert(views[usize(2)].texture().content_revision() == 0);
        auto recovery = queue.Begin().unwrap();
        recovery.commands()
            ->UseTexture({ views[usize()],
                           tex::Access::Sampled,
                           tex::Stages::Fragment,
                           false,
                           None(),
                           true })
            .unwrap();
        queue.wait(queue.Submit(rstd::move(recovery)).unwrap()).unwrap();
    } else
        rstd_assert(submitted.ready().unwrap());
    auto pixels = vrento_test::texture_vulkan::read(queue, views[usize(fail ? 0 : 2)], 0, 0);
    for (usize i {}; i < pixels.len(); ++i)
        rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphQueue, SameQueue) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    queue_output(session, session.device().graphics_queue());
}
TEST(GraphQueue, UncertainSubmission) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    queue_output(session, session.device().graphics_queue(), false, true);
}
TEST(GraphQueue, CompletionSet) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    Option<vk::QueueParameters> other;
    for (auto queue : session.device().queues())
        if ((queue.flags & VK_QUEUE_COMPUTE_BIT) &&
            *queue.handle != *session.device().graphics_queue().handle) {
            other = Some(vk::QueueParameters(queue));
            break;
        }
    if (! other) GTEST_SKIP();
    auto queue  = vk::TextureContext::create(session).unwrap();
    auto assets = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    VkSemaphoreTypeCreateInfo type { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    info.pNext = &type;
    vvk::Semaphore semaphore;
    rstd_assert(session.device().handle().CreateSemaphore(info, semaphore) == VK_SUCCESS);
    auto handle = *semaphore;
    assets->gate =
        Some(queue
                 .ImportDependency(
                     handle, 1, rstd::sync::Arc<dyn<rstd::any::Any>>::make(rstd::move(semaphore)))
                 .unwrap());
    auto               original = queue_graph();
    rg::VulkanPassData data { .scope = original.scope() };
    for (const auto& resource : original.resources())
        data.resources.push(rg::GraphBindingRequirement(resource));
    for (const auto& pass : original.passes()) data.passes.push(pass.clone());
    data.passes.push({ .id = { 50 }, .kind = 5, .queue = { 3, rg::QueueClass::Compute } });
    vrento_test::BindingSources bindings;
    for (unsigned i = 1; i <= 3; ++i) {
        tex::TextureDesc desc;
        desc.extent = { 4, 4 };
        desc.usage  = tex::Usage::Sampled | tex::Usage::ColorAttachment |
                      tex::Usage::TransferSource | tex::Usage::TransferDestination;
        auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        bindings.add({ i, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
    }
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned kind = 1; kind <= 5; ++kind)
        if (kind == 4)
            backends.bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(SurfaceClearBackend {}))
                .unwrap();
        else
            backends
                .bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
                .unwrap();
    vk::GraphQueueAssignment assignments[] {
        { { 0, rg::QueueClass::Graphics }, session.device().graphics_queue() },
        { { 1, rg::QueueClass::Transfer }, session.device().graphics_queue() },
        { { 3, rg::QueueClass::Compute }, *other }
    };
    auto described = vrento_test::make_pass_set(rstd::move(data)).unwrap();
    auto schedule  = described.compile().unwrap();
    auto program   = vk::GraphQueueProgram::prepare(
                         session,
                         described,
                         bindings.for_layout(described.binding_layout()),
                         backends,
                         slice<vk::GraphQueueAssignment>::from_raw_parts(assignments, usize(3)))
                         .unwrap();
    auto submitted = program.execute();
    rstd_assert(submitted.status() == vk::GraphSubmissionStatus::Submitted);
    for (usize batch {}; batch < schedule.batches.len(); ++batch)
        if (schedule.batches[batch].queue.value != 3)
            queue.wait(submitted.accepted()[batch]).unwrap();
    rstd_assert(! submitted.poll().unwrap() && ! submitted.ready().unwrap());
    auto                  signal = vrento_test::timeline_signal(session);
    VkSemaphoreSignalInfo released { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
    released.semaphore = handle;
    released.value     = 1;
    rstd_assert(signal && signal(*session.device().handle(), &released) == VK_SUCCESS);
    submitted.wait().unwrap();
    rstd_assert(submitted.ready().unwrap() && session.validation_errors() == 0);
}
TEST(GraphQueue, SharedFamily) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    for (auto queue : session.device().queues())
        if (queue.family_index == session.device().graphics_queue().family_index &&
            queue.queue_index != 0) {
            queue_output(session, queue);
            return;
        }
    GTEST_SKIP();
}
TEST(GraphQueue, CrossFamily) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    for (auto queue : session.device().queues())
        if (queue.family_index != session.device().graphics_queue().family_index &&
            (queue.flags &
             (VK_QUEUE_TRANSFER_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT))) {
            rstd::io::eprintln("graphics family={} transfer family={} index={} flags={}",
                               session.device().graphics_queue().family_index,
                               queue.family_index,
                               queue.queue_index,
                               queue.flags);
            queue_output(session, queue);
            queue_output(session, queue, true);
            return;
        }
    GTEST_SKIP();
}
TEST(GraphVulkan, BindPrepareRecordAndRetire) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue   = vk::TextureContext::create(session).unwrap();
    auto assets  = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned i = 1; i <= 3; ++i)
        backends.bind(i, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    auto                       original = graph();
    Vec<vk::PassExecutionInfo> declarations;
    for (const auto& pass : original.passes()) declarations.push(pass.clone());
    auto description =
        vk::VulkanPassSet::associate(
            vrento::fg::decode_frame_graph(
                vrento::fg::encode_frame_graph(original.frame_graph()).unwrap().as_slice())
                .unwrap(),
            rstd::move(declarations))
            .unwrap();
    for (unsigned frame {}; frame < 2; ++frame) {
        vrento_test::BindingSources bindings;
        Vec<tex::TextureViewRef>    views;
        for (unsigned i = 1; i <= 3; ++i) {
            tex::TextureDesc desc;
            desc.extent = { 4, 4 };
            desc.usage  = tex::Usage::Sampled | tex::Usage::ColorAttachment |
                          tex::Usage::TransferDestination | tex::Usage::TransferSource;
            auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
            bindings.add(
                { i, 1 },
                rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
            views.push(rstd::move(view));
        }
        if (! frame) {
            rstd_assert(
                vk::PreparedGraphProgram::prepare(
                    session, description, vk::GraphBindings(description.binding_layout()), backends)
                    .unwrap_err()
                    .stage == vk::GraphExecutionStage::Binding);
            rstd_assert(
                vk::PreparedGraphProgram::prepare(
                    session, description, bindings.for_layout(original.binding_layout()), backends)
                    .unwrap_err()
                    .stage == vk::GraphExecutionStage::Binding);
            auto foreign_session = vk::DeviceSession::create({ .validation = true }).unwrap();
            auto foreign_queue   = vk::TextureContext::create(foreign_session).unwrap();
            auto foreign_view =
                foreign_queue
                    .CreateView(foreign_queue.CreateTexture(tex::TextureDesc { .extent = { 4, 4 } })
                                    .unwrap(),
                                {})
                    .unwrap();
            vrento_test::BindingSources foreign;
            foreign.add({ 1, 1 },
                        rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
                            vk::GraphTextureBinding(foreign_view)));
            for (unsigned i = 2; i <= 3; ++i)
                foreign.add({ i, 1 },
                            rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
                                vk::GraphTextureBinding(views[usize(i - 1)])));
            rstd_assert(
                vk::PreparedGraphProgram::prepare(session,
                                                  description,
                                                  foreign.for_layout(description.binding_layout()),
                                                  backends)
                    .unwrap_err()
                    .stage == vk::GraphExecutionStage::Device);
            rg::VulkanPassData unknown;
            unknown.scope = description.scope();
            for (const auto& resource : description.resources())
                unknown.resources.push(rg::GraphBindingRequirement(resource));
            for (const auto& pass : description.passes()) unknown.passes.push(pass.clone());
            unknown.passes[usize()].schema_version = 2;
            auto unknown_graph = vrento_test::make_pass_set(rstd::move(unknown)).unwrap();
            rstd_assert(vk::PreparedGraphProgram::prepare(
                            session,
                            unknown_graph,
                            bindings.for_layout(unknown_graph.binding_layout()),
                            backends)
                            .unwrap_err()
                            .stage == vk::GraphExecutionStage::Schema);
            rstd_assert(assets->live == 0);
            assets->fail_prepare = true;
            rstd_assert(
                vk::PreparedGraphProgram::prepare(session,
                                                  description,
                                                  bindings.for_layout(description.binding_layout()),
                                                  backends)
                    .is_err());
            rstd_assert(assets->live == 0);
            assets->fail_prepare = false;
            assets->pending      = true;
            rstd_assert(! vk::PreparedGraphProgram::prepare(
                              session,
                              description,
                              bindings.for_layout(description.binding_layout()),
                              backends)
                              .unwrap()
                              .ready());
            rstd_assert(assets->live == 0 && views[usize(1)].texture().content_revision() == 0);
            assets->pending = false;
        }
        auto prepared = vk::PreparedGraphProgram::prepare(
            session, description, bindings.for_layout(description.binding_layout()), backends);
        if (prepared.is_err()) {
            auto error = prepared.unwrap_err();
            rstd::io::eprintln("graph prepare stage={} pass={} resource={}",
                               unsigned(error.stage),
                               error.pass.value,
                               error.resource.value);
        }
        auto program = Some(rstd::move(prepared).unwrap());
        if (! frame) {
            assets->fail_record = true;
            {
                auto cancelled = queue.Begin().unwrap();
                auto receipt   = cancelled.receipt();
                rstd_assert(program->record(cancelled).is_err());
                rstd_assert(receipt.cancelled() && ! cancelled.valid());
                assets->fail_record = false;
                auto retry          = queue.Begin().unwrap();
                rstd_assert(program->record(retry).is_ok());
                retry.discard();
            }
            assets->fail_record = false;
        }
        auto work = queue.Begin().unwrap();
        program->record(work).unwrap();
        auto token = queue.Submit(rstd::move(work)).unwrap();
        program    = None();
        rstd_assert(assets->live == 3);
        queue.wait(token).unwrap();
        queue.Poll().unwrap();
        rstd_assert(assets->live == 0);
        auto pixels = vrento_test::texture_vulkan::read(queue, views[usize(2)], 0, 0);
        rstd_assert(pixels.len() == usize(64));
        for (usize i {}; i < pixels.len(); ++i)
            rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    }
    rstd_assert(assets->pipelines.stats().creations == u64(1));
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, VersionedBindings) {
    auto             session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto             queue   = vk::TextureContext::create(session).unwrap();
    tex::TextureDesc texture_description;
    texture_description.extent = { 4, 4 };
    texture_description.usage =
        tex::Usage::Sampled | tex::Usage::TransferSource | tex::Usage::TransferDestination;
    auto first  = queue.CreateView(queue.CreateTexture(texture_description).unwrap(), {}).unwrap();
    auto second = queue.CreateView(queue.CreateTexture(texture_description).unwrap(), {}).unwrap();
    vrento_test::BindingSources bindings;
    bindings.add_version(
        { { 1, 1 }, 1 },
        rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(first)));
    bindings.add_version(
        { { 1, 1 }, 2 },
        rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(second)));
    vk::VulkanPassData    data { .scope = 77, .resources = bindings.requirements() };
    vk::PassExecutionInfo upload { .id    = { 10 },
                                   .kind  = 1,
                                   .queue = { 1, vk::QueueClass::Transfer } };
    upload.uses.push(
        { { 1, 1 }, 1, vk::GraphAccess::Write, vk::PassUsage::Transfer, vk::PassStages::Transfer });
    data.passes.push(rstd::move(upload));
    data.passes.push(vrento_test::texture_copy_pass({ 20 }, { 1, 1 }, 1, { 1, 1 }, 2));
    auto described = vrento_test::make_pass_set(rstd::move(data)).unwrap();
    auto assets    = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    vk::VulkanPassBackends backends;
    backends.bind(1, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() })).unwrap();
    vk::register_texture_passes(backends).unwrap();
    auto prepared =
        vk::PreparedGraphProgram::prepare(
            session, described, bindings.for_layout(described.binding_layout()), backends)
            .unwrap();
    auto cancelled = queue.Begin().unwrap();
    prepared.record(cancelled).unwrap();
    cancelled.discard();
    auto work = queue.Begin().unwrap();
    prepared.record(work).unwrap();
    queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
    rstd::array<tex::TextureViewRef, 2> versions { first, second };
    for (auto view : versions) {
        auto pixels = vrento_test::texture_vulkan::read(queue, view, 0, 0);
        for (usize i {}; i < pixels.len(); ++i)
            rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    }
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, PlannedTextureAliases) {
    auto             session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto             queue   = vk::TextureContext::create(session).unwrap();
    tex::TextureDesc desc;
    desc.extent = { 4, 4 };
    desc.usage  = tex::Usage::Sampled | tex::Usage::TransferDestination;
    auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
    auto other  = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
    for (bool overlap : array<bool, 2> { false, true }) {
        vrento::fg::FrameGraphBuilder builder(78);
        auto first  = builder.create_resource({ .id = { 1, 1 }, .allocation_class = 1 }).unwrap();
        auto second = builder.create_resource({ .id = { 2, 1 }, .allocation_class = 1 }).unwrap();
        auto a = builder.add_pass({ 1 }).unwrap(), b = builder.add_pass({ 2 }).unwrap();
        builder.depends_on(b, a).unwrap();
        first  = builder.reserve_write(a, first).unwrap();
        second = builder.reserve_write(b, second).unwrap();
        Vec<vk::PassExecutionInfo> declarations;
        for (auto version : array<vrento::fg::ResourceVersion, 2> { first, second }) {
            vk::PassExecutionInfo pass { .id = version == first ? a : b, .kind = 1 };
            pass.uses.push({ version.resource,
                             version.version,
                             vk::GraphAccess::Write,
                             vk::PassUsage::Transfer,
                             vk::PassStages::Transfer });
            vrento_test::declare_pass(builder, pass).unwrap();
            declarations.push(rstd::move(pass));
        }
        if (overlap) {
            auto read = builder.add_pass({ 3 }).unwrap();
            auto pass = vrento_test::texture_sampled_pass(read, first.resource, first.version);
            pass.uses.push({ second.resource,
                             second.version,
                             vk::GraphAccess::Read,
                             vk::PassUsage::Sampled,
                             vk::PassStages::Fragment });
            vrento_test::declare_pass(builder, pass).unwrap();
            declarations.push(rstd::move(pass));
        }
        auto        graph = vk::VulkanPassSet::associate(rstd::move(builder).finish().unwrap(),
                                                         rstd::move(declarations))
                                .unwrap();
        const auto& frame = graph.frame_graph();
        ASSERT_NE(frame.allocation_slot(first), vrento::fg::invalid_index);
        ASSERT_NE(frame.allocation_slot(second), vrento::fg::invalid_index);
        EXPECT_EQ(frame.allocation_slot(first) == frame.allocation_slot(second), ! overlap);
        vrento_test::BindingSources bindings;
        bindings.add_version(first,
                             Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
        bindings.add_version(
            second,
            Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(overlap ? other : view)));
        EXPECT_TRUE(bindings.for_layout(graph.binding_layout())
                        .freeze(session, graph.resources(), nullptr)
                        .is_ok());
    }
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, StandalonePasses) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue   = vk::TextureContext::create(session).unwrap();
    auto assets  = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned kind = 1; kind <= 3; ++kind)
        backends.bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    vrento_test::BindingSources bindings;
    Vec<tex::TextureViewRef>    views;
    for (unsigned id = 1; id <= 3; ++id) {
        tex::TextureDesc desc;
        desc.extent = { 4, 4 };
        desc.usage  = tex::Usage::Sampled | tex::Usage::ColorAttachment |
                      tex::Usage::TransferDestination | tex::Usage::TransferSource;
        auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        bindings.add({ id, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
        views.push(rstd::move(view));
    }
    auto description = graph();
    auto record      = [&](vk::PassExecutionInfo pass, tex::Submission& work) {
        auto layout = vk::GraphBindingLayout::for_pass(description.scope(), pass);
        return vk::record_vulkan_pass(session, pass, bindings.for_layout(layout), backends, work);
    };
    auto undefined = queue.Begin().unwrap();
    record(description.passes()[usize(2)].clone(), undefined).unwrap();
    auto load                  = description.passes()[usize(1)].clone();
    load.graphics->color->load = rg::AttachmentLoad::Load;
    load.uses.push({ { 2, 1 },
                     0,
                     rg::GraphAccess::Read,
                     rg::PassUsage::ColorAttachment,
                     rg::PassStages::Color });
    auto error = record(rstd::move(load), undefined).unwrap_err();
    rstd_assert(error.stage == vk::GraphExecutionStage::Access &&
                error.resource == rg::ResourceId({ 2, 1 }));
    rstd_assert(undefined.receipt().cancelled() &&
                views[usize(1)].texture().content_revision() == 0);
    auto cancelled = queue.Begin().unwrap();
    record(description.passes()[usize(2)].clone(), cancelled).unwrap();
    auto unknown           = description.passes()[usize(1)].clone();
    unknown.schema_version = 2;
    rstd_assert(record(rstd::move(unknown), cancelled).unwrap_err().stage ==
                vk::GraphExecutionStage::Schema);
    rstd_assert(cancelled.receipt().cancelled() && ! cancelled.valid());
    rstd_assert(assets->live == 0);
    auto work = queue.Begin().unwrap();
    for (unsigned index = 3; index; --index)
        record(description.passes()[usize(index - 1)].clone(), work).unwrap();
    auto token = queue.Submit(rstd::move(work)).unwrap();
    rstd_assert(assets->live == 3);
    queue.wait(token).unwrap();
    queue.Poll().unwrap();
    rstd_assert(assets->live == 0);
    auto pixels = vrento_test::texture_vulkan::read(queue, views[usize(2)], 0, 0);
    for (usize i {}; i < pixels.len(); ++i)
        rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    rg::VulkanPassData pinned { .scope = 1 };
    auto               resources = bindings.requirements();
    auto               resource  = resources[usize(1)];
    resource.content_revision += 1;
    pinned.passes.push(vrento_test::texture_sampled_pass({ 1 }, resource.id, 0));
    pinned.resources.push(rstd::move(resource));
    auto pinned_graph = vrento_test::make_pass_set(rstd::move(pinned)).unwrap();
    rstd_assert(bindings.for_layout(pinned_graph.binding_layout())
                    .freeze(session, pinned_graph.resources(), nullptr)
                    .unwrap_err()
                    .stage == vk::GraphExecutionStage::Binding);
    auto discard                   = description.passes()[usize(1)].clone();
    discard.graphics->color->store = rg::AttachmentStore::Discard;
    auto discarded                 = queue.Begin().unwrap();
    record(rstd::move(discard), discarded).unwrap();
    auto complete = queue.Submit(rstd::move(discarded)).unwrap();
    queue.wait(complete).unwrap();
    queue.Poll().unwrap();
    auto after         = queue.Begin().unwrap();
    auto lost_contents = record(description.passes()[usize()].clone(), after).unwrap_err();
    rstd_assert(lost_contents.stage == vk::GraphExecutionStage::Binding &&
                lost_contents.resource == rg::ResourceId({ 2, 1 }));
    rstd_assert(after.receipt().cancelled());
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, SurfaceOutput) {
    auto             session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto             queue   = vk::TextureContext::create(session).unwrap();
    tex::TextureDesc source_desc;
    source_desc.extent = { 4, 4 };
    source_desc.usage =
        tex::Usage::TransferDestination | tex::Usage::TransferSource | tex::Usage::Sampled;
    auto source = queue.CreateView(queue.CreateTexture(source_desc).unwrap(), {}).unwrap();
    auto setup  = queue.Begin().unwrap();
    tex::TextureUpload upload;
    upload.target = source;
    upload.width = upload.height = 4;
    Vec<u8> bytes;
    bytes.resize(usize(64), u8(41));
    for (usize alpha(3); alpha < bytes.len(); alpha += usize(4)) bytes[alpha] = u8(255);
    upload.bytes = rstd::move(bytes);
    setup.commands()->Upload(rstd::move(upload)).unwrap();
    queue.wait(queue.Submit(rstd::move(setup)).unwrap()).unwrap();
    queue.Poll().unwrap();
    for (unsigned mode {}; mode < 3; ++mode) {
        unsigned          size  = mode == 1 ? 6 : 4;
        auto              owner = rstd::sync::Arc<SurfaceImage>::make(session);
        VkImageCreateInfo image { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format    = VK_FORMAT_R8G8B8A8_UNORM;
        image.extent    = { size, size, 1 };
        image.mipLevels = image.arrayLayers = 1;
        image.samples                       = VK_SAMPLE_COUNT_1_BIT;
        image.tiling                        = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        owner.get_mut().unwrap()->image =
            session.device().memory_allocator().create_image(image).unwrap();
        VkImageViewCreateInfo view { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        view.image            = owner->image.handle();
        view.format           = image.format;
        view.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        rstd_assert(session.device().handle().CreateImageView(
                        view, owner.get_mut().unwrap()->view) == VK_SUCCESS);
        vrento::FrameSurfaceLease lease;
        lease.identity             = { u64(7), u32(mode), u64(1) };
        lease.image.handle         = owner->image.handle();
        lease.image.view           = *owner->view;
        lease.image.extent         = image.extent;
        lease.format               = image.format;
        lease.initial_queue_family = lease.final_queue_family =
            session.device().graphics_queue().family_index;
        lease.final_layout = VK_IMAGE_LAYOUT_GENERAL;
        rstd_assert(lease.valid());
        vrento_test::BindingSources bindings;
        bindings.add({ 1, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(source)));
        auto pin = rstd::sync::Arc<dyn<rstd::any::Any>>::make(owner.clone());
        bindings.add({ 2, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
                         vk::SurfaceGraphBinding(session, lease, pin.clone())));
        rg::VulkanPassData data { .scope = 1, .resources = bindings.requirements() };
        data.resources[usize(1)].imported = false;
        rg::PassExecutionInfo output { .id   = { 1 },
                                       .kind = mode == 2 ? 9u : vk::surface_transfer_kind };
        if (mode != 2)
            output.uses.push({ { 1, 1 },
                               0,
                               rg::GraphAccess::Read,
                               rg::PassUsage::Transfer,
                               rg::PassStages::Transfer });
        output.uses.push({ { 2, 1 },
                           1,
                           rg::GraphAccess::Write,
                           mode == 2 ? rg::PassUsage::ColorAttachment : rg::PassUsage::Transfer,
                           mode == 2 ? rg::PassStages::Color : rg::PassStages::Transfer });
        if (mode == 2) {
            rg::GraphAttachment color { { 2, 1 } };
            color.clear     = { 0.25f, 0.5f, 0.75f, 1.0f };
            output.graphics = Some(rg::GraphicsDescription { .color = Some(color) });
        }
        data.passes.push(rstd::move(output));
        rg::PassExecutionInfo release { .id = { 2 }, .kind = vk::surface_release_kind };
        release.uses.push({ { 2, 1 },
                            1,
                            rg::GraphAccess::Read,
                            rg::PassUsage::Release,
                            mode == 2 ? rg::PassStages::Color : rg::PassStages::Transfer });
        data.passes.push(rstd::move(release));
        auto                   graph = vrento_test::make_pass_set(rstd::move(data)).unwrap();
        vk::VulkanPassBackends backends;
        backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(
            vk::SurfaceScopeBackend({ 2, 1 }, lease, pin.clone())));
        backends
            .bind(vk::surface_transfer_kind,
                  1,
                  Box<dyn<vk::VulkanPassBackend>>::make(vk::SurfaceTransferBackend { lease }))
            .unwrap();
        backends
            .bind(vk::surface_release_kind,
                  1,
                  Box<dyn<vk::VulkanPassBackend>>::make(vk::SurfaceReleaseBackend { lease }))
            .unwrap();
        backends.bind(9, 1, Box<dyn<vk::VulkanPassBackend>>::make(SurfaceClearBackend {})).unwrap();
        auto program   = vk::PreparedGraphProgram::prepare(
                             session, graph, bindings.for_layout(graph.binding_layout()), backends)
                             .unwrap();
        auto cancelled = queue.Begin().unwrap();
        program.record(cancelled).unwrap();
        cancelled.discard();
        auto work = queue.Begin().unwrap();
        program.record(work).unwrap();
        queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
        queue.Poll().unwrap();
        VkBufferCreateInfo buffer_info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        buffer_info.size  = size * size * 4;
        buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        auto buffer       = session.device()
                                .memory_allocator()
                                .create_buffer(buffer_info, vvk::MemoryRequest::Readback())
                                .unwrap();
        auto read         = queue.Begin().unwrap();
        auto command      = vk::native_recording(read, session).unwrap();
        VkImageMemoryBarrier transition { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        transition.srcAccessMask       = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        transition.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
        transition.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
        transition.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        transition.image                                                = lease.image.handle;
        transition.subresourceRange                                     = view.subresourceRange;
        const auto& d = session.device().handle().Dispatch();
        d.vkCmdPipelineBarrier(command,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,
                               0,
                               nullptr,
                               0,
                               nullptr,
                               1,
                               &transition);
        VkBufferImageCopy copy {};
        copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.imageExtent      = image.extent;
        d.vkCmdCopyImageToBuffer(command,
                                 lease.image.handle,
                                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                 buffer.handle(),
                                 1,
                                 &copy);
        VkBufferMemoryBarrier host { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        host.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask       = VK_ACCESS_HOST_READ_BIT;
        host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        host.buffer                                         = buffer.handle();
        host.size                                           = VK_WHOLE_SIZE;
        d.vkCmdPipelineBarrier(command,
                               VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_HOST_BIT,
                               0,
                               0,
                               nullptr,
                               1,
                               &host,
                               0,
                               nullptr);
        read.retain(owner.clone());
        queue.wait(queue.Submit(rstd::move(read)).unwrap()).unwrap();
        queue.Poll().unwrap();
        auto memory = buffer.allocation();
        auto mapped = memory.map().unwrap();
        memory.invalidate().unwrap();
        auto     bytes = static_cast<const unsigned char*>(mapped.data());
        unsigned clear[] { 64, 128, 191, 255 };
        for (unsigned i {}; i < size * size * 4; ++i) {
            auto expected = mode == 2 ? clear[i % 4] : i % 4 == 3 ? 255u : 41u;
            rstd_assert(bytes[i] + 1 >= expected && bytes[i] <= expected + 1);
        }
    }
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, MergedScopes) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue   = vk::TextureContext::create(session).unwrap();
    auto assets  = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned kind = 1; kind <= 3; ++kind)
        backends.bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    vrento_test::BindingSources bindings;
    Vec<tex::TextureViewRef>    views;
    for (unsigned id = 1; id <= 3; ++id) {
        tex::TextureDesc desc;
        desc.extent = { 4, 4 };
        desc.usage  = tex::Usage::ColorAttachment | tex::Usage::TransferSource |
                      tex::Usage::TransferDestination | tex::Usage::Sampled;
        auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        bindings.add({ id, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
        views.push(rstd::move(view));
    }
    auto description = [&](rg::AttachmentLoad load) {
        auto               original = graph();
        rg::VulkanPassData data { .scope = 77 };
        for (auto resource : original.resources())
            data.resources.push(rg::GraphBindingRequirement(resource));
        auto first                      = original.passes()[usize(1)].clone();
        auto second                     = first.clone();
        second.id                       = { 21 };
        second.uses[usize(1)].version   = 2;
        second.graphics->color->version = 2;
        second.graphics->color->load    = load;
        if (load == rg::AttachmentLoad::Load)
            second.uses.push({ { 2, 1 },
                               1,
                               rg::GraphAccess::Read,
                               rg::PassUsage::ColorAttachment,
                               rg::PassStages::Color });
        auto copy                  = original.passes()[usize()].clone();
        copy.uses[usize()].version = 2;
        data.passes.push(original.passes()[usize(2)].clone());
        data.passes.push(rstd::move(first));
        data.passes.push(rstd::move(second));
        data.passes.push(rstd::move(copy));
        return vrento_test::make_pass_set(rstd::move(data)).unwrap();
    };
    for (unsigned variant {}; variant < 2; ++variant) {
        auto graph   = description(variant ? rg::AttachmentLoad::Clear : rg::AttachmentLoad::Load);
        auto program = vk::PreparedGraphProgram::prepare(
                           session, graph, bindings.for_layout(graph.binding_layout()), backends)
                           .unwrap();
        rstd_assert(program.scope_count() == usize(variant ? 2 : 1));
        if (! variant) {
            assets->fail_pass = 21;
            auto cancelled    = queue.Begin().unwrap();
            rstd_assert(program.record(cancelled).is_err() && cancelled.receipt().cancelled());
            rstd_assert(views[usize(1)].texture().content_revision() == 0);
            assets->fail_pass = 0;
        }
        auto work = queue.Begin().unwrap();
        program.record(work).unwrap();
        queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
        queue.Poll().unwrap();
        auto pixels = vrento_test::texture_vulkan::read(queue, views[usize(2)], 0, 0);
        for (usize i {}; i < pixels.len(); ++i)
            rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    }
    rstd_assert(assets->pipelines.stats().creations == u64(1));
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, CompiledGroupsRebindAndFollowTopology) {
    using rstd::sync::Arc;
    auto         session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto         queue   = vk::TextureContext::create(session).unwrap();
    vk::Renderer renderer(session);
    vk::register_graphics_factories(renderer).unwrap();
    vk::register_texture_factories(renderer).unwrap();
    constexpr rg::GraphSerial scope = 78;
    constexpr rg::ResourceId  input_id { 1, scope }, output_id { 2, scope };
    auto                      compile = [&](bool load) {
        vrento::fg::FrameGraphBuilder builder(scope);
        auto target = builder.create_resource({ .id = input_id, .storage = 1 }).unwrap();
        auto output = builder.create_resource({ .id = output_id, .storage = 2 }).unwrap();
        auto base   = vrento::pass::ContentRef::bind(builder, target).unwrap();
        auto first =
            vk::declare_graphics_clear(builder, { 45 }, base, { 1.f, 0.f, 0.f, 1.f }).unwrap();
        auto id = builder.add_pass({ 7 }).unwrap();
        auto second =
            vrento::pass::ContentRef::write(builder, id, first.output, load, load).unwrap();
        vk::GraphicsClearDesc desc;
        desc.resources.attachments.color = Some(vk::GraphicsAttachment {
            .target   = second.clone(),
            .previous = load ? Some(first.output.clone()) : None(),
            .load     = load ? vk::AttachmentLoad::Load : vk::AttachmentLoad::Clear,
            .clear    = { 0.f, 1.f, 0.f, 1.f } });
        auto next = vk::declare_input(builder, id, rstd::move(desc)).unwrap();
        auto copy = vk::declare_texture_copy(builder, { 103 }, second.version(), output).unwrap();
        builder.export_resource(copy.output).unwrap();
        Vec<vk::PassInput> descriptions;
        descriptions.push(rstd::move(copy.description));
        descriptions.push(rstd::move(next));
        descriptions.push(rstd::move(first.description));
        renderer.compile(rstd::move(builder).finish().unwrap(), rstd::move(descriptions)).unwrap();
        return renderer.compiled().unwrap();
    };
    enum ClearChannel : unsigned
    {
        Red,
        Green,
        Blue
    };
    auto render = [&](const vk::CompiledGraph& graph,
                      unsigned                 size,
                      bool                     merge,
                      bool                     pending,
                      ClearChannel             expected_clear) {
        tex::TextureDesc desc;
        desc.extent = { size, size };
        desc.usage  = tex::Usage::ColorAttachment | tex::Usage::TransferSource |
                      tex::Usage::TransferDestination;
        auto source = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        auto target = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        auto uses   = Arc<rstd::sync::Mutex<Vec<vk::PassResourceUse>>>::make();
        vrento_test::BindingSources bindings;
        bindings.add(input_id, Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(source)));
        bindings.add(output_id,
                     Arc<dyn<vk::GraphBinding>>::make(RecordingTextureBinding {
                         vk::GraphTextureBinding(target), uses.clone() }));
        auto calls = Arc<ScopeCalls>::make(
            ScopeCalls { .pending = pending, .rewrite_second_clear = expected_clear == Blue });
        auto work = queue.Begin().unwrap();
        auto preparing =
            graph
                .prepare_frame(
                    bindings.for_layout(graph.description().binding_layout()),
                    {},
                    Box<dyn<vk::GraphicsScopeBackend>>::make(CountingScopes { calls.clone() }),
                    merge,
                    &work)
                .unwrap();
        EXPECT_EQ(calls->count, 0u);
        if (pending) EXPECT_EQ(preparing.advance().unwrap(), vk::FrameProgress::Pending);
        ASSERT_EQ(preparing.advance().unwrap(), vk::FrameProgress::Ready);
        auto     program         = preparing.program().unwrap();
        unsigned expected_scopes = merge && expected_clear == Red ? 1 : 2;
        EXPECT_EQ(program.scope_count(), usize(expected_scopes));
        EXPECT_EQ(calls->count, expected_scopes + unsigned(pending));
        ASSERT_EQ(calls->clear_colors.len(), usize(expected_scopes));
        EXPECT_EQ(calls->clear_colors[usize()][usize(unsigned(Red))], 1.f);
        if (expected_scopes == 2)
            EXPECT_EQ(calls->clear_colors[usize(1)][usize(unsigned(Green))], 1.f);
        if (expected_scopes == 1)
            EXPECT_EQ(program.record_batch(usize(), work).unwrap_err().stage,
                      vk::GraphExecutionStage::Unsupported);
        EXPECT_TRUE(uses->lock().unwrap()->is_empty());
        program.record(work).unwrap();
        {
            auto recorded = uses->lock().unwrap();
            ASSERT_EQ(recorded->len(), usize(1));
            EXPECT_EQ((*recorded)[usize()].resource, output_id);
            EXPECT_EQ((*recorded)[usize()].access, vk::GraphAccess::Write);
            EXPECT_EQ((*recorded)[usize()].usage, vk::PassUsage::Transfer);
        }
        if (pending) program.record_batch(usize(2), work).unwrap();
        {
            auto recorded = uses->lock().unwrap();
            ASSERT_EQ(recorded->len(), usize(1 + unsigned(pending)));
            if (pending) EXPECT_EQ((*recorded)[usize(1)], (*recorded)[usize()]);
        }
        queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
        auto pixels = vrento_test::texture_vulkan::read(queue, target, 0, 0);
        ASSERT_EQ(pixels.len(), usize(size * size * 4));
        for (usize i {}; i < pixels.len(); ++i) {
            auto channel = i.to_primitive() % 4;
            EXPECT_EQ(pixels[i], u8(channel == expected_clear || channel == 3 ? 255 : 0));
        }
    };
    auto       stable   = compile(true);
    const auto versions = stable.description().binding_layout().versions();
    bool       unused_root {};
    for (const auto& version : versions) {
        if (version.version.resource != input_id) continue;
        unused_root |= version.version.version == 0 && ! version.used;
    }
    EXPECT_TRUE(unused_root);
    auto separate = compile(false);
    render(stable, 4, true, true, Red);
    render(separate, 4, true, false, Green);
    render(stable, 8, true, false, Red);
    render(separate, 8, true, false, Blue);
    render(stable, 4, false, false, Red);
    auto execution = renderer.statistics().execution;
    EXPECT_EQ(execution.frame_preparations, 5u);
    EXPECT_EQ(execution.native_instantiations, 15u);
    EXPECT_EQ(execution.native_records, 16u);
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, DescriptorSnapshot) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue   = vk::TextureContext::create(session).unwrap();
    auto assets  = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    assets->freeze_descriptor = true;
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned kind = 1; kind <= 3; ++kind)
        backends.bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    vrento_test::BindingSources bindings;
    Vec<tex::TextureViewRef>    views;
    for (unsigned id = 1; id <= 4; ++id) {
        tex::TextureDesc desc;
        desc.extent = { 4, 4 };
        desc.usage  = tex::Usage::ColorAttachment | tex::Usage::TransferSource |
                      tex::Usage::TransferDestination | tex::Usage::Sampled;
        auto view   = queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap();
        if (id < 4)
            bindings.add(
                { id, 1 },
                rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
        views.push(rstd::move(view));
    }
    auto               setup = queue.Begin().unwrap();
    tex::TextureUpload alternate;
    alternate.target = views[usize(3)];
    alternate.width = alternate.height = 4;
    Vec<u8> bytes;
    bytes.resize(usize(64), u8(87));
    for (usize alpha(3); alpha < bytes.len(); alpha += usize(4)) bytes[alpha] = u8(255);
    alternate.bytes = rstd::move(bytes);
    setup.commands()->Upload(rstd::move(alternate)).unwrap();
    setup.commands()
        ->UseSampledView(views[usize(3)], assets->sampler, tex::Stages::Fragment)
        .unwrap();
    queue.wait(queue.Submit(rstd::move(setup)).unwrap()).unwrap();
    queue.Poll().unwrap();
    auto described = graph();
    auto program =
        vk::PreparedGraphProgram::prepare(
            session, described, bindings.for_layout(described.binding_layout()), backends)
            .unwrap();
    auto changed = vk::sampled_image(views[usize(3)], assets->sampler).unwrap();
    vrento::resource_registry::DescriptorImageBinding image { 0, changed.image, changed.layout };
    assets->descriptor_source
        ->UpdateImages(slice<vrento::resource_registry::DescriptorImageBinding>::from_raw_parts(
            &image, usize(1)))
        .unwrap();
    auto work = queue.Begin().unwrap();
    program.record(work).unwrap();
    queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
    queue.Poll().unwrap();
    auto pixels = vrento_test::texture_vulkan::read(queue, views[usize(2)], 0, 0);
    for (usize i {}; i < pixels.len(); ++i)
        rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, UncertainSubmissionRetirement) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue  = Some(vk::TextureContext::create(
                           session, Some(Box<dyn<vk::NativeQueueSubmit>>::make(UncertainSubmit {})))
                           .unwrap());
    auto assets = rstd::sync::Arc<Assets>::make(session, queue->CreateSampler({}).unwrap());
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned kind = 1; kind <= 3; ++kind)
        backends.bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    vrento_test::BindingSources bindings;
    Vec<tex::TextureViewRef>    views;
    for (unsigned id = 1; id <= 3; ++id) {
        tex::TextureDesc desc;
        desc.extent = { 4, 4 };
        desc.usage  = tex::Usage::ColorAttachment | tex::Usage::TransferSource |
                      tex::Usage::TransferDestination | tex::Usage::Sampled;
        auto view   = queue->CreateView(queue->CreateTexture(desc).unwrap(), {}).unwrap();
        bindings.add({ id, 1 },
                     rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
        views.push(rstd::move(view));
    }
    auto described = graph();
    auto program =
        Some(vk::PreparedGraphProgram::prepare(
                 session, described, bindings.for_layout(described.binding_layout()), backends)
                 .unwrap());
    auto work    = queue->Begin().unwrap();
    auto receipt = work.receipt();
    program->record(work).unwrap();
    auto error = queue->Submit(rstd::move(work)).unwrap_err();
    program    = None();
    rstd_assert(error.native == VK_ERROR_UNKNOWN && receipt.uncertain() && ! receipt.cancelled());
    rstd_assert(assets->live == 3 && views[usize(2)].texture().content_revision() == 0);
    rstd_assert(queue->Poll().unwrap_err().kind == tex::ErrorKind::Closed);
    rstd_assert(queue->Begin().unwrap_err().kind == tex::ErrorKind::Closed);
    queue = None();
    rstd_assert(assets->live == 0 && receipt.uncertain());
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, UncertainSubmissionDoesNotRecycleDescriptors) {
    auto  session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto  queue = Some(vk::TextureContext::create(
                           session, Some(Box<dyn<vk::NativeQueueSubmit>>::make(UncertainSubmit {})))
                           .unwrap());
    auto& layouts = session.graphics_resources().descriptors;
    vk::DescriptorSetInfo info;
    info.bindings.push({ 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT });
    const auto key = vk::transient_descriptor_layout(
        **layouts.Resolve(layouts.Ensure(session.device(), info).unwrap()));
    const VkDescriptorPoolSize      size { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 };
    const vvk::DescriptorPoolDemand demand {
        1, slice<VkDescriptorPoolSize>::from_raw_parts(&size, usize(1))
    };
    auto                            work  = queue->Begin().unwrap();
    auto                            batch = vk::acquire_transient_descriptors(session, demand);
    VkDescriptorSet                 set {};
    vvk::DescriptorAllocationCounts stats;
    ASSERT_EQ(batch.allocate(key, set, stats), VK_SUCCESS);
    vk::retain_transient_descriptors(work, rstd::move(batch));
    const auto receipt = work.receipt();
    EXPECT_EQ(queue->Submit(rstd::move(work)).unwrap_err().native, VK_ERROR_UNKNOWN);
    EXPECT_TRUE(receipt.uncertain());
    queue     = None();
    auto next = vk::acquire_transient_descriptors(session, demand);
    stats     = {};
    ASSERT_EQ(next.allocate(key, set, stats), VK_SUCCESS);
    EXPECT_EQ(stats.pools, 1u);
    EXPECT_EQ(stats.sets, 1u);
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, AttachmentVariantsAndRetention) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue   = vk::TextureContext::create(session).unwrap();
    auto assets  = rstd::sync::Arc<Assets>::make(session, queue.CreateSampler({}).unwrap());
    vk::VulkanPassBackends backends;
    backends.set_scopes(Box<dyn<vk::GraphicsScopeBackend>>::make(vk::GraphicsScopeCache {}));
    for (unsigned kind = 1; kind <= 3; ++kind)
        backends.bind(kind, 1, Box<dyn<vk::VulkanPassBackend>>::make(Backend { assets.clone() }))
            .unwrap();
    struct Variant {
        vrento::TextureFormat format;
        unsigned              samples;
        bool                  green;
        unsigned              mask;
    };
    Variant variants[] {
        { vrento::TextureFormat::RGBA8, 1, false, 15 },
        { vrento::TextureFormat::RGBA8, 1, false, 15 },
        { vrento::TextureFormat::RGBA8_SRGB, 1, false, 15 },
        { vrento::TextureFormat::RGBA8, 4, false, 15 },
        { vrento::TextureFormat::RGBA8, 1, true, 15 },
        { vrento::TextureFormat::RGBA8, 1, true, 0 },
    };
    for (unsigned index {}; index < 6; ++index) {
        auto variant = variants[index];
        if (index >= 3) assets->recipe = None();
        assets->green      = variant.green;
        assets->write_mask = variant.mask;
        vrento_test::BindingSources bindings;
        Vec<tex::TextureViewRef>    views;
        for (unsigned id = 1; id <= 5; ++id) {
            tex::TextureDesc desc;
            desc.extent  = { 4, 4 };
            desc.format  = id == 1 ? vrento::TextureFormat::RGBA8 : variant.format;
            desc.samples = id == 2 || id == 5 ? variant.samples : 1;
            if (index == 2 && id == 2) desc.mip_levels = 3;
            desc.usage = id == 5 ? tex::Usage::DepthAttachment
                                 : tex::Usage::ColorAttachment | tex::Usage::TransferSource |
                                       tex::Usage::TransferDestination | tex::Usage::Sampled;
            if (id == 5) desc.format = vrento::TextureFormat::D32F;
            rstd_assert(queue.QuerySupport(desc).is_ok());
            tex::ViewDesc view_desc;
            if (id == 5) view_desc.range.aspect = tex::Aspect::Depth;
            auto view = queue.CreateView(queue.CreateTexture(desc).unwrap(), view_desc).unwrap();
            bindings.add(
                { id, 1 },
                rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)));
            views.push(rstd::move(view));
        }
        rg::VulkanPassData data { .scope = 77 };
        for (auto resource : bindings.requirements()) data.resources.push(rstd::move(resource));
        auto original = graph();
        auto upload   = original.passes()[usize(2)].clone();
        auto draw     = original.passes()[usize(1)].clone();
        auto copy     = original.passes()[usize()].clone();
        draw.uses.push({ { 5, 1 },
                         1,
                         rg::GraphAccess::Write,
                         rg::PassUsage::DepthAttachment,
                         rg::PassStages::Depth,
                         { .aspect = 2 } });
        draw.graphics->depth                 = Some(rg::GraphAttachment { { 5, 1 } });
        draw.graphics->depth->clear[usize()] = 1;
        if (variant.samples > 1) {
            draw.uses.push({ { 4, 1 },
                             1,
                             rg::GraphAccess::Write,
                             rg::PassUsage::ColorAttachment,
                             rg::PassStages::Color });
            draw.graphics->resolve =
                Some(rg::GraphAttachment { { 4, 1 }, 1, rg::AttachmentLoad::Discard });
            draw.graphics->color->store = rg::AttachmentStore::Discard;
            copy.uses[usize()].resource = { 4, 1 };
        }
        data.passes.push(rstd::move(upload));
        data.passes.push(rstd::move(draw));
        data.passes.push(rstd::move(copy));
        auto described = vrento_test::make_pass_set(rstd::move(data));
        if (described.is_err()) {
            auto error = described.unwrap_err();
            rstd::io::eprintln("variant={} graph error={} pass={} resource={}",
                               index,
                               unsigned(error.kind),
                               error.pass.value,
                               error.resource.value);
        }
        auto description = rstd::move(described).unwrap();
        auto program     = Some(
            vk::PreparedGraphProgram::prepare(
                session, description, bindings.for_layout(description.binding_layout()), backends)
                .unwrap());
        if (index == 3) {
            auto cancelled = queue.Begin().unwrap();
            program->record(cancelled).unwrap();
            cancelled.discard();
            rstd_assert(views[usize(3)].texture().content_revision() == 0);
        }
        auto        work = queue.Begin().unwrap();
        VkSemaphore held {};
        if (index == 5) {
            VkSemaphoreTypeCreateInfo type { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo info { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            info.pNext = &type;
            vvk::Semaphore semaphore;
            rstd_assert(session.device().handle().CreateSemaphore(info, semaphore) == VK_SUCCESS);
            held = *semaphore;
            auto gate =
                queue
                    .ImportDependency(
                        held, 1, rstd::sync::Arc<dyn<rstd::any::Any>>::make(rstd::move(semaphore)))
                    .unwrap();
            work.commands()->Wait(gate, tex::Stages::All).unwrap();
        }
        program->record(work).unwrap();
        auto token = queue.Submit(rstd::move(work)).unwrap();
        program    = None();
        rstd_assert(assets->live == 3);
        if (held) {
            rstd_assert(! token.poll().unwrap());
            assets->pipelines.SetLimits({ .max_entries = usize(), .unused_collections = u64() });
            rstd_assert(assets->pipelines.entryCount() == usize(1));
            auto                  signal = vrento_test::timeline_signal(session);
            VkSemaphoreSignalInfo release { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
            release.semaphore = held;
            release.value     = 1;
            rstd_assert(signal && signal(*session.device().handle(), &release) == VK_SUCCESS);
        }
        auto creations = assets->pipelines.stats().creations;
        // The active pipeline and its layout must survive a zero cache budget.
        rstd_assert(assets->layouts.Resolve(assets->layout->handle).is_some());
        queue.wait(token).unwrap();
        queue.Poll().unwrap();
        assets->pipelines.PruneExpired();
        rstd_assert(assets->live == 0);
        if (held) rstd_assert(assets->pipelines.entryCount() == usize());
        auto pixels = vrento_test::texture_vulkan::read(queue, views[usize(2)], 0, 0);
        for (usize pixel {}; pixel < pixels.len(); ++pixel) {
            auto channel  = pixel.to_primitive() % 4;
            auto expected = ! variant.mask  ? 0u
                            : channel == 3  ? 255u
                            : variant.green ? (channel == 1 ? 255u : 0u)
                            : variant.format == vrento::TextureFormat::RGBA8_SRGB ? 112u
                                                                                  : 41u;
            auto actual   = u8(pixels[pixel]).to_primitive();
            rstd_assert(actual + 1 >= expected && actual <= expected + 1);
        }
        rstd_assert(creations == u64(index == 0 ? 1 : index));
        assets->pipelines.SetLimits({ .max_entries = usize(16), .unused_collections = u64(10) });
    }
    rstd_assert(session.validation_errors() == 0);
}
TEST(GraphVulkan, TextureTransfers) {
    auto             session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto             context = vk::TextureContext::create(session).unwrap();
    tex::TextureDesc source_desc;
    source_desc.extent = { 4, 4 };
    source_desc.usage =
        tex::Usage::Sampled | tex::Usage::TransferSource | tex::Usage::TransferDestination;
    auto source      = context.CreateView(context.CreateTexture(source_desc).unwrap(), {}).unwrap();
    auto target_desc = source_desc;
    target_desc.mip_levels = 3;
    auto    target = context.CreateView(context.CreateTexture(target_desc).unwrap(), {}).unwrap();
    Vec<u8> bytes;
    for (unsigned i {}; i < 64; ++i) bytes.push(u8(i % 4 == 3 ? 255 : 41));
    auto upload = context.Begin().unwrap();
    upload.commands()
        ->Upload({ .target = source, .width = 4, .height = 4, .bytes = rstd::move(bytes) })
        .unwrap();
    auto ready = context.Submit(rstd::move(upload)).unwrap();
    context.wait(ready).unwrap();
    context.Poll().unwrap();
    vrento_test::BindingSources bindings;
    bindings.add({ 1, 1 },
                 rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(source)));
    bindings.add({ 2, 1 },
                 rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(target)));
    rg::VulkanPassData data { .scope = 1, .resources = bindings.requirements() };
    data.resources[usize(1)].imported       = false;
    data.resources[usize(1)].check_revision = false;
    data.passes.push(vrento_test::texture_copy_pass({ 1 }, { 1, 1 }, 0, { 2, 1 }, 1));
    data.passes.push(vrento_test::texture_mips_pass({ 2 }, { 2, 1 }, 1, 2, 3));
    data.passes.push(vrento_test::texture_sampled_pass({ 3 }, { 2, 1 }, 2, { .mip_count = 3 }));
    data.passes.push(vrento_test::texture_sampled_pass({ 4 }, { 1, 1 }, 0));
    data.dependencies.push({ { 1 }, { 4 } });
    auto                   graph = vrento_test::make_pass_set(rstd::move(data)).unwrap();
    vk::VulkanPassBackends backends;
    vk::register_texture_passes(backends).unwrap();
    auto program   = vk::PreparedGraphProgram::prepare(
                         session, graph, bindings.for_layout(graph.binding_layout()), backends)
                         .unwrap();
    auto cancelled = context.Begin().unwrap();
    program.record(cancelled).unwrap();
    cancelled.discard();
    rstd_assert(target.texture().content_revision() == 0);
    auto work = context.Begin().unwrap();
    program.record(work).unwrap();
    auto complete = context.Submit(rstd::move(work)).unwrap();
    context.wait(complete).unwrap();
    context.Poll().unwrap();
    for (unsigned mip {}; mip < 3; ++mip) {
        auto pixels = vrento_test::texture_vulkan::read(context, target, mip, 0);
        for (usize i {}; i < pixels.len(); ++i)
            rstd_assert(pixels[i] == u8(i.to_primitive() % 4 == 3 ? 255 : 41));
    }
    rstd_assert(session.validation_errors() == 0);
}
} // namespace vrento_test::graph_vulkan

namespace vrento_test::graph_vulkan
{
TEST(GraphVulkan, ImportedTextureReadsReserveOnlyUnwrittenStorage) {
    auto session = vrento::vulkan::DeviceSession::create({ .validation = true }).unwrap();
    auto context = vrento::vulkan::TextureContext::create(session).unwrap();
    vrento::texture::TextureDesc desc;
    desc.extent = { 4, 4 };
    desc.usage  = vrento::texture::Usage::Sampled | vrento::texture::Usage::TransferDestination;
    auto view   = context.CreateView(context.CreateTexture(desc).unwrap(), {}).unwrap();
    auto other  = context.CreateView(context.CreateTexture(desc).unwrap(), {}).unwrap();
    auto setup  = context.Begin().unwrap();
    for (const auto& target : { view, other }) {
        tex::TextureUpload upload;
        upload.target = target;
        upload.width = upload.height = 4;
        Vec<u8> bytes;
        bytes.resize(usize(64), u8());
        upload.bytes = rstd::move(bytes);
        setup.commands()->Upload(rstd::move(upload)).unwrap();
    }
    context.wait(context.Submit(rstd::move(setup)).unwrap()).unwrap();
    namespace registry = vrento::resource_registry;
    Vec<registry::TextureSlot> candidates;
    candidates.push({ .view = view });
    candidates.push({ .view = other });
    auto allocation = rstd::sync::Arc<registry::TextureAllocation>::make(
        rstd::move(candidates), vrento::vulkan::ImageSlotsRef {});
    registry::PreparedResourceTable          prepared;
    const vrento::resource::TextureUseHandle first { u64(1), u64(1) };
    const vrento::resource::TextureUseHandle second { u64(2), u64(1) };
    ASSERT_TRUE(prepared.Insert({ .use = first, .physical = allocation.clone() }));
    ASSERT_TRUE(prepared.Insert({ .use = second, .physical = rstd::move(allocation) }));
    prepared.IndexPhysicalBindings();
    ASSERT_EQ(prepared.PhysicalBindings()->keys().len(), usize(2));
    const auto& prepared_first  = **prepared.Resolve(first);
    const auto& prepared_second = **prepared.Resolve(second);
    const auto  first_slot      = prepared_first.PhysicalBinding(usize()).unwrap();
    const auto  other_slot      = prepared_first.PhysicalBinding(usize(1)).unwrap();
    EXPECT_EQ(prepared_second.PhysicalBinding(usize()).unwrap(), first_slot);
    EXPECT_NE(first_slot, other_slot);

    enum class BindingPath
    {
        Prepared,
        AlternateCandidate,
        Unindexed,
        StaleIndex
    };
    for (bool writes : array<bool, 2> { false, true }) {
        vrento::fg::FrameGraphBuilder builder(711);
        auto                          a  = builder.import_resource({ .id = { 1, 1 } }).unwrap();
        auto                          b  = builder.import_resource({ .id = { 2, 1 } }).unwrap();
        auto                          id = builder.add_pass({ 1 }).unwrap();
        if (writes) a = builder.reserve_write(id, a).unwrap();
        auto pass = vrento_test::texture_sampled_pass(id, b.resource, b.version);
        pass.uses.push(
            { a.resource,
              a.version,
              writes ? vrento::vulkan::GraphAccess::Write : vrento::vulkan::GraphAccess::Read,
              writes ? vrento::vulkan::PassUsage::Transfer : vrento::vulkan::PassUsage::Sampled,
              writes ? vrento::vulkan::PassStages::Transfer
                     : vrento::vulkan::PassStages::Fragment });
        vrento_test::declare_pass(builder, pass).unwrap();
        Vec<vrento::vulkan::PassExecutionInfo> passes;
        passes.push(rstd::move(pass));
        auto graph = vrento::vulkan::VulkanPassSet::associate(rstd::move(builder).finish().unwrap(),
                                                              rstd::move(passes))
                         .unwrap();
        for (auto path : { BindingPath::Prepared,
                           BindingPath::AlternateCandidate,
                           BindingPath::Unindexed,
                           BindingPath::StaleIndex }) {
            const auto&                   layout = graph.binding_layout();
            vrento::vulkan::GraphBindings bindings(layout);
            if (path != BindingPath::Unindexed)
                bindings.use_physical_layout(prepared.PhysicalBindings());
            for (usize i {}; i < layout.versions().len(); ++i) {
                const auto& version = layout.versions()[i];
                if (! version.used) continue;
                const bool alternate =
                    version.version == b && path == BindingPath::AlternateCandidate;
                Option<usize> slot = None();
                if (path != BindingPath::Unindexed) {
                    const bool stale = version.version == b && path == BindingPath::StaleIndex;
                    slot             = Some(usize(alternate || stale ? other_slot : first_slot));
                }
                bindings
                    .bind({ vrento::fg::Index(i.to_primitive()) },
                          rstd::sync::Arc<dyn<vrento::vulkan::GraphBinding>>::make(
                              vrento::vulkan::GraphTextureBinding(alternate ? other : view)),
                          slot)
                    .unwrap();
            }
            auto frozen = rstd::move(bindings).freeze(session, graph.resources(), nullptr);
            ASSERT_TRUE(frozen.is_ok());
            const bool alternate = path == BindingPath::AlternateCandidate;
            auto       writer    = context.Begin().unwrap();
            auto       requested = writer.commands()->UseTexture({ alternate ? other : view,
                                                                   tex::Access::TransferDestination,
                                                                   tex::Stages::Transfer });
            if (! writes || alternate) {
                ASSERT_TRUE(requested.is_err());
                EXPECT_EQ(requested.unwrap_err().kind, tex::ErrorKind::Busy);
            } else {
                EXPECT_TRUE(requested.is_ok());
            }
            writer.discard();
        }
    }
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, FreezeImportedReadAfterUploadInSameSubmission) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto context = vk::TextureContext::create(session).unwrap();
    auto texture = context.CreateTexture(tex::TextureDesc { .extent = { 1, 1 } }).unwrap();
    auto view    = context.CreateView(texture, {}).unwrap();
    vk::PassExecutionInfo pass { .id = { 1 }, .kind = 9 };
    pass.uses.push({ { 1, 1 }, 0 });
    const auto  layout = vk::GraphBindingLayout::for_pass(1, pass);
    const auto& read   = pass.uses[usize()];
    auto        freeze = [&](tex::Submission& work) {
        vk::GraphBindings bindings(layout);
        bindings
            .bind(read.binding,
                  rstd::sync::Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(view)))
            .unwrap();
        return rstd::move(bindings).freeze(session, {}, &work);
    };

    auto    upload = context.Begin().unwrap();
    Vec<u8> bytes;
    bytes.resize(usize(4), u8(127));
    upload.commands()
        ->Upload({ .target = view, .width = 1, .height = 1, .bytes = rstd::move(bytes) })
        .unwrap();
    auto other   = context.Begin().unwrap();
    auto blocked = freeze(other);
    ASSERT_TRUE(blocked.is_err());
    auto error = blocked.unwrap_err();
    EXPECT_EQ(error.stage, vk::GraphExecutionStage::Binding);
    EXPECT_EQ(error.pass, pass.id);
    EXPECT_EQ(error.resource, read.resource);
    ASSERT_TRUE(error.texture_error());
    EXPECT_EQ((*error.texture_error())->kind, tex::ErrorKind::Busy);

    auto uploaded = freeze(upload).unwrap();
    uploaded.use(upload, read, pass.id).unwrap();
    context.wait(context.Submit(rstd::move(upload)).unwrap()).unwrap();
    auto stale = uploaded.use(other, read, pass.id);
    ASSERT_TRUE(stale.is_err());
    EXPECT_EQ(stale.unwrap_err().stage, vk::GraphExecutionStage::Binding);
    auto current = freeze(other).unwrap();
    current.use(other, read, pass.id).unwrap();
    current.use(other, read, pass.id).unwrap();
    context.wait(context.Submit(rstd::move(other)).unwrap()).unwrap();
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, RepeatedFrozenTextureReadSurvivesCancelUntilSubmit) {
    auto    session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto    context = vk::TextureContext::create(session).unwrap();
    auto    texture = context.CreateTexture(tex::TextureDesc { .extent = { 1, 1 } }).unwrap();
    auto    view    = context.CreateView(texture, {}).unwrap();
    auto    setup   = context.Begin().unwrap();
    Vec<u8> bytes;
    bytes.resize(usize(4), u8());
    setup.commands()
        ->Upload({ .target = view, .width = 1, .height = 1, .bytes = rstd::move(bytes) })
        .unwrap();
    context.wait(context.Submit(rstd::move(setup)).unwrap()).unwrap();

    const auto                    revision = texture.content_revision();
    const vk::PassResourceUse     read { .resource = { 1, 1 } };
    const vk::GraphTextureBinding binding(view);
    vk::GraphBindingFrame         frozen, following;
    binding.Freeze(true, frozen).unwrap();
    binding.Freeze(true, following).unwrap();
    auto cancelled = context.Begin().unwrap();
    ASSERT_TRUE(binding.Use(cancelled, read, frozen).is_ok());
    ASSERT_TRUE(binding.Use(cancelled, read, frozen).is_ok());
    cancelled.discard();

    auto                     writer = context.Begin().unwrap();
    const tex::TextureAccess write { view,
                                     tex::Access::TransferDestination,
                                     tex::Stages::Transfer };
    auto                     blocked = writer.commands()->UseTexture(write);
    ASSERT_TRUE(blocked.is_err());
    EXPECT_EQ(blocked.unwrap_err().kind, tex::ErrorKind::Busy);

    auto retry = context.Begin().unwrap();
    ASSERT_TRUE(binding.Use(retry, read, frozen).is_ok());
    ASSERT_TRUE(binding.Use(retry, read, frozen).is_ok());
    context.wait(context.Submit(rstd::move(retry)).unwrap()).unwrap();
    EXPECT_EQ(texture.content_revision(), revision);

    auto reused = binding.Use(writer, read, frozen);
    ASSERT_TRUE(reused.is_err());
    auto error = reused.unwrap_err();
    EXPECT_EQ(error.stage, vk::GraphExecutionStage::Access);
    auto cause = error.texture_error();
    ASSERT_TRUE(cause);
    EXPECT_EQ((*cause)->kind, tex::ErrorKind::Stale);

    blocked = writer.commands()->UseTexture(write);
    ASSERT_TRUE(blocked.is_err());
    EXPECT_EQ(blocked.unwrap_err().kind, tex::ErrorKind::Busy);
    auto next = context.Begin().unwrap();
    ASSERT_TRUE(binding.Use(next, read, following).is_ok());
    context.wait(context.Submit(rstd::move(next)).unwrap()).unwrap();

    EXPECT_TRUE(writer.commands()->UseTexture(write).is_ok());
    writer.discard();

    vk::GraphBindingFrame before, after;
    binding.Freeze(false, before).unwrap();
    auto    update = context.Begin().unwrap();
    Vec<u8> next_bytes;
    next_bytes.resize(usize(4), u8(1));
    update.commands()
        ->Upload({ .target = view, .width = 1, .height = 1, .bytes = rstd::move(next_bytes) })
        .unwrap();
    context.wait(context.Submit(rstd::move(update)).unwrap()).unwrap();
    binding.Freeze(false, after).unwrap();
    auto updated = context.Begin().unwrap();
    EXPECT_TRUE(binding.Use(updated, read, before).is_err());
    EXPECT_TRUE(binding.Use(updated, read, after).is_ok());
    updated.discard();
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, TextureRecordingRetainsDistinctViewsAndReadLeases) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto context = vk::TextureContext::create(session).unwrap();
    auto texture =
        context.CreateTexture(tex::TextureDesc { .extent = { 2, 2 }, .mip_levels = 2 }).unwrap();
    auto full = context.CreateView(texture, {}).unwrap();
    auto mip =
        context.CreateView(texture, { tex::Dimension::D2, { tex::Aspect::Color, 1, 1, 0, 1 } })
            .unwrap();
    auto        first      = full.share_read().unwrap();
    auto        second     = full.share_read().unwrap();
    const auto& full_owner = tex::BackendAccess::ViewStorage(full);
    const auto  owners     = full_owner.strong_count();
    const auto  mip_owners = tex::BackendAccess::ViewStorage(mip).strong_count();
    auto        mip_owner  = tex::BackendAccess::ViewStorage(mip).downgrade();
    auto        work       = context.Begin().unwrap();

    ASSERT_TRUE(work.commands()->UseTexture({ first }).is_ok());
    ASSERT_TRUE(work.commands()->UseTexture({ first }).is_ok());
    EXPECT_EQ(full_owner.strong_count(), owners + usize(1));
    ASSERT_TRUE(work.commands()->UseTexture({ second }).is_ok());
    EXPECT_EQ(full_owner.strong_count(), owners + usize(2));
    ASSERT_TRUE(work.commands()->UseTexture({ mip }).is_ok());
    ASSERT_TRUE(work.commands()->UseTexture({ mip }).is_ok());
    EXPECT_EQ(tex::BackendAccess::ViewStorage(mip).strong_count(), mip_owners + usize(1));
    first  = {};
    second = {};
    mip    = {};

    auto writer = context.Begin().unwrap();
    auto token  = context.Submit(rstd::move(work)).unwrap();
    EXPECT_FALSE(mip_owner.expired());
    const tex::TextureAccess write { full,
                                     tex::Access::TransferDestination,
                                     tex::Stages::Transfer };
    auto                     blocked = writer.commands()->UseTexture(write);
    ASSERT_TRUE(blocked.is_err());
    EXPECT_EQ(blocked.unwrap_err().kind, tex::ErrorKind::Busy);

    context.wait(token).unwrap();
    EXPECT_TRUE(mip_owner.expired());
    EXPECT_TRUE(writer.commands()->UseTexture(write).is_ok());
    writer.discard();
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphVulkan, TextureRecordingReusesOnlyGrantedAccess) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto context = vk::TextureContext::create(session).unwrap();
    auto texture = context.CreateTexture(tex::TextureDesc { .extent = { 2, 2 } }).unwrap();
    auto view    = context.CreateView(texture, {}).unwrap();
    auto reader  = context.Begin().unwrap();
    auto writer  = context.Begin().unwrap();
    {
        auto lease = view.share_read().unwrap();
        ASSERT_TRUE(reader.commands()->UseTexture({ lease }).is_ok());
        ASSERT_TRUE(reader.commands()->UseTexture({ lease }).is_ok());
        auto upgrade = reader.commands()->UseTexture(
            { lease, tex::Access::TransferDestination, tex::Stages::Transfer });
        ASSERT_TRUE(upgrade.is_err());
        EXPECT_EQ(upgrade.unwrap_err().kind, tex::ErrorKind::Invalid);
        auto blocked = reader.commands()->UseTexture(
            { view, tex::Access::TransferDestination, tex::Stages::Transfer });
        ASSERT_TRUE(blocked.is_err());
        EXPECT_EQ(blocked.unwrap_err().kind, tex::ErrorKind::Busy);
    }
    auto competing = writer.commands()->UseTexture({ view });
    ASSERT_TRUE(competing.is_err());
    EXPECT_EQ(competing.unwrap_err().kind, tex::ErrorKind::Busy);
    reader.discard();

    ASSERT_TRUE(writer.commands()->UseTexture({ view }).is_ok());
    const tex::TextureAccess write { view,
                                     tex::Access::TransferDestination,
                                     tex::Stages::Transfer };
    ASSERT_TRUE(writer.commands()->UseTexture(write).is_ok());
    ASSERT_TRUE(writer.commands()->UseTexture(write).is_ok());
    writer.discard();
    EXPECT_EQ(session.validation_errors(), 0u);
}
} // namespace vrento_test::graph_vulkan
namespace vrento_test::binding_index
{
struct Counts {
    mutable unsigned info {}, frozen {}, read_only {}, live {};
    mutable bool     fail {};
};
struct FrozenLease {
    rstd::sync::Arc<Counts> counts;
    explicit FrozenLease(rstd::sync::Arc<Counts> value): counts(rstd::move(value)) {
        ++counts->live;
    }
    ~FrozenLease() { --counts->live; }
};
struct Binding {
    rstd::sync::Arc<Counts>              counts;
    tex::Identity                        identity;
    Option<rstd::sync::Arc<FrozenLease>> lease;
    vk::GraphResourceKind                kind { vk::GraphResourceKind::Buffer };
    auto                                 Info() const -> vk::GraphBindingInfo {
        ++counts->info;
        return { kind, identity, 64 };
    }
    auto Freeze(bool read_only) const
        -> Result<rstd::sync::Arc<dyn<vk::GraphBinding>>, vk::GraphExecutionError>;
};
} // namespace vrento_test::binding_index
namespace rstd
{
template<>
struct Impl<vk::GraphBinding, vrento_test::binding_index::Binding>
    : ImplBase<vrento_test::binding_index::Binding> {
    auto Info() const -> vk::GraphBindingInfo { return self().Info(); }
    auto Texture() const -> Option<tex::TextureViewRef> { return None(); }
    auto Use(tex::Submission&, const vk::PassResourceUse&, const vk::GraphBindingFrame&) const
        -> Result<empty, vk::GraphExecutionError> {
        return Ok(empty {});
    }
    auto Release(tex::Submission&, rstd::uint32_t, const vk::PassResourceUse&) const
        -> Result<empty, vk::GraphExecutionError> {
        return Ok(empty {});
    }
    auto Freeze(bool read_only, vk::GraphBindingFrame&) const -> vk::GraphBinding::FreezeResult {
        auto frozen = self().Freeze(read_only);
        if (frozen.is_err()) return Err(frozen.unwrap_err());
        return Ok(Some(frozen.unwrap()));
    }
};
} // namespace rstd
namespace vrento_test::binding_index
{
auto Binding::Freeze(bool read_only) const
    -> Result<rstd::sync::Arc<dyn<vk::GraphBinding>>, vk::GraphExecutionError> {
    ++counts->frozen;
    if (read_only) ++counts->read_only;
    if (counts->fail) return Err(vk::GraphExecutionError { vk::GraphExecutionStage::Prepare });
    return Ok(rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
        Binding { counts.clone(),
                  identity,
                  Some(rstd::sync::Arc<FrozenLease>::make(counts.clone())),
                  kind }));
}
auto binding(const rstd::sync::Arc<Counts>& counts, tex::Identity identity,
             vk::GraphResourceKind kind = vk::GraphResourceKind::Buffer)
    -> rstd::sync::Arc<dyn<vk::GraphBinding>> {
    return rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
        Binding { .counts = counts.clone(), .identity = identity, .kind = kind });
}
TEST(GraphBindings, SlotsFollowVersionOrderAndRejectDuplicateBindings) {
    vk::PassExecutionInfo pass { .id = { 1 }, .kind = 9 };
    pass.uses.push({ { 9001, 4 }, 5 });
    pass.uses.push({ { 9001, 4 }, 1 });
    pass.uses.push({ { 9001, 4 }, 5 });
    auto              layout = vk::GraphBindingLayout::for_pass(7, pass);
    auto              other  = vk::GraphBindingLayout::for_pass(7, pass);
    vk::GraphBindings values(layout);
    EXPECT_FALSE(values.matches(other));
    ASSERT_EQ(layout.versions().len(), usize(2));
    EXPECT_EQ(pass.uses[usize()].binding, pass.uses[usize(2)].binding);
    EXPECT_NE(pass.uses[usize()].binding, pass.uses[usize(1)].binding);
    auto counts = rstd::sync::Arc<Counts>::make();
    auto first  = binding(counts, { 1, 1, 1 });
    auto second = binding(counts, { 1, 1, 2 });
    values.bind(pass.uses[usize()].binding, first.clone()).unwrap();
    values.bind(pass.uses[usize(1)].binding, second.clone()).unwrap();
    EXPECT_TRUE(values.bind(pass.uses[usize(2)].binding, first.clone()).is_err());
    EXPECT_TRUE(values.bind({}, second.clone()).is_err());
    auto moved = rstd::move(values);
    EXPECT_EQ(moved.resolve(pass.uses[usize(1)].binding).unwrap()->Info().identity.resource, 2u);
}
TEST(GraphBindings, PreparationScale) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    for (unsigned count : array<unsigned, 4> { 16u, 128u, 512u, 1024u }) {
        vrento::fg::FrameGraphBuilder builder(700);
        auto                          id = builder.add_pass({ 1 }).unwrap();
        vk::PassExecutionInfo         pass { .id = id, .kind = 9 };
        auto                          counts = rstd::sync::Arc<Counts>::make();
        for (unsigned n {}; n < count; ++n) {
            auto input = builder
                             .import_resource({ .id    = { 3 * n + 1, 17 },
                                                .kind  = vrento::fg::ResourceKind::Buffer,
                                                .bytes = 64 })
                             .unwrap();
            pass.uses.push({ input.resource,
                             0,
                             vk::GraphAccess::Read,
                             vk::PassUsage::Uniform,
                             vk::PassStages::Vertex,
                             { .size = 64 } });
        }
        vrento_test::declare_pass(builder, pass).unwrap();
        Vec<vk::PassExecutionInfo> passes;
        passes.push(rstd::move(pass));
        auto graph =
            vk::VulkanPassSet::associate(rstd::move(builder).finish().unwrap(), rstd::move(passes))
                .unwrap();
        for (unsigned trial {}; trial < 3; ++trial) {
            counts->info = counts->frozen = counts->read_only = 0;
            auto              start                           = rstd::time::Instant::now();
            vk::GraphBindings bindings(graph.binding_layout());
            for (unsigned n {}; n < count; ++n)
                bindings.bind({ n }, binding(counts, { session.epoch(), session.epoch(), n + 1 }))
                    .unwrap();
            auto bind_elapsed = start.elapsed().as_nanos();
            start             = rstd::time::Instant::now();
            auto prepared =
                rstd::move(bindings).freeze(session, graph.resources(), nullptr).unwrap();
            auto elapsed = start.elapsed().as_nanos();
            EXPECT_EQ(counts->info, count);
            EXPECT_EQ(counts->frozen, count);
            EXPECT_EQ(counts->read_only, count);
            rstd::io::println("binding preparation B=U={} trial={} bind_ns={} freeze_ns={}",
                              count,
                              trial,
                              bind_elapsed,
                              elapsed);
        }
    }
}
TEST(GraphBindings, RebuiltLayoutDoesNotChangeExistingFrameSlots) {
    auto                     session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto                     counts  = rstd::sync::Arc<Counts>::make();
    constexpr vk::ResourceId first { 3, 21 }, second { 14, 21 };
    auto                     make_graph = [&](bool reversed) {
        vrento::fg::FrameGraphBuilder graph(701);
        vk::PassExecutionInfo         pass { .id = { 1 }, .kind = 9 };
        array<vk::ResourceId, 2>      ids { reversed ? second : first, reversed ? first : second };
        for (auto id : ids) {
            graph
                .import_resource(
                    { .id = id, .kind = vrento::fg::ResourceKind::Buffer, .bytes = 64 })
                .unwrap();
            pass.uses.push({ id,
                             0,
                             vk::GraphAccess::Read,
                             vk::PassUsage::Uniform,
                             vk::PassStages::Vertex,
                             { .size = 64 } });
        }
        vrento_test::declare_pass(graph, pass).unwrap();
        Vec<vk::PassExecutionInfo> passes;
        passes.push(rstd::move(pass));
        return vk::VulkanPassSet::associate(rstd::move(graph).finish().unwrap(), rstd::move(passes))
            .unwrap();
    };
    auto capture = [&](const vk::VulkanPassSet& graph, unsigned identity) {
        vk::GraphBindings bindings(graph.binding_layout());
        for (auto use : graph.passes()[usize()].uses)
            bindings
                .bind(use.binding,
                      binding(counts,
                              { session.epoch(), session.epoch(), identity + use.resource.value }))
                .unwrap();
        return rstd::move(bindings).freeze(session, graph.resources(), nullptr).unwrap();
    };
    auto initial      = make_graph(false);
    auto initial_slot = vk::GraphBindingSlot { initial.frame_graph().version_index({ first, 0 }) };
    auto in_flight    = capture(initial, 0);
    auto updated      = make_graph(true);
    auto updated_slot = vk::GraphBindingSlot { updated.frame_graph().version_index({ first, 0 }) };
    auto next         = capture(updated, 100);
    EXPECT_NE(initial_slot, updated_slot);
    EXPECT_FALSE(in_flight.matches(updated.binding_layout()));
    EXPECT_EQ(in_flight.resolve(initial_slot).unwrap()->Info().identity.resource, 3u);
    EXPECT_EQ(next.resolve(updated_slot).unwrap()->Info().identity.resource, 103u);
    EXPECT_EQ(counts->live, 4u);
}
TEST(GraphBindings, FreezePassPropagatesWritesAcrossPhysicalAliases) {
    auto                  session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto                  queue   = vk::TextureContext::create(session).unwrap();
    auto                  work    = queue.Begin().unwrap();
    vk::PassExecutionInfo pass { .id = { 1 }, .kind = 9 };
    pass.uses.push({ { 1, 1 },
                     0,
                     vk::GraphAccess::Read,
                     vk::PassUsage::Uniform,
                     vk::PassStages::Vertex,
                     { .size = 64 } });
    pass.uses.push({ { 2, 1 },
                     1,
                     vk::GraphAccess::Write,
                     vk::PassUsage::Storage,
                     vk::PassStages::Compute,
                     { .size = 64 } });
    auto                   layout = vk::GraphBindingLayout::for_pass(9, pass);
    vk::GraphPhysicalSlots cached;
    for (unsigned scenario : { 0u, 0u, 1u, 1u, 2u, 2u, 0u }) {
        auto              counts = rstd::sync::Arc<Counts>::make();
        vk::GraphBindings bindings(layout);
        auto              shared = binding(counts, { session.epoch(), session.epoch(), 1 });
        for (auto use : pass.uses) {
            bindings
                .bind(use.binding,
                      ! scenario || use.access == vk::GraphAccess::Write
                          ? shared.clone()
                          : binding(counts,
                                    { session.epoch(), session.epoch(), scenario == 1 ? 1u : 2u },
                                    scenario == 1 ? vk::GraphResourceKind::Texture
                                                  : vk::GraphResourceKind::Buffer))
                .unwrap();
        }
        auto frozen = rstd::move(bindings).freeze(session, {}, &work, &cached).unwrap();
        EXPECT_EQ(counts->info, 2u);
        EXPECT_EQ(counts->frozen, 2u);
        EXPECT_EQ(counts->live, 2u);
        EXPECT_EQ(counts->read_only, scenario ? 1u : 0u);
        EXPECT_FALSE(frozen.resolve({ 2 }));
    }
    work.discard();
}
TEST(GraphBindings, PhysicalSlotsIgnoreOnlyReadOnlyHostBufferRotation) {
    auto               session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto               queue   = vk::TextureContext::create(session).unwrap();
    VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size      = 64;
    info.usage     = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    auto make_host = [&] {
        return session.device()
            .memory_allocator()
            .create_buffer(info, vvk::MemoryRequest::Upload())
            .unwrap();
    };
    const auto host_a = make_host(), host_b = make_host();
    ASSERT_NE(host_a.handle(), host_b.handle());

    tex::TextureDesc desc { .extent = { 1, 1 },
                            .usage  = tex::Usage::Sampled | tex::Usage::TransferDestination };
    const tex::TextureViewRef views[] {
        queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap(),
        queue.CreateView(queue.CreateTexture(desc).unwrap(), {}).unwrap()
    };
    auto upload = [](tex::Submission& work, const tex::TextureViewRef& target) {
        Vec<u8> bytes;
        bytes.resize(usize(4), u8(42));
        work.commands()
            ->Upload({ .target = target, .width = 1, .height = 1, .bytes = rstd::move(bytes) })
            .unwrap();
    };
    auto setup = queue.Begin().unwrap();
    for (const auto& view : views) upload(setup, view);
    queue.wait(queue.Submit(rstd::move(setup)).unwrap()).unwrap();

    namespace registry = vrento::resource_registry;
    Vec<registry::TextureSlot> candidates;
    for (const auto& view : views) candidates.push({ .view = view });
    auto allocation = rstd::sync::Arc<registry::TextureAllocation>::make(rstd::move(candidates),
                                                                         vk::ImageSlotsRef {});
    registry::PreparedResourceTable          prepared;
    const vrento::resource::TextureUseHandle texture_use { u64(1), u64(1) };
    ASSERT_TRUE(prepared.Insert({ .use = texture_use, .physical = rstd::move(allocation) }));
    prepared.IndexPhysicalBindings();
    ASSERT_EQ(prepared.PhysicalBindings()->keys().len(), usize(2));

    vk::PassExecutionInfo pass { .id = { 1 }, .kind = 9 };
    pass.uses.push({ { 1, 1 },
                     0,
                     vk::GraphAccess::Read,
                     vk::PassUsage::Uniform,
                     vk::PassStages::Vertex,
                     { .size = 64 } });
    pass.uses.push(
        { { 2, 1 }, 0, vk::GraphAccess::Read, vk::PassUsage::Sampled, vk::PassStages::Fragment });
    pass.uses.push(
        { { 3, 1 }, 1, vk::GraphAccess::Write, vk::PassUsage::Transfer, vk::PassStages::Transfer });
    const auto layout = vk::GraphBindingLayout::for_pass(9, pass);
    const auto host = pass.uses[usize()].binding, read = pass.uses[usize(1)].binding,
               write = pass.uses[usize(2)].binding;

    for (const bool indexed : { false, true }) {
        vk::GraphPhysicalSlots cached;
        auto check = [&](const vvk::AllocatedBuffer& selected, unsigned reader, unsigned writer) {
            vk::GraphBindings bindings(layout);
            if (indexed) bindings.use_physical_layout(prepared.PhysicalBindings());
            auto host_binding = rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
                vk::GraphHostBufferBinding { session, selected.clone(), 64 });
            auto physical = [&](unsigned i) {
                return indexed ? (**prepared.Resolve(texture_use)).PhysicalBinding(usize(i))
                               : Option<usize>(None());
            };
            bindings.bind(host, host_binding.clone()).unwrap();
            bindings
                .bind(
                    read,
                    rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
                        vrento_test::graph_vulkan::RecordingTextureBinding {
                            vk::GraphTextureBinding(views[reader]),
                            rstd::sync::Arc<rstd::sync::Mutex<Vec<vk::PassResourceUse>>>::make() }),
                    physical(reader))
                .unwrap();
            bindings
                .bind(write,
                      rstd::sync::Arc<dyn<vk::GraphBinding>>::make(
                          vk::GraphTextureBinding(views[writer])),
                      physical(writer))
                .unwrap();
            auto frozen      = rstd::move(bindings).freeze(session, {}, nullptr, &cached).unwrap();
            auto frozen_host = frozen.resolve(host).unwrap();
            EXPECT_EQ(frozen_host.as_raw_ptr(), host_binding.deref().as_raw_ptr());
            EXPECT_EQ(frozen_host->Info().identity.resource,
                      reinterpret_cast<rstd::uintptr_t>(selected.handle()));
            auto source = frozen.resolve(read).unwrap()->Texture().unwrap();
            auto target = frozen.resolve(write).unwrap()->Texture().unwrap();
            EXPECT_EQ(source.texture().identity(), views[reader].texture().identity());
            EXPECT_EQ(target.texture().identity(), views[writer].texture().identity());
            if (reader != writer) {
                auto work    = queue.Begin().unwrap();
                auto blocked = work.commands()->UseTexture(
                    { source, tex::Access::TransferDestination, tex::Stages::Transfer });
                ASSERT_TRUE(blocked.is_err());
                EXPECT_EQ(blocked.unwrap_err().kind, tex::ErrorKind::Busy);
                work.discard();
            }
            const auto revision = target.texture().content_revision();
            auto       work     = queue.Begin().unwrap();
            upload(work, target);
            queue.wait(queue.Submit(rstd::move(work)).unwrap()).unwrap();
            EXPECT_EQ(target.texture().content_revision(), revision + 1);
        };
        check(host_a, 0, 1);
        check(host_b, 0, 1);
        check(host_b, 1, 1);
        check(host_a, 1, 1);
        check(host_a, 1, 0);
    }
    EXPECT_EQ(session.validation_errors(), 0u);
}
TEST(GraphBindings, FreezeFailureReleasesCompletedSnapshots) {
    auto session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto queue   = vk::TextureContext::create(session).unwrap();
    auto work    = queue.Begin().unwrap();
    auto first   = rstd::sync::Arc<Counts>::make();
    auto second  = rstd::sync::Arc<Counts>::make();
    second->fail = true;
    vk::PassExecutionInfo pass { .id = { 1 }, .kind = 9 };
    for (unsigned n {}; n < 2; ++n)
        pass.uses.push({ { n + 1, 1 },
                         0,
                         vk::GraphAccess::Read,
                         vk::PassUsage::Uniform,
                         vk::PassStages::Vertex,
                         { .size = 64 } });
    auto layout   = vk::GraphBindingLayout::for_pass(9, pass);
    auto bindings = [&] {
        vk::GraphBindings result(layout);
        result.bind({ 0 }, binding(first, { session.epoch(), session.epoch(), 1 })).unwrap();
        result.bind({ 1 }, binding(second, { session.epoch(), session.epoch(), 2 })).unwrap();
        return result;
    };
    auto source = bindings();
    auto result = rstd::move(source).freeze(session, {}, &work);
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.as_ref().unwrap_err().resource.value, 2u);
    EXPECT_EQ(first->frozen, 1u);
    EXPECT_EQ(first->live, 0u);
    second->fail = false;
    {
        auto retry = bindings().freeze(session, {}, &work).unwrap();
        EXPECT_EQ(first->live, 1u);
        EXPECT_EQ(second->live, 1u);
    }
    EXPECT_EQ(first->live, 0u);
    EXPECT_EQ(second->live, 0u);
    work.discard();
}
} // namespace vrento_test::binding_index
