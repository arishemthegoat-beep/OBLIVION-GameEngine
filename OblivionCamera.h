
#pragma once

#include "OblivionMath.h"
#include "imgui.h"

#include <algorithm>

namespace ob
{
    class EditorCamera
    {
    public:
        FlyCam camera;

        bool IsLooking() const
        {
            return m_looking;
        }

        void Update(ImVec2 viewportMin, ImVec2 viewportMax)
        {
            ImGuiIO& io = ImGui::GetIO();

            const bool hovered =
                ImGui::IsMouseHoveringRect(
                    viewportMin, viewportMax, true);

            const bool rightDown =
                ImGui::IsMouseDown(ImGuiMouseButton_Right);

            if (hovered &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
                !m_blocked)
            {
                m_looking = true;
            }

            if (!rightDown)
            {
                m_looking = false;
                m_blocked = false;
            }

            if (m_looking &&
                ImGui::IsKeyPressed(ImGuiKey_Escape))
            {
                m_looking = false;
                m_blocked = true;
            }

            if (hovered && !m_looking && io.MouseWheel != 0.0f)
            {
                camera.speed *=
                    io.MouseWheel > 0.0f ? 1.25f : 0.8f;

                camera.speed = (std::max)(
                    0.5f, (std::min)(camera.speed, 500.0f));
            }

            if (!m_looking)
                return;

            ImGui::SetMouseCursor(ImGuiMouseCursor_None);

            constexpr float sensitivity = 0.0025f;

            camera.yaw += io.MouseDelta.x * sensitivity;
            camera.pitch -= io.MouseDelta.y * sensitivity;

            constexpr float maxPitch = 1.55334306f;

            camera.pitch = (std::max)(
                -maxPitch,
                (std::min)(camera.pitch, maxPitch));

            const float dt = (std::max)(
                0.0f, (std::min)(io.DeltaTime, 0.05f));

            float speed = camera.speed;

            if (ImGui::IsKeyDown(ImGuiKey_LeftShift) ||
                ImGui::IsKeyDown(ImGuiKey_RightShift))
            {
                speed *= 4.0f;
            }

            const Vec3 forward = camera.Forward();
            const Vec3 right = camera.Right();
            const Vec3 up(0.0f, 1.0f, 0.0f);

            Vec3 movement(0.0f, 0.0f, 0.0f);

            if (ImGui::IsKeyDown(ImGuiKey_W))
                movement = movement + forward;

            if (ImGui::IsKeyDown(ImGuiKey_S))
                movement = movement - forward;

            if (ImGui::IsKeyDown(ImGuiKey_D))
                movement = movement + right;

            if (ImGui::IsKeyDown(ImGuiKey_A))
                movement = movement - right;

            if (ImGui::IsKeyDown(ImGuiKey_E))
                movement = movement + up;

            if (ImGui::IsKeyDown(ImGuiKey_Q))
                movement = movement - up;

            const float len = Length(movement);

            if (len > 0.0001f)
            {
                movement = movement * (1.0f / len);
                const Vec3 moveDelta = movement * (speed * dt);
                camera.Translate(Vec3d(moveDelta.x, moveDelta.y, moveDelta.z));
            }
        }

    private:
        bool m_looking = false;
        bool m_blocked = false;
    };
}
#pragma once
