// age-engine Win32 semantic layer: D3DX9 pure math slots (11 slots).
//
// Portable C++20; no windows.h.  Guest memory is touched only through
// MemoryArena's checked rd32/wr32 helpers.
//
// D3DXMATRIX is 16 IEEE-754 floats in row-major order with the row-vector
// convention (v' = v * M).  Formulas and degenerate-input behaviour follow
// the established emulator-lift implementation:
//   apps/emulator-lift/src/win32-shim/d3dx9.cpp
//   apps/emulator-lift/src/win32-obj/math.cpp
//
//   * The D3DX generators compute with double intermediates and narrow the
//     result to float (mirrors lift's GLM dmat4 generators).
//   * Zero-length axes keep lift's fallback: a diagonal of cos(angle) with
//     the remaining entries from the identity matrix.
//   * LookAtLH: eye == at gives the identity; up parallel to (at - eye)
//     gives zero x/y axes with the z axis and translation retained.
//   * PerspectiveFovLH with aspect == 0 keeps the raw division result
//     instead of asserting.
//   * D3DXVec3Normalize returns the *length* float bit pattern, exactly
//     like lift's shim (and its d3dx9/matrix fixture), not pOut.
//   * D3DXMatrixDecompose is a float port of DirectXMath's
//     XMMatrixDecompose (the reference used by lift): scale and translation
//     are written on both the success and failure paths, the rotation output
//     is left untouched on failure, and the return value is S_OK (0) or
//     D3DERR_INVALIDCALL (0x8876086C).
//
// Invalid/uncommitted guest pointers abort loudly (the equivalent of lift's
// d3dxTrap), matching the other age-engine Win32 shims.

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "win32_shims.hpp"

