
#include "SceneSetup.h"
void InitializeDefaultScene(Scene& scene)
{
    // Main cube.
    SceneObject* cube = scene.CreateObject("Cube");
    cube->SetPosition(0.0f, 1.0f, 0.0f);
    cube->SetScale(1.0f, 1.0f, 1.0f);

    // Second cube.
    SceneObject* cube2 = scene.CreateObject("Cube 2");
    cube2->SetPosition(3.0f, 1.0f, 0.0f);
    cube2->SetScale(1.0f, 1.0f, 1.0f);

    // Third cube.
    SceneObject* cube3 = scene.CreateObject("Cube 3");
    cube3->SetPosition(-3.0f, 1.0f, 0.0f);
    cube3->SetScale(1.0f, 1.0f, 1.0f);

    // Select the main cube.
    scene.SelectObject(cube->GetID());
}
