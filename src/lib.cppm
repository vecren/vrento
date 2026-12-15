export module vrento;

export import :types;
export import :frame_graph;
export import :pass.desc;
export import :pass.graph_builder;
export import :pass.lifecycle;
#if defined(__wasm32__) && __is_target_os(unknown)
export import :resource.handle;
export import :resource.texture;
export import :resource.buffer;
export import :webgpu;
#else
export import :scene;
export import :texture;
export import :uniform;
export import :resource;
export import :resource_registry;
export import :vulkan;
export import :draw_buffer;
export import :trace;

export import :pass.resources;
#endif
