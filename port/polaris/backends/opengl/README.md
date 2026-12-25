# polaris/backends/opengl

Draws with OpenGL on devices without Vulkan 1.1: OpenGL 4.1 core on Windows and Linux, OpenGL ES
3.2 on Android. It carries out [polaris/gpu](../../gpu/README.md), as
[polaris/backends/vulkan](../vulkan/README.md) does. No other folder calls OpenGL.

## When it runs

- By itself, when Vulkan cannot start or only the CPU draws with it.
- When the player picks it in the launcher (`OPENRAC_GL_API=desktop` or `es`).

Apple's systems do not build it: Vulkan runs on Metal there.

It draws the Classic picture. Enhanced graphics, HDR and GPU culling need Vulkan.

## Files

| File | What it holds |
|---|---|
| [opengl.h](opengl.h) | `open` and `close`, for `platform/opengl_context.cpp` |
| [calls.h](calls.h) | The OpenGL functions, loaded by name |
| [numbers.h](numbers.h) | OpenGL's numbers for the enums of `polaris/gpu` |
| [dialect.h](dialect.h) | What differs between OpenGL and OpenGL ES, and what the driver can do |
| [state.h](state.h) | Everything a draw depends on, as one value |
| [opengl_backend.h](opengl_backend.h) | The backend: `resources.cpp`, `programs.cpp`, `executables.cpp`, `draws.cpp` |
| [program_info.h](program_info.h) | A program, its constants, and what the context links for it |
| [program_cache.h](program_cache.h) | Built programs kept in files between runs |
| [gpu_timer.h](gpu_timer.h) | The graphics card's time for each section of a frame |
| [drawn_before.h](drawn_before.h) | How programs were drawn, kept in a file; `rehearsal.cpp` draws each way once while a level loads |

## Rules

- Ask `Dialect` for what a driver can do. Do not ask which OpenGL runs.
- A draw sets only the state that changed since the last one.
- Passes run in the order they are recorded, on the window's thread
  (`Limits::ordered_passes`, `Limits::any_thread`).
- Shaders are the same files Vulkan uses. `stage_text()` fits them to OpenGL ES.

## Tests

`opengl_backend` and `opengl_backend_es` draw with it on the system's driver.
`OPENRAC_GL_API=es` runs a whole game with OpenGL ES on a desktop.
