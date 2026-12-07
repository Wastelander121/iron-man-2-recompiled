# Graphics

The player-facing options are described in the [README](../README.md#graphics). This page holds the technical details.

## Renderer

Direct3D 12 on Windows and Vulkan on Linux. There is no renderer choice. The ReXGlue SDK 0.10.0 Windows runtime is built without Vulkan. The 0.13.1 Windows module list includes the Vulkan plugin (patch `0203` applies to it), but which renderer the Windows host uses under 0.13.1 has not been decided or validated.

## Resolutions and upscaling

- **Render resolution** sets the size the game draws at.
- **Internal render resolution** sets a smaller size inside it. On Direct3D 12 the reduced modes use host render targets (RTV), unless another path has been configured.
- **Upscaling** works from the render resolution to the window. With an upscaler on, Internal render resolution is not used, so the picture is never scaled twice. The 16:9 aspect ratio and Presentation are preserved.

The startup log records, once, the renderer, the guest, render, internal and output resolutions, the requested and effective upscaling method, the sharpness, the render target path, MSAA and HDR. Bug reports carry the same data.

## Ultrawide and render target diagnostics

Both options are off by default, record each distinct case only once up to a limit, and do not change rendering.

| Option | Records |
| --- | --- |
| `iron_man_2_ultrawide_diagnostics = true` | The game's back buffer, render targets, projections and 2D canvas |
| `render_target_diagnostics = true` | Host render targets, EDRAM ownership changes, the viewport and scissor of each target combination, and resolves |

## Shader storage

- The game's shader file (`.xsh`) is read only while each record has a valid size (up to 65535 words, the command packet limit) and is complete. At the first invalid or cut record the file is truncated there, and earlier records are kept.
- The pipeline file (`.xpso`) stores separately the description version, the shader translator version, the structure sizes and the graphics path. It is discarded and rebuilt, with a warning in the log, when any of them changes. The `.xsh` file does not depend on the translator and is kept.
- `.xpso` files created by earlier versions have another format and are rebuilt once on the first run after this update, which can cause stutter while the pipelines are recreated.
- The Vulkan driver pipeline cache (`.vkpc`) did not change.

## Validation

None of the graphics options have been validated visually or measured in FPS. Runtime validation is manual.
