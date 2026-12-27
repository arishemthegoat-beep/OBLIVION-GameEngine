
#pragma once

#include <DirectXMath.h>
#include <string>
#include <cstdint>

class SceneObject
{
public:

    // Unique object identifier.
    using ID = std::uint32_t;

    // Constructor.
    SceneObject(
        ID id,
        const std::string& name
    )
        : m_id(id),
        m_name(name)
    {
    }

    // Object identity.
    ID GetID() const
    {
        return m_id;
    }

    const std::string& GetName() const
    {
        return m_name;
    }

    void SetName(const std::string& name)
    {
        m_name = name;
    }

    // Position.
    DirectX::XMFLOAT3 GetPosition() const
    {
        return m_position;
    }

    void SetPosition(float x, float y, float z)
    {
        m_position = DirectX::XMFLOAT3(x, y, z);
    }

    // Rotation in radians.
    DirectX::XMFLOAT3 GetRotation() const
    {
        return m_rotation;
    }

    void SetRotation(float x, float y, float z)
    {
        m_rotation = DirectX::XMFLOAT3(x, y, z);
    }

    // Scale.
    DirectX::XMFLOAT3 GetScale() const
    {
        return m_scale;
    }

    void SetScale(float x, float y, float z)
    {
        m_scale = DirectX::XMFLOAT3(x, y, z);
    }

    // Build the object's world transformation matrix.
    DirectX::XMMATRIX GetWorldMatrix() const
    {
        using namespace DirectX;

        const XMMATRIX scaleMatrix =
            XMMatrixScaling(
                m_scale.x,
                m_scale.y,
                m_scale.z
            );

        const XMMATRIX rotationMatrix =
            XMMatrixRotationRollPitchYaw(
                m_rotation.x,
                m_rotation.y,
                m_rotation.z
            );

        const XMMATRIX translationMatrix =
            XMMatrixTranslation(
                m_position.x,
                m_position.y,
                m_position.z
            );

        return scaleMatrix * rotationMatrix * translationMatrix;
    }

private:

    ID m_id = 0;

    std::string m_name = "GameObject";

    DirectX::XMFLOAT3 m_position = { 0.0f, 0.0f, 0.0f };

    DirectX::XMFLOAT3 m_rotation = { 0.0f, 0.0f, 0.0f };

    DirectX::XMFLOAT3 m_scale = { 1.0f, 1.0f, 1.0f };
};
