//========= Copyright Valve Corporation, All rights reserved. ============//
#pragma once
#include <cmath>

#define  FORCEINLINE			__forceinline

#define DECL_ALIGN(x) __declspec(align(x))
#define ALIGN16 DECL_ALIGN(16)
#define ALIGN16_POST DECL_ALIGN(16)

#define M_PI		3.14159265358979323846	// matches value in gcc v2 math.h
#define M_PI_F		((float)(M_PI))	// Shouldn't collide with anything.
#define DEG2RAD( x  )  ( (float)(x) * (float)(M_PI_F / 180.f) )
#define RAD2DEG( x  )  ( (float)(x) * (float)(180.f / M_PI_F) )

typedef float vec_t;

class Vector
{
public:
	// Members (zero-initialized by default so Vector v{} is guaranteed initialized in C++17)
	vec_t x = 0.0f;
	vec_t y = 0.0f;
	vec_t z = 0.0f;

	// Construction/destruction:
	Vector(void) = default;
	Vector(vec_t X, vec_t Y, vec_t Z);
	explicit Vector(vec_t XYZ); ///< broadcast initialize

	// Initialization
	void Init(vec_t ix = 0.0f, vec_t iy = 0.0f, vec_t iz = 0.0f);

	// array access...
	vec_t operator[](int i) const;
	vec_t &operator[](int i);

	// arithmetic operations
	FORCEINLINE Vector &operator+=(const Vector &v);
	FORCEINLINE Vector &operator-=(const Vector &v);
	FORCEINLINE Vector &operator*=(float s);
	FORCEINLINE Vector &operator/=(float s);

	// Get the vector's magnitude squared.
	FORCEINLINE vec_t LengthSqr(void) const
	{
		return (x * x + y * y + z * z);
	}

	// return true if this vector is (0,0,0) within tolerance
	bool IsZero(float tolerance = 0.01f) const
	{
		return (x > -tolerance && x < tolerance &&
			y > -tolerance && y < tolerance &&
			z > -tolerance && z < tolerance);
	}

	FORCEINLINE vec_t DistToSqr(const Vector &vOther) const
	{
		Vector delta;

		delta.x = x - vOther.x;
		delta.y = y - vOther.y;
		delta.z = z - vOther.z;

		return delta.LengthSqr();
	}

	// assignment
	Vector &operator=(const Vector &vOther);

#ifndef VECTOR_NO_SLOW_OPERATIONS
	Vector	operator-(void) const;

	Vector	operator+(const Vector &v) const;
	Vector	operator-(const Vector &v) const;
	Vector	operator*(const Vector &v) const;
	Vector	operator*(float fl) const;
	Vector	operator/(float fl) const;

#else

private:
	// No copy constructors allowed if we're in optimal mode
	Vector(const Vector &vOther);
#endif
};

inline void Vector::Init(vec_t ix, vec_t iy, vec_t iz)
{
	x = ix; y = iy; z = iz;
}

FORCEINLINE Vector::Vector(vec_t XYZ)
{
	x = y = z = XYZ;
}

FORCEINLINE Vector::Vector(vec_t X, vec_t Y, vec_t Z)
{
	x = X; y = Y; z = Z;
}

inline vec_t &Vector::operator[](int i)
{
	return ((vec_t *)this)[i];
}

inline vec_t Vector::operator[](int i) const
{
	return ((vec_t *)this)[i];
}

class ALIGN16 VectorAligned : public Vector
{
public:
	inline VectorAligned(void) = default;
	inline VectorAligned(vec_t X, vec_t Y, vec_t Z)
	{
		Init(X, Y, Z);
	}

#ifdef VECTOR_NO_SLOW_OPERATIONS

private:
	// No copy constructors allowed if we're in optimal mode
	VectorAligned(const VectorAligned &vOther);
	VectorAligned(const Vector &vOther);

#else
public:
	explicit VectorAligned(const Vector &vOther)
	{
		Init(vOther.x, vOther.y, vOther.z);
	}

	VectorAligned &operator=(const Vector &vOther)
	{
		Init(vOther.x, vOther.y, vOther.z);
		return *this;
	}

#endif
	float w = 0.0f;	// this space is used anyway
} ALIGN16_POST;


FORCEINLINE void VectorAdd(const Vector &a, const Vector &b, Vector &c)
{
	c.x = a.x + b.x;
	c.y = a.y + b.y;
	c.z = a.z + b.z;
}

