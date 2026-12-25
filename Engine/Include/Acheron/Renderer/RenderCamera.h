#pragma once

#include <Acheron/Math/Math.h>

namespace acheron
{
    struct ViewportRect
    {
        f32 x{ 0.0f };
        f32 y{ 0.0f };
        f32 width{ 0.0f };
        f32 height{ 0.0f };

        [[nodiscard]] bool isValid() const noexcept { return width > 8.0f && height > 8.0f; }
    };

    struct RenderCameraData
    {
        Vec3 position{ 0.0f, 3.0f, -10.0f };
        Vec3 forward{ 0.0f, 0.0f, 1.0f };
        Mat4 view{ Mat4::identity() };
        Mat4 proj{ Mat4::identity() };
    };
}
