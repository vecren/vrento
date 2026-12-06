module vrento:vulkan.memory_usage;
import vvk;

namespace vrento::vulkan
{
inline constexpr vvk::MemoryUsageTag image_memory_tag { 1 };
inline constexpr vvk::MemoryUsageTag glyph_atlas_memory_tag { 2 };
inline constexpr vvk::MemoryUsageTag render_target_memory_tag { 3 };
inline constexpr vvk::MemoryUsageTag buffer_memory_tag { 4 };
static_assert(buffer_memory_tag < vvk::memory_usage_tag_count);
} // namespace vrento::vulkan
