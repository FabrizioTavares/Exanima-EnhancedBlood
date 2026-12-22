# Changelog

## v0.8.0 — Advanced stain appearance

### Added

- Independent gloss and normal strength controls (0–200%, default 100%).
- Random horizontal and vertical mirroring, enabled by default.
- Independent non-uniform UV scaling (0–50%, default 10%), composable with uniform size variation.
- Alpha erosion (0–100%, default disabled).
- Optional smooth value-noise distortion and strength control, disabled by default. The same warped UV and analytical derivatives are used across packed map channels.
- Optional blending of two distinct stain patterns with randomized secondary contribution and adjustable blend amount, disabled by default.

### Performance and stability

- Precompose random rotation, mirroring and independent axis scaling when publishing changed decal records.
- Cache appearance uniforms and refresh them only when settings change.
- Keep optional noise evaluation and second texture sampling behind independent disabled-by-default controls.
- Suppress repeated GPU storage allocation attempts after failure. Retain CPU decals and retry on changes with a one-second backoff, or when expiry becomes due.
- Retain the validated, strictly bounded spatial traversal introduced in v0.7.0.

### Validation

Real OpenGL tests verified distinct output from the appearance controls, isolated and combined optional effects, restoration of the original output when disabled, independent scale and mirror selection, texture state restoration, invalid chain handling and recovery from simulated storage failure. Existing surface and decal-limit regression tests passed. The mod also initialized in Exanima with all 23 settings registered.

## v0.7.0 — Individual stain textures and shader safety

- Replaced full-atlas and low-resolution recrops with ten isolated 512 × 512 stain texture layers: seven individual blood patterns and three selected red spills.
- Decoded the original diffuse, gloss and tangent-space normal maps at their highest available mip level. Applied blood-red tint and view-dependent material detail over native lighting.
- Added random size variation (default 10%, one-sided reduction) and adjustable stain blur using hardware mipmap filtering.
- Selected each stain's layer, rotation, size and intensity at impact. Merging retains its appearance and refreshes its lifetime.
- Replaced manual shader texture interpolation with hardware-filtered texture arrays and isolated mipmaps.
- Rebuilt spatial snapshots only on changes and scheduled CPU expiry for the next stain due to expire.
- Validated GPU buffer ranges and restricted each spatial bucket to 256 recent candidates, terminating malformed or cyclic chains safely.
- Restored texture and storage bindings after the dedicated decal pass.

The v0.7.0 visual improvements were confirmed in-game. Tests retained over 5,000 decals with both limits disabled and verified moving-surface attachment, fading and OpenGL state preservation.

## v0.6.1 — Initial public release

The previous public release introduced the dedicated decal shader and addressed loading and exploration stutters.
