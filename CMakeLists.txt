cmake_minimum_required(VERSION 3.24)

project(AcheronEngine VERSION 11.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "Acheron Engine 11.0 targets Windows with DirectX 12.")
endif()

# -----------------------------------------------------------------------------
# AcheronCore Engine Library (100% Native DirectX 12 — Zero External UI Libraries!)
# -----------------------------------------------------------------------------
set(ACHERON_ENGINE_SOURCES
    Engine/Source/Core/Logger.cpp
    Engine/Source/Core/Timer.cpp
    Engine/Source/Core/JobSystem.cpp
    Engine/Source/Core/Profiler.cpp
    Engine/Source/Core/FrameProfiler.cpp
    Engine/Source/Core/Json.cpp
    Engine/Source/Platform/Window.cpp
    Engine/Source/Platform/Input.cpp
    Engine/Source/Audio/AudioEngine.cpp
    Engine/Source/RHI/D3D12DescriptorHeap.cpp
    Engine/Source/RHI/D3D12Device.cpp
    Engine/Source/RHI/D3D12SwapChain.cpp
    Engine/Source/RHI/D3D12CommandContext.cpp
    Engine/Source/RHI/D3D12Buffer.cpp
    Engine/Source/RHI/D3D12Texture.cpp
    Engine/Source/RHI/D3D12ShaderCompiler.cpp
    Engine/Source/RHI/D3D12PipelineState.cpp
    Engine/Source/RHI/D3D12Raytracing.cpp
    Engine/Source/RHI/ShaderPermutationDB.cpp
    Engine/Source/UI/AcheronFont.cpp
    Engine/Source/UI/AcheronUI.cpp
    Engine/Source/Animation/Animation.cpp
    Engine/Source/Assets/Mesh.cpp
    Engine/Source/Assets/PrimitiveFactory.cpp
    Engine/Source/Assets/WorldMeshFactory.cpp
    Engine/Source/Assets/ObjLoader.cpp
    Engine/Source/Assets/GltfLoader.cpp
    Engine/Source/Assets/AssetManager.cpp
    Engine/Source/Content/MeshOptimizer.cpp
    Engine/Source/Content/TextureStreaming.cpp
    Engine/Source/Content/LightmapBaker.cpp
    Engine/Source/Content/OcclusionBaker.cpp
    Engine/Source/Content/ContentCooker.cpp
    Engine/Source/Content/ClusterCuller.cpp
    Engine/Source/Content/HiZPyramid.cpp
    Engine/Source/Content/InstanceCuller.cpp
    Engine/Source/Content/VirtualGeometryStreamer.cpp
    Engine/Source/Content/OcclusionCuller.cpp
    Engine/Source/Core/MemoryBudget.cpp
    Engine/Source/World/WeatherSystem.cpp
    Engine/Source/World/DayNightCycle.cpp
    Engine/Source/VFX/ClothSimulator.cpp
    Engine/Source/AI/FlockSystem.cpp
    Engine/Source/Animation/SpringBoneChain.cpp
    Engine/Source/World/ExplosionDeformer.cpp
    Engine/Source/AI/CrowdSystem.cpp
    Engine/Source/VFX/PrecipitationSystem.cpp
    Engine/Source/Gameplay/StealthSystem.cpp
    Engine/Source/Gameplay/QuestSystem.cpp
    Engine/Source/Assets/VirtualTextureSystem.cpp
    Engine/Source/Renderer/VirtualShadowMap.cpp
    Engine/Source/Core/GpuTimestampProfiler.cpp
    Engine/Source/Renderer/BindlessResourceTable.cpp
    Engine/Source/Content/MeshletCuller.cpp
    Engine/Source/Assets/CookedAssetStore.cpp
    Engine/Source/Content/CookJobQueue.cpp
    Engine/Source/World/WorldCellLoader.cpp
    Engine/Source/RHI/GpuVirtualTexturingPass.cpp
    Engine/Source/RHI/GpuVsmPass.cpp
    Engine/Source/Content/ParallelCookQueue.cpp
    Engine/Source/Content/VirtualTextureBaker.cpp
    Engine/Source/Assets/UsdSceneLoader.cpp
    Engine/Source/Content/MeshletIndirectBuilder.cpp
    Engine/Source/Content/VirtualTextureMipPlanner.cpp
    Engine/Source/Animation/FacialSolve.cpp
    Engine/Source/VFX/ClothCollider.cpp
    Engine/Source/AI/CoverSystem.cpp
    Engine/Source/Physics/VerletChain.cpp
    Engine/Source/World/HierarchicalCellStreamer.cpp
    Engine/Source/Animation/FacialRig.cpp
    Engine/Source/Assets/UsdMeshLoader.cpp
    Engine/Source/Editor/AssetBrowser.cpp
    Engine/Source/Content/CookPipeline.cpp
    Engine/Source/Content/VirtualTextureFeedback.cpp
    Engine/Source/World/WorldStreamDriver.cpp
    Engine/Source/Animation/SkinnedFacial.cpp
    Engine/Source/Animation/AnimationOptimizer.cpp
    Engine/Source/Core/PerformanceGovernor.cpp
    Engine/Source/RHI/IndirectDrawBuilder.cpp
    Engine/Source/Project/ProjectManager.cpp
    Engine/Source/VFX/EmberVFX.cpp
    Engine/Source/Shaders/PrismGraph.cpp
    Engine/Source/Scripting/ConduitGraph.cpp
    Engine/Source/Scripting/AcheronScript.cpp
    Engine/Source/World/Landscape.cpp
    Engine/Source/World/WorldPartition.cpp
    Engine/Source/World/WaterSystem.cpp
    Engine/Source/World/ProceduralBiome.cpp
    Engine/Source/Network/NetworkManager.cpp
    Engine/Source/AI/Navigation.cpp
    Engine/Source/Gameplay/Reflection.cpp
    Engine/Source/Gameplay/GameplayFramework.cpp
    Engine/Source/Gameplay/BuildSystem.cpp
    Engine/Source/Gameplay/SaveGameManager.cpp
    Engine/Source/Physics/PhysicsWorld.cpp
    Engine/Source/Scene/Scene.cpp
    Engine/Source/Scene/SceneSerializer.cpp
    Engine/Source/Renderer/DebugRenderer.cpp
    Engine/Source/Renderer/SceneRenderer.cpp
    Engine/Source/Editor/EditorCamera.cpp
    Engine/Source/Editor/Gizmo.cpp
    Engine/Source/Editor/EditorUI.cpp
    Engine/Source/Editor/EditorInspectorUI.cpp
    Engine/Source/Editor/EditorNodeGraphs.cpp
    Engine/Source/Editor/EditorWorkspaceUI.cpp
    Engine/Source/Application/Engine.cpp
)

