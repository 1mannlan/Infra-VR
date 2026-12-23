#pragma once

#include "vr_config_bounds.h"
#include "../sdk/vector.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace VRMath
{
	inline constexpr float kPi = 3.14159265358979323846f;
	inline constexpr float kDegToRad = kPi / 180.0f;
	inline constexpr float kRadToDeg = 180.0f / kPi;

	// Shared viewmodel base frame & shift constants (Source units along Fwd, Right, Up).
	// Used consistently across hooks_viewmodel.cpp, hands_physics.cpp, and hand_mirror_math.h.
	inline constexpr float kBasePitchOffsetDeg = -30.0f;
	inline constexpr float kVm0ShiftFwd        = -15.5f;
	inline constexpr float kVm0ShiftRight      =  -1.9f;
	inline constexpr float kVm0ShiftUp         =   2.1f;
	inline constexpr float kVm1ShiftFwd        = -16.7f;
	inline constexpr float kVm1ShiftRight      =   7.6f;
	inline constexpr float kVm1ShiftUp         =   5.0f;

	struct Quat4
	{
		float w = 1.0f, x = 0.0f, y = 0.0f, z = 0.0f;
	};

	inline Quat4 Mat3ToQuat(const matrix3x4_t& m) noexcept
	{
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 3; ++c)
			{
				if (!std::isfinite(m[r][c]))
					return Quat4{};
			}
		}

		Quat4 q{};
		const float trace = m[0][0] + m[1][1] + m[2][2];
		if (trace > 0.0f)
		{
			const float s = std::sqrt(trace + 1.0f) * 2.0f;
			q.w = 0.25f * s;
			q.x = (m[2][1] - m[1][2]) / s;
			q.y = (m[0][2] - m[2][0]) / s;
			q.z = (m[1][0] - m[0][1]) / s;
		}
		else if (m[0][0] > m[1][1] && m[0][0] > m[2][2])
		{
			const float s = std::sqrt(std::max(1.0f + m[0][0] - m[1][1] - m[2][2], 1e-8f)) * 2.0f;
			q.w = (m[2][1] - m[1][2]) / s;
			q.x = 0.25f * s;
			q.y = (m[0][1] + m[1][0]) / s;
			q.z = (m[0][2] + m[2][0]) / s;
		}
		else if (m[1][1] > m[2][2])
		{
			const float s = std::sqrt(std::max(1.0f + m[1][1] - m[0][0] - m[2][2], 1e-8f)) * 2.0f;
			q.w = (m[0][2] - m[2][0]) / s;
			q.x = (m[0][1] + m[1][0]) / s;
			q.y = 0.25f * s;
			q.z = (m[1][2] + m[2][1]) / s;
		}
		else
		{
			const float s = std::sqrt(std::max(1.0f + m[2][2] - m[0][0] - m[1][1], 1e-8f)) * 2.0f;
			q.w = (m[1][0] - m[0][1]) / s;
			q.x = (m[0][2] + m[2][0]) / s;
			q.y = (m[1][2] + m[2][1]) / s;
			q.z = 0.25f * s;
		}
		const float norm = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
		if (!std::isfinite(norm) || norm <= 1e-8f)
			return Quat4{};
		const float inv = 1.0f / norm;
		q.w *= inv; q.x *= inv; q.y *= inv; q.z *= inv;
		return q;
	}

	inline void QuatToMat3(const Quat4& q, matrix3x4_t& m) noexcept
	{
		const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
		const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
		const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
		m[0][0] = 1.0f - 2.0f * (yy + zz);
		m[0][1] = 2.0f * (xy - wz);
		m[0][2] = 2.0f * (xz + wy);
		m[1][0] = 2.0f * (xy + wz);
		m[1][1] = 1.0f - 2.0f * (xx + zz);
		m[1][2] = 2.0f * (yz - wx);
		m[2][0] = 2.0f * (xz - wy);
		m[2][1] = 2.0f * (yz + wx);
		m[2][2] = 1.0f - 2.0f * (xx + yy);
	}

	inline Quat4 QuatSlerp(const Quat4& a, const Quat4& bIn, float t) noexcept
	{
		if (!std::isfinite(a.w) || !std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
		    !std::isfinite(bIn.w) || !std::isfinite(bIn.x) || !std::isfinite(bIn.y) || !std::isfinite(bIn.z) ||
		    !std::isfinite(t))
		{
			return Quat4{};
		}
		const float alpha = std::clamp(t, 0.0f, 1.0f);
		Quat4 b = bIn;
		float dot = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
		if (!std::isfinite(dot))
			return Quat4{};
		if (dot < 0.0f)
		{
			dot = -dot;
			b.w = -b.w; b.x = -b.x; b.y = -b.y; b.z = -b.z;
		}
		Quat4 out{};
		if (dot > 0.9995f)
		{
			out.w = a.w + (b.w - a.w) * alpha;
			out.x = a.x + (b.x - a.x) * alpha;
			out.y = a.y + (b.y - a.y) * alpha;
			out.z = a.z + (b.z - a.z) * alpha;
		}
		else
		{
			const float clampedDot = std::clamp(dot, -1.0f, 1.0f);
			const float theta0 = std::acos(clampedDot);
			const float sinTheta0 = std::sin(theta0);
			if (std::isfinite(sinTheta0) && sinTheta0 > 1e-6f)
			{
				const float s0 = std::sin((1.0f - alpha) * theta0) / sinTheta0;
				const float s1 = std::sin(alpha * theta0) / sinTheta0;
				out.w = a.w * s0 + b.w * s1;
				out.x = a.x * s0 + b.x * s1;
				out.y = a.y * s0 + b.y * s1;
				out.z = a.z * s0 + b.z * s1;
			}
			else
			{
				out = a;
			}
		}
		const float len = std::sqrt(out.w * out.w + out.x * out.x + out.y * out.y + out.z * out.z);
		if (!std::isfinite(len) || len <= 1e-8f)
			return Quat4{};
		const float inv = 1.0f / len;
		out.w *= inv; out.x *= inv; out.y *= inv; out.z *= inv;
		return out;
	}

	// Builds wrist-local delta rotation R_z(curlDeg) * R_y(splayDeg) matching VRHandsInternal::BuildJointDeltaRotation.
	inline void BuildWristDeltaRotation(float pitchDeg, float yawDeg, matrix3x4_t& outR) noexcept
	{
		const float safePitch = std::isfinite(pitchDeg) ? pitchDeg : 0.0f;
		const float safeYaw   = std::isfinite(yawDeg)   ? yawDeg   : 0.0f;
		const float czRad = safePitch * kDegToRad;
		const float cyRad = safeYaw   * kDegToRad;
		const float cz = std::cos(czRad), sz = std::sin(czRad);
		const float cy = std::cos(cyRad), sy = std::sin(cyRad);

		outR[0][0] =  cz * cy; outR[0][1] = -sz;  outR[0][2] =  cz * sy; outR[0][3] = 0.0f;
		outR[1][0] =  sz * cy; outR[1][1] =  cz;  outR[1][2] =  sz * sy; outR[1][3] = 0.0f;
		outR[2][0] = -sy;      outR[2][1] = 0.0f; outR[2][2] =  cy;      outR[2][3] = 0.0f;
	}

	inline float Dot3(const Vector& a, const Vector& b) noexcept
	{
		return a.x * b.x + a.y * b.y + a.z * b.z;
	}

	inline Vector Cross3(const Vector& a, const Vector& b) noexcept
	{
		return Vector(
			a.y * b.z - a.z * b.y,
			a.z * b.x - a.x * b.z,
			a.x * b.y - a.y * b.x);
	}

	inline float DistPointToSegment(const Vector& p, const Vector& a, const Vector& b) noexcept
	{
		const Vector ab = b - a;
		const float abLenSq = ab.x * ab.x + ab.y * ab.y + ab.z * ab.z;
		if (abLenSq <= 1e-6f)
		{
			const Vector d = p - a;
			return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		}
		const float t = std::clamp(Dot3(p - a, ab) / abLenSq, 0.0f, 1.0f);
		const Vector d = p - (a + ab * t);
		return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
	}

	inline float ClampFinite(float v, float lo, float hi, float fallback) noexcept
	{
		if (!std::isfinite(v))
			return fallback;
		return std::clamp(v, lo, hi);
	}

	inline float ClampF(float v, float lo, float hi) noexcept
	{
		return ClampFinite(v, lo, hi, lo);
	}

	inline float LenSq3(const Vector& v) noexcept
	{
		return v.x * v.x + v.y * v.y + v.z * v.z;
	}

	inline float Len3(const Vector& v) noexcept
	{
		return std::sqrt(LenSq3(v));
	}

	inline bool IsFiniteVec(const Vector& v) noexcept
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	inline bool IsFiniteMatrix3x4(const matrix3x4_t& m) noexcept
	{
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 4; ++c)
			{
				if (!std::isfinite(m[r][c]))
					return false;
			}
		}
		return true;
	}

	inline Vector NormalizeSafe(const Vector& v, const Vector& fallback = Vector(1.0f, 0.0f, 0.0f)) noexcept
	{
		const float lsq = LenSq3(v);
		if (std::isfinite(lsq) && lsq > 1e-8f)
		{
			const float inv = 1.0f / std::sqrt(lsq);
			return Vector(v.x * inv, v.y * inv, v.z * inv);
		}
		return fallback;
	}

	inline Vector ClampMaxLength(const Vector& v, float maxLen) noexcept
	{
		if (!IsFiniteVec(v) || !std::isfinite(maxLen) || maxLen <= 0.0f)
			return Vector(0.0f, 0.0f, 0.0f);
		const float lenSq = LenSq3(v);
		if (lenSq > maxLen * maxLen && lenSq > 1e-8f)
		{
			const float scale = maxLen / std::sqrt(lenSq);
			return Vector(v.x * scale, v.y * scale, v.z * scale);
		}
		return v;
	}

	// Wrap angle in degrees into [-180, +180) safely without while-loop hangs on Inf/NaN.
	inline float WrapAngle180(float deg) noexcept
	{
		if (!std::isfinite(deg))
			return 0.0f;
		float r = std::remainder(deg, 360.0f);
		if (r >= 180.0f)
			r -= 360.0f;
		if (r < -180.0f)
			r += 360.0f;
		return r;
	}

	inline float SmoothStep01(float t) noexcept
	{
		const float c = ClampFinite(t, 0.0f, 1.0f, 0.0f);
		return c * c * (3.0f - 2.0f * c);
	}

	inline float SmoothStepRange(float edge0, float edge1, float x) noexcept
	{
		if (edge1 <= edge0)
			return (x >= edge1) ? 1.0f : 0.0f;
		return SmoothStep01((x - edge0) / (edge1 - edge0));
	}

	inline void ClampEyeResolutionProportional(
		uint32_t  recW,
		uint32_t  recH,
		float     renderScale,
		uint32_t  cap,
		uint32_t& outW,
		uint32_t& outH) noexcept
	{
		if (recW == 0u || recH == 0u)
		{
			outW = 0u;
			outH = 0u;
			return;
		}
		const float scale = ClampFinite(renderScale, VRConfigBounds::kRenderScaleMin, VRConfigBounds::kRenderScaleMax, 1.0f);
		double w = static_cast<double>(recW) * static_cast<double>(scale);
		double h = static_cast<double>(recH) * static_cast<double>(scale);
		const uint32_t safeCap = (cap < 256u) ? 256u : cap;
		const double maxDim = (w > h) ? w : h;
		if (maxDim > static_cast<double>(safeCap))
		{
			const double factor = static_cast<double>(safeCap) / maxDim;
			w *= factor;
			h *= factor;
		}
		uint32_t iw = static_cast<uint32_t>(std::lround(w));
		uint32_t ih = static_cast<uint32_t>(std::lround(h));
		iw = std::clamp(iw, 256u, safeCap) & ~1u;
		ih = std::clamp(ih, 256u, safeCap) & ~1u;
		outW = (iw < 256u) ? 256u : iw;
		outH = (ih < 256u) ? 256u : ih;
	}

	// Smooth, monotonic pose prediction lead for multithreaded rendering (mat_queue_mode 2).
	// Avoids VSync-phase wraparound sawtooth jumps and reactive framedrop delay oscillation.
	inline float ComputeSmoothPosePredictionSec(float frameDurationSec, float vsyncToPhotonsSec) noexcept
	{
		const float frameDur = (std::isfinite(frameDurationSec) && frameDurationSec > 0.001f && frameDurationSec < 0.05f)
			? frameDurationSec
			: (1.0f / 90.0f);
		const float v2p = (std::isfinite(vsyncToPhotonsSec) && vsyncToPhotonsSec >= 0.0f && vsyncToPhotonsSec < 0.1f)
			? vsyncToPhotonsSec
			: 0.0f;
		return std::clamp(1.5f * frameDur + v2p, 0.0f, 0.045f);
	}

	inline void MatrixCopy(const matrix3x4_t& in, matrix3x4_t& out) noexcept
	{
		out = in;
	}

	inline matrix3x4_t MirrorModelWristForLeftHanded(const matrix3x4_t& m) noexcept
	{
		return matrix3x4_t(
			 m[0][0],  m[0][1], -m[0][2],  m[0][3],
			-m[1][0], -m[1][1],  m[1][2], -m[1][3],
			 m[2][0],  m[2][1], -m[2][2],  m[2][3]);
	}

	inline void MultiplyMatrix3x4(const matrix3x4_t& a, const matrix3x4_t& b, matrix3x4_t& out) noexcept
	{
		matrix3x4_t tmp;
		for (int i = 0; i < 3; ++i)
		{
			for (int j = 0; j < 3; ++j)
				tmp[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
			tmp[i][3] = a[i][0] * b[0][3] + a[i][1] * b[1][3] + a[i][2] * b[2][3] + a[i][3];
		}
		out = tmp;
	}

	inline void InvertRigidMatrix3x4(const matrix3x4_t& m, matrix3x4_t& out) noexcept
	{
		matrix3x4_t tmp;
		tmp[0][0] = m[0][0]; tmp[0][1] = m[1][0]; tmp[0][2] = m[2][0];
		tmp[1][0] = m[0][1]; tmp[1][1] = m[1][1]; tmp[1][2] = m[2][1];
		tmp[2][0] = m[0][2]; tmp[2][1] = m[1][2]; tmp[2][2] = m[2][2];

		tmp[0][3] = -(m[0][0] * m[0][3] + m[1][0] * m[1][3] + m[2][0] * m[2][3]);
		tmp[1][3] = -(m[0][1] * m[0][3] + m[1][1] * m[1][3] + m[2][1] * m[2][3]);
		tmp[2][3] = -(m[0][2] * m[0][3] + m[1][2] * m[1][3] + m[2][2] * m[2][3]);
		out = tmp;
	}

	inline Vector TransformPoint(const matrix3x4_t& m, const Vector& p) noexcept
	{
		return Vector(
			m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3],
			m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
			m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]);
	}

	inline Vector RotateVector(const matrix3x4_t& m, const Vector& v) noexcept
	{
		return Vector(
			m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
			m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
			m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z);
	}

	// Mirrors a viewmodel C_VGuiScreen attachment (controlpanel0_ll / controlpanel0_ur) across the
	// viewmodel's local Y=0 plane matching ReflectBonesAcrossModelY, while flipping the horizontal
	// panel axis (+u) so the resulting screen frame stays right-handed (det=+1), front-facing,
	// legible (not backwards text), and aligned on the mirrored camera LCD / smartphone bezel.
	inline bool MirrorViewModelScreenAttachment(
		const matrix3x4_t& vmToWorld,
		const matrix3x4_t& origLLWorld,
		const Vector& origURWorld,
		bool isLowerLeft,
		matrix3x4_t& outMirroredWorld) noexcept
	{
		if (!IsFiniteMatrix3x4(vmToWorld) || !IsFiniteMatrix3x4(origLLWorld) || !IsFiniteVec(origURWorld))
			return false;

		matrix3x4_t invVm{};
		InvertRigidMatrix3x4(vmToWorld, invVm);

		matrix3x4_t llLocalMat{};
		MultiplyMatrix3x4(invVm, origLLWorld, llLocalMat);
		const Vector urLocal = TransformPoint(invVm, origURWorld);

		const Vector llLocal(llLocalMat[0][3], llLocalMat[1][3], llLocalMat[2][3]);
		const Vector uLocal(llLocalMat[0][0], llLocalMat[1][0], llLocalMat[2][0]);
		const Vector vLocal(llLocalMat[0][1], llLocalMat[1][1], llLocalMat[2][1]);
		const Vector nLocal(llLocalMat[0][2], llLocalMat[1][2], llLocalMat[2][2]);

		const Vector diag = urLocal - llLocal;
		const float width  = Dot3(diag, uLocal);
		const float height = Dot3(diag, vLocal);
		if (!std::isfinite(width) || !std::isfinite(height) || width <= 1e-3f || height <= 1e-3f)
			return false;

		auto reflectY = [](const Vector& p) noexcept -> Vector {
			return Vector(p.x, -p.y, p.z);
		};

		const Vector lrLocal = llLocal + uLocal * width;
		const Vector ulLocal = llLocal + vLocal * height;
		const Vector newPosLocal = isLowerLeft ? reflectY(lrLocal) : reflectY(ulLocal);
		const Vector uNew = reflectY(uLocal) * -1.0f;
		const Vector vNew = reflectY(vLocal);
		const Vector nNew = reflectY(nLocal);

		const matrix3x4_t newLocalMat(uNew, vNew, nNew, newPosLocal);
		MultiplyMatrix3x4(vmToWorld, newLocalMat, outMirroredWorld);
		return IsFiniteMatrix3x4(outMirroredWorld);
	}

	// Computes a continuous, gimbal-lock-free horizontal forward direction in XY for
	// MoveRelativeTo=hand using the physical controller pointer basis (ptrFwd / ptrUp),
	// smoothly blending ptrUp (or -ptrUp) when the hand points steeply down or up.
	inline bool ComputeHandLocomotionForwardXY(
		const Vector& ptrFwd,
		const Vector& ptrUp,
		Vector& outForwardXY) noexcept
	{
		if (!IsFiniteVec(ptrFwd) || !IsFiniteVec(ptrUp))
			return false;

		const Vector fwdXY(ptrFwd.x, ptrFwd.y, 0.0f);
		const float fwdLen = std::hypot(fwdXY.x, fwdXY.y);
		const Vector fwdDir = (fwdLen > 1e-4f) ? (fwdXY * (1.0f / fwdLen)) : Vector(0.0f, 0.0f, 0.0f);

		const float absZ = std::fabs(ptrFwd.z);
		const float blendUp = SmoothStepRange(0.70f, 0.92f, absZ);

		Vector blended = fwdDir * (1.0f - blendUp);
		if (blendUp > 1e-4f)
		{
			const float sign = (ptrFwd.z < 0.0f) ? 1.0f : -1.0f;
			const Vector upXY(ptrUp.x * sign, ptrUp.y * sign, 0.0f);
			const float upLen = std::hypot(upXY.x, upXY.y);
			if (upLen > 1e-4f)
				blended = blended + (upXY * (blendUp / upLen));
			else if (fwdLen > 0.15f)
				blended = fwdDir;
		}

		const float outLen = std::hypot(blended.x, blended.y);
		if (!std::isfinite(outLen) || outLen <= 0.15f)
			return false;

		outForwardXY = Vector(blended.x / outLen, blended.y / outLen, 0.0f);
		return true;
	}

	// Physical face-button slots for non-stick VR controls on 4-button controllers
	// (Index, Quest/Touch, G2, Cosmos). Sticks and stick clicks follow Option A (standard VR:
	// Left Stick = Walk + L3 Sprint, Right Stick = Turn/Jump/Crouch + R3 Camera Flash);
	// tool/phone/menu face buttons mirror in LeftHanded mode.
	enum class FaceButtonSlot : uint8_t
	{
		RightA = 0, // /actions/main/in/EquipCamera
		RightB = 1, // /actions/main/in/Pause
		LeftA  = 2, // /actions/main/in/CameraZoom
		LeftB  = 3, // /actions/main/in/EquipFlashlight
	};

	struct NonStickControlMapping
	{
		bool           flashOnLeftStickClick     = false;
		bool           sprintOnLeftStickClick    = true;
		bool           mirroredFaceButtons       = false;
		bool           useLeftFaceForMenuActions = false;
		FaceButtonSlot pauseToggle               = FaceButtonSlot::RightB;
		FaceButtonSlot equipCamera               = FaceButtonSlot::RightA;
		FaceButtonSlot cameraZoom                = FaceButtonSlot::LeftA;
		FaceButtonSlot equipOrFlipFlashlight     = FaceButtonSlot::LeftB;
	};

	inline NonStickControlMapping ResolveNonStickControls(bool leftHanded, bool isViveOrWmr) noexcept
	{
		NonStickControlMapping m{};
		// Under Option A sticks are not swapped, so stick clicks stay bound to their sticks:
		// L3 = Sprint (movement stick), R3 = Camera Flash Mode (turn stick).
		m.flashOnLeftStickClick  = false;
		m.sprintOnLeftStickClick = true;

		const bool mirrorFace = leftHanded && !isViveOrWmr;
		m.mirroredFaceButtons       = mirrorFace;
		m.useLeftFaceForMenuActions = mirrorFace;
		if (mirrorFace)
		{
			m.pauseToggle           = FaceButtonSlot::LeftB;
			m.equipCamera           = FaceButtonSlot::LeftA;
			m.cameraZoom            = FaceButtonSlot::RightA;
			m.equipOrFlipFlashlight = FaceButtonSlot::RightB;
		}
		else
		{
			m.pauseToggle           = FaceButtonSlot::RightB;
			m.equipCamera           = FaceButtonSlot::RightA;
			m.cameraZoom            = FaceButtonSlot::LeftA;
			m.equipOrFlipFlashlight = FaceButtonSlot::LeftB;
		}
		return m;
	}

	inline void AngleMatrix(const QAngle& angles, matrix3x4_t& matrix) noexcept
	{
		const float yaw = angles[YAW] * kDegToRad;
		const float pitch = angles[PITCH] * kDegToRad;
		const float roll = angles[ROLL] * kDegToRad;
		const float sy = std::sin(yaw), cy = std::cos(yaw);
		const float sp = std::sin(pitch), cp = std::cos(pitch);
		const float sr = std::sin(roll), cr = std::cos(roll);

		matrix[0][0] = cp * cy;
		matrix[1][0] = cp * sy;
		matrix[2][0] = -sp;

		matrix[0][1] = sr * sp * cy + cr * -sy;
		matrix[1][1] = sr * sp * sy + cr * cy;
		matrix[2][1] = sr * cp;

		matrix[0][2] = cr * sp * cy + -sr * -sy;
		matrix[1][2] = cr * sp * sy + -sr * cy;
		matrix[2][2] = cr * cp;

		matrix[0][3] = 0.0f;
		matrix[1][3] = 0.0f;
		matrix[2][3] = 0.0f;
	}

	inline void MatrixAngles(const matrix3x4_t& matrix, float* angles) noexcept
	{
		const float f0 = matrix[0][0];
		const float f1 = matrix[1][0];
		const float f2 = matrix[2][0];
		const float l0 = matrix[0][1];
		const float l1 = matrix[1][1];
		const float l2 = matrix[2][1];
		const float u2 = matrix[2][2];

		const float xyDist = std::sqrt(f0 * f0 + f1 * f1);
		if (xyDist > 0.001f)
		{
			angles[1] = std::atan2(f1, f0) * kRadToDeg;
			angles[0] = std::atan2(-f2, xyDist) * kRadToDeg;
			angles[2] = std::atan2(l2, u2) * kRadToDeg;
		}
		else
		{
			angles[1] = std::atan2(-l0, l1) * kRadToDeg;
			angles[0] = std::atan2(-f2, xyDist) * kRadToDeg;
			angles[2] = 0.0f;
		}
	}

	inline void MatrixAngles(const matrix3x4_t& matrix, QAngle& angles) noexcept
	{
		MatrixAngles(matrix, &angles.x);
	}

	inline QAngle TransformAnglesToLocalSpace(const QAngle& worldAngles, const matrix3x4_t& parentMatrix) noexcept
	{
		matrix3x4_t invParent{};
		InvertRigidMatrix3x4(parentMatrix, invParent);
		matrix3x4_t angToWorld{};
		AngleMatrix(worldAngles, angToWorld);
		matrix3x4_t angToParent{};
		MultiplyMatrix3x4(invParent, angToWorld, angToParent);
		QAngle out{};
		MatrixAngles(angToParent, out);
		return out;
	}

	// Converts Source Euler angles (pitch=x, yaw=y, roll=z) to quaternion (x, y, z, w).
	inline void AngleToQuaternion(const QAngle& angles, float outQuat[4]) noexcept
	{
		const float halfPitch = angles.x * kDegToRad * 0.5f;
		const float halfYaw   = angles.y * kDegToRad * 0.5f;
		const float halfRoll  = angles.z * kDegToRad * 0.5f;

		const float sp = std::sin(halfPitch), cp = std::cos(halfPitch);
		const float sy = std::sin(halfYaw),   cy = std::cos(halfYaw);
		const float sr = std::sin(halfRoll),  cr = std::cos(halfRoll);

		const float srXcp = sr * cp;
		const float crXsp = cr * sp;
		outQuat[0] = srXcp * cy - crXsp * sy; // qx
		outQuat[1] = crXsp * cy + srXcp * sy; // qy

		const float crXcp = cr * cp;
		const float srXsp = sr * sp;
		outQuat[2] = crXcp * sy - srXsp * cy; // qz
		outQuat[3] = crXcp * cy + srXsp * sy; // qw
	}

	// Orthonormalizes OpenVR controller basis vectors into Source's right-handed frame
	// (+X = Fwd, -Y = Right, +Y = Left = -Right, +Z = Up, guaranteeing det([Fwd, -Right, Up]) == +1).
	inline void OrthonormalizeControllerBasis(
		const Vector& rawFwd,
		const Vector& rawRight,
		const Vector& rawUp,
		const QAngle& fallbackAng,
		Vector& outFwd,
		Vector& outRight,
		Vector& outUp) noexcept
	{
		if (LenSq3(rawFwd) > 0.25f && (LenSq3(rawRight) > 0.25f || LenSq3(rawUp) > 0.25f))
		{
			outFwd = NormalizeSafe(rawFwd, Vector(1.0f, 0.0f, 0.0f));
			const Vector orthoR = rawRight - outFwd * Dot3(rawRight, outFwd);
			if (LenSq3(orthoR) > 1e-6f)
			{
				outRight = NormalizeSafe(orthoR, Vector(0.0f, -1.0f, 0.0f));
			}
			else
			{
				outRight = NormalizeSafe(Cross3(outFwd, rawUp), Vector(0.0f, -1.0f, 0.0f));
			}
			// Up = Right x Fwd guarantees right-handed det([Fwd, -Right, Up]) == +1.
			outUp = NormalizeSafe(Cross3(outRight, outFwd), Vector(0.0f, 0.0f, 1.0f));
		}
		else
		{
			QAngle::AngleVectors(fallbackAng, &outFwd, &outRight, &outUp);
		}
	}

	inline bool ProjectWorldToEyeScreen(
		const Vector& eyeOrigin,
		const QAngle& eyeAngles,
		float fovDeg,
		float viewW,
		float viewH,
		const Vector& worldPos,
		float& outSx,
		float& outSy,
		float* outZ = nullptr,
		float aspectOverride = 0.0f) noexcept
	{
		if (!IsFiniteVec(eyeOrigin) || !IsFiniteVec(worldPos) ||
		    !std::isfinite(eyeAngles.x) || !std::isfinite(eyeAngles.y) || !std::isfinite(eyeAngles.z) ||
		    !std::isfinite(viewW) || !std::isfinite(viewH) || viewW <= 1.0f || viewH <= 1.0f)
		{
			return false;
		}

		Vector vf{}, vr{}, vu{};
		QAngle::AngleVectors(eyeAngles, &vf, &vr, &vu);
		const Vector v = worldPos - eyeOrigin;
		const float z = Dot3(v, vf);
		if (!std::isfinite(z) || z < 1.0f)
			return false;

		const float safeFov = ClampFinite(fovDeg, 10.0f, 170.0f, 90.0f);
		const float tanX = std::tan(safeFov * 0.5f * kDegToRad);
		if (!std::isfinite(tanX) || tanX <= 1e-4f)
			return false;
		const float aspect = (std::isfinite(aspectOverride) && aspectOverride > 0.1f && aspectOverride < 10.0f)
			? aspectOverride
			: (viewW / viewH);
		const float tanY = tanX / aspect;

		const float sx = (0.5f + 0.5f * Dot3(v, vr) / (z * tanX)) * viewW;
		const float sy = (0.5f - 0.5f * Dot3(v, vu) / (z * tanY)) * viewH;
		if (!std::isfinite(sx) || !std::isfinite(sy))
			return false;
		outSx = sx;
		outSy = sy;
		if (outZ)
			*outZ = z;
		return true;
	}

	// Selection updated in HudUpdate runs immediately before RenderView increments s_RenderFrameId,
	// so the current frame's valid selection has selFrame == renderFrame - 1 (or == renderFrame
	// when refreshed mid-frame by FindUseEntity). Accept a <= 1 frame lag window.
	inline bool IsHandSelectionFreshForRender(uint64_t renderFrameId, uint64_t selFrameId) noexcept
	{
		return renderFrameId >= selFrameId && (renderFrameId - selFrameId) <= 1ULL;
	}

	// Picks the active viewmodel projection aspect when available, falling back to eye view aspect
	// or render-target pixel aspect so viewmodel-attached overlays always align with DrawViewModels.
	inline float ResolveOverlayProjectionAspect(
		float preferredAspect, float viewAspect, float viewW, float viewH) noexcept
	{
		if (std::isfinite(preferredAspect) && preferredAspect > 0.1f && preferredAspect < 10.0f)
			return preferredAspect;
		if (std::isfinite(viewAspect) && viewAspect > 0.1f && viewAspect < 10.0f)
			return viewAspect;
		if (std::isfinite(viewW) && std::isfinite(viewH) && viewW > 1.0f && viewH > 1.0f)
			return viewW / viewH;
		return 1.0f;
	}

	// Physical real-crouch state machine with standing baseline & hysteresis.
	struct RealCrouchState
	{
		float    standingHeightM = 0.0f;
		float    candidateStandM = 0.0f;
		uint16_t candidateStandFrames = 0;
		bool     hasStandingBaseline = false;
		bool     isCrouched = false;
	};

	inline bool UpdateRealCrouch(
		RealCrouchState& st,
		float            hmdHeightM,
		bool             poseValid,
		float            dropThresholdCm,
		float            hysteresisCm,
		bool             enabled) noexcept
	{
		if (!enabled || !poseValid || !std::isfinite(hmdHeightM) || hmdHeightM < 0.25f || hmdHeightM > 2.60f)
		{
			st.isCrouched = false;
			st.candidateStandFrames = 0;
			return false;
		}

		const float clampedDrop = ClampFinite(dropThresholdCm, VRConfigBounds::kRealCrouchDropMinCm, VRConfigBounds::kRealCrouchDropMaxCm, 35.0f);
		const float clampedHyst = ClampFinite(
			hysteresisCm,
			VRConfigBounds::kRealCrouchHystMinCm,
			std::max(VRConfigBounds::kRealCrouchHystMinCm, std::min(VRConfigBounds::kRealCrouchHystMaxCm, clampedDrop - 5.0f)),
			5.0f);

		if (!st.hasStandingBaseline)
		{
			if (hmdHeightM >= 0.90f && hmdHeightM <= 2.30f)
			{
				st.standingHeightM = hmdHeightM;
				st.hasStandingBaseline = true;
			}
			st.isCrouched = false;
			return false;
		}

		if (!st.isCrouched && hmdHeightM > st.standingHeightM && hmdHeightM <= 2.30f)
		{
			// Prevent single tracking spikes / headset lifts from irreversibly ratcheting standingHeightM upward.
			if (hmdHeightM <= st.standingHeightM + 0.08f)
			{
				st.standingHeightM = std::min(hmdHeightM, st.standingHeightM + 0.002f);
				st.candidateStandFrames = 0;
			}
			else if (st.candidateStandFrames == 0 || std::fabs(hmdHeightM - st.candidateStandM) > 0.04f)
			{
				st.candidateStandM = hmdHeightM;
				st.candidateStandFrames = 1;
			}
			else if (++st.candidateStandFrames >= 45u)
			{
				st.standingHeightM = st.candidateStandM;
				st.candidateStandFrames = 0;
			}
		}
		else
		{
			st.candidateStandFrames = 0;
		}

		const float dropCm = (st.standingHeightM - hmdHeightM) * 100.0f;
		if (!st.isCrouched)
		{
			if (dropCm >= clampedDrop)
				st.isCrouched = true;
		}
		else
		{
			const float standThresholdCm = (clampedDrop - clampedHyst > 5.0f) ? (clampedDrop - clampedHyst) : 5.0f;
			if (dropCm <= standThresholdCm)
				st.isCrouched = false;
		}

		return st.isCrouched;
	}

	// Sweeps a padded sphere segment against an axis-aligned OBB in local space.
	// Returns hit fraction in [0..1] (0.0f if start is already inside), or 2.0f on miss / non-finite input.
	inline float SweepSphereAgainstLocalOBB(
		const Vector& localStart,
		const Vector& localEnd,
		const Vector& obbMins,
		const Vector& obbMaxs,
		float padRadius) noexcept
	{
		if (!IsFiniteVec(localStart) || !IsFiniteVec(localEnd) ||
		    !IsFiniteVec(obbMins) || !IsFiniteVec(obbMaxs) ||
		    !std::isfinite(padRadius))
		{
			return 2.0f;
		}
		if (padRadius < 0.0f || obbMins.x > obbMaxs.x || obbMins.y > obbMaxs.y || obbMins.z > obbMaxs.z)
			return 2.0f;
		const float minB[3] = { obbMins.x - padRadius, obbMins.y - padRadius, obbMins.z - padRadius };
		const float maxB[3] = { obbMaxs.x + padRadius, obbMaxs.y + padRadius, obbMaxs.z + padRadius };
		const float s[3] = { localStart.x, localStart.y, localStart.z };
		const float d[3] = { localEnd.x - localStart.x, localEnd.y - localStart.y, localEnd.z - localStart.z };
		for (int a = 0; a < 3; ++a)
		{
			if (!std::isfinite(minB[a]) || !std::isfinite(maxB[a]) || !std::isfinite(d[a]) || minB[a] > maxB[a])
				return 2.0f;
		}

		if (s[0] >= minB[0] && s[0] <= maxB[0] &&
		    s[1] >= minB[1] && s[1] <= maxB[1] &&
		    s[2] >= minB[2] && s[2] <= maxB[2])
		{
			return 0.0f;
		}

		float tEnter = 0.0f;
		float tExit = 1.0f;
		for (int a = 0; a < 3; ++a)
		{
			if (std::fabs(d[a]) < 1e-6f)
			{
				if (s[a] < minB[a] || s[a] > maxB[a])
					return 2.0f;
			}
			else
			{
				const float invD = 1.0f / d[a];
				float t0 = (minB[a] - s[a]) * invD;
				float t1 = (maxB[a] - s[a]) * invD;
				if (!std::isfinite(t0) || !std::isfinite(t1))
					return 2.0f;
				if (t0 > t1)
					std::swap(t0, t1);
				if (t0 > tEnter)
					tEnter = t0;
				if (t1 < tExit)
					tExit = t1;
				if (tEnter > tExit)
					return 2.0f;
			}
		}
		return (tEnter >= 0.0f && tEnter <= 1.0f) ? tEnter : 2.0f;
	}

	// Applies WaterReflectionMode (0=Full, 1=WorldOnly, 2=Cheap) to Source's WaterRenderInfo_t flags0 byte.
	// Bit layout verified from client.dll+0x18CC90 / 0x197DC0:
	//   0x01=CheapWater, 0x02=Reflect, 0x04=Refract, 0x08=ReflectEntities, 0x10=ReflectOnlyMarkedEntities.
	inline uint8_t ApplyWaterReflectionModeBits(uint8_t flags0, int waterReflectionMode) noexcept
	{
		if (waterReflectionMode == 1) // WorldOnly: keep live world/skybox reflection, skip $reflectentities
		{
			flags0 = static_cast<uint8_t>(flags0 & ~0x08u);
		}
		else if (waterReflectionMode == 2) // Cheap: disable expensive reflection pass & force cheap water
		{
			flags0 = static_cast<uint8_t>((flags0 & ~(0x02u | 0x08u | 0x10u)) | 0x01u);
		}
		return flags0;
	}

	// Physical fingertip button touch stays enabled while holding Grip (e.g. Meta Quest 3 / Index pointing
	// pose with middle/ring/pinky curled and index extended), as long as the hand is bare and not holding
	// a prop or driving an active CUseController (valve/crank).
	inline bool CanOpenHandTouchButtons(
		bool  calibrating,
		bool  holdsProp,
		bool  useCtrlHoldingThisHand,
		bool  busyWithInventory,
		bool  isBareHand,
		float indexCurl) noexcept
	{
		return !calibrating && !holdsProp && !useCtrlHoldingThisHand &&
		       !busyWithInventory && isBareHand &&
		       std::isfinite(indexCurl) && (indexCurl < 0.72f);
	}

	// Minimal-pullback button touch retraction evaluator: tracks the deepest real-finger penetration
	// along the button's outward normal and unlatches as soon as the player pulls back by threshold,
	// even while the virtual finger remains pinned on the wall/keypad surface from over-penetration.
	struct ButtonPressRetractEval
	{
		float updatedMinRawProj = 0.0f;
		bool  retracted         = false;
	};

	inline ButtonPressRetractEval EvaluateButtonRetraction(
		float currentRawProj,
		float prevMinRawProj,
		bool  isMomentaryHold,
		float impulseRetractDist   = 0.16f, // ~3.7 mm real-finger pullback for keypad/impulse buttons
		float momentaryRetractDist = 0.85f) noexcept // ~20 mm deliberate pullback for hold buttons
	{
		ButtonPressRetractEval res{};
		if (!std::isfinite(currentRawProj) || !std::isfinite(prevMinRawProj))
		{
			res.updatedMinRawProj = std::isfinite(prevMinRawProj) ? prevMinRawProj : 0.0f;
			res.retracted = false;
			return res;
		}
		res.updatedMinRawProj = std::min(prevMinRawProj, currentRawProj);
		const float threshold = isMomentaryHold ? momentaryRetractDist : impulseRetractDist;
		res.retracted = (currentRawProj - res.updatedMinRawProj) >= threshold;
		return res;
	}

	// Guards re-triggering after unlatching near/inside a button surface so only a genuine
	// forward push stroke (never continued pull-back or lateral sliding) fires the next click.
	inline bool CanRepressAfterButtonUnlatch(
		float currentRawProj,
		float peakRetractProj,
		float rawInwardSpeed,
		float minRepressPushDist = 0.14f, // ~3.2 mm forward push from retraction peak
		float minApproachSpeed   = 0.45f) noexcept
	{
		if (!std::isfinite(currentRawProj) || !std::isfinite(peakRetractProj) || !std::isfinite(rawInwardSpeed))
			return false;
		const float inwardTravel = peakRetractProj - currentRawProj;
		return (inwardTravel >= minRepressPushDist) && (rawInwardSpeed >= minApproachSpeed);
	}

	// Clamps/snaps WaterResolution (-reflectionTextureSize) to supported Source power-of-2 sizes: 512, 1024, or 2048.
	inline int SanitizeWaterResolution(int requested) noexcept
	{
		if (requested <= 768)
			return 512;
		if (requested <= 1536)
			return 1024;
		return 2048;
	}

	// Maps eye AntiAliasing setting (0/2/4/8) to water RT MSAA sample count (capped at 8x).
	inline uint32_t ComputeWaterMsaaSamples(uint32_t eyeAntiAliasing) noexcept
	{
		if (eyeAntiAliasing >= 8u)
			return 8u;
		if (eyeAntiAliasing >= 4u)
			return 4u;
		if (eyeAntiAliasing >= 2u)
			return 2u;
		return 0u;
	}

	// Held loose battery arrangement in VR hand, sized to INFRA's v_light.mdl (Maglite 3D: 210.5mm x 41.5mm barrel)
	// and v_camera.mdl (compact camera: 129.3mm x 75.8mm x 19.9mm) at VRScale = 43.2 (1u = 23.15mm):
	//   - D-cells:  3x stacked end-to-end (scale 1.04 -> 32.2mm dia x 59.7mm each, 179.0mm stack), '+' nubs thumb-forward.
	//   - AA-cells: 2x side-by-side rotated 180 deg relative to each other (scale 0.94 -> 14.5mm dia x 43.9mm each, 29.6mm pair).
	inline constexpr float kSingleDBatteryRawLen    = 2.479f; // battery_d_single.vvd X span (-1.239..+1.239)
	inline constexpr float kSingleAABatteryRawDiam  = 0.667f; // battery_aa_single.vvd YZ span
	inline constexpr float kHeldDBatteryScale       = 1.04f;
	inline constexpr float kHeldAABatteryScale      = 0.94f;
	inline constexpr float kHeldDBatteryPitch       = kSingleDBatteryRawLen * kHeldDBatteryScale;          // 2.578u (flush + to -)
	inline constexpr float kHeldAABatteryPairSpace  = kSingleAABatteryRawDiam * kHeldAABatteryScale + 0.025f; // 0.652u (15.1mm c-to-c)

	struct HeldBatteryCellTransform
	{
		Vector center{ 0.0f, 0.0f, 0.0f };
		Vector axisX{ 1.0f, 0.0f, 0.0f }; // -X = positive nub (+), +X = flat negative base (-)
		Vector axisY{ 0.0f, 1.0f, 0.0f };
		Vector axisZ{ 0.0f, 0.0f, 1.0f }; // +Z = front STALENERGY label
		float  scale = 1.0f;
	};

	struct HeldBatteryLayout
	{
		HeldBatteryCellTransform cells[3]{};
		int    count = 0;
		Vector groupCenter{ 0.0f, 0.0f, 0.0f };
		Vector stackAxis{ 1.0f, 0.0f, 0.0f };
		float  halfSpan = 0.0f;
	};

	inline HeldBatteryLayout BuildHeldBatteryLayout(
		bool isDBattery,
		const Vector& palmCenter,
		const Vector& thumbRadialDir,
		const Vector& fingerDistalDir,
		const Vector& palmOutwardNormal) noexcept
	{
		HeldBatteryLayout out{};
		const Vector uThumb  = NormalizeSafe(thumbRadialDir,    Vector(0.0f, 1.0f, 0.0f));
		const Vector uDistal = NormalizeSafe(fingerDistalDir,   Vector(1.0f, 0.0f, 0.0f));
		const Vector uPalm   = NormalizeSafe(palmOutwardNormal, Vector(0.0f, 0.0f, 1.0f));

		if (isDBattery)
		{
			// Anatomical Maglite palm-crease slope (~24 deg toward dorsal at thumb web) clears the thumb cleanly.
			const Vector stackAxis = NormalizeSafe(uThumb * 0.92f - uPalm * 0.44f + uDistal * 0.06f, uThumb);
			const Vector groupCenter = palmCenter + uDistal * 0.70f + uPalm * 0.72f;
			const Vector cellX = -stackAxis; // -X (+ button nub) faces +stackAxis (thumb-side forward)
			const Vector cellZ = NormalizeSafe(uPalm - cellX * Dot3(uPalm, cellX), uPalm);
			const Vector cellY = NormalizeSafe(Cross3(cellZ, cellX), uDistal);

			out.count = 3;
			out.groupCenter = groupCenter;
			out.stackAxis = stackAxis;
			out.halfSpan = 1.5f * kHeldDBatteryPitch;
			for (int i = 0; i < 3; ++i)
			{
				const float slotOffset = static_cast<float>(i - 1) * kHeldDBatteryPitch;
				out.cells[i].center = groupCenter + stackAxis * slotOffset;
				out.cells[i].axisX = cellX;
				out.cells[i].axisY = cellY;
				out.cells[i].axisZ = cellZ;
				out.cells[i].scale = kHeldDBatteryScale;
			}
		}
		else
		{
			// 2x AA-cells side-by-side along the palm/finger cradle with cell 1 rotated 180 deg around palmOutwardNormal.
			const Vector longAxis = NormalizeSafe(uThumb * 0.94f - uPalm * 0.32f + uDistal * 0.04f, uThumb);
			const Vector sepAxis  = NormalizeSafe(uDistal - longAxis * Dot3(uDistal, longAxis), uDistal);
			const Vector groupCenter = palmCenter + uDistal * 0.50f + uPalm * 0.45f;

			out.count = 2;
			out.groupCenter = groupCenter;
			out.stackAxis = longAxis;
			out.halfSpan = 0.5f * kHeldAABatteryPairSpace;
			for (int i = 0; i < 2; ++i)
			{
				const float sideSign = (i == 0) ? -0.5f : 0.5f;
				const Vector cellX = (i == 0) ? -longAxis : longAxis; // Alternating + / - (180 deg rotated)
				const Vector cellZ = NormalizeSafe(uPalm - cellX * Dot3(uPalm, cellX), uPalm);
				const Vector cellY = NormalizeSafe(Cross3(cellZ, cellX), (i == 0) ? sepAxis : -sepAxis);
				out.cells[i].center = groupCenter + sepAxis * (sideSign * kHeldAABatteryPairSpace);
				out.cells[i].axisX = cellX;
				out.cells[i].axisY = cellY;
				out.cells[i].axisZ = cellZ;
				out.cells[i].scale = kHeldAABatteryScale;
			}
		}

		return out;
	}

	inline void GetHeldBatteryFingerCurlLimits(bool isDBattery, float outMaxCurls[5]) noexcept
	{
		if (!outMaxCurls)
			return;
		if (isDBattery)
		{
			outMaxCurls[0] = 0.36f; // Thumb rests cleanly against upper-side of D-cell stack
			outMaxCurls[1] = 0.70f; // Index
			outMaxCurls[2] = 0.72f; // Middle
			outMaxCurls[3] = 0.69f; // Ring
			outMaxCurls[4] = 0.54f; // Pinky
		}
		else
		{
			outMaxCurls[0] = 0.68f; // Thumb
			outMaxCurls[1] = 0.77f; // Index
			outMaxCurls[2] = 0.80f; // Middle
			outMaxCurls[3] = 0.77f; // Ring
			outMaxCurls[4] = 0.58f; // Pinky
		}
	}
}
