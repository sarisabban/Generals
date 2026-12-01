/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	d3dx8math.h: the subset of the D3DX 8 math library the game uses,
**	implemented in portable C++ with D3D conventions (row vectors, row-major
**	matrices, v' = v * M). Because it is plain C++ compiled with strict FP
**	settings, results are identical on every platform, which matters for
**	game-logic users such as BezierSegment.
*/
#pragma once
#ifndef PORT_D3DX8MATH_H
#define PORT_D3DX8MATH_H

#include <cmath>
#include <cstring>

#ifndef PORT_D3DMATRIX_DEFINED
#define PORT_D3DMATRIX_DEFINED
typedef struct _D3DMATRIX {
	union {
		struct {
			float _11, _12, _13, _14;
			float _21, _22, _23, _24;
			float _31, _32, _33, _34;
			float _41, _42, _43, _44;
		};
		float m[4][4];
	};
} D3DMATRIX;
typedef struct _D3DVECTOR { float x, y, z; } D3DVECTOR;
#endif

#ifndef D3DX_PI
#define D3DX_PI ((float)3.141592654f)
#endif

struct D3DXVECTOR2 {
	float x, y;
	D3DXVECTOR2() {}
	D3DXVECTOR2(float fx, float fy) : x(fx), y(fy) {}
	operator float *() { return &x; }
	operator const float *() const { return &x; }
};

struct D3DXVECTOR3 : public D3DVECTOR {
	D3DXVECTOR3() {}
	D3DXVECTOR3(float fx, float fy, float fz) { x = fx; y = fy; z = fz; }
	D3DXVECTOR3(const D3DVECTOR &v) { x = v.x; y = v.y; z = v.z; }
	explicit D3DXVECTOR3(const float *f) { x = f[0]; y = f[1]; z = f[2]; }
	operator float *() { return &x; }
	operator const float *() const { return &x; }
	D3DXVECTOR3 &operator+=(const D3DXVECTOR3 &v) { x += v.x; y += v.y; z += v.z; return *this; }
	D3DXVECTOR3 &operator-=(const D3DXVECTOR3 &v) { x -= v.x; y -= v.y; z -= v.z; return *this; }
	D3DXVECTOR3 &operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
	D3DXVECTOR3 &operator/=(float s) { float i = 1.0f / s; x *= i; y *= i; z *= i; return *this; }
	D3DXVECTOR3 operator+() const { return *this; }
	D3DXVECTOR3 operator-() const { return D3DXVECTOR3(-x, -y, -z); }
	D3DXVECTOR3 operator+(const D3DXVECTOR3 &v) const { return D3DXVECTOR3(x + v.x, y + v.y, z + v.z); }
	D3DXVECTOR3 operator-(const D3DXVECTOR3 &v) const { return D3DXVECTOR3(x - v.x, y - v.y, z - v.z); }
	D3DXVECTOR3 operator*(float s) const { return D3DXVECTOR3(x * s, y * s, z * s); }
	D3DXVECTOR3 operator/(float s) const { float i = 1.0f / s; return D3DXVECTOR3(x * i, y * i, z * i); }
	friend D3DXVECTOR3 operator*(float s, const D3DXVECTOR3 &v) { return v * s; }
	bool operator==(const D3DXVECTOR3 &v) const { return x == v.x && y == v.y && z == v.z; }
	bool operator!=(const D3DXVECTOR3 &v) const { return !(*this == v); }
};

struct D3DXVECTOR4 {
	float x, y, z, w;
	D3DXVECTOR4() {}
	D3DXVECTOR4(float fx, float fy, float fz, float fw) : x(fx), y(fy), z(fz), w(fw) {}
	explicit D3DXVECTOR4(const float *f) : x(f[0]), y(f[1]), z(f[2]), w(f[3]) {}
	operator float *() { return &x; }
	operator const float *() const { return &x; }
	D3DXVECTOR4 &operator+=(const D3DXVECTOR4 &v) { x += v.x; y += v.y; z += v.z; w += v.w; return *this; }
	D3DXVECTOR4 &operator-=(const D3DXVECTOR4 &v) { x -= v.x; y -= v.y; z -= v.z; w -= v.w; return *this; }
	D3DXVECTOR4 &operator*=(float s) { x *= s; y *= s; z *= s; w *= s; return *this; }
	D3DXVECTOR4 &operator/=(float s) { float i = 1.0f / s; x *= i; y *= i; z *= i; w *= i; return *this; }
	D3DXVECTOR4 operator+() const { return *this; }
	D3DXVECTOR4 operator-() const { return D3DXVECTOR4(-x, -y, -z, -w); }
	D3DXVECTOR4 operator+(const D3DXVECTOR4 &v) const { return D3DXVECTOR4(x + v.x, y + v.y, z + v.z, w + v.w); }
	D3DXVECTOR4 operator-(const D3DXVECTOR4 &v) const { return D3DXVECTOR4(x - v.x, y - v.y, z - v.z, w - v.w); }
	D3DXVECTOR4 operator*(float s) const { return D3DXVECTOR4(x * s, y * s, z * s, w * s); }
	D3DXVECTOR4 operator/(float s) const { float i = 1.0f / s; return D3DXVECTOR4(x * i, y * i, z * i, w * i); }
	friend D3DXVECTOR4 operator*(float s, const D3DXVECTOR4 &v) { return v * s; }
	bool operator==(const D3DXVECTOR4 &v) const { return x == v.x && y == v.y && z == v.z && w == v.w; }
	bool operator!=(const D3DXVECTOR4 &v) const { return !(*this == v); }
};

struct D3DXMATRIX : public D3DMATRIX {
	D3DXMATRIX() {}
	explicit D3DXMATRIX(const float *f) { memcpy(m, f, sizeof(m)); }
	D3DXMATRIX(const D3DMATRIX &mat) { memcpy(m, mat.m, sizeof(m)); }
	D3DXMATRIX(float f11, float f12, float f13, float f14,
	           float f21, float f22, float f23, float f24,
	           float f31, float f32, float f33, float f34,
	           float f41, float f42, float f43, float f44)
	{
		_11 = f11; _12 = f12; _13 = f13; _14 = f14;
		_21 = f21; _22 = f22; _23 = f23; _24 = f24;
		_31 = f31; _32 = f32; _33 = f33; _34 = f34;
		_41 = f41; _42 = f42; _43 = f43; _44 = f44;
	}
	float &operator()(unsigned r, unsigned c) { return m[r][c]; }
	float operator()(unsigned r, unsigned c) const { return m[r][c]; }
	operator float *() { return &_11; }
	operator const float *() const { return &_11; }
	D3DXMATRIX &operator*=(const D3DXMATRIX &b);
	D3DXMATRIX &operator+=(const D3DXMATRIX &b) { for (int i = 0; i < 16; ++i) (&_11)[i] += (&b._11)[i]; return *this; }
	D3DXMATRIX &operator-=(const D3DXMATRIX &b) { for (int i = 0; i < 16; ++i) (&_11)[i] -= (&b._11)[i]; return *this; }
	D3DXMATRIX &operator*=(float s) { for (int i = 0; i < 16; ++i) (&_11)[i] *= s; return *this; }
	D3DXMATRIX &operator/=(float s) { float i2 = 1.0f / s; for (int i = 0; i < 16; ++i) (&_11)[i] *= i2; return *this; }
	D3DXMATRIX operator*(const D3DXMATRIX &b) const { D3DXMATRIX r(*this); r *= b; return r; }
	D3DXMATRIX operator+(const D3DXMATRIX &b) const { D3DXMATRIX r(*this); r += b; return r; }
	D3DXMATRIX operator-(const D3DXMATRIX &b) const { D3DXMATRIX r(*this); r -= b; return r; }
	D3DXMATRIX operator*(float s) const { D3DXMATRIX r(*this); r *= s; return r; }
	D3DXMATRIX operator/(float s) const { D3DXMATRIX r(*this); r /= s; return r; }
	friend D3DXMATRIX operator*(float s, const D3DXMATRIX &a) { return a * s; }
	bool operator==(const D3DXMATRIX &b) const { return memcmp(m, b.m, sizeof(m)) == 0; }
	bool operator!=(const D3DXMATRIX &b) const { return !(*this == b); }
};

// ------------------------------------------------------------------ functions
inline D3DXMATRIX *D3DXMatrixIdentity(D3DXMATRIX *out)
{
	memset(out->m, 0, sizeof(out->m));
	out->_11 = out->_22 = out->_33 = out->_44 = 1.0f;
	return out;
}

inline D3DXMATRIX *D3DXMatrixMultiply(D3DXMATRIX *out, const D3DXMATRIX *a, const D3DXMATRIX *b)
{
	D3DXMATRIX r;
	for (int i = 0; i < 4; ++i)
		for (int j = 0; j < 4; ++j)
			r.m[i][j] = a->m[i][0] * b->m[0][j] + a->m[i][1] * b->m[1][j] + a->m[i][2] * b->m[2][j] + a->m[i][3] * b->m[3][j];
	*out = r;
	return out;
}

inline D3DXMATRIX &D3DXMATRIX::operator*=(const D3DXMATRIX &b) { D3DXMatrixMultiply(this, this, &b); return *this; }

inline D3DXMATRIX *D3DXMatrixTranspose(D3DXMATRIX *out, const D3DXMATRIX *a)
{
	D3DXMATRIX r;
	for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) r.m[i][j] = a->m[j][i];
	*out = r;
	return out;
}

