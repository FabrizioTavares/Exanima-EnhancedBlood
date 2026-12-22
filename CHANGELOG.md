# EnhancedBlood v0.9.1 — map decal layering

## Changes

- Compose blood after Exanima's depth-biased map material queue so native dirt and other pre-placed surface overlays can remain visible underneath blood.
- Preserve the native mesh and terrain projection shader, depth occlusion, stain appearance, particle physics, attachment, and lifetime behavior from v0.9.0.
- Reuse selected indexed geometry with its original transform and raster state. In scenes with an empty native overlay queue, render blood immediately as before.
- Scope the ordering change to two verified renderer call sites. Both native calls still run, and the native material flags, shaders, and render queue order are preserved.
- Bound the transient queue to 512 draws and client-array staging to 4 MiB per world pass. GPU-backed meshes reuse existing buffers, and any unsupported draw or exhausted staging capacity falls back to immediate composition.
- Keep the existing Surface diagnostics setting available for investigating the late pass and fallback behavior.

## Validation

- Windows x64 build completed with strict warnings-as-errors.
- An OpenGL regression reproduced the original overwrite using a depth-preserving map overlay, then confirmed that delayed composition restores the expected blood pixels.
- Tested GPU-backed geometry, client indices, fully client-backed geometry, terrain, scene invalidation, and restoration of native GL state.
- Existing CPU and GPU regressions passed for collision and receiver routing, moving attachments, terrain, material variations, lifetime/count limits, spatial caching, and bleeding.
- The player confirmed v0.9.0 in Exanima. v0.9.1 still requires in-game confirmation on actual overlapping map decals.

## Installation

Close Exanima and replace the DLL and Hearth manifest under HearthLoader/Mods. Existing settings are retained. No new setting is required. Enable Surface diagnostics if a native decal still covers blood.

For technical details, see MAP_DECAL_RENDERING.md and the existing terrain findings.