FORCEINLINE void VectorSubtract(const Vector &a, const Vector &b, Vector &c)
{
	c.x = a.x - b.x;
	c.y = a.y - b.y;
	c.z = a.z - b.z;
}

inline bool IsFinite(vec_t f)
{
	return std::isfinite(f);
}

FORCEINLINE void VectorMultiply(const Vector &a, vec_t b, Vector &c)
{
	c.x = a.x * b;
	c.y = a.y * b;
	c.z = a.z * b;
}

FORCEINLINE void VectorMultiply(const Vector &a, const Vector &b, Vector &c)
{
	c.x = a.x * b.x;
	c.y = a.y * b.y;
	c.z = a.z * b.z;
}

inline void VectorClear(Vector &a)
{
	a.x = a.y = a.z = 0.0f;
}

FORCEINLINE void VectorCopy(const Vector &src, Vector &dst)
{
	dst.x = src.x;
	dst.y = src.y;
	dst.z = src.z;
}

typedef Vector vec3_t;

struct matrix3x4_t
{
	matrix3x4_t() = default;
	matrix3x4_t(
		float m00, float m01, float m02, float m03,
		float m10, float m11, float m12, float m13,
		float m20, float m21, float m22, float m23)
	{
		m_matrix[0][0] = m00;
		m_matrix[0][1] = m01;
		m_matrix[0][2] = m02;
		m_matrix[0][3] = m03;
		m_matrix[1][0] = m10;
		m_matrix[1][1] = m11;
		m_matrix[1][2] = m12;
		m_matrix[1][3] = m13;
		m_matrix[2][0] = m20;
		m_matrix[2][1] = m21;
		m_matrix[2][2] = m22;
		m_matrix[2][3] = m23;
	}
	matrix3x4_t(const vec3_t& x_axis, const vec3_t& y_axis, const vec3_t& z_axis, const vec3_t& vec_origin)
	{
		init(x_axis, y_axis, z_axis, vec_origin);
	}

	void init(const vec3_t& x_axis, const vec3_t& y_axis, const vec3_t& z_axis, const vec3_t& vec_origin)
	{
		m_matrix[0][0] = x_axis.x;
		m_matrix[0][1] = y_axis.x;
		m_matrix[0][2] = z_axis.x;
		m_matrix[0][3] = vec_origin.x;
		m_matrix[1][0] = x_axis.y;
		m_matrix[1][1] = y_axis.y;
		m_matrix[1][2] = z_axis.y;
		m_matrix[1][3] = vec_origin.y;
		m_matrix[2][0] = x_axis.z;
		m_matrix[2][1] = y_axis.z;
		m_matrix[2][2] = z_axis.z;
		m_matrix[2][3] = vec_origin.z;
	}

	float* operator[](int i)
	{
		return m_matrix[i];
	}

	const float* operator[](int i) const
	{
		return m_matrix[i];
	}

	float m_matrix[3][4]{};

	float* Base() { return &m_matrix[0][0]; }
	const float* Base() const { return &m_matrix[0][0]; }

};

class QAngle;

class VMatrix
{
public:

	VMatrix() = default;

	VMatrix(
		vec_t m00, vec_t m01, vec_t m02, vec_t m03,
		vec_t m10, vec_t m11, vec_t m12, vec_t m13,
		vec_t m20, vec_t m21, vec_t m22, vec_t m23,
		vec_t m30, vec_t m31, vec_t m32, vec_t m33
	)
	{
		Init(
			m00, m01, m02, m03,
			m10, m11, m12, m13,
			m20, m21, m22, m23,
			m30, m31, m32, m33
		);
	}

	// Set the values in the matrix.
	void		Init(
		vec_t m00, vec_t m01, vec_t m02, vec_t m03,
		vec_t m10, vec_t m11, vec_t m12, vec_t m13,
		vec_t m20, vec_t m21, vec_t m22, vec_t m23,
		vec_t m30, vec_t m31, vec_t m32, vec_t m33
	)
	{
		m[0][0] = m00;
		m[0][1] = m01;
		m[0][2] = m02;
		m[0][3] = m03;

		m[1][0] = m10;
		m[1][1] = m11;
		m[1][2] = m12;
		m[1][3] = m13;

		m[2][0] = m20;
		m[2][1] = m21;
		m[2][2] = m22;
		m[2][3] = m23;

		m[3][0] = m30;
		m[3][1] = m31;
		m[3][2] = m32;
		m[3][3] = m33;
	}