namespace age::runtime::win32::d3dx9_43 {
namespace {

constexpr std::uint32_t kOk = 0u;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr float kDecomposeEpsilon = 0.0001f;

[[noreturn]] void shim_abort(const char* api, const char* what,
                             std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: d3dx9_43!%s: %s (0x%08X)\n",
                 api, what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

float bits_to_float(std::uint32_t bits) {
    return std::bit_cast<float>(bits);
}

std::uint32_t float_to_bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

// Reads/writes `count` little-endian IEEE-754 floats through the checked
// 32-bit MemoryArena helpers.  Unaligned guest addresses are supported by
// the arena.  The whole range is rejected up front when it would wrap past
// 4 GiB; each element is then individually checked by rd32/wr32.
bool read_floats(ThreadCtx& thread, std::uint32_t address, float* out,
                 std::size_t count) {
    if (thread.process == nullptr) return false;
    if (static_cast<std::uint64_t>(address) + count * 4u >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t i = 0; i < count; ++i) {
        const auto bits =
            memory.rd32(address + static_cast<std::uint32_t>(i * 4u));
        if (!bits.has_value()) return false;
        out[i] = bits_to_float(*bits);
    }
    return true;
}

bool write_floats(ThreadCtx& thread, std::uint32_t address,
                  const float* values, std::size_t count) {
    if (thread.process == nullptr) return false;
    if (static_cast<std::uint64_t>(address) + count * 4u >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t i = 0; i < count; ++i) {
        if (!memory.wr32(address + static_cast<std::uint32_t>(i * 4u),
                         float_to_bits(values[i]))) {
            return false;
        }
    }
    return true;
}

void read_floats_or_abort(ThreadCtx& thread, const char* api,
                          const char* what, std::uint32_t address, float* out,
                          std::size_t count) {
    if (!read_floats(thread, address, out, count)) shim_abort(api, what, address);
}

void write_floats_or_abort(ThreadCtx& thread, const char* api,
                           const char* what, std::uint32_t address,
                           const float* values, std::size_t count) {
    if (!write_floats(thread, address, values, count))
        shim_abort(api, what, address);
}

void set_identity(float out[16]) {
    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    out[0] = 1.0f;
    out[5] = 1.0f;
    out[10] = 1.0f;
    out[15] = 1.0f;
}

// ---------------------------------------------------------------------------
// D3DX generators: double intermediates in GLM's column-major storage.
// A Mat4d stores m[column][row]; the final D3DX flat layout is obtained by
// out[i * 4 + j] = float(m[i][j]) (lift's toFloat + toD3DLayout).
// ---------------------------------------------------------------------------

struct Mat4d {
    double m[4][4];
};

Mat4d identity_d() {
    Mat4d result{};
    result.m[0][0] = 1.0;
    result.m[1][1] = 1.0;
    result.m[2][2] = 1.0;
    result.m[3][3] = 1.0;
    return result;
}

// glm's scalar 4x4 product: left-associative accumulation over k = 0..3.
Mat4d multiply_d(const Mat4d& a, const Mat4d& b) {
    Mat4d result{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            double value = a.m[0][row] * b.m[col][0];
            value += a.m[1][row] * b.m[col][1];
            value += a.m[2][row] * b.m[col][2];
            value += a.m[3][row] * b.m[col][3];
            result.m[col][row] = value;
        }
    }
    return result;
}

// glm::rotate(identity, angle, axis) in double: cos/sin, re-normalisation of
// the axis via 1/sqrt(dot), and the same per-entry expression order.
Mat4d rotate_identity_d(double angle, double ax, double ay, double az) {
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double inv = 1.0 / std::sqrt(ax * ax + ay * ay + az * az);
    const double x = ax * inv;
    const double y = ay * inv;
    const double z = az * inv;
    const double temp0 = (1.0 - c) * x;
    const double temp1 = (1.0 - c) * y;
    const double temp2 = (1.0 - c) * z;
    Mat4d result = identity_d();
    result.m[0][0] = c + temp0 * x;
    result.m[0][1] = temp0 * y + s * z;
    result.m[0][2] = temp0 * z - s * y;
    result.m[1][0] = temp1 * x - s * z;
    result.m[1][1] = c + temp1 * y;
    result.m[1][2] = temp1 * z + s * x;
    result.m[2][0] = temp2 * x + s * y;
    result.m[2][1] = temp2 * y - s * x;
    result.m[2][2] = c + temp2 * z;
    // glm multiplies the identity by Rotate for columns 0..2; reproduce the
    // signed-zero pattern of that last row (0 * Rotate[i][j] sums).
    for (int col = 0; col < 3; ++col) {
        const double v0 = result.m[col][0];
        const double v1 = result.m[col][1];
        const double v2 = result.m[col][2];
        result.m[col][3] = 0.0 * v0 + 0.0 * v1 + 0.0 * v2;
    }
    return result;
}

void narrow_d3d(const Mat4d& m, float out[16]) {
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out[col * 4 + row] = static_cast<float>(m.m[col][row]);
        }
    }
}

// ---------------------------------------------------------------------------
// Float vector helpers for D3DXMatrixDecompose.  length3 / normalize3 follow
// DirectXMath's win32 SSE helper paths; the quaternion conversion is the
// simpler scalar branch of XMQuaternionRotationMatrix.
// ---------------------------------------------------------------------------

struct Vec4f {
    float x;
    float y;
    float z;
    float w;
};

float length3(const Vec4f& v) {
    // DirectXMath's SSE XMVector3Length accumulates x^2 + z^2 first, then
    // adds y^2.  This is the path lift's win32 build executes.
    return std::sqrt((v.x * v.x + v.z * v.z) + v.y * v.y);
}

// DirectXMath's SSE XMVector3Normalize: zero length yields the zero vector,
// infinite length yields QNaN in every lane, otherwise divide every lane by
// the length (component-wise float division).
Vec4f normalize3(const Vec4f& v) {
    const float len = length3(v);
    if (len == 0.0f) return Vec4f{0.0f, 0.0f, 0.0f, 0.0f};
    if (std::isinf(len)) {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        return Vec4f{nan, nan, nan, nan};
    }
    return Vec4f{v.x / len, v.y / len, v.z / len, v.w / len};
}