file(GLOB_RECURSE ACHERON_ENGINE_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/*.h"
)

file(GLOB_RECURSE ACHERON_SHADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/*.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/*.hlsli"
)

# User-derived C++ Gameplay Classes & Sample Game Modules (strictly outside AcheronCore!)
file(GLOB_RECURSE ACHERON_USER_GAME_CLASSES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Sandbox/GameClasses/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Sandbox/GameClasses/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Sandbox/Samples/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Sandbox/Samples/*.h"
)

add_library(AcheronCore STATIC
    ${ACHERON_ENGINE_SOURCES}
    ${ACHERON_ENGINE_HEADERS}
)

target_include_directories(AcheronCore PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include"
)

target_compile_definitions(AcheronCore PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

target_link_libraries(AcheronCore PUBLIC
    d3d12
    dxgi
    dxcompiler
    d3dcompiler
    dxguid
    windowscodecs
    xaudio2
    ws2_32
    comdlg32
    shell32
    ole32
    user32
    gdi32
    kernel32
)

if(MSVC)
    target_compile_options(AcheronCore PRIVATE
        /W4
        /permissive-
        /Zc:__cplusplus
        /utf-8
        /MP
        /wd4324
    )
endif()

# -----------------------------------------------------------------------------
# Main Executable (Sandbox / Studio + User C++ Game Classes)
# -----------------------------------------------------------------------------
add_executable(AcheronEngine
    Sandbox/main.cpp
    ${ACHERON_USER_GAME_CLASSES}
    ${ACHERON_SHADERS}
)

target_link_libraries(AcheronEngine PRIVATE AcheronCore
    gdi32
)

if(MSVC)
    target_compile_options(AcheronEngine PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    # Preserve static self-registration of gameplay classes inside AcheronCore
    target_link_options(AcheronEngine PRIVATE "/SUBSYSTEM:CONSOLE" "/WHOLEARCHIVE:AcheronCore")
endif()

set_target_properties(AcheronEngine PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# -----------------------------------------------------------------------------
# Editor Launcher (native Win32: procedural logo, world-preset gallery)
# -----------------------------------------------------------------------------
add_executable(AcheronLauncher WIN32
    Launcher/main.cpp
)

target_link_libraries(AcheronLauncher PRIVATE
    user32
    gdi32
    gdiplus
    msimg32
    comctl32
)

if(MSVC)
    target_compile_options(AcheronLauncher PRIVATE /W4 /permissive- /utf-8)
    target_link_options(AcheronLauncher PRIVATE "/SUBSYSTEM:WINDOWS")
endif()

set_target_properties(AcheronLauncher PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# -----------------------------------------------------------------------------
# Stage Shaders and Windows SDK DXC Runtime DLLs alongside executable
# -----------------------------------------------------------------------------
add_custom_command(TARGET AcheronEngine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/Shaders"
        "$<TARGET_FILE_DIR:AcheronEngine>/Shaders"
    COMMENT "Staging HLSL SM 6.0/6.5 shaders..."
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Content/Models")
    add_custom_command(TARGET AcheronEngine POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Models"
            "$<TARGET_FILE_DIR:AcheronEngine>/Content/Models"
        COMMENT "Staging external Content/Models..."
    )
endif()

find_program(DXC_EXECUTABLE NAMES dxc
    HINTS
        "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64"
)

if(DXC_EXECUTABLE)
    get_filename_component(DXC_BIN_DIR "${DXC_EXECUTABLE}" DIRECTORY)
    foreach(DXC_DLL dxcompiler.dll dxil.dll)
        if(EXISTS "${DXC_BIN_DIR}/${DXC_DLL}")
            add_custom_command(TARGET AcheronEngine POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DXC_BIN_DIR}/${DXC_DLL}"
                    "$<TARGET_FILE_DIR:AcheronEngine>/${DXC_DLL}"
                COMMENT "Staging ${DXC_DLL}..."
            )
        endif()
    endforeach()
endif()
