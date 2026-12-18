module vrento;

#if LITO_FEAT_COMPUTE
import :vulkan.compute_image;
import :vulkan.texture;
import :vulkan.transient_descriptor;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace vrento::vulkan
{
namespace
{
auto failed(const DeviceSession& session, String operation, BackendCause cause) -> tex::Error {
    session.observe_result(cause.native());
    return tex::Error::from_backend({ rstd::move(operation), rstd::move(cause) });
}

auto prepare_layout(const DeviceSession& session, unsigned inputs, unsigned push_bytes)
    -> Result<resource_registry::PipelineLayoutResult, tex::Error> {
    resource_registry::PipelineLayoutRequest request;
    DescriptorSetInfo                        set;
    set.bindings.push({ 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT });
    for (unsigned i = 0; i < inputs; ++i)
        set.bindings.push(
            { i + 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT });
    request.descriptor_sets.push(rstd::move(set));
    if (push_bytes) request.push_constants.push({ VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes });
    auto& graphics = session.graphics_resources();
    auto  layout   = graphics.layouts.Ensure(session.device(), request, graphics.descriptors);
    if (layout.is_ok()) return Ok(layout.unwrap());
    auto error = layout.unwrap_err();
    if (error.source && error.source->is_Native())
        return Err(failed(session,
                          rstd::move(error.message),
                          BackendCause::Native(VkResult(error.source->as_Native().code))));
    return Err(failed(
        session, "prepare compute layout"_Str, BackendCause::State(rstd::move(error.message))));
}

auto upload(const DeviceSession& session, ComputeInput input)
    -> Result<vvk::AllocatedBuffer, tex::Error> {
    VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.usage   = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    info.size    = input.bytes;
    auto created = session.device().create_buffer(info, vvk::MemoryRequest::Upload());
    if (created.is_err())
        return Err(failed(
            session, "allocate compute input"_Str, BackendCause::Memory(created.unwrap_err())));
    auto buffer = created.unwrap();
    auto memory = buffer.allocation();
    auto mapped = memory.map();
    if (mapped.is_err())
        return Err(
            failed(session, "map compute input"_Str, BackendCause::Memory(mapped.unwrap_err())));
    auto mapping = mapped.unwrap();
    rstd::mem::memcpy(mapping.data(), input.data, usize(input.bytes));
    auto flushed = memory.flush();
    if (flushed.is_err())
        return Err(
            failed(session, "flush compute input"_Str, BackendCause::Memory(flushed.unwrap_err())));
    return Ok(rstd::move(buffer));
}

auto write_descriptors(const DeviceSession& session, tex::Submission& work,
                       vvk::DescriptorSetKey key, VkImageView target, slice<ComputeInput> inputs)
    -> Result<VkDescriptorSet, tex::Error> {
    const auto                 count = unsigned(inputs.len().to_primitive());
    const VkDescriptorPoolSize sizes[] { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
                                         { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, count } };
    auto                       batch = acquire_transient_descriptors(
        session, { 1, slice<VkDescriptorPoolSize>::from_raw_parts(sizes, usize(count ? 2 : 1)) });
    VkDescriptorSet                 set {};
    vvk::DescriptorAllocationCounts allocations;
    auto                            allocated = batch.allocate(key, set, allocations);
    if (allocated != VK_SUCCESS)
        return Err(failed(
            session, "allocate compute descriptor set"_Str, BackendCause::Native(allocated)));
    auto writes = Vec<VkWriteDescriptorSet>::with_capacity(inputs.len() + usize(1));
    VkDescriptorImageInfo image { VK_NULL_HANDLE, target, VK_IMAGE_LAYOUT_GENERAL };
    writes.push({ .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                  .dstSet          = set,
                  .dstBinding      = 0,
                  .descriptorCount = 1,
                  .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                  .pImageInfo      = &image });
    auto buffers = Vec<VkDescriptorBufferInfo>::with_capacity(inputs.len());
    for (usize i {}; i < inputs.len(); ++i) {
        auto uploaded = upload(session, inputs[i]);
        if (uploaded.is_err()) return Err(uploaded.unwrap_err());
        auto buffer = uploaded.unwrap();
        buffers.push({ buffer.handle(), 0, inputs[i].bytes });
        work.retain(rstd::move(buffer));
        writes.push({ .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                      .dstSet          = set,
                      .dstBinding      = unsigned(i.to_primitive()) + 1,
                      .descriptorCount = 1,
                      .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                      .pBufferInfo     = &buffers[i] });
    }
    const auto& device = session.device().handle();
    device.Dispatch().vkUpdateDescriptorSets(*device, count + 1, writes.data(), 0, nullptr);
    retain_transient_descriptors(work, rstd::move(batch));
    return Ok(rstd::move(set));
}

auto compatible_view(const tex::TextureViewRef& target, TextureFormat format) -> bool {
    if (! target.valid()) return false;
    const auto& desc = target.texture().description();
    const auto& view = target.description();
    return desc.format == format && desc.samples == 1 && view.dimension == tex::Dimension::D2 &&
           view.range.mip_count == 1 && view.range.layer_count == 1 &&
           tex::has(desc.usage, tex::Usage::Sampled);
}

auto finish(TextureContext& context, tex::Submission work, const tex::TextureViewRef& target)
    -> Result<tex::SubmissionToken, tex::Error> {
    auto sampled =
        work.commands()->UseTexture({ target, tex::Access::Sampled, tex::Stages::Fragment });
    if (sampled.is_err()) return Err(sampled.unwrap_err());
    return context.Submit(rstd::move(work));
}
} // namespace

auto ComputeImage::create(DeviceSession session, slice<unsigned> spirv, unsigned input_count,
                          unsigned push_bytes, TextureFormat format)
    -> Result<ComputeImage, tex::Error> {
    if (! session.valid() || spirv.len() < usize(5) || spirv[usize()] != 0x07230203 ||
        push_bytes % 4)
        return Err(tex::Error { tex::ErrorKind::Invalid });
    const auto& limits = session.device().limits();
    if (! (session.device().graphics_queue().flags & VK_QUEUE_COMPUTE_BIT) ||
        push_bytes > limits.maxPushConstantsSize ||
        input_count > limits.maxPerStageDescriptorStorageBuffers ||
        input_count > limits.maxDescriptorSetStorageBuffers ||
        input_count >= limits.maxPerStageResources ||
        (format != TextureFormat::RGBA8 && format != TextureFormat::RGBA16F &&
         format != TextureFormat::RGBA32F && format != TextureFormat::R32F))
        return Err(tex::Error { tex::ErrorKind::Unsupported });
    auto isolated = session.with_isolated_graphics();
    if (isolated.is_err()) {
        auto error = isolated.unwrap_err();
        if (error.cause) return Err(tex::Error::from_backend(error.cause.unwrap()));
        return Err(texture_error(error.result));
    }
    auto owner   = isolated.unwrap();
    auto context = TextureContext::create(owner);
    if (context.is_err()) return Err(context.unwrap_err());
    auto prepared = prepare_layout(owner, input_count, push_bytes);
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    auto layout = prepared.unwrap();
    auto entry  = owner.graphics_resources().descriptors.Resolve(
        layout.physical->descriptor_layouts[usize()]);
    if (! entry) return Err(tex::Error { tex::ErrorKind::Stale });
    auto                     key = transient_descriptor_layout(**entry);
    VkShaderModuleCreateInfo shader { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    shader.codeSize = spirv.len().to_primitive() * sizeof(unsigned);
    shader.pCode    = spirv.as_raw_ptr();
    vvk::ShaderModule module;
    const auto&       device   = owner.device().handle();
    auto              compiled = device.CreateShaderModule(shader, module);
    if (compiled != VK_SUCCESS)
        return Err(failed(owner, "create compute shader"_Str, BackendCause::Native(compiled)));
    VkComputePipelineCreateInfo info { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    info.stage  = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    nullptr,
                    0,
                    VK_SHADER_STAGE_COMPUTE_BIT,
                    *module,
                    "main",
                    nullptr };
    info.layout = *layout.physical->layout;
    vvk::Pipeline pipeline;
    auto          created = device.CreateComputePipeline(info, pipeline);
    if (created != VK_SUCCESS)
        return Err(failed(owner, "create compute pipeline"_Str, BackendCause::Native(created)));
    return Ok(ComputeImage(context.unwrap(),
                           { rstd::move(owner),
                             rstd::move(layout),
                             key,
                             rstd::move(pipeline),
                             input_count,
                             push_bytes,
                             format }));
}

auto ComputeImage::create_target(unsigned width, unsigned height)
    -> Result<tex::TextureViewRef, tex::Error> {
    auto target = context_->CreateTexture(
        { .extent         = { width, height },
          .format         = program_->format,
          .usage          = tex::Usage::Storage | tex::Usage::Sampled | tex::Usage::TransferSource,
          .memory_purpose = tex::TextureMemoryPurpose::RenderTarget });
    if (target.is_err()) return Err(target.unwrap_err());
    return context_->CreateView(target.unwrap(), {});
}

auto ComputeImage::dispatch(const tex::TextureViewRef& target, slice<ComputeInput> inputs,
                            ComputeInput constants, unsigned groups_x, unsigned groups_y)
    -> Result<tex::SubmissionToken, tex::Error> {
    if (! compatible_view(target, program_->format) || inputs.len() != usize(program_->inputs) ||
        constants.bytes != program_->push_bytes || (constants.bytes && ! constants.data) ||
        ! groups_x || ! groups_y)
        return Err(tex::Error { tex::ErrorKind::Invalid });
    const auto& session = context_->session();
    const auto& limits  = session.device().limits();
    if (groups_x > limits.maxComputeWorkGroupCount[0] ||
        groups_y > limits.maxComputeWorkGroupCount[1])
        return Err(tex::Error { tex::ErrorKind::Unsupported });
    for (const auto& input : inputs) {
        if (! input.data || ! input.bytes) return Err(tex::Error { tex::ErrorKind::Invalid });
        if (input.bytes > limits.maxStorageBufferRange)
            return Err(tex::Error { tex::ErrorKind::Unsupported });
    }
    auto begun = context_->Begin();
    if (begun.is_err()) return Err(begun.unwrap_err());
    auto work  = begun.unwrap();
    auto write = work.commands()->UseTexture(
        { target, tex::Access::StorageWrite, tex::Stages::Compute, true });
    if (write.is_err()) return Err(write.unwrap_err());
    auto view = native_view(target);
    if (view.is_err()) return Err(view.unwrap_err());
    auto recorded = native_recording(work, session);
    if (recorded.is_err()) return Err(recorded.unwrap_err());
    auto command     = recorded.unwrap();
    auto descriptors = write_descriptors(session, work, program_->set, view.unwrap(), inputs);
    if (descriptors.is_err()) return Err(descriptors.unwrap_err());
    auto set = descriptors.unwrap();
    work.retain(program_.clone());
    const auto& d      = session.device().handle().Dispatch();
    auto        layout = *program_->layout.physical->layout;
    d.vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, *program_->pipeline);
    d.vkCmdBindDescriptorSets(
        command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    if (program_->push_bytes)
        d.vkCmdPushConstants(
            command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, program_->push_bytes, constants.data);
    d.vkCmdDispatch(command, groups_x, groups_y, 1);
    return finish(*context_, rstd::move(work), target);
}

auto ComputeImage::readback(const tex::TextureViewRef& target)
    -> Result<Vec<unsigned char>, tex::Error> {
    if (! compatible_view(target, program_->format))
        return Err(tex::Error { tex::ErrorKind::Invalid });
    const auto&  range  = target.description().range;
    auto         extent = tex::mip_extent(target.texture().description(), range.first_mip);
    VkDeviceSize size   = VkDeviceSize(extent.width) * extent.height *
                          tex::format_layout(program_->format).block_bytes;
    if (size > usize::MAX.to_primitive()) return Err(tex::Error { tex::ErrorKind::Unsupported });
    const auto& session = context_->session();
    auto        begun   = context_->Begin();
    if (begun.is_err()) return Err(begun.unwrap_err());
    auto work     = begun.unwrap();
    auto transfer = work.commands()->UseTexture(
        { target, tex::Access::TransferSource, tex::Stages::Transfer, false, None(), true });
    if (transfer.is_err()) return Err(transfer.unwrap_err());
    auto image = native_texture(target.texture());
    if (image.is_err()) return Err(image.unwrap_err());
    auto recorded = native_recording(work, session);
    if (recorded.is_err()) return Err(recorded.unwrap_err());
    auto               command = recorded.unwrap();
    VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size    = size;
    info.usage   = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    auto created = session.device().create_buffer(info, vvk::MemoryRequest::Readback());
    if (created.is_err())
        return Err(failed(
            session, "allocate compute readback"_Str, BackendCause::Memory(created.unwrap_err())));
    auto buffer = created.unwrap();
    work.retain(buffer.clone());
    VkBufferImageCopy region {};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, range.first_mip, range.first_layer, 1 };
    region.imageExtent      = { extent.width, extent.height, 1 };
    const auto& d           = session.device().handle().Dispatch();
    d.vkCmdCopyImageToBuffer(
        command, image.unwrap(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer.handle(), 1, &region);
    VkBufferMemoryBarrier barrier { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask       = VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer                                            = buffer.handle();
    barrier.size                                              = size;
    d.vkCmdPipelineBarrier(command,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT,
                           0,
                           0,
                           nullptr,
                           1,
                           &barrier,
                           0,
                           nullptr);
    auto submitted = finish(*context_, rstd::move(work), target);
    if (submitted.is_err()) return Err(submitted.unwrap_err());
    auto waited = wait(submitted.unwrap());
    if (waited.is_err()) return Err(waited.unwrap_err());
    auto memory = buffer.allocation();
    auto mapped = memory.map();
    if (mapped.is_err())
        return Err(
            failed(session, "map compute readback"_Str, BackendCause::Memory(mapped.unwrap_err())));
    auto mapping     = mapped.unwrap();
    auto invalidated = memory.invalidate();
    if (invalidated.is_err())
        return Err(failed(session,
                          "invalidate compute readback"_Str,
                          BackendCause::Memory(invalidated.unwrap_err())));
    Vec<unsigned char> result;
    result.extend_from_slice(slice<unsigned char>::from_raw_parts(
        static_cast<const unsigned char*>(mapping.data()), usize(size)));
    return Ok(rstd::move(result));
}
} // namespace vrento::vulkan
#endif