Vec4f cross3(const Vec4f& a, const Vec4f& b) {
    return Vec4f{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                 a.x * b.y - a.y * b.x, 0.0f};
}

Vec4f canonical_basis(int index) {
    if (index == 0) return Vec4f{1.0f, 0.0f, 0.0f, 0.0f};
    if (index == 1) return Vec4f{0.0f, 1.0f, 0.0f, 0.0f};
    return Vec4f{0.0f, 0.0f, 1.0f, 0.0f};
}

void rank_decompose(int& a, int& b, int& c, float x, float y, float z) {
    if (x < y) {
        if (y < z) {
            a = 2;
            b = 1;
            c = 0;
        } else {
            a = 1;
            if (x < z) {
                b = 2;
                c = 0;
            } else {
                b = 0;
                c = 2;
            }
        }
    } else {
        if (x < z) {
            a = 2;
            b = 0;
            c = 1;
        } else {
            a = 0;
            if (y < z) {
                b = 2;
                c = 1;
            } else {
                b = 1;
                c = 2;
            }
        }
    }
}

// XMQuaternionRotationMatrix (the portable scalar branch of DirectXMath).
void quaternion_rotation_matrix(const Vec4f& r0, const Vec4f& r1,
                                const Vec4f& r2, float q[4]) {
    const float m00 = r0.x, m01 = r0.y, m02 = r0.z;
    const float m10 = r1.x, m11 = r1.y, m12 = r1.z;
    const float m20 = r2.x, m21 = r2.y, m22 = r2.z;
    float qx = 0.0f;
    float qy = 0.0f;
    float qz = 0.0f;
    float qw = 1.0f;
    if (m22 <= 0.0f) {
        const float dif10 = m11 - m00;
        const float omr22 = 1.0f - m22;
        if (dif10 <= 0.0f) {
            const float four_x_sqr = omr22 - dif10;
            const float inv4x = 0.5f / std::sqrt(four_x_sqr);
            qx = four_x_sqr * inv4x;
            qy = (m01 + m10) * inv4x;
            qz = (m02 + m20) * inv4x;
            qw = (m12 - m21) * inv4x;
        } else {
            const float four_y_sqr = omr22 + dif10;
            const float inv4y = 0.5f / std::sqrt(four_y_sqr);
            qx = (m01 + m10) * inv4y;
            qy = four_y_sqr * inv4y;
            qz = (m12 + m21) * inv4y;
            qw = (m20 - m02) * inv4y;
        }
    } else {
        const float sum10 = m11 + m00;
        const float opr22 = 1.0f + m22;
        if (sum10 <= 0.0f) {
            const float four_z_sqr = opr22 - sum10;
            const float inv4z = 0.5f / std::sqrt(four_z_sqr);
            qx = (m02 + m20) * inv4z;
            qy = (m12 + m21) * inv4z;
            qz = four_z_sqr * inv4z;
            qw = (m01 - m10) * inv4z;
        } else {
            const float four_w_sqr = opr22 + sum10;
            const float inv4w = 0.5f / std::sqrt(four_w_sqr);
            qx = (m12 - m21) * inv4w;
            qy = (m20 - m02) * inv4w;
            qz = (m01 - m10) * inv4w;
            qw = four_w_sqr * inv4w;
        }
    }
    q[0] = qx;
    q[1] = qy;
    q[2] = qz;
    q[3] = qw;
}

float determinant3(const Vec4f& r0, const Vec4f& r1, const Vec4f& r2) {
    return r0.x * (r1.y * r2.z - r1.z * r2.y) -
           r0.y * (r1.x * r2.z - r1.z * r2.x) +
           r0.z * (r1.x * r2.y - r1.y * r2.x);
}

