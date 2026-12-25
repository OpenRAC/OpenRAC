# polaris/gpu

How the renderers use the graphics card, without naming a graphics API. A backend carries it out:
[polaris/backends/vulkan](../backends/vulkan/README.md), or [polaris/backends/opengl](../backends/opengl/README.md) on devices
without Vulkan 1.1.

## Interface

| File | What it holds |
|---|---|
| [blend.h](blend.h) | How a draw's colour is mixed with its target |
| [program.h](program.h) | A shader program and the struct its constants come from |
| [buffer.h](buffer.h) | Vertices and indices, and how a shader reads them |
| [texture.h](texture.h) | A picture for shaders to read |
| [texel_buffer.h](texel_buffer.h) | A row of values for shaders to read |
| [framebuffer.h](framebuffer.h) | Pictures to draw into |
| [target.h](target.h) | The framebuffer and the part of it that draws go to |
| [draw.h](draw.h) | `Draw`, `PassDesc`, `draw_pass()` and `clear()`: a pass as plain data |
| [draw_state.h](draw_state.h), [slots.h](slots.h), [vertex_inputs.h](vertex_inputs.h), [submit.h](submit.h) | The same in steps, for renderers with many draws that share most of their state |
| [device.h](device.h) | What the device is and can do |
| [stats.h](stats.h) | Counts of draws and changes, for the debug tools |
| [backend.h](backend.h) | `Backend`, the class a graphics API is one of. Only this folder calls it |

A pass in short:

```cpp
struct Constants {
    float sigma = 0.0f;  // `uniform float sigma;` in the shader
};
constexpr std::array kConstants{OPENRAC_GPU_CONSTANT(Constants, sigma)};

program.build({"Blur", kVertex, kFragment, kConstants}, error);

const Constants constants{.sigma = 3.0f};
const gpu::Draw draw{
    .program = &program,
    .constants = gpu::constants_of(constants),
    .textures = {&picture, 1},  // tex_T0
};
gpu::draw_pass({.name = "blur", .target = target}, {&draw, 1});
```

## Rules

- `build()` fails when the struct and the shader disagree on a name or a size.
- The textures of the draws are the inputs of the pass. They are not listed twice.
- Add a field to `Draw` only with the first renderer that needs it.
- The destructors free nothing. Call `release()` while the graphics device is open.
- `set_draw_state()` takes the whole state. Nothing of the last draw stays by accident.
- Ask `limits()` before using something a device may lack.

## A new backend

Make a class from `Backend` in a folder of its own, and call `set_backend()` when its device opens.

## Tests

`gpu_draw` draws with it on Vulkan, `opengl_backend` on OpenGL.
