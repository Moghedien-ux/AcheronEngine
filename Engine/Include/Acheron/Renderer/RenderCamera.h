#pragma once

#include <Acheron/Math/Math.h>

namespace acheron
{
    struct RenderCameraData
    {
        Vec3 position{ 0.0f, 3.0f, -10.0f };
        Vec3 forward{ 0.0f, 0.0f, 1.0f };
        Mat4 view{ Mat4::identity() };
        Mat4 proj{ Mat4::identity() };
    };
}