// XMMatrixDecompose.  On failure scale/translation are still produced and
// rotation is not touched.  Returns true for S_OK.
bool decompose_d3d(const float m[16], float scale[3], float rotation[4],
                   float translation[3]) {
    translation[0] = m[12];
    translation[1] = m[13];
    translation[2] = m[14];

    Vec4f basis[3] = {
        Vec4f{m[0], m[1], m[2], m[3]},
        Vec4f{m[4], m[5], m[6], m[7]},
        Vec4f{m[8], m[9], m[10], m[11]},
    };
    float scales[3] = {length3(basis[0]), length3(basis[1]), length3(basis[2])};

    int a = 0;
    int b = 1;
    int c = 2;
    rank_decompose(a, b, c, scales[0], scales[1], scales[2]);

    if (scales[a] < kDecomposeEpsilon) basis[a] = canonical_basis(a);
    basis[a] = normalize3(basis[a]);

    if (scales[b] < kDecomposeEpsilon) {
        const float abs_x = std::fabs(basis[a].x);
        const float abs_y = std::fabs(basis[a].y);
        const float abs_z = std::fabs(basis[a].z);
        int aa = 0;
        int bb = 1;
        int cc = 2;
        rank_decompose(aa, bb, cc, abs_x, abs_y, abs_z);
        basis[b] = cross3(basis[a], canonical_basis(cc));
    }
    basis[b] = normalize3(basis[b]);

    if (scales[c] < kDecomposeEpsilon) {
        basis[c] = cross3(basis[a], basis[b]);
    }
    basis[c] = normalize3(basis[c]);

    float det = determinant3(basis[0], basis[1], basis[2]);
    if (det < 0.0f) {
        scales[a] = -scales[a];
        basis[a] = Vec4f{-basis[a].x, -basis[a].y, -basis[a].z, -basis[a].w};
        det = -det;
    }

    det -= 1.0f;
    det *= det;

    scale[0] = scales[0];
    scale[1] = scales[1];
    scale[2] = scales[2];

    if (kDecomposeEpsilon < det) {
        return false;
    }

    quaternion_rotation_matrix(basis[0], basis[1], basis[2], rotation);
    return true;
}

}  // namespace

std::uint32_t D3DXMatrixTranslation(ThreadCtx& thread, std::uint32_t pOut,
                                    std::uint32_t x, std::uint32_t y,
                                    std::uint32_t z) {
    float out[16];
    set_identity(out);
    out[12] = bits_to_float(x);
    out[13] = bits_to_float(y);
    out[14] = bits_to_float(z);
    write_floats_or_abort(thread, "D3DXMatrixTranslation", "pOut", pOut, out,
                          16);
    return pOut;
}

std::uint32_t D3DXMatrixRotationYawPitchRoll(ThreadCtx& thread,
                                             std::uint32_t pOut,
                                             std::uint32_t fYaw,
                                             std::uint32_t fPitch,
                                             std::uint32_t fRoll) {
    const double yaw = static_cast<double>(bits_to_float(fYaw));
    const double pitch = static_cast<double>(bits_to_float(fPitch));
    const double roll = static_cast<double>(bits_to_float(fRoll));
    const Mat4d rz = rotate_identity_d(roll, 0.0, 0.0, 1.0);
    const Mat4d rx = rotate_identity_d(pitch, 1.0, 0.0, 0.0);
    const Mat4d ry = rotate_identity_d(yaw, 0.0, 1.0, 0.0);
    // lift: multiplyD3D(multiplyD3D(rz, rx), ry) = ry * (rx * rz)
    const Mat4d product = multiply_d(ry, multiply_d(rx, rz));
    float out[16];
    narrow_d3d(product, out);
    write_floats_or_abort(thread, "D3DXMatrixRotationYawPitchRoll", "pOut",
                          pOut, out, 16);
    return pOut;
}

std::uint32_t D3DXMatrixScaling(ThreadCtx& thread, std::uint32_t pOut,
                                std::uint32_t sx, std::uint32_t sy,
                                std::uint32_t sz) {
    float out[16];
    set_identity(out);
    out[0] = bits_to_float(sx);
    out[5] = bits_to_float(sy);
    out[10] = bits_to_float(sz);
    write_floats_or_abort(thread, "D3DXMatrixScaling", "pOut", pOut, out, 16);
    return pOut;
}