	// array access
	inline float *operator[](int i)
	{
		return m[i];
	}

	inline const float *operator[](int i) const
	{
		return m[i];
	}

	Vector		operator*(const Vector &vVec) const;

	// The matrix.
	vec_t		m[4][4]{};
};

inline Vector VMatrix::operator*(const Vector& vVec) const
{
	Vector vRet;
	vRet.x = m[0][0] * vVec.x + m[0][1] * vVec.y + m[0][2] * vVec.z + m[0][3];
	vRet.y = m[1][0] * vVec.x + m[1][1] * vVec.y + m[1][2] * vVec.z + m[1][3];
	vRet.z = m[2][0] * vVec.x + m[2][1] * vVec.y + m[2][2] * vVec.z + m[2][3];

	return vRet;
}

inline Vector Vector::operator*(float fl) const
{
	Vector res;
	VectorMultiply(*this, fl, res);
	return res;
}

inline Vector operator*(const float lhs, const Vector &rhs)
{
	Vector res;
	VectorMultiply(rhs, lhs, res);
	return res;
}

inline Vector Vector::operator*(const Vector &v) const
{
	Vector res;
	VectorMultiply(*this, v, res);
	return res;
}

inline Vector &Vector::operator=(const Vector &vOther)
{
	x = vOther.x; y = vOther.y; z = vOther.z;
	return *this;
}

inline Vector Vector::operator+(const Vector &v) const
{
	Vector res;
	VectorAdd(*this, v, res);
	return res;
}

inline Vector Vector::operator-(void) const
{
	return Vector(-x, -y, -z);
}

FORCEINLINE void VectorDivide(const Vector &a, vec_t b, Vector &c)
{
	if (!std::isfinite(b) || std::fabs(b) <= 1e-12f)
	{
		c.x = c.y = c.z = 0.0f;
		return;
	}
	vec_t oob = 1.0f / b;
	c.x = a.x * oob;
	c.y = a.y * oob;
	c.z = a.z * oob;
}

inline Vector Vector::operator/(float fl) const
{
	Vector res;
	VectorDivide(*this, fl, res);
	return res;
}

FORCEINLINE  Vector &Vector::operator+=(const Vector &v)
{
	x += v.x; y += v.y; z += v.z;
	return *this;
}

FORCEINLINE  Vector &Vector::operator-=(const Vector &v)
{
	x -= v.x; y -= v.y; z -= v.z;
	return *this;
}

inline Vector Vector::operator-(const Vector &v) const
{
	Vector res;
	VectorSubtract(*this, v, res);
	return res;
}

FORCEINLINE  Vector &Vector::operator*=(float fl)
{
	x *= fl;
	y *= fl;
	z *= fl;
	return *this;
}

FORCEINLINE  Vector &Vector::operator/=(float fl)
{
	if (!std::isfinite(fl) || std::fabs(fl) <= 1e-12f)
	{
		x = y = z = 0.0f;
		return *this;
	}
	float oofl = 1.0f / fl;
	x *= oofl;
	y *= oofl;
	z *= oofl;
	return *this;
}



void inline SinCos(float radians, float *sine, float *cosine)
{
	*sine = sin(radians);
	*cosine = cos(radians);
}

enum
{
	PITCH = 0,	// up / down
	YAW,		// left / right
	ROLL		// fall over
};


FORCEINLINE vec_t DotProduct(const Vector &a, const Vector &b)
{
	return(a.x * b.x + a.y * b.y + a.z * b.z);
}

FORCEINLINE vec_t DotProduct2D(const Vector &a, const Vector &b)
{
	return(a.x * b.x + a.y * b.y);
}

inline void CrossProduct(const Vector &a, const Vector &b, Vector &result)
{
	result.x = a.y * b.z - a.z * b.y;
	result.y = a.z * b.x - a.x * b.z;
	result.z = a.x * b.y - a.y * b.x;
}

inline Vector CrossProduct(const Vector &a, const Vector &b)
{
	Vector result{};
	result.x = a.y * b.z - a.z * b.y;
	result.y = a.z * b.x - a.x * b.z;
	result.z = a.x * b.y - a.y * b.x;
	return result;
}

