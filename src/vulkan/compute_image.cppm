export module vrento:vulkan.compute_image;

#if LITO_FEAT_COMPUTE
import :vulkan.texture;
import :vulkan.texture_reader;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

export namespace vrento::vulkan
{
struct ComputeInput {
    const void*    data {};
    rstd::uint64_t bytes {};
};

class ComputeImage {
    struct Program {
        DeviceSession                           owner;
        resource_registry::PipelineLayoutResult layout;
        vvk::DescriptorSetKey                   set;
        vvk::Pipeline                           pipeline;
        unsigned                                inputs, push_bytes;
        TextureFormat                           format;
    };
    using Context = Arc<rstd::sync::Mutex<TextureContext>>;
    Context       context_;
    TextureReader reader_;
    Arc<Program>  program_;

    ComputeImage(TextureContext context, Program program)
        : context_(Context::make(rstd::move(context))),
          reader_(context_.clone()),
          program_(Arc<Program>::make(rstd::move(program))) {}

public:
    // main writes a single image2D at set 0 binding 0. Read-only SSBOs occupy bindings 1..N.
    static auto create(DeviceSession session, slice<unsigned> spirv, unsigned input_count,
                       unsigned push_bytes, TextureFormat format = TextureFormat::RGBA8)
        -> Result<ComputeImage, tex::Error>;
    auto create_target(unsigned width, unsigned height) -> Result<tex::TextureViewRef, tex::Error>;
    // Inputs are copied before return. The shader must cover the target and guard excess
    // invocations.
    auto dispatch(const tex::TextureViewRef& target, slice<ComputeInput> inputs,
                  ComputeInput constants, unsigned groups_x, unsigned groups_y)
        -> Result<tex::SubmissionToken, tex::Error>;
    auto wait(const tex::SubmissionToken& token) -> Result<empty, tex::Error> {
        return context_->lock().unwrap()->wait(token);
    }
    auto readback_async(const tex::TextureViewRef& target, Option<ReadbackRegion> region = None())
        -> Result<TextureReadback, tex::Error>;
    // Waits for the transfer and returns tightly packed rows in the texture's native encoding.
    auto readback(const tex::TextureViewRef& target) -> Result<Vec<unsigned char>, tex::Error>;
};
} // namespace vrento::vulkan
#endif