std::uint32_t D3DXMatrixLookAtLH(ThreadCtx& thread, std::uint32_t pOut,
                                 std::uint32_t pEye, std::uint32_t pAt,
                                 std::uint32_t pUp) {
    float eye[3];
    float at[3];
    float up[3];
    read_floats_or_abort(thread, "D3DXMatrixLookAtLH", "pEye", pEye, eye, 3);
    read_floats_or_abort(thread, "D3DXMatrixLookAtLH", "pAt", pAt, at, 3);
    read_floats_or_abort(thread, "D3DXMatrixLookAtLH", "pUp", pUp, up, 3);

    const double e0 = static_cast<double>(eye[0]);
    const double e1 = static_cast<double>(eye[1]);
    const double e2 = static_cast<double>(eye[2]);
    const double a0 = static_cast<double>(at[0]);
    const double a1 = static_cast<double>(at[1]);
    const double a2 = static_cast<double>(at[2]);
    const double u0 = static_cast<double>(up[0]);
    const double u1 = static_cast<double>(up[1]);
    const double u2 = static_cast<double>(up[2]);

    float out[16] = {};
    if (e0 == a0 && e1 == a1 && e2 == a2) {
        // lift keeps the identity when at == eye.
        set_identity(out);
    } else {
        const double dx = a0 - e0;
        const double dy = a1 - e1;
        const double dz = a2 - e2;
        const double inv_f = 1.0 / std::sqrt(dx * dx + dy * dy + dz * dz);
        const double f0 = dx * inv_f;
        const double f1 = dy * inv_f;
        const double f2 = dz * inv_f;

        // cross(up, f)
        const double c0 = u1 * f2 - u2 * f1;
        const double c1 = u2 * f0 - u0 * f2;
        const double c2 = u0 * f1 - u1 * f0;
        const double cross_len = std::sqrt(c0 * c0 + c1 * c1 + c2 * c2);

        if (cross_len == 0.0) {
            // up parallel to the view direction: lift leaves x/y axes zero.
            out[2] = static_cast<float>(f0);
            out[6] = static_cast<float>(f1);
            out[10] = static_cast<float>(f2);
            out[14] = static_cast<float>(-(f0 * e0 + f1 * e1 + f2 * e2));
            out[15] = 1.0f;
        } else {
            const double inv_s = 1.0 / cross_len;
            const double s0 = c0 * inv_s;
            const double s1 = c1 * inv_s;
            const double s2 = c2 * inv_s;

            // u = cross(f, s)
            const double y0 = f1 * s2 - f2 * s1;
            const double y1 = f2 * s0 - f0 * s2;
            const double y2 = f0 * s1 - f1 * s0;

            const double ds = s0 * e0 + s1 * e1 + s2 * e2;
            const double dy_dot = y0 * e0 + y1 * e1 + y2 * e2;
            const double df = f0 * e0 + f1 * e1 + f2 * e2;

            out[0] = static_cast<float>(s0);
            out[1] = static_cast<float>(y0);
            out[2] = static_cast<float>(f0);
            out[4] = static_cast<float>(s1);
            out[5] = static_cast<float>(y1);
            out[6] = static_cast<float>(f1);
            out[8] = static_cast<float>(s2);
            out[9] = static_cast<float>(y2);
            out[10] = static_cast<float>(f2);
            out[12] = static_cast<float>(-ds);
            out[13] = static_cast<float>(-dy_dot);
            out[14] = static_cast<float>(-df);
            out[15] = 1.0f;
        }
    }
    write_floats_or_abort(thread, "D3DXMatrixLookAtLH", "pOut", pOut, out, 16);
    return pOut;
}

