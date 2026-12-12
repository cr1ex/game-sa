# game-sa modern pilot

This is the first standalone target for the [graphics overhaul](../docs/overhaul/README.md). It uses a 60 Hz simulation
clock and loads either an original standalone scene pack or generated material calibration swatches. The optional
Vulkan 1.3 backend renders into an RGBA16F target with reversed-Z depth, then writes a tone-mapped sRGB preview.
Its HLSL shaders compile to SPIR-V at build time. The spherical clear-air model shares transmittance, single
and multiple scattering between the HDR sky and the camera-to-surface path. A nine-coefficient sky projection
lights the diffuse part of the GGX materials. The sun disc is drawn analytically at its physical angular size.

## Build and run

The headless target needs CMake 3.24 or newer and a 64-bit C++20 toolchain. Configure from the repository root:

```sh
cmake -S modern -B build/modern-headless -DCMAKE_BUILD_TYPE=Release
cmake --build build/modern-headless
ctest --test-dir build/modern-headless --output-on-failure
build/modern-headless/world_pilot --fps 30
```

For the frame preview, install a Vulkan 1.3 loader and driver, Vulkan development headers and a DXC build with SPIR-V
support. A Vulkan SDK can supply the headers and loader. Put DXC on `PATH` or configure with
`-DGAME_SA_DXC=/path/to/dxc`.

```sh
cmake -S modern -B build/modern-vulkan -DCMAKE_BUILD_TYPE=Release -DGAME_SA_WITH_VULKAN=ON
cmake --build build/modern-vulkan
ctest --test-dir build/modern-vulkan --output-on-failure
build/modern-vulkan/world_pilot --hour 12 --time-scale 0 --output noon.ppm
build/modern-vulkan/world_pilot --hour 16.65 --time-scale 0 --output twilight.ppm
build/modern-vulkan/world_pilot --hour 0 --time-scale 0 --output night.ppm
```

For a multi-configuration generator, select `--config Release` when building and `-C Release` with CTest. Its
executable is normally under `Release/`. The sample renders a single offscreen frame, with `--fps` controlling the
simulated frame schedule for the fixed timestep check.

### Fixed-exposure reference

The pilot uses 127,500 lx of direct normal illuminance above the atmosphere. The clear-air model attenuates
the three linear sRGB channels. The headless and offscreen commands report the photopic sum in lux at
camera height, first normal to the light and then projected onto a horizontal surface.

The reference exposure is EV100 15, equivalent to ISO 100, f/16 and 1/128 s. The frame multiplies
sunlight and sky illumination by `1 / (1.2 × 2^15)` before storing HDR color. Scene pack version 1
emissive factors stay in the pilot's pre-exposed linear RGB scale.

The calibration scene's first sphere has 18% reflectance. Run the Vulkan atmosphere test to render
a flat neutral 18% card at noon, low sun and midnight and print the measured pixels and illuminance.

```sh
ctest --test-dir build/modern-vulkan -R modern_vulkan_atmosphere -V
```

### Bake the GGX BRDF table

```sh
cmake --build build/modern-headless --target bake_ggx_brdf
build/modern-headless/bake_ggx_brdf build/ggx-brdf.rg16f
ctest --test-dir build/modern-headless -R modern_ggx_brdf_lut -V
```

The baker writes a headerless 64 KiB texture in row-major order. Each of its 128 × 128 texels
contains two little-endian binary16 channels, ready for `VK_FORMAT_R16G16_SFLOAT`.
Columns increase with `N·V` and rows increase with perceptual roughness. Texel `(x, y)`
evaluates the BRDF at `((x + 0.5) / 128, (y + 0.5) / 128)`.
In split-sum IBL, multiply prefiltered radiance by `F0 × R + G`.

