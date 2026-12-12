cmake_minimum_required(VERSION 3.24)
project(game_sa_modern LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The modern game-sa runtime requires a 64-bit target.")
endif()

option(GAME_SA_WITH_VULKAN "Build the offscreen Vulkan rendering pilot" OFF)
option(GAME_SA_WITH_VULKAN_WINDOW "Add SDL3 window presentation to the Vulkan pilot" OFF)
option(GAME_SA_TEST_VULKAN_X11 "Test Vulkan presentation on an isolated Linux X11 server" OFF)
if(GAME_SA_WITH_VULKAN_WINDOW AND NOT GAME_SA_WITH_VULKAN)
    message(FATAL_ERROR "GAME_SA_WITH_VULKAN_WINDOW requires GAME_SA_WITH_VULKAN=ON.")
endif()

include(CTest)

add_library(world_pilot_scene STATIC assets/scene_pack.cpp environment/atmosphere.cpp render/scene.cpp)
target_include_directories(world_pilot_scene PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(world_pilot_scene PUBLIC cxx_std_20)

add_executable(world_pilot app/main.cpp)
target_link_libraries(world_pilot PRIVATE world_pilot_scene)
set_target_properties(world_pilot_scene world_pilot PROPERTIES CXX_EXTENSIONS OFF)

add_executable(bake_ggx_brdf tools/bake_ggx_brdf.cpp)
target_include_directories(bake_ggx_brdf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(bake_ggx_brdf PRIVATE cxx_std_20)
set_target_properties(bake_ggx_brdf PROPERTIES CXX_EXTENSIONS OFF)

if(GAME_SA_WITH_VULKAN)
    find_package(Vulkan 1.3 REQUIRED)
    find_program(GAME_SA_DXC NAMES dxc HINTS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin" REQUIRED)

    set(shader_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders")
    function(compile_pilot_shader source output profile entry)
        set(shader_source "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}")
        add_custom_command(
            OUTPUT "${shader_directory}/${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_directory}"
            COMMAND "${GAME_SA_DXC}" -spirv -fspv-target-env=vulkan1.3 -T "${profile}" -E "${entry}"
                    -Fo "${shader_directory}/${output}" "${shader_source}"
            DEPENDS "${shader_source}" ${ARGN}
            VERBATIM)
    endfunction()
    set(atmosphere_includes "${CMAKE_CURRENT_SOURCE_DIR}/shaders/frame.hlsli"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/atmosphere.hlsli"
        "${CMAKE_CURRENT_SOURCE_DIR}/environment/atmosphere_constants.h")
    set(shadow_includes "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sun_shadow.hlsli"
        "${CMAKE_CURRENT_SOURCE_DIR}/render/sun_shadow_constants.h")
    set(spot_shadow_include "${CMAKE_CURRENT_SOURCE_DIR}/shaders/spot_shadow.hlsli")
    set(pilot_includes ${atmosphere_includes} ${shadow_includes} ${spot_shadow_include}
        "${CMAKE_CURRENT_SOURCE_DIR}/render/ggx_constants.h")
    compile_pilot_shader(pilot.hlsl pilot.vert.spv vs_6_0 VSMain ${pilot_includes})
    compile_pilot_shader(pilot.hlsl pilot.frag.spv ps_6_0 PSMain ${pilot_includes})
    compile_pilot_shader(pilot.hlsl pilot-shadowed.frag.spv ps_6_0 PSShadowed ${pilot_includes})
    compile_pilot_shader(pilot.hlsl pilot-spot-shadowed.frag.spv ps_6_0 PSSpotShadowed ${pilot_includes})
    compile_pilot_shader(pilot.hlsl pilot-all-shadowed.frag.spv ps_6_0 PSSunAndSpotShadowed ${pilot_includes})
    compile_pilot_shader(sun_shadow.hlsl sun-shadow.vert.spv vs_6_0 VSMain ${shadow_includes})
    compile_pilot_shader(spot_shadow.hlsl spot-shadow.vert.spv vs_6_0 VSMain "${spot_shadow_include}")
    compile_pilot_shader(sky.hlsl sky.vert.spv vs_6_0 VSMain ${atmosphere_includes})
    compile_pilot_shader(sky.hlsl sky-view.frag.spv ps_6_0 PSSkyView ${atmosphere_includes})
    compile_pilot_shader(sky.hlsl sky-irradiance.frag.spv ps_6_0 PSIrradiance ${atmosphere_includes})
    compile_pilot_shader(sky.hlsl sky-background.frag.spv ps_6_0 PSBackground ${atmosphere_includes})
    compile_pilot_shader(sky.hlsl sky-cube.frag.spv ps_6_0 PSCube ${atmosphere_includes})
    compile_pilot_shader(sky_prefilter.hlsl sky-prefilter.frag.spv ps_6_0 PSPrefilter
        "${CMAKE_CURRENT_SOURCE_DIR}/render/ggx_constants.h")
    compile_pilot_shader(sky.hlsl sky-multiple.frag.spv ps_6_0 PSMultipleScatter ${atmosphere_includes})
    set(pilot_shaders "${shader_directory}/pilot.vert.spv" "${shader_directory}/pilot.frag.spv"
        "${shader_directory}/pilot-shadowed.frag.spv" "${shader_directory}/sun-shadow.vert.spv"
        "${shader_directory}/pilot-spot-shadowed.frag.spv" "${shader_directory}/pilot-all-shadowed.frag.spv"
        "${shader_directory}/spot-shadow.vert.spv"
        "${shader_directory}/sky.vert.spv" "${shader_directory}/sky-view.frag.spv"
        "${shader_directory}/sky-irradiance.frag.spv" "${shader_directory}/sky-background.frag.spv"
        "${shader_directory}/sky-multiple.frag.spv" "${shader_directory}/sky-cube.frag.spv"
        "${shader_directory}/sky-prefilter.frag.spv")
    if(GAME_SA_WITH_VULKAN_WINDOW)
        find_package(SDL3 3.2 CONFIG REQUIRED)
        set(exposure_includes "${CMAKE_CURRENT_SOURCE_DIR}/render/exposure_constants.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/exposure_result.hlsli")
        set(adaptation_header "${CMAKE_CURRENT_SOURCE_DIR}/render/exposure_adaptation.h")
        compile_pilot_shader(tonemap.hlsl tonemap.vert.spv vs_6_0 VSMain ${exposure_includes})
        compile_pilot_shader(tonemap.hlsl tonemap.frag.spv ps_6_0 PSMain ${exposure_includes})
        compile_pilot_shader(tonemap.hlsl tonemap-auto.frag.spv ps_6_0 PSAuto ${exposure_includes})
        compile_pilot_shader(exposure.hlsl exposure-histogram.comp.spv cs_6_0 CSHistogram
            ${exposure_includes} "${adaptation_header}")
        compile_pilot_shader(exposure.hlsl exposure-reduce.comp.spv cs_6_0 CSReduce
            ${exposure_includes} "${adaptation_header}")
        list(APPEND pilot_shaders "${shader_directory}/tonemap.vert.spv" "${shader_directory}/tonemap.frag.spv"
            "${shader_directory}/tonemap-auto.frag.spv"
            "${shader_directory}/exposure-histogram.comp.spv" "${shader_directory}/exposure-reduce.comp.spv")
        target_sources(world_pilot PRIVATE platform/sdl/pilot_window.cpp rhi/vulkan/exposure_pass.cpp rhi/vulkan/swapchain.cpp)
        target_link_libraries(world_pilot PRIVATE SDL3::SDL3)
        target_compile_definitions(world_pilot PRIVATE GAME_SA_WITH_VULKAN_WINDOW=1)
    endif()
    add_custom_target(world_pilot_shaders DEPENDS ${pilot_shaders})

    add_dependencies(world_pilot world_pilot_shaders)
    target_sources(world_pilot PRIVATE rhi/vulkan/atmosphere_pass.cpp
        rhi/vulkan/pilot_renderer.cpp rhi/vulkan/resources.cpp rhi/vulkan/sky_prefilter.cpp rhi/vulkan/spot_shadow_pass.cpp
        rhi/vulkan/sun_shadow_pass.cpp)
    target_link_libraries(world_pilot PRIVATE Vulkan::Vulkan)
    target_compile_definitions(world_pilot PRIVATE
        GAME_SA_WITH_VULKAN=1 GAME_SA_SHADER_DIRECTORY="${shader_directory}")
endif()

if(BUILD_TESTING)
    add_executable(fixed_step_check tests/fixed_step.cpp)
    target_include_directories(fixed_step_check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_features(fixed_step_check PRIVATE cxx_std_20)
    set_target_properties(fixed_step_check PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME modern_fixed_step COMMAND fixed_step_check)
    add_executable(exposure_adaptation_check tests/exposure_adaptation.cpp)
    target_link_libraries(exposure_adaptation_check PRIVATE world_pilot_scene)
    set_target_properties(exposure_adaptation_check PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME modern_exposure_adaptation COMMAND exposure_adaptation_check)
    add_executable(sun_shadow_cascades_check tests/sun_shadow_cascades.cpp)
    target_link_libraries(sun_shadow_cascades_check PRIVATE world_pilot_scene)
    set_target_properties(sun_shadow_cascades_check PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME modern_sun_shadow_cascades COMMAND sun_shadow_cascades_check)
    add_executable(transmittance_check tests/transmittance.cpp)
    target_link_libraries(transmittance_check PRIVATE world_pilot_scene)
    set_target_properties(transmittance_check PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME modern_atmospheric_transmittance COMMAND transmittance_check)
    add_test(NAME modern_headless_boot COMMAND world_pilot --fps 30)
    if(GAME_SA_TEST_VULKAN_X11)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    else()
        find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
    endif()
    if(Python3_Interpreter_FOUND)
        add_test(NAME modern_ggx_brdf_lut COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/ggx_brdf_lut.py" --baker $<TARGET_FILE:bake_ggx_brdf>)
        set_tests_properties(modern_ggx_brdf_lut PROPERTIES TIMEOUT 45)
    endif()
    set(pilot_model "${CMAKE_CURRENT_SOURCE_DIR}/../docs/overhaul/asset-pilot/tide-gauge/tide_gauge_lod0.glb")
    if(Python3_Interpreter_FOUND AND EXISTS "${pilot_model}")
        set(pack_test_args)
        if(GAME_SA_WITH_VULKAN)
            list(APPEND pack_test_args --vulkan)
        endif()
        add_test(NAME modern_scene_pack COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/scene_pack.py" --pilot $<TARGET_FILE:world_pilot>
            --cooker "${CMAKE_CURRENT_SOURCE_DIR}/tools/cook_scene.py" --model "${pilot_model}" ${pack_test_args})
        set_tests_properties(modern_scene_pack PROPERTIES TIMEOUT 45)
    endif()
    if(GAME_SA_WITH_VULKAN)
        add_test(NAME modern_vulkan_frame COMMAND world_pilot --width 256 --height 144
            --output "${CMAKE_CURRENT_BINARY_DIR}/pilot-smoke.ppm")
        set_tests_properties(modern_vulkan_frame PROPERTIES TIMEOUT 45)
        if(Python3_Interpreter_FOUND)
            add_test(NAME modern_vulkan_atmosphere COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_atmosphere.py" --pilot $<TARGET_FILE:world_pilot>)
            set_tests_properties(modern_vulkan_atmosphere PROPERTIES TIMEOUT 60)
            add_test(NAME modern_vulkan_sun_shadows COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_sun_shadows.py" --pilot $<TARGET_FILE:world_pilot>)
            set_tests_properties(modern_vulkan_sun_shadows PROPERTIES TIMEOUT 45)
            add_test(NAME modern_vulkan_spot_shadows COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_spot_shadows.py" --pilot $<TARGET_FILE:world_pilot>)
            set_tests_properties(modern_vulkan_spot_shadows PROPERTIES TIMEOUT 45)
            add_test(NAME modern_vulkan_reference_ibl COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_reference_ibl.py" --pilot $<TARGET_FILE:world_pilot>
                --baker $<TARGET_FILE:bake_ggx_brdf>)
            set_tests_properties(modern_vulkan_reference_ibl PROPERTIES TIMEOUT 45)
            add_test(NAME modern_vulkan_sky_cube COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_sky_cube.py" --pilot $<TARGET_FILE:world_pilot>)
            set_tests_properties(modern_vulkan_sky_cube PROPERTIES TIMEOUT 45)
            add_test(NAME modern_vulkan_sky_prefilter COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_sky_prefilter.py" --pilot $<TARGET_FILE:world_pilot>)
            set_tests_properties(modern_vulkan_sky_prefilter PROPERTIES TIMEOUT 60)
        endif()
    endif()
    if(GAME_SA_TEST_VULKAN_X11)
        if(NOT GAME_SA_WITH_VULKAN_WINDOW OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_CROSSCOMPILING)
            message(FATAL_ERROR "GAME_SA_TEST_VULKAN_X11 requires a native Linux window build.")
        endif()
        find_program(GAME_SA_XVFB NAMES Xvfb REQUIRED)
        add_test(NAME modern_vulkan_window COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan_window.py" --xvfb "${GAME_SA_XVFB}"
            --pilot $<TARGET_FILE:world_pilot> --cooker "${CMAKE_CURRENT_SOURCE_DIR}/tools/cook_scene.py"
            --model "${pilot_model}")
        set_tests_properties(modern_vulkan_window PROPERTIES TIMEOUT 90)
    endif()
endif()
