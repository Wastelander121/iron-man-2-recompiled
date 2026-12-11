# Graphics

The player-facing options are described in the [README](../README.md#graphics). This page holds the technical details.

## Renderer

Direct3D 12 on Windows and Vulkan on Linux. There is no renderer choice. The ReXGlue SDK 0.10.0 Windows runtime is built without Vulkan. The 0.13.1 Windows module list includes the Vulkan plugin (patch `0203` applies to it), but which renderer the Windows host uses under 0.13.1 has not been decided or validated.

## Resolutions

- **Render resolution** sets the size the game draws at, from 1x to 4x of 1280×720. The window size is separate, and the 16:9 aspect ratio and Presentation are preserved.

FXAA is a pass of the GPU plugin on the game's output, at the render resolution. The presenter's `effects:` log line lists only the scaling to the window, so it never names FXAA.

The presenter scales the picture to the window with bilinear filtering. While the picture is more than twice the output size in either dimension, it is first halved in separate bilinear passes (patch `0208`), because a single pass would skip pixels. A reduction of exactly 2x or 4x per dimension averages every rendered pixel; 3x is not an exact 3×3 average. Reductions of 2x or less, equal sizes and upscaling use one pass.

The startup log records, once, the renderer, the guest and render resolutions, the render target path, MSAA, anti-aliasing and texture filtering. Bug reports carry the same data.

The game draws fire, explosions, shots, thrusters, smoke and other particles into 4x MSAA surfaces that share memory with the full-size scene. Above 1x those draws shade every sample (patches `0223` to `0226`, Direct3D 12 and Vulkan), so the effects reach the render resolution instead of repeating one value over each 1280×720 pixel. This costs pixel shader work only in those draws.

The game's two screen swizzle pixel shaders reorder each group of four pixels to match how the console stores those samples. The port keeps a pixel's samples together, so the shaders receive the position of the group's first pixel and the reorder does nothing, at every render resolution (patch `0223`, replacing `0216`). Without it, the effects were scrambled at 1x and read across the groups above 1x, which drew vertical stripes in fire and other screen effects.

The runtime keeps the internal render scale and spatial upscaling patches (`0178` to `0180`, `0201` to `0204`) at their defaults: the port does not set them, and saved values from earlier versions are removed from the settings file.

## Ultrawide and render target diagnostics

Both options are off by default, record each distinct case only once up to a limit, and do not change rendering.

| Option | Records |
| --- | --- |
| `iron_man_2_ultrawide_diagnostics = true` | The game's back buffer, render targets, projections and 2D canvas |
| `render_target_diagnostics = true` | Host render targets, EDRAM ownership changes, the viewport and scissor of each target combination, and resolves |

## Frame profile

`gpu.xenos.frame_profile = true`, off by default, is a temporary diagnostic that writes two `Frame profile:` lines to the log about every five seconds without changing rendering. Development builds (not Release) turn it on automatically; in a Release build, add the line to `user_data/settings.toml` and remove it after measuring.

| Line | Contents (averages per frame unless noted) |
| --- | --- |
| First | FPS, average and longest frame time; GPU time of the submissions, resolves, EDRAM ownership transfers, texture loads and FXAA; command thread CPU time, time waiting for the game and for GPU fences, and the CPU time of queue submission, resolves, swap and present |
| Second | Draws, resolves and resolved megabytes, EDRAM ownership transfers and the render target updates that recorded them, texture cache hits; texture misses, texture loads with their guest megabytes and how many were scaled resolve textures, render targets created and GPU spans that found no free timestamp pair, in the whole window; host texture memory, render resolution and video memory use against its budget |

GPU times come from timestamp queries that are read after their submission completes, so nothing waits for them, and show `n/a` when none were measured. Transfer and texture load times are part of the submission time, not added to it; transfers recorded for a resolve clear are counted with the resolve.

Log 039 (RTX 4070, 2560x1440, 240 FPS, MSAA 2x, FXAA) measured 9 to 11 ms of GPU time per frame in combat, of which EDRAM ownership transfers took 2.5 to 4.3 ms (40 to 59 transfers per frame) and texture loads 1.1 to 1.35 ms, with more than 4000 draws per frame in some scenes. The same session ended in a Direct3D 12 device hang (`DEVICE_HUNG` at an indexed draw); its cause is not identified. Command thread CPU time is the frame time minus the two waits. Present is timed on the presentation path and can overlap the other times. Intermediate buffer sizes are listed by `render_target_diagnostics`.

## Frame capture

Development builds (not Release) set `gpu.xenos.frame_capture_directory` to a `<log name>_captures` folder next to the session log; it is empty, and nothing is captured, otherwise. This temporary diagnostic does not change rendering.

- Once the game has resolved at least 16 times a frame for 600 frames in a row (gameplay), one frame is captured, then at most two more, 3600 frames apart.
- `index.txt` lists, for each captured frame, every resolve with its EDRAM source (base, pitch, MSAA, format, offset and size), destination (address, format, pitch, height, offset and range), window offset, draw resolution scale, resolve path and the shaders of the draw before it.
- On Direct3D 12 the images are DDS files: each texture a draw samples that a resolve of the frame wrote, once per resolve, with its guest size, pitch, format, tiling, scaling and the shaders of the draw; the swap texture before gamma; the FXAA source; the presenter input; and the next presented back buffer.
- Copies are read back after their GPU work completes, without waiting. A frame keeps at most 64 images and 320 MB, and a session 768 MB.
- Vulkan writes the resolve list but no images yet.

## Shader storage

- The game's shader file (`.xsh`) is read only while each record has a valid size (up to 65535 words, the command packet limit) and is complete. At the first invalid or cut record the file is truncated there, and earlier records are kept.
- The pipeline file (`.xpso`) stores separately the description version, the shader translator version, the structure sizes and the graphics path. It is discarded and rebuilt, with a warning in the log, when any of them changes. The `.xsh` file does not depend on the translator and is kept.
- `.xpso` files created by earlier versions have another format and are rebuilt once on the first run after this update, which can cause stutter while the pipelines are recreated.
- The Vulkan driver pipeline cache (`.vkpc`) did not change.

## Invalid texture fetch constants

Some draws read texture fetch slot 3 while its constant has the invalid type (type 0) and an otherwise complete
1280x720 tiled descriptor at `1D200000`; the previous type of the slot was a texture. Both renderers bind no texture
for it, as the ReXGlue SDK does upstream, and `xenos.allow_invalid_fetch_constants` stays off.

The pixel shader that reads it (`A8F8C38DD5FFC96E`) fetches slot 3 only behind a predicated jump and a predicated exec
whose predicates come from `setp_gt` on its float constants `c76` and `c77`, so whether the draw samples the slot
depends on values the game sets for each draw. Development builds log, at the first draw that reads each such
constant, the slot, the shaders, the decoded descriptor and the values of the pixel shader's float constants, and the
count of draws per constant when the renderer stops (`[DEBUG_SAULO][TextureFetch]`, patches 0230 and 0231). Until a
log shows those values, whether the game skips the fetch or samples an unbound slot is not proven, and the warning is
kept.

## Validation

None of the graphics options have been validated visually or measured in FPS. Runtime validation is manual.