std::uint32_t D3DXVec3Normalize(ThreadCtx& thread, std::uint32_t pOut,
                                std::uint32_t pV) {
    float in[3];
    read_floats_or_abort(thread, "D3DXVec3Normalize", "pV", pV, in, 3);
    const float x = in[0];
    const float y = in[1];
    const float z = in[2];
    // glm::length(vec3) = sqrt(x*x + y*y + z*z), left-associative in float.
    const float len = std::sqrt(x * x + y * y + z * z);
    float out[3];
    if (len == 0.0f) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 0.0f;
    } else {
        out[0] = x / len;
        out[1] = y / len;
        out[2] = z / len;
    }
    write_floats_or_abort(thread, "D3DXVec3Normalize", "pOut", pOut, out, 3);
    // lift's shim returns the length bit pattern (not pOut).
    return float_to_bits(len);
}

std::uint32_t D3DXMatrixPerspectiveFovLH(ThreadCtx& thread,
                                         std::uint32_t pOut,
                                         std::uint32_t fovY,
                                         std::uint32_t Aspect,
                                         std::uint32_t zn, std::uint32_t zf) {
    const float fovy = bits_to_float(fovY);
    const float aspect = bits_to_float(Aspect);
    const double n = static_cast<double>(bits_to_float(zn));
    const double f = static_cast<double>(bits_to_float(zf));
    float out[16] = {};
    if (aspect == 0.0f) {
        // lift's explicit aspect == 0 fallback: raw division, no assert.
        const double h = 1.0 / std::tan(static_cast<double>(fovy) / 2.0);
        out[0] = static_cast<float>(h / static_cast<double>(aspect));
        out[5] = static_cast<float>(h);
        out[10] = static_cast<float>(f / (f - n));
        out[11] = 1.0f;
        out[14] = static_cast<float>(-(f * n) / (f - n));
    } else {
        // glm::perspectiveLH_ZO (double), narrowed to float.
        const double tan_half_fovy =
            std::tan(static_cast<double>(fovy) / 2.0);
        out[0] = static_cast<float>(
            1.0 / (static_cast<double>(aspect) * tan_half_fovy));
        out[5] = static_cast<float>(1.0 / tan_half_fovy);
        out[10] = static_cast<float>(f / (f - n));
        out[11] = 1.0f;
        out[14] = static_cast<float>(-(f * n) / (f - n));
    }
    write_floats_or_abort(thread, "D3DXMatrixPerspectiveFovLH", "pOut", pOut,
                          out, 16);
    return pOut;
}

std::uint32_t D3DXMatrixRotationAxis(ThreadCtx& thread, std::uint32_t pOut,
                                     std::uint32_t pV,
                                     std::uint32_t Angle) {
    float axis[3];
    read_floats_or_abort(thread, "D3DXMatrixRotationAxis", "pV", pV, axis, 3);
    const double angle = static_cast<double>(bits_to_float(Angle));
    const double x = static_cast<double>(axis[0]);
    const double y = static_cast<double>(axis[1]);
    const double z = static_cast<double>(axis[2]);
    const double len = std::sqrt(x * x + y * y + z * z);
    float out[16];
    if (len == 0.0) {
        // lift's zero-axis fallback: diagonal cos, rest identity.
        set_identity(out);
        const float c = static_cast<float>(std::cos(angle));
        out[0] = c;
        out[5] = c;
        out[10] = c;
    } else {
        const double nx = x / len;
        const double ny = y / len;
        const double nz = z / len;
        const Mat4d rotation = rotate_identity_d(angle, nx, ny, nz);
        narrow_d3d(rotation, out);
    }
    write_floats_or_abort(thread, "D3DXMatrixRotationAxis", "pOut", pOut, out,
                          16);
    return pOut;
}