inline D3DXMATRIX *D3DXMatrixScaling(D3DXMATRIX *out, float sx, float sy, float sz)
{
	D3DXMatrixIdentity(out);
	out->_11 = sx; out->_22 = sy; out->_33 = sz;
	return out;
}

inline D3DXMATRIX *D3DXMatrixTranslation(D3DXMATRIX *out, float x, float y, float z)
{
	D3DXMatrixIdentity(out);
	out->_41 = x; out->_42 = y; out->_43 = z;
	return out;
}

inline D3DXMATRIX *D3DXMatrixRotationX(D3DXMATRIX *out, float a)
{
	float c = cosf(a), s = sinf(a);
	D3DXMatrixIdentity(out);
	out->_22 = c; out->_23 = s; out->_32 = -s; out->_33 = c;
	return out;
}

inline D3DXMATRIX *D3DXMatrixRotationY(D3DXMATRIX *out, float a)
{
	float c = cosf(a), s = sinf(a);
	D3DXMatrixIdentity(out);
	out->_11 = c; out->_13 = -s; out->_31 = s; out->_33 = c;
	return out;
}

inline D3DXMATRIX *D3DXMatrixRotationZ(D3DXMATRIX *out, float a)
{
	float c = cosf(a), s = sinf(a);
	D3DXMatrixIdentity(out);
	out->_11 = c; out->_12 = s; out->_21 = -s; out->_22 = c;
	return out;
}

