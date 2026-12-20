// Minimal column-major 4x4 math for OpenGL ES + OpenXR poses.
#pragma once
#include <cmath>
#include <openxr/openxr.h>

struct Mat4 {
    float m[16];  // column-major

    static Mat4 identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    Mat4 operator*(const Mat4& b) const {
        Mat4 r{};
        for (int c = 0; c < 4; ++c)
            for (int row = 0; row < 4; ++row) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += m[k * 4 + row] * b.m[c * 4 + k];
                r.m[c * 4 + row] = s;
            }
        return r;
    }

    static Mat4 fromArray(const float a[16]) {
        Mat4 r;
        for (int i = 0; i < 16; ++i) r.m[i] = a[i];
        return r;
    }
    static Mat4 scale(float x, float y, float z) {
        Mat4 r = identity();
        r.m[0] = x; r.m[5] = y; r.m[10] = z;
        return r;
    }

    static Mat4 translation(float x, float y, float z) {
        Mat4 r = identity();
        r.m[12] = x; r.m[13] = y; r.m[14] = z;
        return r;
    }

    static Mat4 rotationX(float radians) {
        Mat4 r = identity();
        const float c = std::cos(radians), s = std::sin(radians);
        r.m[5] = c; r.m[6] = s;
        r.m[9] = -s; r.m[10] = c;
        return r;
    }

    static Mat4 rotationY(float radians) {
        Mat4 r = identity();
        const float c = std::cos(radians), s = std::sin(radians);
        r.m[0] = c; r.m[2] = -s;
        r.m[8] = s; r.m[10] = c;
        return r;
    }

    static Mat4 rotationZ(float radians) {
        Mat4 r = identity();
        const float c = std::cos(radians), s = std::sin(radians);
        r.m[0] = c; r.m[1] = s;
        r.m[4] = -s; r.m[5] = c;
        return r;
    }

    // Rigid transform from an OpenXR pose.
    static Mat4 fromPose(const XrPosef& p) {
        const float x = p.orientation.x, y = p.orientation.y, z = p.orientation.z, w = p.orientation.w;
        Mat4 r = identity();
        r.m[0] = 1 - 2 * (y * y + z * z);
        r.m[1] = 2 * (x * y + z * w);
        r.m[2] = 2 * (x * z - y * w);
        r.m[4] = 2 * (x * y - z * w);
        r.m[5] = 1 - 2 * (x * x + z * z);
        r.m[6] = 2 * (y * z + x * w);
        r.m[8] = 2 * (x * z + y * w);
        r.m[9] = 2 * (y * z - x * w);
        r.m[10] = 1 - 2 * (x * x + y * y);
        r.m[12] = p.position.x;
        r.m[13] = p.position.y;
        r.m[14] = p.position.z;
        return r;
    }

    // Inverse of a rigid transform (rotation + translation only).
    Mat4 rigidInverse() const {
        Mat4 r = identity();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) r.m[j * 4 + i] = m[i * 4 + j];
        for (int i = 0; i < 3; ++i)
            r.m[12 + i] = -(r.m[i] * m[12] + r.m[4 + i] * m[13] + r.m[8 + i] * m[14]);
        return r;
    }

    // Asymmetric projection from an OpenXR field of view (OpenGL clip space).
    static Mat4 projection(const XrFovf& fov, float nearZ, float farZ) {
        const float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight);
        const float d = std::tan(fov.angleDown), u = std::tan(fov.angleUp);
        const float w = r - l, h = u - d;
        Mat4 p{};
        p.m[0] = 2.0f / w;
        p.m[5] = 2.0f / h;
        p.m[8] = (r + l) / w;
        p.m[9] = (u + d) / h;
        p.m[10] = -(farZ + nearZ) / (farZ - nearZ);
        p.m[11] = -1.0f;
        p.m[14] = -2.0f * farZ * nearZ / (farZ - nearZ);
        return p;
    }
};
