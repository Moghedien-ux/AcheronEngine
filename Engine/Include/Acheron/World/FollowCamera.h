#pragma once
// T25.2: moves every entity with a FollowCameraComponent behind the entity above it (Docs/Gameplay/Phase25.md).

#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/Scene.h>

namespace acheron::world
{
    // After the physics and the logic, before Scene::updateTransforms. `input`: null while the game does not get it.
    void updateFollowCameras(Scene& scene, f32 dt, const platform::InputState* input);
}
