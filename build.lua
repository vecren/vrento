local glslang = lito.tool("glslang")
if not glslang then return end

local spirv = require("@lito.spirv")
local target = lito.target({ kind = "test", name = "vrento" })
local inputs = {}
local content = {
  "export module vrento.tests.shaders;",
  "import vrento;",
  "export namespace vrento_test::shaders {",
}
for _, shader in ipairs({
  { name = "vertex", source = "cache.vert", stage = "vertex" },
  { name = "fragment", source = "cache.frag", stage = "fragment" },
  { name = "graph_fragment", source = "graph.frag", stage = "fragment" },
  { name = "buffer_fragment", source = "buffer.frag", stage = "fragment" },
  { name = "buffer_compute", source = "buffer.comp", stage = "compute" },
  { name = "image_compute", source = "image.comp", stage = "compute" },
}) do
  local result = spirv.compile({
    backend = "glslang", tool = glslang, language = "glsl",
    source = "tests/shaders/" .. shader.source, stage = shader.stage,
    target_env = "vulkan1.1", output = "tests/" .. shader.source .. ".spv",
  })
  inputs[#inputs + 1] = result.spirv
  content[#content + 1] = "inline constexpr auto " .. shader.name .. " = vrento::decode_spirv({"
  content[#content + 1] = '#embed "@INPUT:' .. #inputs .. '@"'
  content[#content + 1] = "});"
end
content[#content + 1] = "}"
local source = lito.write({
  output = "tests/shaders.cppm", inputs = inputs,
  content = table.concat(content, "\n") .. "\n",
})
lito.target_add_generated_source(target, source.output)