The two channels integrate the Schlick Fresnel basis with height-correlated Smith visibility and the
same GGX roughness floor as the direct shader. The baker samples 2048 GGX visible normals per texel.
CTest checks byte reproducibility, energy bounds, the mirror limit and eight texels against direct
hemisphere quadrature. [Sampling the GGX Distribution of Visible Normals](https://jcgt.org/published/0007/04/01/)

### Capture uniform HDR reflections

```sh
build/modern-vulkan/bake_ggx_brdf build/ggx-brdf.rg16f
build/modern-vulkan/world_pilot --hour 0 --time-scale 0 --ibl-reference build/ggx-brdf.rg16f 24000 \
  --output reference-ibl.ppm
ctest --test-dir build/modern-vulkan -R modern_vulkan_reference_ibl -V
```

`--ibl-reference PATH LUMINANCE_CD_M2` adds an isotropic specular environment to an offscreen capture.
Vulkan uploads the validated 64 KiB table to `VK_FORMAT_R16G16_SFLOAT` and samples it linearly at
`(N·V, roughness)`. The material adds `L × (F0 × R + G)` in pre-exposed HDR before applying view
transmittance. Zero luminance contributes zero reflected radiance. The test checks four combinations
of metal roughness and view angle at EV100 15 against CPU interpolation of the same table.

### Bake the HDR sky cubemap

```sh
build/modern-vulkan/world_pilot --hour 12 --time-scale 0 --sky-cubemap build/noon-sky.rgba16f
ctest --test-dir build/modern-vulkan -R modern_vulkan_sky_cube -V
```

The offscreen bake reprojects the atmospheric Sky View LUT into six 90° faces of one cube-compatible
`VK_FORMAT_R16G16B16A16_SFLOAT` image. The solar hour and camera altitude come from the same frame
parameters as the background render. A scene pack can supply the observer altitude. The cube contains
scattered sky radiance and the atmospheric model's ground contribution. The background pass draws
the solar disc separately.

The file is headerless and contains 202 800 bytes. Each face is 65 × 65 with its axis at the center
texel. Faces follow Vulkan's `+X, -X, +Y, -Y, +Z, -Z` order in row-major order, with rows increasing
downward and four little-endian binary16 channels per texel. RGB is linear HDR in the pilot's EV100 15
pre-exposure scale and alpha is one. The six faces form the base level for GGX prefiltering.

### Prefilter the sky cubemap for GGX

```sh
build/modern-vulkan/world_pilot --prefilter-sky build/noon-sky.rgba16f build/noon-sky-ggx.rgba16f
ctest --test-dir build/modern-vulkan -R modern_vulkan_sky_prefilter -V
```

The Vulkan bake takes a base cubemap in the format above. It writes a 268 320-byte file with seven
levels in order of increasing perceptual roughness. The face dimensions are 65, 32, 16, 8, 4, 2 and
1. Each level contains all six faces in the base order and encoding. Level zero copies the mirror
radiance byte for byte. For the other levels, perceptual roughness equals the level index divided
by six. Each texel integrates 1024 GGX importance samples from the original cube with the view and
normal aligned to the reflection direction. Normalizing the cosine weights preserves uniform
radiance. The test checks all seven levels in HDR, the spread of a directional highlight across a
cube edge, and the reduction in peak radiance in the procedural noon sky.

### Calibrate a point light

```sh
build/modern-vulkan/world_pilot --hour 0 --time-scale 0 --point-light 0 3 0 120000 --output point-light.ppm
build/modern-window/world_pilot --window --hour 0 --time-scale 0 \
  --point-light 0 3 0 120000 --point-light-kelvin 2856
```

`--point-light X Y Z CANDELA` enables one local light in either Vulkan mode with isotropic emission by default.
The position is in world meters and the intensity is in candela. The same GGX and diffuse response used for the sun takes
the point light's normal illuminance, `I / r²`, and the surface incidence cosine. The denominator uses a
minimum distance of 0.1 m to bound the near-field illuminance. The calibration light contributes unshadowed
direct lighting and shares the scene's HDR exposure. The photometry test checks an 18%
gray card at 1 m and 2 m, and the X11 suite compares the lit card with the offscreen capture at EV100 15.

The light defaults to sRGB white. Add `--point-light-kelvin K` with an integer from 1667 through
25000 to use the Planckian color at that temperature. The CPU approximates CIE xy with the Kang
et al. fit, converts to linear sRGB and clips negative channels at the gamut boundary. It divides
the RGB channels by photopic luminance so the chosen color retains the intensity in candela.
The gray-card test checks chromaticity and luminance at 2856 K and 6500 K alongside the neutral reference.

### Calibrate a spotlight

```sh
build/modern-vulkan/world_pilot --hour 0 --time-scale 0 --point-light 0 3 0 120000 \
  --point-light-kelvin 2856 --spot-cone 0 -1 0 15 40 --output spotlight.ppm
```

`--spot-cone DX DY DZ INNER_DEG OUTER_DEG` aims the existing local light in either Vulkan mode.
The direction points from the emitter along the beam. Both angles are half-angles measured from the beam axis,
with `0 <= INNER_DEG < OUTER_DEG <= 90`. The light keeps its candela value inside the inner cone, fades
with a cubic smoothstep of the angle cosine between the cones and reaches zero at the outer cone.
Distance attenuation and color temperature use the same photometry as the isotropic light.
The shader reads the light record from a scene uniform buffer shared by the two Vulkan modes.

### Capture spotlight shadows

```sh
build/modern-vulkan/world_pilot --hour 0 --time-scale 0 --point-light 0 3 0 120000 \
  --point-light-kelvin 2856 --spot-cone 0 -1 0 15 40 --spot-shadows --output spotlight-shadowed.ppm
build/modern-window/world_pilot --window --hour 12 --time-scale 0 --point-light 0 3 0 120000 \
  --point-light-kelvin 2856 --spot-cone 0 -1 0 15 40 --spot-shadows --sun-shadows
```

`--spot-shadows` enables a perspective 1024 × 1024 reversed-Z D32 map for one spotlight in either Vulkan mode.
The projection uses a 2 cm near plane and covers the outer cone. It requires an outer half-angle below 90°.
The material shader applies 2 × 2 PCF to the direct spotlight contribution. Sunlight, skylight and emissive
surfaces keep their own contributions. Add `--sun-shadows` to render both types of shadow together.
The spotlight map is rendered once when the static scene is initialized and survives swapchain recreation.
At EV100 15 the offscreen test checks the two shadows and an open part of a gray card. The X11 test compares
those pixels with the offscreen capture before and after resizing, hiding and restoring the window.

### Capture solar shadows

```sh
build/modern-vulkan/world_pilot --hour 12 --time-scale 0 --sun-shadows --output noon-shadowed.ppm
build/modern-window/world_pilot --window --hour 12 --time-scale 600 --sun-shadows
```

Both modes fit two orthographic cascades to camera ranges of approximately 0.1–17.23 m and
15.52–100 m. Each camera slice fits inside a sphere whose projected center is snapped to the texel
grid. The depth range includes scene casters outside the camera view. A depth-only pass writes two
1024 × 1024 tiles in a reversed-Z D32 atlas.

The material shader applies a 2 × 2 percentage-closer filter to the direct solar term. It blends the
cascades across their overlap and fades shadowing at the far end of the range. Both modes default to EV100 15. Diffuse sky
illumination and emissive materials keep their own contributions. The window retains the atlas across
swapchain recreation, redraws it when the fitted projections change and skips caster draws after sunset.

### Meter an HDR capture

```sh
build/modern-vulkan/world_pilot --hour 12 --time-scale 0 --output noon.ppm --measure-exposure
```

The offscreen meter reads the existing RGBA16F capture on the CPU before tone mapping and divides out
the fixed pre-exposure. It samples the central half of each image dimension. The 64 histogram counts
cover log₂ luminance in cd/m² from −12 to 20 in half-stop bins, with darker and brighter samples
included in the end bins. The meter drops the lowest and highest 10% of samples and uses the
remaining bin centers to estimate geometric mean luminance. It reports a target
`EV100 = log2(luminance × 100 / 12.5)` limited to −8 through 20. The PPM uses the fixed EV100 15.

Use `--measure-exposure` with `--window` to run the equivalent histogram and reduction as compute passes
on the window's HDR image before tone mapping. The diagnostic records the first frame of each swapchain
generation and reads back the 268-byte result after the existing frame fence. For a frozen comparison
with an offscreen capture, use the same dimensions, scene and hour with `--time-scale 0`.
Meter-only presentation uses the reference EV100 15.

### Adapt exposure in the window

```sh
build/modern-window/world_pilot --window --auto-exposure --hour 15 --time-scale 3600
```

Auto exposure starts at EV100 15 and smooths the GPU meter's target in EV units. The time constant
is 0.6 s when the scene brightens and 2.0 s when it darkens. The step uses elapsed visible time in
seconds, independent of the solar time scale. The GPU retains the applied EV across swapchain
recreation. Tone mapping scales the pre-exposed HDR image by `2^(15 - applied EV100)`.
Add `--measure-exposure` to report the target and applied EV on the first completed frame of
each swapchain generation.

## Present in a desktop window

Install an SDL 3.2 development package and configure an optional window build. The window uses the same scene and
lighting pass as the capture, then tone maps the linear HDR frame on the GPU and presents in SDR sRGB. The window
uses the real elapsed time for the 60 Hz simulation. Close it with Escape or the window manager.

```sh
cmake -S modern -B build/modern-window -DCMAKE_BUILD_TYPE=Release \
  -DGAME_SA_WITH_VULKAN=ON -DGAME_SA_WITH_VULKAN_WINDOW=ON
cmake --build build/modern-window
build/modern-window/world_pilot --window --scene-pack build/tide-gauge.gsa
build/modern-window/world_pilot --window --scene-pack build/tide-gauge.gsa --hour 16 --time-scale 600
```

`--hour` takes decimal local solar time. `--time-scale` sets solar seconds per simulation second. The default is
one, zero freezes the sun, and 600 advances ten solar minutes per simulation second.

On Linux with SDL built for X11, Xvfb and Python 3.8+, reconfigure with `-DGAME_SA_TEST_VULKAN_X11=ON`.
`ctest --test-dir build/modern-window --output-on-failure` compares presented pixels to day, twilight and night
captures and exercises 100 resizes, hiding, restoring, closing and lookup updates during accelerated sunset.
With `--sun-shadows` it also checks agreement at EV100 15 after resizing and follows a shadow across two receivers
as the sun moves.
The offscreen atmosphere test checks the solar disc, diffuse twilight and haze over distance. Run with the Vulkan
validation layer and synchronization validation enabled for GPU synchronization checks.

The [pilot workflow](../.github/workflows/modern-pilot.yml) runs a separate headless build and the Linux Vulkan/X11
regression suite. It uses a pinned Debian image and a checksum-verified DXC release for the Vulkan job.

## Pack and run the original scene

Python 3.8 or newer is required for the cooker and its CTest integration. From the repository root, build a scene pack
from the original [tide gauge model](../docs/overhaul/asset-pilot/tide-gauge/tide_gauge_lod0.glb).

```sh
python3 modern/tools/cook_scene.py \
  docs/overhaul/asset-pilot/tide-gauge/tide_gauge_lod0.glb build/tide-gauge.gsa
build/modern-headless/world_pilot --scene-pack build/tide-gauge.gsa
build/modern-vulkan/world_pilot --scene-pack build/tide-gauge.gsa --hour 12 --output tide-gauge.ppm
```

Version 1 accepts embedded, static GLB triangle meshes with opaque untextured metallic/roughness materials and
emissive factors. The cooker applies node transforms and generates a camera from the scene bounds. The runtime
reads a 40-byte little-endian header with a version, counts, payload size and CRC32. The payload contains the camera,
56-byte vertices and 32-bit triangle indices. Textures, collision and streaming are later steps. See the [milestone
status](../docs/overhaul/PROGRESS.md) for verified features and device support.

## Local reference copy

The original PC game directory is useful for comparisons with the legacy renderer once it is available. Keep it
outside the tracked tree or in the ignored `deps/game/` folder. The Linux legacy executable takes it with
`build/linux/gta_sa --data /path/to/your/install`. Confirm the game version and data layout before comparing
legacy frames. The modern target builds and runs independently of the game directory and the legacy SDKs.
See [the legacy port's data folder instructions](../README.md#linux-port).
