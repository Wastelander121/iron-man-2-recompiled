# Graphics

The player-facing options are described in the [README](../README.md#graphics). This page holds the technical details.

## Renderer

Direct3D 12 on Windows and Vulkan on Linux. There is no renderer choice. The 0.13.1 Windows module list includes the Vulkan plugin (patch `0203` applies to it), but the Windows host always uses Direct3D 12.

## Resolutions

- **Render resolution** sets the size the game draws at, from 1x to 4x of 1280×720. The window size is separate, and the 16:9 aspect ratio and Presentation are preserved.

FXAA is a pass of the GPU plugin on the game's output, at the render resolution. The presenter's `effects:` log line lists only the scaling to the window, so it never names FXAA.

The presenter scales the picture to the window with bilinear filtering. While the picture is more than twice the output size in either dimension, it is first halved in separate bilinear passes (patch `0208`), because a single pass would skip pixels. A reduction of exactly 2x or 4x per dimension averages every rendered pixel; 3x is not an exact 3×3 average. Reductions of 2x or less, equal sizes and upscaling use one pass.

The startup log records, once, the renderer, the guest and render resolutions, the render target path, MSAA, anti-aliasing and texture filtering. Bug reports carry the same data.

The game draws fire, explosions, shots, thrusters, smoke and other particles into 4x MSAA surfaces that share memory with the full-size scene. Above 1x those draws shade every sample (patches `0223` to `0226`, Direct3D 12 and Vulkan), so the effects reach the render resolution instead of repeating one value over each 1280×720 pixel. This costs pixel shader work only in those draws.

The game's two screen swizzle pixel shaders reorder each group of four pixels to match how the console stores those samples. The port keeps a pixel's samples together, so the shaders receive the position of the group's first pixel and the reorder does nothing, at every render resolution (patch `0223`, replacing `0216`). Without it, the effects were scrambled at 1x and read across the groups above 1x, which drew vertical stripes in fire and other screen effects.

The heat haze of thrusters and exhausts shifts the finished picture by whole pixels of the original 1280×720. Above 1x it shifts by whole rendered pixels instead (patch `0230`), so what is behind the haze, including the armor in flight, keeps the render resolution. It also blends the dithered glass and hair behind it like the rest of the picture (patch `0234`).

The game draws glass, hair and fades by leaving out pixels in a pattern that repeats every two pixels, and jitters its shadows with the same pattern. Above 1x the pattern follows the rendered pixels instead of the original ones (patch `0231`), so it is as fine as the render resolution allows. The transparency itself is still a pattern, as on the console.

`--gpu.xenos.gpu_pass_timing=true` logs, on Direct3D 12, how long the GPU spent in each kind of pass and in the slowest shaders of one frame in 120 (patch `0233`).

The game resets the stencil before every light through a 4x view of the depth buffer. On Direct3D 12 this is drawn without copying the scene to 4x and back (patch `0235`); `--gpu.d3d12.msaa_fill_at_1x=false` restores the copies for a comparison.

The depth of vertices is calculated with extra precision on Direct3D 12 (patch `0238`). The game rounds it in steps that its depth range magnifies with distance, so rubble and other surfaces that nearly touch the ground flickered at their edges while the camera moved. `--gpu.xenos.precise_vertex_depth=false` restores the original rounding for a comparison.

Above 1x, parts of textures the game draws again are updated in place on Direct3D 12 (patches `0239` and `0240`). This applies to its sheets of distant objects, scene buffers and scene copy, which were loaded as a whole every frame. `--gpu.xenos.resolve_copy_texture_regions=false` loads them again for a comparison.

The game adapts its exposure to a small copy of the scene that it reads on the CPU. On Direct3D 12 this copy is read back from the GPU (patch `0241`); without it the game saw a black scene and outdoor levels were far too bright. `--gpu.xenos.readback_resolve_unsampled=false` turns this off for a comparison.

The shadow maps of the game hold signed values, which the runtime lost when it copied them, so nothing cast a shadow. They are copied without a conversion now (patch `0243`, Direct3D 12 and Vulkan).

Shadow maps are drawn at 1024x1024 times the render resolution, then blurred over a fixed width that hides the added detail. **Shadow resolution** in the launcher (`gpu.xenos.shadow_resolution`, 1, 2 or 4) narrows the blur (patches `0244` to `0246`). The render resolution limits it: 4x at a render resolution of 3x gives 3x, and at 1x it has no effect. The number of texture reads stays the same.

Start the game with --gpu.xenos.frame_spike_log=<file> to record whether a slow frame waited for the game, the graphics card, the display or the system (patch `0248`). When the graphics card is the cause, the log of the game lists what it spent the time on (patch `0252`).

The limits of the texture cache grow with the render resolution by 96 MB for each multiple of the original picture (patch `0249`), as the images of the game itself take 838 MB at 3x.

On Direct3D 12 the textures of the game are placed in heaps of 64 MB (patch `0250`), because giving each its own memory took the driver half a millisecond and made frames uneven while the game streamed textures. `--gpu.d3d12.texture_heap_pool=false` restores that for a comparison.

On Direct3D 12 the shadow maps are copied straight into the textures that use them, without a detour through the emulated memory (patch `0251`). `--gpu.xenos.shadow_map_speedup=false` restores the detour for a comparison.

On Direct3D 12 the shaders of fire, smoke and other effects are built for the kind of their textures instead of checking it in every pixel (patch `0253`). The picture is the same. `--gpu.xenos.specialized_effect_shaders=false` restores the checks for a comparison.

The scene buffers, which the title copies in three bands, also go straight into their textures on Direct3D 12 (patch `0254`). `--gpu.xenos.resolve_copy_bands=false` restores the detour for a comparison.

The shaders of lights first check whether the light reaches a pixel, and skip the rest if it does not (Direct3D 12, patch `0255`). The picture is the same. `--gpu.xenos.leave_unlit_pixels=false` turns that off for a comparison.

If the graphics card stops responding, the log of the game tells what it was doing (patch `0258`). `--gpu.d3d12.crash_pass_names=true` adds the shaders and images of the steps it did not finish.

`--gpu.xenos.frame_capture=<path>` writes the registers and resolved images of one frame every six seconds to files, for analysis (patch `0242`, Direct3D 12).

The runtime keeps the internal render scale and spatial upscaling patches (`0178` to `0180`, `0201` to `0204`) at their defaults: the port does not set them, and saved values from earlier versions are removed from the settings file.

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

## Invalid texture fetch constants

Some draws read texture fetch slot 3 while its constant has the invalid type (type 0) and an otherwise complete
1280x720 tiled descriptor at `1D200000`; the previous type of the slot was a texture. Both renderers bind no texture
for it, as the ReXGlue SDK does upstream, and `xenos.allow_invalid_fetch_constants` stays off.

## Validation

None of the graphics options have been validated visually or measured in FPS. Runtime validation is manual.
