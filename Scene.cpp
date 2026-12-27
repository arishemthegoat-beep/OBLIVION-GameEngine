
#include "Scene.h"
#include "Scene.h"
#include <algorithm>
#include <utility>

SceneObject* Scene::CreateObject(const std::string& name)
{
    const ObjectID id = m_nextObjectID++;

    auto object = std::make_unique<SceneObject>(id, name);

    SceneObject* objectPointer = object.get();

    m_objects.push_back(std::move(object));

    return objectPointer;
}

bool Scene::DestroyObject(ObjectID id)
{
    const auto it = std::find_if(
        m_objects.begin(),
        m_objects.end(),
        [id](const std::unique_ptr<SceneObject>& object)
        {
            return object->GetID() == id;
        }
    );

    if (it == m_objects.end())
        return false;

    if (m_selectedObjectID == id)
        ClearSelection();

    m_objects.erase(it);

    return true;
}

SceneObject* Scene::FindObject(ObjectID id)
{
    for (const auto& object : m_objects)
    {
        if (object->GetID() == id)
            return object.get();
    }

    return nullptr;
}

const SceneObject* Scene::FindObject(ObjectID id) const
{
    for (const auto& object : m_objects)
    {
        if (object->GetID() == id)
            return object.get();
    }

    return nullptr;
}

const std::vector<std::unique_ptr<SceneObject>>& Scene::GetObjects() const
{
    return m_objects;
}

std::size_t Scene::GetObjectCount() const
{
    return m_objects.size();
}

bool Scene::SelectObject(ObjectID id)
{
    if (FindObject(id) == nullptr)
        return false;

    m_selectedObjectID = id;

    return true;
}

void Scene::ClearSelection()
{
    m_selectedObjectID = 0;
}

SceneObject* Scene::GetSelectedObject()
{
    if (m_selectedObjectID == 0)
        return nullptr;

    return FindObject(m_selectedObjectID);
}

const SceneObject* Scene::GetSelectedObject() const
{
    if (m_selectedObjectID == 0)
        return nullptr;

    return FindObject(m_selectedObjectID);
}

Scene::ObjectID Scene::GetSelectedObjectID() const
{
    return m_selectedObjectID;
}