/// General 4x4 inverse by cofactors. Returns NULL (and leaves *out untouched)
/// if the matrix is singular, like D3DX.
inline D3DXMATRIX *D3DXMatrixInverse(D3DXMATRIX *out, float *determinant, const D3DXMATRIX *in)
{
	const float *a = &in->_11;
	float inv[16];
	inv[0]  =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
	inv[4]  = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
	inv[8]  =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
	inv[12] = -a[4]*a[9]*a[14]  + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
	inv[1]  = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
	inv[5]  =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
	inv[9]  = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
	inv[13] =  a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
	inv[2]  =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
	inv[6]  = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
	inv[10] =  a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
	inv[14] = -a[0]*a[5]*a[14]  + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];
	inv[3]  = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
	inv[7]  =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
	inv[11] = -a[0]*a[5]*a[11]  + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
	inv[15] =  a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];
	float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
	if (determinant) *determinant = det;
	if (det == 0.0f) return nullptr;
	float id = 1.0f / det;
	float *o = &out->_11;
	for (int i = 0; i < 16; ++i) o[i] = inv[i] * id;
	return out;
}

inline float D3DXVec4Dot(const D3DXVECTOR4 *a, const D3DXVECTOR4 *b)
{
	return a->x * b->x + a->y * b->y + a->z * b->z + a->w * b->w;
}

