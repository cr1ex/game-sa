# game-sa modern pilot

This is the first standalone target for the [graphics overhaul](../docs/overhaul/README.md). It uses a 60 Hz simulation
clock and loads either an original standalone scene pack or generated material calibration swatches. The optional
Vulkan 1.3 backend renders into an RGBA16F target with reversed-Z depth, then writes a tone-mapped sRGB preview.
Its HLSL shaders compile to SPIR-V at build time. A 256 × 64 CPU transmittance lookup attenuates and colors the direct
sun in the GGX material pass. The pilot generates the table once from a spherical atmosphere. The ambient term and
sky clear remain provisional.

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
build/modern-vulkan/world_pilot --hour 12 --output noon.ppm
build/modern-vulkan/world_pilot --hour 21 --output night.ppm
```

For a multi-configuration generator, select `--config Release` when building and `-C Release` with CTest. Its
executable is normally under `Release/`. The sample renders a single offscreen frame, with `--fps` controlling the
simulated frame schedule for the fixed timestep check.

## Present in a desktop window

Install an SDL 3.2 development package and configure an optional window build. The window uses the same scene and
lighting pass as the capture, then tone maps the linear HDR frame on the GPU and presents in SDR sRGB. The window
uses the real elapsed time for the 60 Hz simulation. Close it with Escape or the window manager.

```sh
cmake -S modern -B build/modern-window -DCMAKE_BUILD_TYPE=Release \
  -DGAME_SA_WITH_VULKAN=ON -DGAME_SA_WITH_VULKAN_WINDOW=ON
cmake --build build/modern-window
build/modern-window/world_pilot --window --scene-pack build/tide-gauge.gsa
```

On Linux with SDL built for X11, Xvfb and Python 3.8+, reconfigure with `-DGAME_SA_TEST_VULKAN_X11=ON`.
`ctest --test-dir build/modern-window --output-on-failure` compares presented pixels to an offscreen capture and
exercises 100 resizes, hiding, restoring and closing the window. Run with the Vulkan validation layer and
synchronization validation enabled for GPU synchronization checks.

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
