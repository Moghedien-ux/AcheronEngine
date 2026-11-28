cmake_minimum_required(VERSION 3.24)

project(AcheronEngine VERSION 4.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "Acheron Engine 4.0 targets Windows with DirectX 12.")
endif()

# -----------------------------------------------------------------------------
# Dear ImGui 1.92 (Win32 + DirectX 12 Backend)
# -----------------------------------------------------------------------------
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/imgui")
if(NOT EXISTS "${IMGUI_DIR}/imgui.h")
    message(FATAL_ERROR "Dear ImGui not found in ${IMGUI_DIR}")
endif()

add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx12.cpp"
)
target_include_directories(imgui PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
)
target_compile_definitions(imgui PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(imgui PRIVATE /W0 /utf-8)
endif()

# -----------------------------------------------------------------------------
# AcheronCore Engine Library
# -----------------------------------------------------------------------------
set(ACHERON_ENGINE_SOURCES
    Engine/Source/Core/Logger.cpp
    Engine/Source/Core/Timer.cpp
    Engine/Source/Core/JobSystem.cpp
    Engine/Source/Core/Profiler.cpp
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
    Engine/Source/Animation/Animation.cpp
    Engine/Source/Assets/Mesh.cpp
    Engine/Source/Assets/PrimitiveFactory.cpp
    Engine/Source/Assets/WorldMeshFactory.cpp
    Engine/Source/Assets/ObjLoader.cpp
    Engine/Source/Assets/GltfLoader.cpp
    Engine/Source/Assets/AssetManager.cpp
    Engine/Source/VFX/EmberVFX.cpp
    Engine/Source/Shaders/PrismGraph.cpp
    Engine/Source/Scripting/ConduitGraph.cpp
    Engine/Source/World/Landscape.cpp
    Engine/Source/AI/Navigation.cpp
    Engine/Source/Gameplay/Reflection.cpp
    Engine/Source/Gameplay/GameplayFramework.cpp
    Engine/Source/Physics/PhysicsWorld.cpp
    Engine/Source/Scene/Scene.cpp
    Engine/Source/Scene/SceneSerializer.cpp
    Engine/Source/Renderer/DebugRenderer.cpp
    Engine/Source/Renderer/SceneRenderer.cpp
    Engine/Source/Editor/EditorCamera.cpp
    Engine/Source/Editor/Gizmo.cpp
    Engine/Source/Editor/EditorUI.cpp
    Engine/Source/Editor/EditorNodeGraphs.cpp
    Engine/Source/Application/Engine.cpp
)

file(GLOB_RECURSE ACHERON_ENGINE_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Include/*.h"
)

file(GLOB_RECURSE ACHERON_SHADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/*.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/*.hlsli"
)

# User-derived C++ Gameplay Classes (automatically picks up files forged by Class Forge!)
file(GLOB_RECURSE ACHERON_USER_GAME_CLASSES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Sandbox/GameClasses/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Sandbox/GameClasses/*.h"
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
    imgui
    d3d12
    dxgi
    dxcompiler
    d3dcompiler
    dxguid
    windowscodecs
    xaudio2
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

target_link_libraries(AcheronEngine PRIVATE AcheronCore)

if(MSVC)
    target_compile_options(AcheronEngine PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    # Preserve static self-registration of gameplay classes inside AcheronCore
    target_link_options(AcheronEngine PRIVATE "/SUBSYSTEM:CONSOLE" "/WHOLEARCHIVE:AcheronCore")
endif()

set_target_properties(AcheronEngine PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# -----------------------------------------------------------------------------
# Stage Shaders and Windows SDK DXC Runtime DLLs alongside executable
# -----------------------------------------------------------------------------
add_custom_command(TARGET AcheronEngine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/Shaders"
        "$<TARGET_FILE_DIR:AcheronEngine>/Shaders"
    COMMENT "Staging HLSL SM 6.0 shaders..."
)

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
