#if LITO_FEAT_COMPUTE
#    include <rstd/test/gtest.hpp>
import rstd;
import rstd.test;
import vrento;
import vrento.tests.shaders;

using namespace rstd::prelude;

namespace vrento_test::compute_image
{
namespace vk  = vrento::vulkan;
namespace tex = vrento::texture;
TEST(ComputeImage, DispatchAndReadback) {
    auto       session = vk::DeviceSession::create({ .validation = true }).unwrap();
    const auto words   = slice<unsigned>::from_array(shaders::image_compute.words);
    auto       kernel  = vk::ComputeImage::create(session, words, 2, sizeof(unsigned)).unwrap();
    auto       target  = kernel.create_target(9, 3).unwrap();
    unsigned   columns[] { 12, 13, 14, 15, 16, 17, 18, 19, 20 };
    unsigned   rows[] { 101, 102, 103 };
    const vk::ComputeInput buffers[] { { columns, sizeof(columns) }, { rows, sizeof(rows) } };
    const auto             inputs = slice<vk::ComputeInput>::from_array(buffers);
    unsigned               blue   = 42;
    const vk::ComputeInput params { &blue, sizeof(blue) };
    auto                   token = kernel.dispatch(target, inputs, params, 2, 1).unwrap();
    columns[0] = blue = 100;
    {
        auto frame = target.share_read().unwrap();
        auto read  = vk::prepare_texture_read(session, frame, tex::Stages::Fragment).unwrap();
        ASSERT_TRUE(read.dependency == token);
        vk::cancel_texture_read(read);
        ASSERT_TRUE(kernel.dispatch(target, inputs, params, 2, 1).unwrap_err().kind ==
                    tex::ErrorKind::Busy);
    }
    auto pixels = kernel.readback(target).unwrap();
    ASSERT_TRUE(pixels.len() == usize(9 * 3 * 4));
    for (unsigned y = 0; y < 3; ++y)
        for (unsigned x = 0; x < 9; ++x) {
            const auto i = usize((y * 9 + x) * 4);
            ASSERT_TRUE((pixels[i] == 12 + x && pixels[i + usize(1)] == 101 + y &&
                         pixels[i + usize(2)] == 42 && pixels[i + usize(3)] == 255));
        }
    kernel.wait(token).unwrap();
    auto sampled = vk::prepare_texture_read(session, target, tex::Stages::Fragment).unwrap();
    vk::cancel_texture_read(sampled);
    auto done   = kernel.dispatch(target, inputs, params, 2, 1).unwrap();
    auto result = kernel.readback(target).unwrap();
    ASSERT_TRUE((result[usize()] == 100 && result[usize(2)] == 100));
    ASSERT_TRUE(done.valid());
    ASSERT_TRUE(session.validation_errors() == 0);
}

TEST(ComputeImage, ExternalTargetsAndPendingWork) {
    auto                 session = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto                 context = vk::TextureContext::create(session).unwrap();
    auto                 factory = dyn<tex::TextureDevice>::from_ref(context);
    tex::TextureDesc     desc { .extent = { 1, 1 },
                                .usage  = tex::Usage::Storage | tex::Usage::Sampled |
                                          tex::Usage::TransferSource };
    auto                 pool  = tex::TexturePool::create(factory.as_mut_ref(), desc, 1).unwrap();
    const auto           words = slice<unsigned>::from_array(shaders::image_compute.words);
    tex::TextureViewRef  published;
    tex::SubmissionToken token;
    {
        auto     kernel = vk::ComputeImage::create(session, words, 2, sizeof(unsigned)).unwrap();
        auto     write  = pool.acquire().unwrap();
        unsigned first = 7, second = 9, blue = 11;
        const vk::ComputeInput buffers[] { { &first, sizeof(first) }, { &second, sizeof(second) } };
        auto                   inputs = slice<vk::ComputeInput>::from_array(buffers);
        const vk::ComputeInput params { &blue, sizeof(blue) };
        kernel.dispatch(write.view(), inputs, params, 1, 1).unwrap();
        first     = 57;
        token     = kernel.dispatch(write.view(), inputs, params, 1, 1).unwrap();
        published = pool.publish(rstd::move(write), token).unwrap();
    }
    ASSERT_TRUE(token.poll().unwrap());
    auto consumer = vk::ComputeImage::create(session, words, 2, sizeof(unsigned)).unwrap();
    auto bytes    = consumer.readback(published).unwrap();
    ASSERT_TRUE((bytes[usize()] == 57 && bytes[usize(1)] == 9 && bytes[usize(2)] == 11));
    ASSERT_TRUE(pool.acquire().unwrap_err().kind == tex::ErrorKind::Busy);
    published = {};
    ASSERT_TRUE(pool.acquire().is_ok());
    ASSERT_TRUE(session.validation_errors() == 0);
}

TEST(ComputeImage, QueuedReadbacksRemainIndependentAfterKernelDestruction) {
    auto                     session = vk::DeviceSession::create({ .validation = true }).unwrap();
    Vec<vk::TextureReadback> tickets;
    {
        auto     words  = slice<unsigned>::from_array(shaders::image_compute.words);
        auto     kernel = vk::ComputeImage::create(session, words, 2, sizeof(unsigned)).unwrap();
        auto     target = kernel.create_target(5, 3).unwrap();
        unsigned columns[] { 10, 11, 12, 13, 14 };
        unsigned rows[] { 20, 21, 22 };
        const vk::ComputeInput buffers[] { { columns, sizeof(columns) }, { rows, sizeof(rows) } };
        auto                   inputs = slice<vk::ComputeInput>::from_array(buffers);
        for (unsigned frame = 0; frame < 8; ++frame) {
            kernel.dispatch(target, inputs, { &frame, sizeof(frame) }, 1, 1).unwrap();
            if (frame == 3) {
                (void)kernel.readback_async(target).unwrap();
                continue;
            }
            auto pending =
                kernel.readback_async(target, Some(vk::ReadbackRegion { 2, 1, 3, 2 })).unwrap();
            ASSERT_EQ(pending.width(), 3u);
            ASSERT_EQ(pending.height(), 2u);
            ASSERT_EQ(pending.size_bytes(), usize(24));
            ASSERT_TRUE(pending.poll().is_ok());
            tickets.push(rstd::move(pending));
        }
    }
    for (int frame = 7; frame >= 0; --frame) {
        if (frame == 3) continue;
        auto pending = tickets.pop().unwrap();
        pending.wait().unwrap();
        ASSERT_TRUE(pending.poll().unwrap());
        Vec<u8> bytes;
        bytes.resize(usize(23), u8(0));
        ASSERT_TRUE(pending.copy_to(bytes.deref_mut()).unwrap_err().kind ==
                    tex::ErrorKind::Invalid);
        bytes.resize(usize(25), u8(0xee));
        pending.copy_to(bytes.deref_mut()).unwrap();
        ASSERT_EQ(bytes[usize(24)], u8(0xee));
        for (unsigned i {}; i < 6; ++i) {
            ASSERT_EQ(bytes[usize(i * 4)], u8(12 + i % 3));
            ASSERT_EQ(bytes[usize(i * 4 + 1)], u8(21 + i / 3));
            ASSERT_EQ(bytes[usize(i * 4 + 2)], u8(frame));
            ASSERT_EQ(bytes[usize(i * 4 + 3)], u8(255));
        }
    }
    ASSERT_TRUE(session.validation_errors() == 0);
}

TEST(ComputeImage, RejectsInvalidAndForeignRequests) {
    auto       session = vk::DeviceSession::create({ .validation = true }).unwrap();
    const auto words   = slice<unsigned>::from_array(shaders::image_compute.words);
    ASSERT_TRUE(vk::ComputeImage::create(session, {}, 2, 4).unwrap_err().kind ==
                tex::ErrorKind::Invalid);
    ASSERT_TRUE(vk::ComputeImage::create(session, words, 2, 3).unwrap_err().kind ==
                tex::ErrorKind::Invalid);
    auto kernel = vk::ComputeImage::create(session, words, 2, sizeof(unsigned)).unwrap();
    ASSERT_TRUE(kernel.create_target(0, 1).unwrap_err().kind == tex::ErrorKind::Invalid);
    auto target = kernel.create_target(1, 1).unwrap();
    ASSERT_TRUE(kernel.readback(target).unwrap_err().kind == tex::ErrorKind::Invalid);
    unsigned               value = 1;
    const vk::ComputeInput params { &value, sizeof(value) };
    const vk::ComputeInput buffers[] { params, params };
    auto                   inputs = slice<vk::ComputeInput>::from_array(buffers);
    ASSERT_TRUE(kernel.dispatch(target, {}, params, 1, 1).unwrap_err().kind ==
                tex::ErrorKind::Invalid);
    ASSERT_TRUE(kernel.dispatch(target, inputs, {}, 1, 1).unwrap_err().kind ==
                tex::ErrorKind::Invalid);
    ASSERT_TRUE(kernel.dispatch(target, inputs, params, 0, 1).unwrap_err().kind ==
                tex::ErrorKind::Invalid);
    auto second = vk::DeviceSession::create({ .validation = true }).unwrap();
    auto other  = vk::ComputeImage::create(second, words, 2, sizeof(unsigned)).unwrap();
    ASSERT_TRUE(other.dispatch(target, inputs, params, 1, 1).unwrap_err().kind ==
                tex::ErrorKind::DeviceMismatch);
    auto token = kernel.dispatch(target, inputs, params, 1, 1).unwrap();
    kernel.wait(token).unwrap();
    ASSERT_TRUE(other.readback(target).unwrap_err().kind == tex::ErrorKind::DeviceMismatch);
    ASSERT_TRUE(session.validation_errors() == 0);
    ASSERT_TRUE(second.validation_errors() == 0);
}
} // namespace vrento_test::compute_image
#endif
