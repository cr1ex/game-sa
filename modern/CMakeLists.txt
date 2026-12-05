cmake_minimum_required(VERSION 3.24)
project(game_sa_modern LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The modern game-sa runtime requires a 64-bit target.")
endif()

option(GAME_SA_WITH_VULKAN "Build the offscreen Vulkan rendering pilot" OFF)

include(CTest)

add_library(world_pilot_scene STATIC assets/scene_pack.cpp render/scene.cpp)
target_include_directories(world_pilot_scene PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(world_pilot_scene PUBLIC cxx_std_20)

add_executable(world_pilot app/main.cpp)
target_link_libraries(world_pilot PRIVATE world_pilot_scene)
set_target_properties(world_pilot_scene world_pilot PROPERTIES CXX_EXTENSIONS OFF)

if(GAME_SA_WITH_VULKAN)
    find_package(Vulkan 1.3 REQUIRED)
    find_program(GAME_SA_DXC NAMES dxc HINTS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin" REQUIRED)

    set(shader_source "${CMAKE_CURRENT_SOURCE_DIR}/shaders/pilot.hlsl")
    set(shader_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders")
    function(compile_pilot_shader output profile entry)
        add_custom_command(
            OUTPUT "${shader_directory}/${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_directory}"
            COMMAND "${GAME_SA_DXC}" -spirv -fspv-target-env=vulkan1.3 -T "${profile}" -E "${entry}"
                    -Fo "${shader_directory}/${output}" "${shader_source}"
            DEPENDS "${shader_source}"
            VERBATIM)
    endfunction()
    compile_pilot_shader(pilot.vert.spv vs_6_0 VSMain)
    compile_pilot_shader(pilot.frag.spv ps_6_0 PSMain)
    add_custom_target(world_pilot_shaders
        DEPENDS "${shader_directory}/pilot.vert.spv" "${shader_directory}/pilot.frag.spv")

    add_dependencies(world_pilot world_pilot_shaders)
    target_sources(world_pilot PRIVATE rhi/vulkan/pilot_renderer.cpp)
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
    add_test(NAME modern_headless_boot COMMAND world_pilot --fps 30)
    find_package(Python3 QUIET COMPONENTS Interpreter)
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
    endif()
endif()
