# game-sa modern pilot

This is the first standalone target for the [graphics overhaul](../docs/overhaul/README.md). It starts with a generated
material calibration scene and a 60 Hz simulation clock. The optional Vulkan 1.3 backend renders four swatches into an
RGBA16F target with reversed-Z depth, then writes a tone-mapped sRGB preview. Its HLSL shaders compile to SPIR-V at build
time. The scene uses a directional sun, GGX material shading and a provisional ambient term.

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
simulated frame schedule for the fixed timestep check. The next project milestone adds the independently packaged
scene and the platform presentation path.

## Local reference copy

The original PC game directory is useful for comparisons with the legacy renderer once it is available. Keep it
outside the tracked tree or in the ignored `deps/game/` folder. The Linux legacy executable takes it with
`build/linux/gta_sa --data /path/to/your/install`. Confirm the game version and data layout before comparing
legacy frames. The modern target generates its current scene and builds independently of the game directory
and the legacy SDKs. See [the legacy port's data folder instructions](../README.md#linux-port).
