#pragma once

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

namespace ob
{
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kDeg2Rad = kPi / 180.0f;

    // ----------------------------------------------------------------------------
    //  Vec3
    // ----------------------------------------------------------------------------
    struct Vec3
    {
        float x, y, z;
        Vec3() : x(0), y(0), z(0) {}
        Vec3(float X, float Y, float Z) : x(X), y(Y), z(Z) {}
    };

    // Absolute world coordinates stay in double precision until the renderer
    // subtracts the active world's origin and converts the local result to Vec3.
    struct Vec3d
    {
        double x, y, z;
        Vec3d() : x(0.0), y(0.0), z(0.0) {}
        Vec3d(double X, double Y, double Z) : x(X), y(Y), z(Z) {}
    };

    // Stable large-world coordinates. Each axis is represented by an integer
    // region and a canonical local offset in [0, kRegionSize). Keeping the
    // small offset separate avoids losing sub-metre precision when absolute
    // coordinates become too large for a single double to represent them.
    struct WorldPosition
    {
        static constexpr double kRegionSize = 65536.0;

        int64_t regionX = 0, regionY = 0, regionZ = 0;
        Vec3d local;

        static bool TryFromAbsolute(const Vec3d& absolute, WorldPosition& result)
        {
            return result.SetRegionOffset(0, 0, 0, absolute);
        }

        bool SetRegionOffset(int64_t x, int64_t y, int64_t z, const Vec3d& offset)
        {
            WorldPosition candidate;
            candidate.regionX = x;
            candidate.regionY = y;
            candidate.regionZ = z;
            candidate.local = offset;
            if (!NormalizeAxis(candidate.regionX, candidate.local.x) ||
                !NormalizeAxis(candidate.regionY, candidate.local.y) ||
                !NormalizeAxis(candidate.regionZ, candidate.local.z))
                return false;
            *this = candidate;
            return true;
        }

