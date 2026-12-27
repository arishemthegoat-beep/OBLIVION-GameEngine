
#pragma once

#include "SceneObject.h"

#include <vector>
#include <memory>
#include <cstdint>

class Scene
{
public:

    using ObjectID = SceneObject::ID;

    Scene() = default;
    ~Scene() = default;

    // Create a new scene object.
    SceneObject* CreateObject(const std::string& name);

    // Delete an object by ID.
    bool DestroyObject(ObjectID id);

    // Find an object by ID.
    SceneObject* FindObject(ObjectID id);

    const SceneObject* FindObject(ObjectID id) const;

    // Access all scene objects.
    const std::vector<std::unique_ptr<SceneObject>>& GetObjects() const;

    // Object count.
    std::size_t GetObjectCount() const;

    // Selection.
    bool SelectObject(ObjectID id);

    void ClearSelection();

    SceneObject* GetSelectedObject();

    const SceneObject* GetSelectedObject() const;

    ObjectID GetSelectedObjectID() const;

private:

    std::vector<std::unique_ptr<SceneObject>> m_objects;

    ObjectID m_nextObjectID = 1;

    ObjectID m_selectedObjectID = 0;
};
