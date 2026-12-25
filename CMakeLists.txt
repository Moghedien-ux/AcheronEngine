cmake_minimum_required(VERSION 3.24)

project(AcheronEngine VERSION 10.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "Acheron Engine targets Windows with DirectX 12.")
endif()

option(ACHERON_BUILD_SAMPLES "Build the GPU-driven rendering demo" ON)
option(ACHERON_BUILD_STUDIO  "Build Acheron Studio (the editor)" ON)

# Optional D3D12 Agility SDK: extract the Microsoft.Direct3D.D3D12 NuGet package and point
# ACHERON_AGILITY_SDK_DIR at it (the folder containing build/native). Gives you the newest
# D3D12 runtime (enhanced barriers, SM 6.8, GPU upload heaps, ...) on any Windows 10/11.
set(ACHERON_AGILITY_SDK_DIR "" CACHE PATH "Extracted Microsoft.Direct3D.D3D12 NuGet package (optional)")
set(ACHERON_AGILITY_SDK_VERSION "" CACHE STRING "D3D12SDKVersion of that package, e.g. 614 for 1.614.x")

set(ACHERON_MSVC_FLAGS /W4 /permissive- /Zc:__cplusplus /utf-8 /MP /wd4324)

# -----------------------------------------------------------------------------
# AcheronFoundation — core utilities shared by every module (logger, jobs, timing)
# -----------------------------------------------------------------------------
add_library(AcheronFoundation STATIC
    Engine/Source/Core/Logger.cpp
    Engine/Source/Core/Timer.cpp
    Engine/Source/Core/JobSystem.cpp
    Engine/Source/Core/Profiler.cpp
    Engine/Source/Core/Json.cpp
    Engine/Source/Core/CrashReport.cpp
)
target_include_directories(AcheronFoundation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include")
target_compile_definitions(AcheronFoundation PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(AcheronFoundation PRIVATE ${ACHERON_MSVC_FLAGS})
endif()

# -----------------------------------------------------------------------------
# AcheronGfx — low-level DirectX 12 layer (device, memory, bindless, queues,
# uploads, pipelines, swap chain, profiler, render graph). Written from scratch.
# -----------------------------------------------------------------------------
file(GLOB ACHERON_GFX_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Gfx/*.cpp")
file(GLOB ACHERON_GFX_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Gfx/*.h")
file(GLOB ACHERON_GFX_SHADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Gfx/*.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Gfx/*.hlsli"
)
set_source_files_properties(${ACHERON_GFX_SHADERS} PROPERTIES HEADER_FILE_ONLY TRUE)

add_library(AcheronGfx STATIC ${ACHERON_GFX_SOURCES} ${ACHERON_GFX_HEADERS} ${ACHERON_GFX_SHADERS})
target_link_libraries(AcheronGfx PUBLIC AcheronFoundation d3d12 dxgi dxguid)
target_include_directories(AcheronGfx PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Shaders")
if(MSVC)
    target_compile_options(AcheronGfx PRIVATE ${ACHERON_MSVC_FLAGS})
endif()

if(ACHERON_AGILITY_SDK_DIR)
    set(_AGILITY_INC "${ACHERON_AGILITY_SDK_DIR}/build/native/include")
    if(NOT EXISTS "${_AGILITY_INC}/d3d12.h")
        message(FATAL_ERROR "ACHERON_AGILITY_SDK_DIR does not contain build/native/include/d3d12.h")
    endif()
    # BEFORE: the Agility headers must shadow the Windows SDK's d3d12.h
    target_include_directories(AcheronFoundation BEFORE PUBLIC "${_AGILITY_INC}")
    target_compile_definitions(AcheronFoundation PUBLIC ACHERON_AGILITY_HEADERS=1)
    message(STATUS "Acheron: using D3D12 Agility SDK headers from ${_AGILITY_INC}")
endif()

# Locate the Windows SDK DXC runtime (dxcompiler.dll + dxil.dll for shader signing).
find_program(DXC_EXECUTABLE NAMES dxc
    HINTS
        "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22000.0/x64"
)

# Copies shaders, DXC and (optionally) the Agility runtime next to an executable.
# All executables share one output folder, so their link steps (which run these POST_BUILD
# copies) go through a one-slot Ninja pool; parallel copy_directory calls into the same
# Shaders folder could fail with "Error copying directory".
set_property(GLOBAL APPEND PROPERTY JOB_POOLS acheron_stage=1)
function(acheron_stage_runtime target)
    set_property(TARGET ${target} PROPERTY JOB_POOL_LINK acheron_stage)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders" "$<TARGET_FILE_DIR:${target}>/Shaders"
        COMMENT "Staging HLSL shaders for ${target}")

    if(DXC_EXECUTABLE)
        get_filename_component(_DXC_DIR "${DXC_EXECUTABLE}" DIRECTORY)
        foreach(_DLL dxcompiler.dll dxil.dll)
            if(EXISTS "${_DXC_DIR}/${_DLL}")
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_DXC_DIR}/${_DLL}" "$<TARGET_FILE_DIR:${target}>/${_DLL}")
            endif()
        endforeach()
    else()
        message(WARNING "dxc not found: copy dxcompiler.dll and dxil.dll next to ${target} manually.")
    endif()

    if(ACHERON_AGILITY_SDK_DIR AND ACHERON_AGILITY_SDK_VERSION)
        target_compile_definitions(${target} PRIVATE ACHERON_AGILITY_SDK_VERSION=${ACHERON_AGILITY_SDK_VERSION})
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/D3D12"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ACHERON_AGILITY_SDK_DIR}/build/native/bin/x64/D3D12Core.dll"
                "${ACHERON_AGILITY_SDK_DIR}/build/native/bin/x64/d3d12SDKLayers.dll"
                "$<TARGET_FILE_DIR:${target}>/D3D12/"
            COMMENT "Staging D3D12 Agility SDK runtime")
    endif()

    # Optional: Tools/fetch_directstorage.ps1 gets the two DLLs. Without them files are read without DirectStorage and packages are not compressed.
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/External/DirectStorage/bin/dstorage.dll")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/External/DirectStorage/bin/dstorage.dll"
                "${CMAKE_CURRENT_SOURCE_DIR}/External/DirectStorage/bin/dstoragecore.dll"
                "$<TARGET_FILE_DIR:${target}>/"
            COMMENT "Staging DirectStorage for ${target}")
    endif()

    set_target_properties(${target} PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:${target}>")
endfunction()

# -----------------------------------------------------------------------------
# AcheronRuntime — platform window/input, reflection, ECS scene, asset database
# (glTF 2.0, WIC images), world renderer and the AcheronUI toolkit.
# -----------------------------------------------------------------------------
file(GLOB ACHERON_RUNTIME_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Platform/AppWindow.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Platform/InputMap.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Reflect/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Scene.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/WeatherKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/LightPattern.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Air.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/LookZones.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/WorldMap.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Terrain.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/LargeTerrain.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/TerrainGenerator.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Foliage.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/TreeGenerator.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/CreatureGenerator.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Fur.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Cloth.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Combat.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Equipment.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/FighterClips.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Morph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Prefab.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Levels.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/VFX/Effect.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/VFX/EffectCheck.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/CameraShake.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Vibration.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Hero.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/GameCamera.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/NavAvoid.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/NavMesh.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/NavAir.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/NavAirCheck.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Navigation.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/NavigationCheck.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Content/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Render/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Anim/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Script/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Entity/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Game/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Mind/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Story/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/ECS/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/SimPhysics.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/SimPhysicsCheck.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/Collide.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/CollisionShapes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/World.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/WorldSolve.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/Vehicles.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Water.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/FollowCamera.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Building.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Sprites.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Fracture.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/Breaking.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/World/BreakingCheck.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Physics/PhysicsRules.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Net/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/BuiltinSounds.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/Clip.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/Mixer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/Voice.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/Sounds.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/SpatialAudio.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Audio/SoundCheck.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/UI/*.cpp"
)
file(GLOB ACHERON_RUNTIME_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Platform/AppWindow.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Reflect/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/World/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Content/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Render/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Anim/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Script/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Entity/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Game/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Mind/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Story/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Physics/SimPhysics.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Physics/CollisionShapes.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Physics/PhysicsRules.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Net/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Audio/Clip.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Audio/Mixer.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Audio/Sounds.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/Audio/SpatialAudio.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/Acheron/UI/*.h"
)
file(GLOB ACHERON_RUNTIME_SHADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/World/*.hlsl*"
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/UI/*.hlsl*"
)
set_source_files_properties(${ACHERON_RUNTIME_SHADERS} PROPERTIES HEADER_FILE_ONLY TRUE)
list(REMOVE_ITEM ACHERON_RUNTIME_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Entity/ModuleEntry.cpp")
add_library(AcheronRuntime STATIC ${ACHERON_RUNTIME_SOURCES} ${ACHERON_RUNTIME_HEADERS} ${ACHERON_RUNTIME_SHADERS})
target_include_directories(AcheronRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/External/DirectStorage/include")  # T15.2: loaded at run time
target_link_libraries(AcheronRuntime PUBLIC AcheronGfx ws2_32 xaudio2 mfuuid windowscodecs ole32 comdlg32 user32 gdi32 shell32)
if(MSVC)
    target_compile_options(AcheronRuntime PRIVATE ${ACHERON_MSVC_FLAGS})
endif()

# -----------------------------------------------------------------------------
# GameModule.dll — the game's own C++ classes: every .cpp in Game/ (T21.3). The editor
# reloads it while running; see Engine/Include/Acheron/Entity/GameModule.h.
# -----------------------------------------------------------------------------
if(ACHERON_BUILD_STUDIO)
    file(GLOB_RECURSE ACHERON_GAME_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Game/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/Game/*.h")
    if(ACHERON_GAME_SOURCES)
        add_library(GameModule SHARED ${ACHERON_GAME_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Source/Entity/ModuleEntry.cpp")
        target_link_libraries(GameModule PRIVATE AcheronRuntime)
        if(MSVC)
            target_compile_options(GameModule PRIVATE ${ACHERON_MSVC_FLAGS})
        endif()
    endif()
endif()

# -----------------------------------------------------------------------------
# Acheron Player — standalone packaged game runtime (no editor UI)
# -----------------------------------------------------------------------------
if(ACHERON_BUILD_STUDIO)
    add_executable(AcheronPlayer Runtime/GameMain.cpp)
    target_link_libraries(AcheronPlayer PRIVATE AcheronRuntime)
    target_link_options(AcheronPlayer PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO>)  # T25.10: a .pdb with the names of functions for crash reports; the code is the same
    if(MSVC)
        target_compile_options(AcheronPlayer PRIVATE ${ACHERON_MSVC_FLAGS})
        target_link_options(AcheronPlayer PRIVATE "/SUBSYSTEM:CONSOLE")
    endif()
    acheron_stage_runtime(AcheronPlayer)
endif()

# -----------------------------------------------------------------------------
# Acheron Studio — the editor
# -----------------------------------------------------------------------------
if(ACHERON_BUILD_STUDIO)
    file(GLOB ACHERON_STUDIO_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Editor/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/Editor/*.h")
    add_executable(AcheronStudio ${ACHERON_STUDIO_SOURCES})
    target_link_libraries(AcheronStudio PRIVATE AcheronRuntime)
    target_link_options(AcheronStudio PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO>)  # T25.10
    if(MSVC)
        target_compile_options(AcheronStudio PRIVATE ${ACHERON_MSVC_FLAGS})
        target_link_options(AcheronStudio PRIVATE "/SUBSYSTEM:CONSOLE")
    endif()
    acheron_stage_runtime(AcheronStudio)
endif()

# -----------------------------------------------------------------------------
# GPU-driven rendering demo
# -----------------------------------------------------------------------------
if(ACHERON_BUILD_SAMPLES)
    add_executable(GpuDrivenDemo Samples/GpuDrivenDemo/main.cpp)
    target_link_libraries(GpuDrivenDemo PRIVATE AcheronGfx)
    if(MSVC)
        target_compile_options(GpuDrivenDemo PRIVATE ${ACHERON_MSVC_FLAGS})
        target_link_options(GpuDrivenDemo PRIVATE "/SUBSYSTEM:CONSOLE")
    endif()
    acheron_stage_runtime(GpuDrivenDemo)
endif()

