#pragma once

#include "OblivionMath.h"
#include "Renderer.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ob
{
    using ObjID = std::uint32_t;

    inline const char* const kPrimitiveNames[PRIM_COUNT] = {
        "Cube", "Sphere", "Plane", "Capsule", "Cylinder"
    };

    struct SceneObjectData
    {
        ObjID id = 0;
        ObjID parentId = 0;
        std::string name = "GameObject";
        bool active = true;
        bool expanded = true;

        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float rot[3] = { 0.0f, 0.0f, 0.0f };
        float scl[3] = { 1.0f, 1.0f, 1.0f };

        // Root objects may store their absolute translation as an exact
        // region-plus-local position. The ordinary transform remains the
        // compact local representation used by existing editor operations.
        WorldPosition worldPosition;
        bool hasWorldPosition = false;

        bool  hasCamera = false;
        float fov = 60.0f;
        float nearClip = 0.3f;
        float farClip = 1000.0f;

        bool  hasLight = false;
        int   lightType = 0; // 0 = Directional
        float lightColor[3] = { 1.0f, 0.96f, 0.88f };
        float intensity = 1.0f;

        bool  hasMesh = false;
        int   meshIdx = PRIM_CUBE;
        std::string meshAssetPath;
        int   matIdx = 0;
        std::string materialTexturePath; // legacy/albedo path (kept for compatibility)
        // Optional PBR texture paths (4K-ready). Empty means missing/unset.
        std::string materialNormalPath;
        std::string materialRoughnessPath;
        std::string materialMetallicPath;
        std::string materialAOPath;
        std::string materialEmissivePath;
        std::string materialOpacityPath;
        float materialRoughness = 1.0f;
        float materialMetallic = 0.0f;
        float materialAO = 1.0f;
        float materialNormalScale = 1.0f;
        float materialEmissive = 0.0f;
        float meshColor[3] = { 1.0f, 1.0f, 1.0f };
        float meshOpacity = 1.0f;
        float alphaCutoff = 0.0f;
        bool  cast = true;
        bool  recv = true;

        // --- Player controller components ---
        bool  hasPlayer = false;
        float playerHeight = 2.0f;
        float playerStepHeight = 0.5f;
        float playerSlopeLimit = 45.0f; // max slope angle in degrees
        bool  onGround = false;
        float groundContactDist = 0.1f;
        ob::Vec3 groundNormal;
        bool  wasOnGround = false;
        float moveSpeed = 4.0f;
        float runSpeed = 8.0f;
        float jumpImpulse = 5.0f;
        float lastMove[3] = { 0.0f, 0.0f, 0.0f };
        float moveYaw = 0.0f;
        float movePitch = 0.0f;
        float moveForward[3] = { 0.0f, 0.0f, 1.0f };
        float strafeRight[3] = { 1.0f, 0.0f, 0.0f };

        // --- Physics components (Milestone 4 foundation) ---
        // Body: defines simulation participation for the object.
        bool  hasPhysicsBody = false;
        int   physicsBodyType = 0;       // 0=Static, 1=Dynamic, 2=Kinematic
        float physicsMass = 1.0f;
        bool  physicsUseGravity = true;
        float physicsGravityScale = 1.0f;
        float physicsLinearDamping = 0.02f;
        float physicsRestitution = 0.0f;

        // Collider: defines collision shape. Can exist without a body (static world collider).
        bool  hasCollider = false;
        int   colliderShape = 0;         // 0=Box, 1=Sphere, 2=Capsule
        float colliderHalfExtents[3] = { 0.5f, 0.5f, 0.5f }; // box
        float colliderRadius = 0.5f;      // sphere/capsule
        float colliderCapsuleHalfHeight = 0.5f; // capsule (cylinder half-height along Y)
        bool  colliderIsTrigger = false;
    };

    struct SceneSnapshot
    {
        std::string label;
        std::vector<SceneObjectData> objs;
        ObjID selectedId = 0;
        ObjID nextId = 1;
    };

    struct SceneDocument
    {
        std::string name = "MainScene";
        std::string filePath; // empty until saved or loaded
        std::vector<SceneObjectData> objs;
        ObjID selectedId = 0;
        ObjID nextId = 1;
        bool dirty = false;

        // Per-scene editor fly camera bookmark
        FlyCam editorCam;

        std::vector<SceneSnapshot> undoStack;
        std::vector<SceneSnapshot> redoStack;
    };

    // ------------------------------------------------------------------------
    //  Math helpers for hierarchical transforms
    // ------------------------------------------------------------------------
    inline Mat4 InverseUpper3x3(const Mat4& w)
    {
        const float a = w.m[0][0], b = w.m[0][1], c = w.m[0][2];
        const float d = w.m[1][0], e = w.m[1][1], f = w.m[1][2];
        const float g = w.m[2][0], h = w.m[2][1], i = w.m[2][2];

        const float cof00 = (e * i - f * h), cof01 = -(d * i - f * g), cof02 = (d * h - e * g);
        const float cof10 = -(b * i - c * h), cof11 = (a * i - c * g), cof12 = -(a * h - b * g);
        const float cof20 = (b * f - c * e), cof21 = -(a * f - c * d), cof22 = (a * e - b * d);

        const float det = a * cof00 + b * cof01 + c * cof02;
        if (std::fabs(det) <= 1e-10f)
            return Identity();

        const float inv = 1.0f / det;
        Mat4 r = Identity();
        r.m[0][0] = cof00 * inv; r.m[0][1] = cof10 * inv; r.m[0][2] = cof20 * inv;
        r.m[1][0] = cof01 * inv; r.m[1][1] = cof11 * inv; r.m[1][2] = cof21 * inv;
        r.m[2][0] = cof02 * inv; r.m[2][1] = cof12 * inv; r.m[2][2] = cof22 * inv;
        return r;
    }

    inline Vec3 InverseTransformPointAffine(const Mat4& worldMat, const Vec3& worldPt)
    {
        const Vec3 t(worldMat.m[3][0], worldMat.m[3][1], worldMat.m[3][2]);
        const Mat4 inv3 = InverseUpper3x3(worldMat);
        return TransformDir(inv3, worldPt - t);
    }

    // ------------------------------------------------------------------------
    //  Scene query & manipulation helpers
    // ------------------------------------------------------------------------
    inline SceneObjectData* FindObj(SceneDocument& doc, ObjID id)
    {
        if (id == 0) return nullptr;
        for (auto& o : doc.objs)
            if (o.id == id) return &o;
        return nullptr;
    }

    inline const SceneObjectData* FindObj(const SceneDocument& doc, ObjID id)
    {
        if (id == 0) return nullptr;
        for (const auto& o : doc.objs)
            if (o.id == id) return &o;
        return nullptr;
    }

    inline int FindObjIndex(const SceneDocument& doc, ObjID id)
    {
        if (id == 0) return -1;
        for (int i = 0; i < (int)doc.objs.size(); ++i)
            if (doc.objs[i].id == id) return i;
        return -1;
    }

    inline bool HasChildren(const SceneDocument& doc, ObjID id)
    {
        for (const auto& o : doc.objs)
            if (o.parentId == id) return true;
        return false;
    }

    inline bool IsDescendant(const SceneDocument& doc, ObjID candidateId, ObjID ancestorId)
    {
        if (candidateId == 0 || ancestorId == 0) return false;
        ObjID cur = candidateId;
        for (int guard = 0; guard < 128 && cur != 0; ++guard)
        {
            if (cur == ancestorId) return true;
            const SceneObjectData* o = FindObj(doc, cur);
            if (!o) break;
            cur = o->parentId;
        }
        return false;
    }

    inline bool IsActiveInHierarchy(const SceneDocument& doc, ObjID id)
    {
        ObjID cur = id;
        for (int guard = 0; guard < 128 && cur != 0; ++guard)
        {
            const SceneObjectData* o = FindObj(doc, cur);
            if (!o || !o->active) return false;
            cur = o->parentId;
        }
        return true;
    }

    inline Mat4 GetWorldMatrix(const SceneDocument& doc, ObjID id, int depth = 0)
    {
        if (depth > 64) return Identity();
        const SceneObjectData* o = FindObj(doc, id);
        if (!o) return Identity();
        const Mat4 local = TRS(o->pos, o->rot, o->scl);
        if (o->parentId == 0) return local;
        return Mul(local, GetWorldMatrix(doc, o->parentId, depth + 1));
    }

    inline Mat4 GetWorldRotationMatrix(const SceneDocument& doc, ObjID id, int depth = 0)
    {
        if (depth > 64) return Identity();
        const SceneObjectData* o = FindObj(doc, id);
        if (!o) return Identity();
        const Mat4 localRot = RotationEulerDeg(o->rot[0], o->rot[1], o->rot[2]);
        if (o->parentId == 0) return localRot;
        return Mul(localRot, GetWorldRotationMatrix(doc, o->parentId, depth + 1));
    }

    inline Vec3 GetWorldPosition(const SceneDocument& doc, ObjID id)
    {
        const Mat4 w = GetWorldMatrix(doc, id);
        return Vec3(w.m[3][0], w.m[3][1], w.m[3][2]);
    }

    inline bool TryGetWorldPosition(const SceneDocument& doc, ObjID id,
        WorldPosition& position, int depth = 0)
    {
        if (depth > 64)
            return false;
        const SceneObjectData* object = FindObj(doc, id);
        if (!object)
            return false;
        if (object->hasWorldPosition)
        {
            if (!object->worldPosition.IsCanonical())
                return false;
            position = object->worldPosition;
            return true;
        }

        const Mat4 world = GetWorldMatrix(doc, id);
        const Vec3 worldTranslation(world.m[3][0], world.m[3][1], world.m[3][2]);
        if (object->parentId == 0)
            return WorldPosition::TryFromAbsolute(
                Vec3d(worldTranslation.x, worldTranslation.y, worldTranslation.z), position);

        WorldPosition parentPosition;
        if (!TryGetWorldPosition(doc, object->parentId, parentPosition, depth + 1))
            return false;
        const Mat4 parentWorld = GetWorldMatrix(doc, object->parentId);
        const Vec3 relativeTranslation(
            world.m[3][0] - parentWorld.m[3][0],
            world.m[3][1] - parentWorld.m[3][1],
            world.m[3][2] - parentWorld.m[3][2]);
        position = parentPosition;
        return position.AddOffset(Vec3d(relativeTranslation.x,
            relativeTranslation.y, relativeTranslation.z));
    }

    inline Vec3 GetWorldScaleApprox(const SceneDocument& doc, ObjID id)
    {
        const Mat4 w = GetWorldMatrix(doc, id);
        const float sx = Length(Vec3(w.m[0][0], w.m[0][1], w.m[0][2]));
        const float sy = Length(Vec3(w.m[1][0], w.m[1][1], w.m[1][2]));
        const float sz = Length(Vec3(w.m[2][0], w.m[2][1], w.m[2][2]));
        return Vec3(sx, sy, sz);
    }

    inline View ViewFromWorldMatrix(const Mat4& world, float fovYDeg, float nearZ, float farZ)
    {
        View v;
        v.pos = Vec3(world.m[3][0], world.m[3][1], world.m[3][2]);
        v.fwd = Normalize(TransformDir(world, Vec3(0.0f, 0.0f, 1.0f)));
        v.up = Normalize(TransformDir(world, Vec3(0.0f, 1.0f, 0.0f)));
        v.fovYDeg = fovYDeg;
        v.nearZ = nearZ;
        v.farZ = farZ;
        return v;
    }

    inline std::string MakeUniqueName(const SceneDocument& doc, const std::string& base)
    {
        auto exists = [&](const std::string& candidate)
        {
            for (const auto& o : doc.objs)
                if (o.name == candidate) return true;
            return false;
        };
        if (!exists(base)) return base;
        for (int n = 1; n < 10000; ++n)
        {
            const std::string cand = base + " (" + std::to_string(n) + ")";
            if (!exists(cand)) return cand;
        }
        return base;
    }

    // ------------------------------------------------------------------------
    //  Undo / Redo
    // ------------------------------------------------------------------------
    inline void PushUndo(SceneDocument& doc, const char* label)
    {
        constexpr size_t kMaxUndo = 64;
        SceneSnapshot snap;
        snap.label = label ? label : "Edit";
        snap.objs = doc.objs;
        snap.selectedId = doc.selectedId;
        snap.nextId = doc.nextId;
        doc.undoStack.push_back(std::move(snap));
        if (doc.undoStack.size() > kMaxUndo)
            doc.undoStack.erase(doc.undoStack.begin());
        doc.redoStack.clear();
        doc.dirty = true;
    }

    inline void PushUndoSnapshot(SceneDocument& doc, const SceneSnapshot& before)
    {
        constexpr size_t kMaxUndo = 64;
        doc.undoStack.push_back(before);
        if (doc.undoStack.size() > kMaxUndo)
            doc.undoStack.erase(doc.undoStack.begin());
        doc.redoStack.clear();
        doc.dirty = true;
    }

    inline SceneSnapshot CaptureSnapshot(const SceneDocument& doc, const char* label)
    {
        SceneSnapshot snap;
        snap.label = label ? label : "Edit";
        snap.objs = doc.objs;
        snap.selectedId = doc.selectedId;
        snap.nextId = doc.nextId;
        return snap;
    }

    inline bool PerformUndo(SceneDocument& doc, std::string* outLabel = nullptr)
    {
        if (doc.undoStack.empty()) return false;
        SceneSnapshot cur = CaptureSnapshot(doc, doc.undoStack.back().label.c_str());
        doc.redoStack.push_back(std::move(cur));

        const SceneSnapshot prev = std::move(doc.undoStack.back());
        doc.undoStack.pop_back();
        doc.objs = prev.objs;
        doc.selectedId = prev.selectedId;
        doc.nextId = prev.nextId;
        doc.dirty = true;
        if (outLabel) *outLabel = prev.label;
        return true;
    }

    inline bool PerformRedo(SceneDocument& doc, std::string* outLabel = nullptr)
    {
        if (doc.redoStack.empty()) return false;
        SceneSnapshot cur = CaptureSnapshot(doc, doc.redoStack.back().label.c_str());
        doc.undoStack.push_back(std::move(cur));

        const SceneSnapshot next = std::move(doc.redoStack.back());
        doc.redoStack.pop_back();
        doc.objs = next.objs;
        doc.selectedId = next.selectedId;
        doc.nextId = next.nextId;
        doc.dirty = true;
        if (outLabel) *outLabel = next.label;
        return true;
    }

    // ------------------------------------------------------------------------
    //  Object creation, deletion, duplication, reparenting
    // ------------------------------------------------------------------------
    inline void InitDefaultScene(SceneDocument& doc, bool withDefaultCube = true)
    {
        doc.objs.clear();
        doc.nextId = 1;
        doc.undoStack.clear();
        doc.redoStack.clear();
        doc.dirty = false;
        doc.editorCam = FlyCam();

        SceneObjectData cam;
        cam.id = doc.nextId++;
        cam.name = "MainCamera";
        cam.hasCamera = true;
        cam.pos[0] = 0.0f; cam.pos[1] = 1.5f; cam.pos[2] = -6.0f;
        cam.rot[0] = 9.5f;
        doc.objs.push_back(cam);

        SceneObjectData sun;
        sun.id = doc.nextId++;
        sun.name = "DirectionalLight";
        sun.hasLight = true;
        sun.pos[0] = 0.0f; sun.pos[1] = 3.0f; sun.pos[2] = 0.0f;
        sun.rot[0] = 50.0f; sun.rot[1] = -30.0f;
        doc.objs.push_back(sun);

        if (withDefaultCube)
        {
            SceneObjectData cube;
            cube.id = doc.nextId++;
            cube.name = "Cube";
            cube.hasMesh = true;
            cube.meshIdx = PRIM_CUBE;
            cube.pos[1] = 0.5f;
            doc.objs.push_back(cube);
            doc.selectedId = cube.id;
        }
        else
        {
            doc.selectedId = sun.id;
        }
    }

    inline SceneObjectData* CreateEmptyObject(SceneDocument& doc, const std::string& desiredName, ObjID parentId = 0)
    {
        PushUndo(doc, "Create GameObject");
        if (parentId != 0 && !FindObj(doc, parentId))
            parentId = 0;
        if (parentId != 0)
            FindObj(doc, parentId)->expanded = true;

        SceneObjectData obj;
        obj.id = doc.nextId++;
        obj.parentId = parentId;
        obj.name = MakeUniqueName(doc, desiredName);
        doc.objs.push_back(std::move(obj));
        doc.selectedId = doc.objs.back().id;
        return &doc.objs.back();
    }

    inline SceneObjectData* CreatePrimitiveObject(SceneDocument& doc, PrimitiveKind prim, ObjID parentId = 0)
    {
        const int idx = std::clamp((int)prim, 0, (int)PRIM_COUNT - 1);
        SceneObjectData* obj = CreateEmptyObject(doc, kPrimitiveNames[idx], parentId);
        obj->hasMesh = true;
        obj->meshIdx = idx;
        if (prim == PRIM_CAPSULE)
            obj->pos[1] = 1.0f;
        else if (prim == PRIM_PLANE)
            obj->pos[1] = 0.05f;
        else
            obj->pos[1] = 0.5f;

        if (parentId != 0)
        {
            const Vec3 worldPos(obj->pos[0], obj->pos[1], obj->pos[2]);
            const Vec3 localPos = InverseTransformPointAffine(GetWorldMatrix(doc, parentId), worldPos);
            obj->pos[0] = localPos.x; obj->pos[1] = localPos.y; obj->pos[2] = localPos.z;
        }
        return obj;
    }

    inline SceneObjectData* CreateLightObject(SceneDocument& doc, ObjID parentId = 0)
    {
        SceneObjectData* obj = CreateEmptyObject(doc, "Directional Light", parentId);
        obj->hasLight = true;
        obj->pos[1] = 3.0f;
        obj->rot[0] = 50.0f;
        obj->rot[1] = -30.0f;
        return obj;
    }

    inline SceneObjectData* CreateCameraObject(SceneDocument& doc, ObjID parentId = 0)
    {
        SceneObjectData* obj = CreateEmptyObject(doc, "Camera", parentId);
        obj->hasCamera = true;
        obj->pos[1] = 1.5f;
        obj->pos[2] = -6.0f;
        return obj;
    }

    inline void CollectSubtreeIDs(const SceneDocument& doc, ObjID rootId, std::vector<ObjID>& outIds)
    {
        outIds.push_back(rootId);
        for (const auto& o : doc.objs)
        {
            if (o.parentId == rootId)
                CollectSubtreeIDs(doc, o.id, outIds);
        }
    }

    inline bool DeleteObjectSubtree(SceneDocument& doc, ObjID id)
    {
        if (id == 0 || !FindObj(doc, id)) return false;
        PushUndo(doc, "Delete GameObject");

        const int oldIdx = FindObjIndex(doc, id);
        std::vector<ObjID> toRemove;
        CollectSubtreeIDs(doc, id, toRemove);

        doc.objs.erase(
            std::remove_if(doc.objs.begin(), doc.objs.end(), [&](const SceneObjectData& o)
                {
                    return std::find(toRemove.begin(), toRemove.end(), o.id) != toRemove.end();
                }),
            doc.objs.end());

        if (std::find(toRemove.begin(), toRemove.end(), doc.selectedId) != toRemove.end())
        {
            if (doc.objs.empty())
                doc.selectedId = 0;
            else
            {
                const int nextIdx = std::min(oldIdx, (int)doc.objs.size() - 1);
                doc.selectedId = doc.objs[std::max(0, nextIdx)].id;
            }
        }
        return true;
    }

    inline std::vector<SceneObjectData> CopySubtree(const SceneDocument& doc, ObjID rootId)
    {
        std::vector<SceneObjectData> out;
        std::vector<ObjID> ids;
        CollectSubtreeIDs(doc, rootId, ids);
        for (const auto& o : doc.objs)
        {
            if (std::find(ids.begin(), ids.end(), o.id) != ids.end())
                out.push_back(o);
        }
        return out;
    }

    inline ObjID PasteSubtree(SceneDocument& doc, const std::vector<SceneObjectData>& clip, ObjID targetParentId, bool offsetRoot)
    {
        if (clip.empty()) return 0;
        PushUndo(doc, "Paste / Duplicate");

        std::unordered_map<ObjID, ObjID> remap;
        for (const auto& src : clip)
            remap[src.id] = doc.nextId++;

        const ObjID srcRootId = clip.front().id;
        ObjID newRootId = 0;

        for (const auto& src : clip)
        {
            SceneObjectData copy = src;
            copy.id = remap[src.id];
            if (src.id == srcRootId)
            {
                copy.parentId = (targetParentId != 0 && FindObj(doc, targetParentId)) ? targetParentId : 0;
                copy.name = MakeUniqueName(doc, src.name);
                if (offsetRoot)
                    copy.pos[0] += 1.0f;
                newRootId = copy.id;
            }
            else
            {
                auto it = remap.find(src.parentId);
                copy.parentId = (it != remap.end()) ? it->second : newRootId;
            }
            doc.objs.push_back(std::move(copy));
        }

        if (newRootId != 0)
            doc.selectedId = newRootId;
        return newRootId;
    }

    inline ObjID DuplicateObjectSubtree(SceneDocument& doc, ObjID id)
    {
        const SceneObjectData* src = FindObj(doc, id);
        if (!src) return 0;
        const ObjID parentId = src->parentId;
        const std::vector<SceneObjectData> sub = CopySubtree(doc, id);
        return PasteSubtree(doc, sub, parentId, true);
    }

    inline bool SetParentPreserveWorld(SceneDocument& doc, ObjID childId, ObjID newParentId)
    {
        SceneObjectData* child = FindObj(doc, childId);
        if (!child) return false;
        if (child->parentId == newParentId) return false;
        if (newParentId == childId || IsDescendant(doc, newParentId, childId)) return false;
        if (newParentId != 0 && !FindObj(doc, newParentId)) return false;

        PushUndo(doc, "Reparent GameObject");

        const Vec3 oldWorldPos = GetWorldPosition(doc, childId);
        child->parentId = newParentId;
        if (newParentId != 0)
        {
            SceneObjectData* parent = FindObj(doc, newParentId);
            parent->expanded = true;
            const Vec3 newLocal = InverseTransformPointAffine(GetWorldMatrix(doc, newParentId), oldWorldPos);
            child->pos[0] = newLocal.x;
            child->pos[1] = newLocal.y;
            child->pos[2] = newLocal.z;
        }
        else
        {
            child->pos[0] = oldWorldPos.x;
            child->pos[1] = oldWorldPos.y;
            child->pos[2] = oldWorldPos.z;
        }
        return true;
    }

    inline bool MoveSiblingOrder(SceneDocument& doc, ObjID id, int dir)
    {
        const int idx = FindObjIndex(doc, id);
        if (idx < 0) return false;
        const ObjID parent = doc.objs[idx].parentId;

        int target = -1;
        if (dir < 0)
        {
            for (int i = idx - 1; i >= 0; --i)
                if (doc.objs[i].parentId == parent) { target = i; break; }
        }
        else
        {
            for (int i = idx + 1; i < (int)doc.objs.size(); ++i)
                if (doc.objs[i].parentId == parent) { target = i; break; }
        }
        if (target < 0) return false;

        PushUndo(doc, "Reorder GameObject");
        std::swap(doc.objs[idx], doc.objs[target]);
        return true;
    }

    // ------------------------------------------------------------------------
    //  Hierarchy flattened display row
    // ------------------------------------------------------------------------
    struct HierarchyRow
    {
        ObjID id = 0; // 0 = Scene root
        int level = 0;
        bool hasKids = false;
        bool expanded = true;
    };

    inline void BuildHierarchyRowsRecursive(
        const SceneDocument& doc,
        ObjID parentId,
        int level,
        const char* search,
        bool filtering,
        std::vector<HierarchyRow>& outRows)
    {
        auto containsNoCase = [](const std::string& hay, const char* needle)
        {
            const size_t n = std::strlen(needle);
            if (n == 0) return true;
            if (n > hay.size()) return false;
            for (size_t i = 0; i + n <= hay.size(); ++i)
            {
                size_t j = 0;
                while (j < n && std::tolower((unsigned char)hay[i + j]) == std::tolower((unsigned char)needle[j]))
                    ++j;
                if (j == n) return true;
            }
            return false;
        };

        for (const auto& o : doc.objs)
        {
            if (!filtering && o.parentId != parentId)
                continue;
            if (filtering && !containsNoCase(o.name, search))
                continue;

            const bool kids = !filtering && HasChildren(doc, o.id);
            outRows.push_back(HierarchyRow{ o.id, filtering ? 1 : level, kids, o.expanded });

            if (!filtering && kids && o.expanded)
                BuildHierarchyRowsRecursive(doc, o.id, level + 1, search, false, outRows);
        }
    }

    inline std::vector<HierarchyRow> BuildHierarchyRows(const SceneDocument& doc, const char* search, bool sceneRootExpanded)
    {
        std::vector<HierarchyRow> rows;
        const bool filtering = search && search[0] != 0;
        rows.push_back(HierarchyRow{ 0, 0, !doc.objs.empty(), sceneRootExpanded });
        if (sceneRootExpanded || filtering)
            BuildHierarchyRowsRecursive(doc, 0, 1, search ? search : "", filtering, rows);
        return rows;
    }

    // ------------------------------------------------------------------------
    //  Scene directory & .scene serialization (Milestones 16 & 17)
    // ------------------------------------------------------------------------
    inline std::string EscapeSceneStr(const std::string& s)
    {
        std::string out;
        out.reserve(s.size() + 4);
        for (char ch : s)
        {
            if (ch == '\\') out += "\\\\";
            else if (ch == '"') out += "\\\"";
            else if (ch == '\n') out += "\\n";
            else if (ch == '\r') {}
            else out += ch;
        }
        return out;
    }

    inline std::string UnescapeSceneStr(const std::string& s)
    {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '\\' && i + 1 < s.size())
            {
                char nx = s[++i];
                if (nx == 'n') out += '\n';
                else out += nx;
            }
            else
            {
                out += s[i];
            }
        }
        return out;
    }

    inline std::string ResolveScenesDirectory()
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path cwd = fs::current_path(ec);
        fs::path candidate = cwd / "Scenes";
        if (fs::exists(cwd.parent_path() / "OblivionEngine.slnx", ec))
            candidate = cwd.parent_path() / "Scenes";
        else if (cwd.filename() == "Debug" || cwd.filename() == "Release")
        {
            if (fs::exists(cwd.parent_path().parent_path() / "OblivionEngine.slnx", ec))
                candidate = cwd.parent_path().parent_path() / "Scenes";
        }
        fs::create_directories(candidate, ec);
        return candidate.string();
    }

    inline std::string SceneDisplayNameFromPath(const std::string& path)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path p(path);
        std::string stem = p.stem().string();
        return stem.empty() ? "Untitled" : stem;
    }

    inline std::vector<std::string> ScanSceneFiles(const std::string& dir)
    {
        namespace fs = std::filesystem;
        std::vector<std::string> files;
        std::error_code ec;
        if (!fs::exists(dir, ec)) return files;
        for (const auto& entry : fs::directory_iterator(dir, ec))
        {
            if (!entry.is_regular_file(ec)) continue;
            if (entry.path().extension() == ".scene")
                files.push_back(entry.path().string());
        }
        std::sort(files.begin(), files.end());
        return files;
    }

    inline bool SaveSceneFile(SceneDocument& doc, const std::string& path)
    {
        if (doc.editorCam.hasWorldPosition && !doc.editorCam.worldPosition.IsCanonical())
            return false;
        for (const auto& object : doc.objs)
            if (object.hasWorldPosition &&
                (object.parentId != 0 || !object.worldPosition.IsCanonical()))
                return false;

        std::ofstream f(path, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return false;

        const Vec3 savedCameraPos = doc.editorCam.hasWorldPosition
            ? Vec3(static_cast<float>(doc.editorCam.worldPosition.local.x),
                static_cast<float>(doc.editorCam.worldPosition.local.y),
                static_cast<float>(doc.editorCam.worldPosition.local.z))
            : doc.editorCam.pos;
        f << "OBLIVION_SCENE 4\n";
        f << "nextId " << doc.nextId << "\n";
        f << "selectedId " << doc.selectedId << "\n";
        f << "editorCam " << savedCameraPos.x << " " << savedCameraPos.y << " " << savedCameraPos.z
          << " " << doc.editorCam.yaw << " " << doc.editorCam.pitch << " " << doc.editorCam.speed << "\n";
        if (doc.editorCam.hasWorldPosition)
        {
            f << "editorCamWorldPosition " << doc.editorCam.worldPosition.regionX << " "
              << doc.editorCam.worldPosition.regionY << " " << doc.editorCam.worldPosition.regionZ << " "
              << std::setprecision(std::numeric_limits<double>::max_digits10)
              << doc.editorCam.worldPosition.local.x << " " << doc.editorCam.worldPosition.local.y << " "
              << doc.editorCam.worldPosition.local.z << std::setprecision(6) << "\n";
        }

        for (const auto& o : doc.objs)
        {
            f << "OBJECT\n";
            f << "id " << o.id << "\n";
            f << "parentId " << o.parentId << "\n";
            f << "name \"" << EscapeSceneStr(o.name) << "\"\n";
            f << "active " << (o.active ? 1 : 0) << "\n";
            f << "expanded " << (o.expanded ? 1 : 0) << "\n";
            f << "pos " << o.pos[0] << " " << o.pos[1] << " " << o.pos[2] << "\n";
            if (o.hasWorldPosition)
            {
                f << "worldPosition " << o.worldPosition.regionX << " "
                  << o.worldPosition.regionY << " " << o.worldPosition.regionZ << " "
                  << std::setprecision(std::numeric_limits<double>::max_digits10)
                  << o.worldPosition.local.x << " " << o.worldPosition.local.y << " "
                  << o.worldPosition.local.z << std::setprecision(6) << "\n";
            }
            f << "rot " << o.rot[0] << " " << o.rot[1] << " " << o.rot[2] << "\n";
            f << "scl " << o.scl[0] << " " << o.scl[1] << " " << o.scl[2] << "\n";
            f << "hasCamera " << (o.hasCamera ? 1 : 0) << " " << o.fov << " " << o.nearClip << " " << o.farClip << "\n";
            f << "hasLight " << (o.hasLight ? 1 : 0) << " " << o.lightType << " "
              << o.lightColor[0] << " " << o.lightColor[1] << " " << o.lightColor[2] << " " << o.intensity << "\n";
            f << "hasMesh " << (o.hasMesh ? 1 : 0) << " " << o.meshIdx << " " << o.matIdx << " "
              << o.meshColor[0] << " " << o.meshColor[1] << " " << o.meshColor[2] << " "
              << (o.cast ? 1 : 0) << " " << (o.recv ? 1 : 0) << "\n";
            f << "meshAssetPath \"" << EscapeSceneStr(o.meshAssetPath) << "\"\n";
            f << "materialTexturePath \"" << EscapeSceneStr(o.materialTexturePath) << "\"\n";
            f << "materialNormalPath \"" << EscapeSceneStr(o.materialNormalPath) << "\"\n";
            f << "materialRoughnessPath \"" << EscapeSceneStr(o.materialRoughnessPath) << "\"\n";
            f << "materialMetallicPath \"" << EscapeSceneStr(o.materialMetallicPath) << "\"\n";
            f << "materialAOPath \"" << EscapeSceneStr(o.materialAOPath) << "\"\n";
            f << "materialEmissivePath \"" << EscapeSceneStr(o.materialEmissivePath) << "\"\n";
            f << "materialOpacityPath \"" << EscapeSceneStr(o.materialOpacityPath) << "\"\n";
            f << "materialFactors " << o.materialRoughness << " " << o.materialMetallic << " " << o.materialAO
              << " " << o.materialNormalScale << " " << o.materialEmissive << "\n";
            const float meshOpacity = std::isfinite(o.meshOpacity)
                ? std::clamp(o.meshOpacity, 0.0f, 1.0f) : 1.0f;
            f << "meshOpacity " << meshOpacity << "\n";
            const float alphaCutoff = std::isfinite(o.alphaCutoff)
                ? std::clamp(o.alphaCutoff, 0.0f, 1.0f) : 0.0f;
            f << "alphaCutoff " << alphaCutoff << "\n";
            f << "hasPhysicsBody " << (o.hasPhysicsBody ? 1 : 0) << " " << o.physicsBodyType << " "
              << o.physicsMass << " " << (o.physicsUseGravity ? 1 : 0) << " "
              << o.physicsGravityScale << " " << o.physicsLinearDamping << " " << o.physicsRestitution << "\n";
            f << "hasCollider " << (o.hasCollider ? 1 : 0) << " " << o.colliderShape << " "
              << o.colliderHalfExtents[0] << " " << o.colliderHalfExtents[1] << " " << o.colliderHalfExtents[2] << " "
              << o.colliderRadius << " " << o.colliderCapsuleHalfHeight << " " << (o.colliderIsTrigger ? 1 : 0) << "\n";
            f << "END_OBJECT\n";
        }

        doc.filePath = path;
        doc.name = SceneDisplayNameFromPath(path);
        doc.dirty = false;
        return f.good();
    }

    inline bool LoadSceneFile(SceneDocument& doc, const std::string& path)
    {
        std::ifstream f(path);
        if (!f.is_open()) return false;

        std::string header;
        std::getline(f, header);
        std::istringstream headerStream(header);
        std::string sceneMagic;
        int sceneVersion = 0;
        if (!(headerStream >> sceneMagic >> sceneVersion) || sceneMagic != "OBLIVION_SCENE" ||
            sceneVersion < 1 || sceneVersion > 4)
            return false;

        SceneDocument loaded;
        loaded.filePath = path;
        loaded.name = SceneDisplayNameFromPath(path);
        loaded.dirty = false;

        bool inObj = false;
        bool invalidWorldPosition = false;
        SceneObjectData cur;
        std::string line;
        while (std::getline(f, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;

            std::istringstream iss(line);
            std::string key;
            iss >> key;

            if (!inObj)
            {
                if (key == "nextId") iss >> loaded.nextId;
                else if (key == "selectedId") iss >> loaded.selectedId;
                else if (key == "editorCam")
                {
                    iss >> loaded.editorCam.pos.x >> loaded.editorCam.pos.y >> loaded.editorCam.pos.z
                        >> loaded.editorCam.yaw >> loaded.editorCam.pitch >> loaded.editorCam.speed;
                }
                else if (key == "editorCamWorldPosition" && sceneVersion >= 3)
                {
                    int64_t regionX = 0, regionY = 0, regionZ = 0;
                    Vec3d local;
                    if (!(iss >> regionX >> regionY >> regionZ >> local.x >> local.y >> local.z) ||
                        !loaded.editorCam.worldPosition.SetRegionOffset(regionX, regionY, regionZ, local))
                    {
                        invalidWorldPosition = true;
                    }
                    else
                    {
                        loaded.editorCam.hasWorldPosition = true;
                        loaded.editorCam.pos = Vec3(
                            static_cast<float>(local.x), static_cast<float>(local.y),
                            static_cast<float>(local.z));
                    }
                }
                else if (key == "OBJECT")
                {
                    inObj = true;
                    cur = SceneObjectData();
                }
            }
            else
            {
                if (key == "END_OBJECT")
                {
                    if (cur.id != 0)
                    {
                        if (cur.hasWorldPosition && cur.parentId != 0)
                            invalidWorldPosition = true;
                        if (cur.hasWorldPosition && cur.parentId == 0)
                        {
                            cur.pos[0] = static_cast<float>(cur.worldPosition.local.x);
                            cur.pos[1] = static_cast<float>(cur.worldPosition.local.y);
                            cur.pos[2] = static_cast<float>(cur.worldPosition.local.z);
                        }
                        loaded.objs.push_back(cur);
                        if (cur.id >= loaded.nextId) loaded.nextId = cur.id + 1;
                    }
                    inObj = false;
                }
                else if (key == "id") iss >> cur.id;
                else if (key == "parentId") iss >> cur.parentId;
                else if (key == "name")
                {
                    const size_t q1 = line.find('"');
                    const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1)
                        cur.name = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "active") { int v = 1; iss >> v; cur.active = (v != 0); }
                else if (key == "expanded") { int v = 1; iss >> v; cur.expanded = (v != 0); }
                else if (key == "pos") iss >> cur.pos[0] >> cur.pos[1] >> cur.pos[2];
                else if (key == "worldPosition" && sceneVersion >= 3)
                {
                    int64_t regionX = 0, regionY = 0, regionZ = 0;
                    Vec3d local;
                    if (!(iss >> regionX >> regionY >> regionZ >> local.x >> local.y >> local.z) ||
                        !cur.worldPosition.SetRegionOffset(regionX, regionY, regionZ, local))
                    {
                        invalidWorldPosition = true;
                    }
                    else
                    {
                        cur.hasWorldPosition = true;
                    }
                }
                else if (key == "rot") iss >> cur.rot[0] >> cur.rot[1] >> cur.rot[2];
                else if (key == "scl") iss >> cur.scl[0] >> cur.scl[1] >> cur.scl[2];
                else if (key == "hasCamera")
                {
                    int v = 0;
                    iss >> v >> cur.fov >> cur.nearClip >> cur.farClip;
                    cur.hasCamera = (v != 0);
                }
                else if (key == "hasLight")
                {
                    int v = 0;
                    iss >> v >> cur.lightType >> cur.lightColor[0] >> cur.lightColor[1] >> cur.lightColor[2] >> cur.intensity;
                    cur.hasLight = (v != 0);
                }
                else if (key == "hasMesh")
                {
                    int v = 0, c = 1, r = 1;
                    iss >> v >> cur.meshIdx >> cur.matIdx >> cur.meshColor[0] >> cur.meshColor[1] >> cur.meshColor[2] >> c >> r;
                    cur.hasMesh = (v != 0);
                    cur.meshIdx = std::clamp(cur.meshIdx, 0, (int)PRIM_COUNT - 1);
                    cur.cast = (c != 0);
                    cur.recv = (r != 0);
                }
                else if (key == "meshAssetPath")
                {
                    const size_t q1 = line.find('"');
                    const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1)
                        cur.meshAssetPath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialTexturePath")
                {
                    const size_t q1 = line.find('"');
                    const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1)
                        cur.materialTexturePath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialNormalPath")
                {
                    const size_t q1 = line.find('"'); const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1) cur.materialNormalPath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialRoughnessPath")
                {
                    const size_t q1 = line.find('"'); const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1) cur.materialRoughnessPath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialMetallicPath")
                {
                    const size_t q1 = line.find('"'); const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1) cur.materialMetallicPath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialAOPath")
                {
                    const size_t q1 = line.find('"'); const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1) cur.materialAOPath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialEmissivePath")
                {
                    const size_t q1 = line.find('"'); const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1) cur.materialEmissivePath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialOpacityPath")
                {
                    const size_t q1 = line.find('"'); const size_t q2 = line.rfind('"');
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1) cur.materialOpacityPath = UnescapeSceneStr(line.substr(q1 + 1, q2 - q1 - 1));
                }
                else if (key == "materialFactors")
                {
                    iss >> cur.materialRoughness >> cur.materialMetallic >> cur.materialAO >> cur.materialNormalScale >> cur.materialEmissive;
                    if (!std::isfinite(cur.materialRoughness)) cur.materialRoughness = 1.0f;
                    if (!std::isfinite(cur.materialMetallic)) cur.materialMetallic = 0.0f;
                    if (!std::isfinite(cur.materialAO)) cur.materialAO = 1.0f;
                    if (!std::isfinite(cur.materialNormalScale)) cur.materialNormalScale = 1.0f;
                    if (!std::isfinite(cur.materialEmissive)) cur.materialEmissive = 0.0f;
                    cur.materialRoughness = std::clamp(cur.materialRoughness, 0.0f, 4.0f);
                    cur.materialMetallic = std::clamp(cur.materialMetallic, 0.0f, 1.0f);
                    cur.materialAO = std::clamp(cur.materialAO, 0.0f, 2.0f);
                    cur.materialNormalScale = std::clamp(cur.materialNormalScale, 0.0f, 4.0f);
                    cur.materialEmissive = std::clamp(cur.materialEmissive, 0.0f, 64.0f);
                }
                else if (key == "meshOpacity")
                {
                    float opacity = 1.0f;
                    if (iss >> opacity && std::isfinite(opacity))
                        cur.meshOpacity = std::clamp(opacity, 0.0f, 1.0f);
                }
                else if (key == "alphaCutoff")
                {
                    float cutoff = 0.0f;
                    if (iss >> cutoff && std::isfinite(cutoff))
                        cur.alphaCutoff = std::clamp(cutoff, 0.0f, 1.0f);
                }
                else if (key == "hasPhysicsBody")
                {
                    int v = 0, useGravity = 1;
                    iss >> v >> cur.physicsBodyType >> cur.physicsMass >> useGravity
                        >> cur.physicsGravityScale >> cur.physicsLinearDamping >> cur.physicsRestitution;
                    cur.hasPhysicsBody = (v != 0);
                    cur.physicsBodyType = std::clamp(cur.physicsBodyType, 0, 2);
                    if (!std::isfinite(cur.physicsMass) || cur.physicsMass <= 0.0f) cur.physicsMass = 1.0f;
                    cur.physicsUseGravity = (useGravity != 0);
                    if (!std::isfinite(cur.physicsGravityScale)) cur.physicsGravityScale = 1.0f;
                    if (!std::isfinite(cur.physicsLinearDamping) || cur.physicsLinearDamping < 0.0f) cur.physicsLinearDamping = 0.0f;
                    if (!std::isfinite(cur.physicsRestitution)) cur.physicsRestitution = 0.0f;
                    cur.physicsRestitution = std::clamp(cur.physicsRestitution, 0.0f, 1.0f);
                }
                else if (key == "hasCollider")
                {
                    int v = 0, trigger = 0;
                    iss >> v >> cur.colliderShape
                        >> cur.colliderHalfExtents[0] >> cur.colliderHalfExtents[1] >> cur.colliderHalfExtents[2]
                        >> cur.colliderRadius >> cur.colliderCapsuleHalfHeight >> trigger;
                    cur.hasCollider = (v != 0);
                    cur.colliderShape = std::clamp(cur.colliderShape, 0, 2);
                    for (int i = 0; i < 3; ++i)
                    {
                        if (!std::isfinite(cur.colliderHalfExtents[i]) || cur.colliderHalfExtents[i] <= 0.0f)
                            cur.colliderHalfExtents[i] = 0.5f;
                    }
                    if (!std::isfinite(cur.colliderRadius) || cur.colliderRadius <= 0.0f) cur.colliderRadius = 0.5f;
                    if (!std::isfinite(cur.colliderCapsuleHalfHeight) || cur.colliderCapsuleHalfHeight < 0.0f)
                        cur.colliderCapsuleHalfHeight = 0.5f;
                    cur.colliderIsTrigger = (trigger != 0);
                }
            }
        }

        if (loaded.editorCam.hasWorldPosition)
        {
            loaded.editorCam.pos = Vec3(
                static_cast<float>(loaded.editorCam.worldPosition.local.x),
                static_cast<float>(loaded.editorCam.worldPosition.local.y),
                static_cast<float>(loaded.editorCam.worldPosition.local.z));
        }

        if (invalidWorldPosition)
            return false;

        if (loaded.selectedId != 0 && !FindObj(loaded, loaded.selectedId))
            loaded.selectedId = loaded.objs.empty() ? 0 : loaded.objs.front().id;

        doc = std::move(loaded);
        return true;
    }
} // namespace ob