        bool AddOffset(const Vec3d& delta)
        {
            if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z))
                return false;
            return SetRegionOffset(regionX, regionY, regionZ,
                Vec3d(local.x + delta.x, local.y + delta.y, local.z + delta.z));
        }

        bool IsCanonical() const
        {
            return std::isfinite(local.x) && std::isfinite(local.y) && std::isfinite(local.z) &&
                local.x >= 0.0 && local.x < kRegionSize &&
                local.y >= 0.0 && local.y < kRegionSize &&
                local.z >= 0.0 && local.z < kRegionSize;
        }

        // Returns position - origin without first combining either into a
        // lossy absolute double coordinate.
        bool TryDeltaFrom(const WorldPosition& origin, Vec3d& delta) const
        {
            const long double dx = RegionDifference(regionX, origin.regionX) * kRegionSize +
                (static_cast<long double>(local.x) - origin.local.x);
            const long double dy = RegionDifference(regionY, origin.regionY) * kRegionSize +
                (static_cast<long double>(local.y) - origin.local.y);
            const long double dz = RegionDifference(regionZ, origin.regionZ) * kRegionSize +
                (static_cast<long double>(local.z) - origin.local.z);
            const long double maxDouble = (std::numeric_limits<double>::max)();
            if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz) ||
                std::abs(dx) > maxDouble || std::abs(dy) > maxDouble || std::abs(dz) > maxDouble)
                return false;
            delta = Vec3d(static_cast<double>(dx), static_cast<double>(dy), static_cast<double>(dz));
            return std::isfinite(delta.x) && std::isfinite(delta.y) && std::isfinite(delta.z);
        }

        bool TryDeltaFromFloat(const WorldPosition& origin, Vec3& delta) const
        {
            Vec3d preciseDelta;
            if (!TryDeltaFrom(origin, preciseDelta))
                return false;

            const double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
            if (std::abs(preciseDelta.x) > maxFloat ||
                std::abs(preciseDelta.y) > maxFloat ||
                std::abs(preciseDelta.z) > maxFloat)
                return false;

            const Vec3 candidate(static_cast<float>(preciseDelta.x),
                static_cast<float>(preciseDelta.y), static_cast<float>(preciseDelta.z));
            if (!std::isfinite(candidate.x) || !std::isfinite(candidate.y) ||
                !std::isfinite(candidate.z))
                return false;
            delta = candidate;
            return true;
        }

        Vec3d ToAbsoluteApproximate() const
        {
            return Vec3d(static_cast<double>(regionX) * kRegionSize + local.x,
                static_cast<double>(regionY) * kRegionSize + local.y,
                static_cast<double>(regionZ) * kRegionSize + local.z);
        }

    private:
        static long double RegionDifference(int64_t a, int64_t b)
        {
            // Unsigned subtraction is well-defined modulo 2^64 and preserves
            // the exact distance even when the signed regions straddle zero.
            if (a >= b)
                return static_cast<long double>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
            return -static_cast<long double>(static_cast<uint64_t>(b) - static_cast<uint64_t>(a));
        }

        static bool NormalizeAxis(int64_t& region, double& offset)
        {
            if (!std::isfinite(offset)) return false;
            const double carryValue = std::floor(offset / kRegionSize);
            const long double carryWide = static_cast<long double>(carryValue);
            const long double minRegion = static_cast<long double>((std::numeric_limits<int64_t>::min)());
            const long double maxRegionExclusive = -minRegion;
            // Beyond 2^53 regions a double offset cannot identify each region.
            constexpr double maxExactlyRepresentedInteger = 9007199254740992.0;
            if (!std::isfinite(carryValue) || std::abs(carryValue) > maxExactlyRepresentedInteger ||
                carryWide < minRegion || carryWide >= maxRegionExclusive)
                return false;

            const int64_t carry = static_cast<int64_t>(carryValue);
            const int64_t minValue = (std::numeric_limits<int64_t>::min)();
            const int64_t maxValue = (std::numeric_limits<int64_t>::max)();
            if ((carry > 0 && region > maxValue - carry) ||
                (carry < 0 && region < minValue - carry))
                return false;

            region += carry;
            offset -= carryValue * kRegionSize;
            if (offset < 0.0)
            {
                if (region == minValue) return false;
                --region;
                offset += kRegionSize;
            }
            else if (offset >= kRegionSize)
            {
                if (region == maxValue) return false;
                ++region;
                offset -= kRegionSize;
            }
            return std::isfinite(offset) && offset >= 0.0 && offset < kRegionSize;
        }
    };

    // ----------------------------------------------------------------------------
    //  Vec4
    // ----------------------------------------------------------------------------
    struct Vec4
    {
        float x, y, z, w;
        Vec4() : x(0), y(0), z(0), w(0) {}
        Vec4(float X, float Y, float Z, float W) : x(X), y(Y), z(Z), w(W) {}
        Vec4(const Vec3& v, float W) : x(v.x), y(v.y), z(v.z), w(W) {}
    };
    inline Vec4 operator+(const Vec4& a, const Vec4& b) { return Vec4(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); }
    inline Vec4 operator-(const Vec4& a, const Vec4& b) { return Vec4(a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w); }
    inline Vec4 operator*(const Vec4& a, float s) { return Vec4(a.x * s, a.y * s, a.z * s, a.w * s); }
    inline Vec4 operator*(float s, const Vec4& a) { return Vec4(a.x * s, a.y * s, a.z * s, a.w * s); }
    inline float Dot(const Vec4& a, const Vec4& b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
    inline float Length(const Vec4& a) { return std::sqrt(Dot(a, a)); }
    inline Vec4 Normalize(const Vec4& a)
    {
        const float l = Length(a);
        return l > 1e-20f ? a * (1.0f / l) : a;
    }
    // Plane equations are normalized by the length of their normal only. The
    // distance term is an offset and must not affect sphere-distance tests.
    inline Vec4 NormalizePlane(const Vec4& plane)
    {
        const float normalLength = std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z);
        return normalLength > 1e-20f ? plane * (1.0f / normalLength) : plane;
    }
    inline Vec3  operator+(const Vec3& a, const Vec3& b) { return Vec3(a.x + b.x, a.y + b.y, a.z + b.z); }
    inline Vec3  operator-(const Vec3& a, const Vec3& b) { return Vec3(a.x - b.x, a.y - b.y, a.z - b.z); }
    inline Vec3  operator*(const Vec3& a, float s) { return Vec3(a.x * s, a.y * s, a.z * s); }
    inline Vec3  operator*(float s, const Vec3& a) { return Vec3(a.x * s, a.y * s, a.z * s); }
    inline Vec3  operator-(const Vec3& a) { return Vec3(-a.x, -a.y, -a.z); }
    inline float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    inline Vec3  Cross(const Vec3& a, const Vec3& b)
    {
        return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
    }
    inline float Length(const Vec3& a) { return std::sqrt(Dot(a, a)); }
    inline Vec3  Normalize(const Vec3& a)
    {
        const float l = Length(a);
        return l > 1e-20f ? a * (1.0f / l) : a;
    }

    // ----------------------------------------------------------------------------
    //  Mat4  (row-major, row-vector convention)
    // ----------------------------------------------------------------------------
    struct Mat4
    {
        float m[4][4];
    };

    inline Mat4 Identity()
    {
        Mat4 r = {};
        r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0f;
        return r;
    }

    // result = a * b  (a is applied first)
    inline Mat4 Mul(const Mat4& a, const Mat4& b)
    {
        Mat4 r;
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
            {
                float s = 0.0f;
                for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j];
                r.m[i][j] = s;
            }
        return r;
    }

    inline Mat4 Translation(float x, float y, float z)
    {
        Mat4 r = Identity();
        r.m[3][0] = x; r.m[3][1] = y; r.m[3][2] = z;
        return r;
    }
    inline Mat4 ScaleM(float x, float y, float z)
    {
        Mat4 r = Identity();
        r.m[0][0] = x; r.m[1][1] = y; r.m[2][2] = z;
        return r;
    }
    // Positive X rotation tilts the forward vector DOWN (like Unity / Unreal pitch).
    inline Mat4 RotationX(float rad)
    {
        const float c = std::cos(rad), s = std::sin(rad);
        Mat4 r = Identity();
        r.m[1][1] = c;  r.m[1][2] = s;
        r.m[2][1] = -s; r.m[2][2] = c;
        return r;
    }
    // Positive Y rotation turns +Z toward +X (yaw to the right).
    inline Mat4 RotationY(float rad)
    {
        const float c = std::cos(rad), s = std::sin(rad);
        Mat4 r = Identity();
        r.m[0][0] = c;  r.m[0][2] = -s;
        r.m[2][0] = s;  r.m[2][2] = c;
        return r;
    }
    inline Mat4 RotationZ(float rad)
    {
        const float c = std::cos(rad), s = std::sin(rad);
        Mat4 r = Identity();
        r.m[0][0] = c;  r.m[0][1] = s;
        r.m[1][0] = -s; r.m[1][1] = c;
        return r;
    }
    // Editor Euler angles in degrees. Order: Z (roll), then X (pitch), then Y (yaw) - same as Unity.
    inline Mat4 RotationEulerDeg(float rx, float ry, float rz)
    {
        return Mul(RotationZ(rz * kDeg2Rad), Mul(RotationX(rx * kDeg2Rad), RotationY(ry * kDeg2Rad)));
    }
    // scale -> rotate -> translate
    inline Mat4 TRS(const float pos[3], const float rotDeg[3], const float scl[3])
    {
        return Mul(Mul(ScaleM(scl[0], scl[1], scl[2]), RotationEulerDeg(rotDeg[0], rotDeg[1], rotDeg[2])),
            Translation(pos[0], pos[1], pos[2]));
    }

    inline Vec3 TransformDir(const Mat4& M, const Vec3& v)
    {
        return Vec3(v.x * M.m[0][0] + v.y * M.m[1][0] + v.z * M.m[2][0],
            v.x * M.m[0][1] + v.y * M.m[1][1] + v.z * M.m[2][1],
            v.x * M.m[0][2] + v.y * M.m[1][2] + v.z * M.m[2][2]);
    }
    inline Vec3 TransformPoint(const Mat4& M, const Vec3& p)
    {
        return TransformDir(M, p) + Vec3(M.m[3][0], M.m[3][1], M.m[3][2]);
    }

    // Matrix for transforming normals (inverse-transpose of the upper 3x3), valid for
    // non-uniform scale.  Use as  n' = normalize(n * NormalMatrix(world)).
    inline Mat4 NormalMatrix(const Mat4& w)
    {
        const float a = w.m[0][0], b = w.m[0][1], c = w.m[0][2];
        const float d = w.m[1][0], e = w.m[1][1], f = w.m[1][2];
        const float g = w.m[2][0], h = w.m[2][1], i = w.m[2][2];
        const float cof00 = (e * i - f * h), cof01 = -(d * i - f * g), cof02 = (d * h - e * g);
        const float cof10 = -(b * i - c * h), cof11 = (a * i - c * g), cof12 = -(a * h - b * g);
        const float cof20 = (b * f - c * e), cof21 = -(a * f - c * d), cof22 = (a * e - b * d);
        const float det = a * cof00 + b * cof01 + c * cof02;
        const float inv = std::fabs(det) > 1e-12f ? 1.0f / det : 0.0f;
        Mat4 r = Identity();
        r.m[0][0] = cof00 * inv; r.m[0][1] = cof01 * inv; r.m[0][2] = cof02 * inv;
        r.m[1][0] = cof10 * inv; r.m[1][1] = cof11 * inv; r.m[1][2] = cof12 * inv;
        r.m[2][0] = cof20 * inv; r.m[2][1] = cof21 * inv; r.m[2][2] = cof22 * inv;
        return r;
    }

    // ----------------------------------------------------------------------------
    //  View / projection
    // ----------------------------------------------------------------------------
    inline Mat4 LookToLH(const Vec3& eye, const Vec3& dir, const Vec3& up)
    {
        const Vec3 z = Normalize(dir);
        const Vec3 x = Normalize(Cross(up, z));
        const Vec3 y = Cross(z, x);
        Mat4 r = Identity();
        r.m[0][0] = x.x; r.m[0][1] = y.x; r.m[0][2] = z.x;
        r.m[1][0] = x.y; r.m[1][1] = y.y; r.m[1][2] = z.y;
        r.m[2][0] = x.z; r.m[2][1] = y.z; r.m[2][2] = z.z;
        r.m[3][0] = -Dot(x, eye); r.m[3][1] = -Dot(y, eye); r.m[3][2] = -Dot(z, eye);
        return r;
    }

    // Reverse-Z perspective: depth = 1 at the near plane, 0 at the far plane.
    //   depth(z) = (A*z + B) / z   with  A = -n/(f-n),  B = n*f/(f-n)
    inline Mat4 PerspectiveReverseZLH(float fovYRad, float aspect, float nearZ, float farZ)
    {
        const float h = 1.0f / std::tan(fovYRad * 0.5f);
        const float w = h / aspect;
        Mat4 r = {};
        r.m[0][0] = w;
        r.m[1][1] = h;
        r.m[2][2] = -nearZ / (farZ - nearZ);
        r.m[2][3] = 1.0f;
        r.m[3][2] = nearZ * farZ / (farZ - nearZ);
        return r;
    }

    // Reverse-Z orthographic projection: depth = 1 at nearZ and 0 at farZ.
    // The row-vector layout matches LookToLH and the perspective helper above.
    inline Mat4 OrthographicReverseZLH(float width, float height, float nearZ, float farZ)
    {
        width = (std::max)(width, 1e-4f);
        height = (std::max)(height, 1e-4f);
        nearZ = (std::max)(nearZ, 0.0f);
        farZ = (std::max)(farZ, nearZ + 1e-4f);

        Mat4 r = {};
        r.m[0][0] = 2.0f / width;
        r.m[1][1] = 2.0f / height;
        r.m[2][2] = -1.0f / (farZ - nearZ);
        r.m[3][2] = farZ / (farZ - nearZ);
        r.m[3][3] = 1.0f;
        return r;
    }

    // A camera description (position + orientation + lens).
    struct View
    {
        Vec3  pos;
        Vec3d absolutePosition;
        bool  hasAbsolutePosition = false;
        WorldPosition worldPosition;
        bool  hasWorldPosition = false;
        // Optional editor-grid anchor, expressed in the same camera-relative
        // frame as scene objects when the camera uses exact world coordinates.
        Vec3 sceneGridAnchor;
        Vec3 sceneGridAxes;
        bool hasSceneGridAnchor = false;
        Vec3  fwd = Vec3(0, 0, 1);
        Vec3  up = Vec3(0, 1, 0);
        float fovYDeg = 60.0f, nearZ = 0.3f, farZ = 3000.0f;

        void SetAbsolutePosition(const Vec3d& position)
        {
            absolutePosition = position;
            hasAbsolutePosition = true;
            hasWorldPosition = WorldPosition::TryFromAbsolute(position, worldPosition);
        }
        void SetWorldPosition(const WorldPosition& position)
        {
            worldPosition = position;
            absolutePosition = position.ToAbsoluteApproximate();
            hasAbsolutePosition = true;
            hasWorldPosition = true;
        }
        void UseLocalPosition() { hasAbsolutePosition = false; hasWorldPosition = false; }

        Mat4 ViewMatrix() const { return LookToLH(pos, fwd, up); }
        Mat4 Proj(float aspect) const { return PerspectiveReverseZLH(fovYDeg * kDeg2Rad, aspect, nearZ, farZ); }
        Vec3 Forward() const { return Normalize(fwd); }
        Vec3 Right() const { return Normalize(Cross(up, Forward())); }
        Vec3 Up() const { return Cross(Forward(), Right()); }
    };

    // View from an editor transform (position + Euler degrees), e.g. the MainCamera object.
    inline View ViewFromTransform(const float pos[3], const float rotDeg[3], float fovYDeg, float nearZ, float farZ)
    {
        const Mat4 R = RotationEulerDeg(rotDeg[0], rotDeg[1], rotDeg[2]);
        View v;
        v.pos = Vec3(pos[0], pos[1], pos[2]);
        v.fwd = TransformDir(R, Vec3(0, 0, 1));
        v.up = TransformDir(R, Vec3(0, 1, 0));
        v.fovYDeg = fovYDeg; v.nearZ = nearZ; v.farZ = farZ;
        return v;
    }

    // Free-fly editor camera (yaw / pitch in radians)
    struct FlyCam
    {
        Vec3  pos = Vec3(5.0f, 3.5f, -8.0f);
        WorldPosition worldPosition;
        bool hasWorldPosition = false;
        float yaw = -0.5586f, pitch = -0.308f;
        float speed = 8.0f;

        Vec3 Forward() const
        {
            return Vec3(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
        }
        Vec3 Right() const { return Vec3(std::cos(yaw), 0.0f, -std::sin(yaw)); }
        bool Translate(const Vec3d& delta)
        {
            if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z))
                return false;

            const double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
            const double x = static_cast<double>(pos.x) + delta.x;
            const double y = static_cast<double>(pos.y) + delta.y;
            const double z = static_cast<double>(pos.z) + delta.z;
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                std::abs(x) > maxFloat || std::abs(y) > maxFloat || std::abs(z) > maxFloat)
                return false;

            WorldPosition movedWorld = worldPosition;
            if (hasWorldPosition && !movedWorld.AddOffset(delta))
                return false;

            const Vec3 movedLocal(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
            if (!std::isfinite(movedLocal.x) || !std::isfinite(movedLocal.y) ||
                !std::isfinite(movedLocal.z))
                return false;

            if (hasWorldPosition)
                worldPosition = movedWorld;
            pos = movedLocal;
            return true;
        }
        View ToView(float fovYDeg, float nearZ, float farZ) const
        {
            View v;
            v.pos = pos;
            v.fwd = Forward();
            v.up = Vec3(0, 1, 0);
            v.fovYDeg = fovYDeg; v.nearZ = nearZ; v.farZ = farZ;
            if (hasWorldPosition) v.SetWorldPosition(worldPosition);
            return v;
        }
    };

    // ----------------------------------------------------------------------------
    //  Frustum culling (Gribb / Hartmann plane extraction for row-vector matrices)
    // ----------------------------------------------------------------------------
    struct Plane { float a, b, c, d; };

    struct Frustum
    {
        Plane p[6];   // left, right, bottom, top, and the two depth planes

        static Frustum FromViewProj(const Mat4& M)
        {
            // clip = (x,y,z,1) * M  ->  column i of M gives clip component i
            auto col = [&](int i, float out[4]) {
                out[0] = M.m[0][i]; out[1] = M.m[1][i]; out[2] = M.m[2][i]; out[3] = M.m[3][i];
                };
            float c0[4], c1[4], c2[4], c3[4];
            col(0, c0); col(1, c1); col(2, c2); col(3, c3);

            Frustum f;
            auto set = [&](int k, float sign, const float* ca, const float* cb) {
                Plane pl;
                pl.a = cb[0] + sign * ca[0]; pl.b = cb[1] + sign * ca[1];
                pl.c = cb[2] + sign * ca[2]; pl.d = cb[3] + sign * ca[3];
                const float l = std::sqrt(pl.a * pl.a + pl.b * pl.b + pl.c * pl.c);
                if (l > 1e-20f) { pl.a /= l; pl.b /= l; pl.c /= l; pl.d /= l; }
                f.p[k] = pl;
                };
            const float zero[4] = { 0, 0, 0, 0 };
            set(0, +1.0f, c0, c3);       //  w + x >= 0   left
            set(1, -1.0f, c0, c3);       //  w - x >= 0   right
            set(2, +1.0f, c1, c3);       //  w + y >= 0   bottom
            set(3, -1.0f, c1, c3);       //  w - y >= 0   top
            set(4, +1.0f, c2, zero);     //      z >= 0   (far plane with reverse-Z)
            set(5, -1.0f, c2, c3);       //  w - z >= 0   (near plane with reverse-Z)
            return f;
        }

        bool ContainsPoint(const Vec3& q) const
        {
            for (int i = 0; i < 6; ++i)
                if (p[i].a * q.x + p[i].b * q.y + p[i].c * q.z + p[i].d < 0.0f) return false;
            return true;
        }

        // Conservative: never returns false for a box that is (even partly) visible.
        bool IntersectsAABB(const Vec3& mn, const Vec3& mx) const
        {
            for (int i = 0; i < 6; ++i)
            {
                const Plane& pl = p[i];
                const float x = pl.a >= 0.0f ? mx.x : mn.x;
                const float y = pl.b >= 0.0f ? mx.y : mn.y;
                const float z = pl.c >= 0.0f ? mx.z : mn.z;
                if (pl.a * x + pl.b * y + pl.c * z + pl.d < 0.0f) return false;
            }
            return true;
        }
    };


    inline float DistPointAABB(const Vec3& p, const Vec3& mn, const Vec3& mx)
    {
        const float dx = std::max(std::max(mn.x - p.x, 0.0f), p.x - mx.x);
        const float dy = std::max(std::max(mn.y - p.y, 0.0f), p.y - mx.y);
        const float dz = std::max(std::max(mn.z - p.z, 0.0f), p.z - mx.z);
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

} // namespace ob