std::uint32_t D3DXMatrixDecompose(ThreadCtx& thread,
                                  std::uint32_t pOutScale,
                                  std::uint32_t pOutRotation,
                                  std::uint32_t pOutTranslation,
                                  std::uint32_t pM) {
    float m[16];
    read_floats_or_abort(thread, "D3DXMatrixDecompose", "pM", pM, m, 16);

    float scale[3] = {0.0f, 0.0f, 0.0f};
    float translation[3] = {0.0f, 0.0f, 0.0f};
    float rotation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const bool ok = decompose_d3d(m, scale, rotation, translation);

    // Both paths write scale + translation; rotation is only written on OK.
    write_floats_or_abort(thread, "D3DXMatrixDecompose", "pOutScale",
                          pOutScale, scale, 3);
    write_floats_or_abort(thread, "D3DXMatrixDecompose", "pOutTranslation",
                          pOutTranslation, translation, 3);
    if (ok) {
        write_floats_or_abort(thread, "D3DXMatrixDecompose", "pOutRotation",
                              pOutRotation, rotation, 4);
        return kOk;
    }
    return kInvalidCall;
}

std::uint32_t D3DXMatrixOrthoLH(ThreadCtx& thread, std::uint32_t pOut,
                                std::uint32_t w, std::uint32_t h,
                                std::uint32_t zn, std::uint32_t zf) {
    const double half_w = static_cast<double>(bits_to_float(w)) / 2.0;
    const double half_h = static_cast<double>(bits_to_float(h)) / 2.0;
    const double left = -half_w;
    const double right = half_w;
    const double bottom = -half_h;
    const double top = half_h;
    const double n = static_cast<double>(bits_to_float(zn));
    const double f = static_cast<double>(bits_to_float(zf));
    float out[16];
    set_identity(out);
    // glm::orthoLH_ZO, then toFloat + toD3DLayout.
    out[0] = static_cast<float>(2.0 / (right - left));
    out[5] = static_cast<float>(2.0 / (top - bottom));
    out[10] = static_cast<float>(1.0 / (f - n));
    out[12] = static_cast<float>(-(right + left) / (right - left));
    out[13] = static_cast<float>(-(top + bottom) / (top - bottom));
    out[14] = static_cast<float>(-n / (f - n));
    write_floats_or_abort(thread, "D3DXMatrixOrthoLH", "pOut", pOut, out, 16);
    return pOut;
}

std::uint32_t D3DXVec4Transform(ThreadCtx& thread, std::uint32_t pOut,
                                std::uint32_t pV, std::uint32_t pM) {
    float v[4];
    float m[16];
    read_floats_or_abort(thread, "D3DXVec4Transform", "pV", pV, v, 4);
    read_floats_or_abort(thread, "D3DXVec4Transform", "pM", pM, m, 16);
    float out[4];
    for (int r = 0; r < 4; ++r) {
        // v' = v * M (row vector).  glm's mat4*vec4 groups terms pairwise:
        // (term0 + term1) + (term2 + term3).
        const float t0 = v[0] * m[0 * 4 + r];
        const float t1 = v[1] * m[1 * 4 + r];
        const float t2 = v[2] * m[2 * 4 + r];
        const float t3 = v[3] * m[3 * 4 + r];
        out[r] = (t0 + t1) + (t2 + t3);
    }
    write_floats_or_abort(thread, "D3DXVec4Transform", "pOut", pOut, out, 4);
    return pOut;
}

std::uint32_t D3DXMatrixMultiply(ThreadCtx& thread, std::uint32_t pOut,
                                 std::uint32_t pM1, std::uint32_t pM2) {
    float a[16];
    float b[16];
    read_floats_or_abort(thread, "D3DXMatrixMultiply", "pM1", pM1, a, 16);
    read_floats_or_abort(thread, "D3DXMatrixMultiply", "pM2", pM2, b, 16);
    float out[16];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[r * 4 + c] =
                ((a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c]) +
                 a[r * 4 + 2] * b[2 * 4 + c]) +
                a[r * 4 + 3] * b[3 * 4 + c];
        }
    }
    write_floats_or_abort(thread, "D3DXMatrixMultiply", "pOut", pOut, out,
                          16);
    return pOut;
}

}  // namespace age::runtime::win32::d3dx9_43