inline D3DXVECTOR4 *D3DXVec4Transform(D3DXVECTOR4 *out, const D3DXVECTOR4 *v, const D3DXMATRIX *m)
{
	D3DXVECTOR4 r;
	r.x = v->x * m->_11 + v->y * m->_21 + v->z * m->_31 + v->w * m->_41;
	r.y = v->x * m->_12 + v->y * m->_22 + v->z * m->_32 + v->w * m->_42;
	r.z = v->x * m->_13 + v->y * m->_23 + v->z * m->_33 + v->w * m->_43;
	r.w = v->x * m->_14 + v->y * m->_24 + v->z * m->_34 + v->w * m->_44;
	*out = r;
	return out;
}

/// (x, y, z, 1) * M, result kept in 4D (no divide), like D3DX.
inline D3DXVECTOR4 *D3DXVec3Transform(D3DXVECTOR4 *out, const D3DXVECTOR3 *v, const D3DXMATRIX *m)
{
	D3DXVECTOR4 r;
	r.x = v->x * m->_11 + v->y * m->_21 + v->z * m->_31 + m->_41;
	r.y = v->x * m->_12 + v->y * m->_22 + v->z * m->_32 + m->_42;
	r.z = v->x * m->_13 + v->y * m->_23 + v->z * m->_33 + m->_43;
	r.w = v->x * m->_14 + v->y * m->_24 + v->z * m->_34 + m->_44;
	*out = r;
	return out;
}

inline D3DXVECTOR3 *D3DXVec3TransformCoord(D3DXVECTOR3 *out, const D3DXVECTOR3 *v, const D3DXMATRIX *m)
{
	D3DXVECTOR4 r;
	D3DXVec3Transform(&r, v, m);
	float iw = 1.0f / r.w;
	out->x = r.x * iw; out->y = r.y * iw; out->z = r.z * iw;
	return out;
}

inline D3DXVECTOR3 *D3DXVec3TransformNormal(D3DXVECTOR3 *out, const D3DXVECTOR3 *v, const D3DXMATRIX *m)
{
	D3DXVECTOR3 r;
	r.x = v->x * m->_11 + v->y * m->_21 + v->z * m->_31;
	r.y = v->x * m->_12 + v->y * m->_22 + v->z * m->_32;
	r.z = v->x * m->_13 + v->y * m->_23 + v->z * m->_33;
	*out = r;
	return out;
}

inline float D3DXVec3Dot(const D3DXVECTOR3 *a, const D3DXVECTOR3 *b) { return a->x * b->x + a->y * b->y + a->z * b->z; }
inline float D3DXVec3Length(const D3DXVECTOR3 *v) { return sqrtf(D3DXVec3Dot(v, v)); }
inline D3DXVECTOR3 *D3DXVec3Cross(D3DXVECTOR3 *out, const D3DXVECTOR3 *a, const D3DXVECTOR3 *b)
{
	D3DXVECTOR3 r(a->y * b->z - a->z * b->y, a->z * b->x - a->x * b->z, a->x * b->y - a->y * b->x);
	*out = r;
	return out;
}
inline D3DXVECTOR3 *D3DXVec3Normalize(D3DXVECTOR3 *out, const D3DXVECTOR3 *v)
{
	float l = D3DXVec3Length(v);
	if (l == 0.0f) { out->x = out->y = out->z = 0.0f; return out; }
	*out = *v / l;
	return out;
}

#endif