inline vec_t VectorLength(const Vector &v)
{
	return (vec_t)sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

inline vec_t VectorNormalize(Vector &v)
{
	vec_t l = VectorLength(v);
	if (std::isfinite(l) && l > 1e-12f)
	{
		v /= l;
		return l;
	}
	v.x = v.y = 0.0f;
	v.z = 1.0f;
	return 0.0f;
}

inline Vector VectorRotate(const Vector &v, const Vector &k, float degrees)
{
	// Rodrigues rotation
	float radians = degrees * (3.14159265f / 180.0f);

	Vector crossProduct;
	CrossProduct(k, v, crossProduct);

	return v * std::cos(radians) + crossProduct * std::sin(radians) + k * DotProduct(k, v) * (1.0f - std::cos(radians));
}

inline void VectorPivotXY(Vector &point, const Vector &pivot, float degrees)
{
	float s = std::sin(degrees * (3.14159265f / 180.0f));
	float c = std::cos(degrees * (3.14159265f / 180.0f));
	point.x -= pivot.x;
	point.y -= pivot.y;
	float xnew = point.x * c - point.y * s;
	float ynew = point.x * s + point.y * c;
	point.x = xnew + pivot.x;
	point.y = ynew + pivot.y;
}

class QAngle
{
public:
	// Members
	vec_t x = 0.0f;
	vec_t y = 0.0f;
	vec_t z = 0.0f;

	// Construction/destruction
	QAngle() = default;
	QAngle(vec_t X, vec_t Y, vec_t Z);
	//	QAngle(RadianEuler const &angles);	// evil auto type promotion!!!

	// Initialization
	void Init(vec_t ix = 0.0f, vec_t iy = 0.0f, vec_t iz = 0.0f);

	// array access...
	vec_t operator[](int i) const;
	vec_t &operator[](int i);

	// equality
	bool operator!=(const QAngle &v) const;

	void Normalize();

	// No assignment operators either...
	QAngle &operator=(const QAngle &src);

#ifndef VECTOR_NO_SLOW_OPERATIONS
	QAngle	operator-(void) const;
	QAngle	operator+(const QAngle &v) const;
	QAngle	operator-(const QAngle &v) const;
#else

private:
	// No copy constructors allowed if we're in optimal mode
	QAngle(const QAngle &vOther);

#endif

	static void AngleVectors(const QAngle &angles, Vector *forward, Vector *right, Vector *up);
	static void VectorAngles(const Vector &forward, QAngle &angles);
	static void VectorAngles(const Vector &forward, const Vector &pseudoup, QAngle &angles);
};



static_assert(sizeof(Vector) == 12, "Vector ABI size must be 12 bytes");
static_assert(sizeof(matrix3x4_t) == 48, "matrix3x4_t ABI size must be 48 bytes");

inline void QAngle::Init(vec_t ix, vec_t iy, vec_t iz)
{
	x = ix; y = iy; z = iz;
}


inline QAngle::QAngle(vec_t X, vec_t Y, vec_t Z)
{
	x = X; y = Y; z = Z;
}

inline vec_t &QAngle::operator[](int i)
{
	return ((vec_t *)this)[i];
}

inline vec_t QAngle::operator[](int i) const
{
	return ((vec_t *)this)[i];
}

inline QAngle &QAngle::operator=(const QAngle &vOther)
{
	x = vOther.x; y = vOther.y; z = vOther.z;
	return *this;
}

inline QAngle QAngle::operator-(void) const
{
	QAngle ret(-x, -y, -z);
	return ret;
}

inline QAngle QAngle::operator+(const QAngle &v) const
{
	QAngle res;
	res.x = x + v.x;
	res.y = y + v.y;
	res.z = z + v.z;
	return res;
}

inline QAngle QAngle::operator-(const QAngle &v) const
{
	QAngle res;
	res.x = x - v.x;
	res.y = y - v.y;
	res.z = z - v.z;
	return res;
}

inline bool QAngle::operator!=(const QAngle& src) const
{
	return (src.x != this->x) || (src.y != this->y) || (src.z != this->z);
}

inline float AngleNormalize(float angle)
{
	if (!std::isfinite(angle))
		return 0.0f;
	angle = std::fmod(angle, 360.0f);
	if (angle > 180.0f)
		angle -= 360.0f;
	else if (angle < -180.0f)
		angle += 360.0f;
	return angle;
}

inline void QAngle::Normalize()
{
	this->x = AngleNormalize(this->x);
	this->y = AngleNormalize(this->y);
	this->z = AngleNormalize(this->z);
}

inline void QAngle::AngleVectors(const QAngle &angles, Vector *forward, Vector *right, Vector *up)
{

	float sr, sp, sy, cr, cp, cy;

	SinCos(DEG2RAD(angles[YAW]), &sy, &cy);
	SinCos(DEG2RAD(angles[PITCH]), &sp, &cp);
	SinCos(DEG2RAD(angles[ROLL]), &sr, &cr);

	if (forward)
	{
		forward->x = cp * cy;
		forward->y = cp * sy;
		forward->z = -sp;
	}

	if (right)
	{
		right->x = (-1 * sr * sp * cy + -1 * cr * -sy);
		right->y = (-1 * sr * sp * sy + -1 * cr * cy);
		right->z = -1 * sr * cp;
	}

	if (up)
	{
		up->x = (cr * sp * cy + -sr * -sy);
		up->y = (cr * sp * sy + -sr * cy);
		up->z = cr * cp;
	}
}

//-----------------------------------------------------------------------------
// Forward direction vector -> Euler angles
//-----------------------------------------------------------------------------
inline void QAngle::VectorAngles(const Vector &forward, QAngle &angles)
{
	float	tmp, yaw, pitch;

	if (forward[1] == 0 && forward[0] == 0)
	{
		yaw = 0;
		if (forward[2] > 0)
			pitch = 270;
		else
			pitch = 90;
	}
	else
	{
		yaw = std::atan2(forward[1], forward[0]) * 180.0f / static_cast<float>(M_PI);
		if (yaw < 0.0f)
			yaw += 360.0f;

		tmp = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1]);
		pitch = std::atan2(-forward[2], tmp) * 180.0f / static_cast<float>(M_PI);
		if (pitch < 0.0f)
			pitch += 360.0f;
	}

	angles[0] = pitch;
	angles[1] = yaw;
	angles[2] = 0;
}
//-----------------------------------------------------------------------------
// Forward direction vector with a reference up vector -> Euler angles
//-----------------------------------------------------------------------------
inline void QAngle::VectorAngles(const Vector &forward, const Vector &pseudoup, QAngle &angles)
{
	Vector left;

	CrossProduct(pseudoup, forward, left);
	VectorNormalize(left);

	float xyDist = sqrtf(forward[0] * forward[0] + forward[1] * forward[1]);

	// enough here to get angles?
	if (xyDist > 0.001f)
	{
		// (yaw)	y = ATAN( forward.y, forward.x );		-- in our space, forward is the X axis
		angles[1] = RAD2DEG(atan2f(forward[1], forward[0]));

		// The engine does pitch inverted from this, but we always end up negating it in the DLL
		// UNDONE: Fix the engine to make it consistent
		// (pitch)	x = ATAN( -forward.z, sqrt(forward.x*forward.x+forward.y*forward.y) );
		angles[0] = RAD2DEG(atan2f(-forward[2], xyDist));

		float up_z = (left[1] * forward[0]) - (left[0] * forward[1]);

		// (roll)	z = ATAN( left.z, up.z );
		angles[2] = RAD2DEG(atan2f(left[2], up_z));
	}
	else	// forward is mostly Z, gimbal lock-
	{
		// (yaw)	y = ATAN( -left.x, left.y );			-- forward is mostly z, so use right for yaw
		angles[1] = (fabsf(left[0]) > 1e-4f || fabsf(left[1]) > 1e-4f)
			? RAD2DEG(atan2f(-left[0], left[1]))
			: 0.0f;

		// The engine does pitch inverted from this, but we always end up negating it in the DLL
		// UNDONE: Fix the engine to make it consistent
		// (pitch)	x = ATAN( -forward.z, sqrt(forward.x*forward.x+forward.y*forward.y) );
		angles[0] = RAD2DEG(atan2f(-forward[2], xyDist));

		// Assume no roll in this case as one degree of freedom has been lost (i.e. yaw == roll)
		angles[2] = 0;
	}
}

static_assert(sizeof(QAngle) == 12, "QAngle ABI size must be 12 bytes");
static_assert(sizeof(VMatrix) == 64, "VMatrix ABI size must be 64 bytes");
