#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "hand_pose_tables.h"
#include "../engine/game.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
	struct FlashlightGripAnimState
	{
		bool initialized = false;
		bool snapPending = false;
		bool hasTime = false;
		float blend = 0.0f; // 0.0 = standard/underhand, 1.0 = overhand (180 deg)
		std::chrono::steady_clock::time_point lastTime{};
	};

	std::mutex s_FlashlightGripAnimMutex;
	FlashlightGripAnimState s_FlashlightGripAnim;
}

namespace VRHandsInternal
{
	void ApplyRadialFullnessToBone(const matrix3x4_t& wKin, const float radialParams[4], float flexSin, matrix3x4_t& outSkinBone)
	{
		const float cy = radialParams[0];
		const float cz = radialParams[1];
		// Subtle curl-dependent palmar pad volume compensation counteracts LBS knuckle pinching under flexion
		const float sy = radialParams[2] * (1.0f + 0.055f * flexSin);
		const float sz = radialParams[3];
		const float ty = cy * (1.0f - sy);
		const float tz = cz * (1.0f - sz);

		for (int r = 0; r < 3; ++r)
		{
			const float x0 = wKin[r][0];
			const float y0 = wKin[r][1];
			const float z0 = wKin[r][2];
			const float w0 = wKin[r][3];
			outSkinBone[r][0] = x0;
			outSkinBone[r][1] = y0 * sy;
			outSkinBone[r][2] = z0 * sz;
			outSkinBone[r][3] = y0 * ty + z0 * tz + w0;
		}
	}

	void BuildJointDeltaRotation(float curlDeg, float splayDeg, matrix3x4_t& outR)
	{
		VRMath::BuildWristDeltaRotation(curlDeg, splayDeg, outR);
	}

	void CollapseBoneToPoint(matrix3x4_t* activeBones, int numBones, int boneIdx, float wx, float wy, float wz)
	{
		if (boneIdx >= 0 && boneIdx < numBones)
		{
			std::memset(&activeBones[boneIdx], 0, sizeof(matrix3x4_t));
			activeBones[boneIdx][0][3] = wx;
			activeBones[boneIdx][1][3] = wy;
			activeBones[boneIdx][2][3] = wz;
		}
	}

	void EvalBareThumbCurlDeg(float c01, float outDeg[3], bool isLeftHandMesh)
	{
		const float c = ClampF(c01, 0.0f, 1.0f);
		if (isLeftHandMesh)
		{
			outDeg[0] = kBareThumbRestDeg[0] + c * (26.0f - kBareThumbRestDeg[0]);
			outDeg[1] = kBareThumbRestDeg[1] + c * (14.0f - kBareThumbRestDeg[1]);
			outDeg[2] = kBareThumbRestDeg[2] + c * (48.0f - kBareThumbRestDeg[2]);
		}
		else
		{
			outDeg[0] = kBareThumbRestDeg[0] + c * (12.0f - kBareThumbRestDeg[0]);
			outDeg[1] = kBareThumbRestDeg[1] + c * (38.0f - kBareThumbRestDeg[1]);
			outDeg[2] = kBareThumbRestDeg[2] + c * (42.0f - kBareThumbRestDeg[2]);
		}
	}

	void EvalBareFingerCurlDeg(int fingerSlot, float c01, float outDeg[4])
	{
		const float c = ClampF(c01, 0.0f, 1.0f);
		// Keep resting/open fingers straight & extended across the low/mid curl range (0.0..0.45)
		// while preserving full fist closure at c = 1.0.
		const float cEff = (fingerSlot == 0)
			? (0.28f * c + 0.72f * c * c)
			: (0.45f * c + 0.55f * c * c);
		const float fullMeta = (fingerSlot >= 2) ? 6.0f : 2.0f;
		outDeg[0] = kBareFingerRestDeg[0] + cEff * (fullMeta - kBareFingerRestDeg[0]);
		outDeg[1] = kBareFingerRestDeg[1] + cEff * (65.0f - kBareFingerRestDeg[1]);
		outDeg[2] = kBareFingerRestDeg[2] + cEff * (70.0f - kBareFingerRestDeg[2]);
		outDeg[3] = kBareFingerRestDeg[3] + cEff * (50.0f - kBareFingerRestDeg[3]);
	}

	void AnimateHandRig(
		int numBones,
		int wristBone,
		const int thumbBones[3],
		const int fingerBones[4][4],
		const matrix3x4_t* backupBones,
		matrix3x4_t* activeBones,
		const float* rawCurls,
		const float* splays,
		const float* maxCurlClamp,
		bool isLeftHandMesh,
		bool isBareHand,
		bool usePhoneOpenTable,
		const HandSurfaceFingerPose* surfacePose)
	{
		if (wristBone < 0 || wristBone >= numBones)
			return;

		float curls[5];
		for (int i = 0; i < 5; ++i)
		{
			const float hi = (isBareHand && maxCurlClamp) ? ClampF(maxCurlClamp[i], 0.0f, 1.0f) : 1.0f;
			curls[i] = ClampF(rawCurls[i], 0.0f, hi);
		}

		const auto& radialThumb = usePhoneOpenTable
			? s_RadialPhoneRightThumb
			: (isLeftHandMesh ? s_RadialLeftThumb : s_RadialRightThumb);
		const auto& radialFingers = usePhoneOpenTable
			? s_RadialPhoneRightFingers
			: (isLeftHandMesh ? s_RadialLeftFingers : s_RadialRightFingers);

		// When the Flashlight is equipped in the Left Hand, keep all joints locked on the handle
		if (isLeftHandMesh && !isBareHand)
		{
			for (int k = 0; k < 3; ++k)
			{
				const int b = thumbBones[k];
				if (b >= 0 && b < numBones)
					ApplyRadialFullnessToBone(backupBones[b], radialThumb[k], 0.25f, activeBones[b]);
			}
			for (int f = 0; f < 4; ++f)
			{
				for (int k = 0; k < 4; ++k)
				{
					const int b = fingerBones[f][k];
					if (b >= 0 && b < numBones)
						ApplyRadialFullnessToBone(backupBones[b], radialFingers[f][k], 0.45f, activeBones[b]);
				}
			}
			return;
		}

		// When the 3D Phone is actively held, preserve its native phone-cradling pose
		if (!isLeftHandMesh && !isBareHand && usePhoneOpenTable)
		{
			for (int k = 0; k < 3; ++k)
			{
				const int b = thumbBones[k];
				if (b >= 0 && b < numBones)
					ApplyRadialFullnessToBone(backupBones[b], radialThumb[k], 0.20f, activeBones[b]);
			}
			for (int f = 0; f < 4; ++f)
			{
				for (int k = 0; k < 4; ++k)
				{
					const int b = fingerBones[f][k];
					if (b >= 0 && b < numBones)
						ApplyRadialFullnessToBone(backupBones[b], radialFingers[f][k], 0.35f, activeBones[b]);
				}
			}
			return;
		}

		const matrix3x4_t& W_wrist_orig = backupBones[wristBone];

		auto rotateChain = [&](const int* chain, int count, const float (*openPose)[3][4],
		                       const float (*radialTable)[4], const float* curlDegPerJoint, const float* splayDegPerJoint)
		{
			matrix3x4_t W_parent_orig = W_wrist_orig;
			matrix3x4_t W_parent_kin  = W_wrist_orig;
			for (int k = 0; k < count; ++k)
			{
				const int b = chain[k];
				if (b < 0 || b >= numBones)
					break;

				const matrix3x4_t& W_b_orig = backupBones[b];
				matrix3x4_t T_local_base{};
				if (isBareHand && openPose)
				{
					std::memcpy(&T_local_base, openPose[k], sizeof(matrix3x4_t));
				}
				else
				{
					matrix3x4_t W_parent_orig_inv{};
					InvertOrtho3x4(W_parent_orig, W_parent_orig_inv);
					Mul3x4(W_parent_orig_inv, W_b_orig, T_local_base);
				}

				matrix3x4_t R_delta{};
				const float splayDeg = splayDegPerJoint ? splayDegPerJoint[k] : 0.0f;
				BuildJointDeltaRotation(curlDegPerJoint[k], splayDeg, R_delta);

				matrix3x4_t T_local_kin{}, W_b_kin{};
				Mul3x4(T_local_base, R_delta, T_local_kin);
				Mul3x4(W_parent_kin, T_local_kin, W_b_kin);

				const float flexSin = (k >= 1 && curlDegPerJoint[k] > 0.0f)
					? std::sin(std::min(curlDegPerJoint[k], 80.0f) * kDeg2Rad)
					: 0.0f;
				ApplyRadialFullnessToBone(W_b_kin, radialTable[k], flexSin, activeBones[b]);

				W_parent_orig = W_b_orig;
				W_parent_kin  = W_b_kin;
			}
		};

		const auto& openThumb = usePhoneOpenTable
			? s_OpenPhoneRightThumb
			: (isLeftHandMesh ? s_OpenCamLeftThumb : s_OpenCamRightThumb);
		const auto& openFingers = usePhoneOpenTable
			? s_OpenPhoneRightFingers
			: (isLeftHandMesh ? s_OpenCamLeftFingers : s_OpenCamRightFingers);

		const bool applySurface = (isBareHand && surfacePose && surfacePose->blendAlpha > 0.002f);
		const float surfAlpha = applySurface ? ClampF(surfacePose->blendAlpha, 0.0f, 1.0f) : 0.0f;

		// 1. Thumb (CMC, MCP, IP)
		const float thumbCurl = curls[0];
		const float thumbFactor = -4.0f + thumbCurl * 3.0f;
		float thumbDeg[3]{};
		if (isBareHand)
		{
			EvalBareThumbCurlDeg(thumbCurl, thumbDeg, isLeftHandMesh);
		}
		else
		{
			thumbDeg[0] = thumbFactor * 2.0f;
			thumbDeg[1] = thumbFactor * 4.0f;
			thumbDeg[2] = thumbFactor * 4.0f;
		}
		const float baseThumbSplay = isBareHand ? ComputeBaseThumbSplayDeg(splays[0], isLeftHandMesh) : 0.0f;
		float thumbSplays[3] = { 0.0f, baseThumbSplay, 0.0f };
		if (applySurface)
		{
			for (int k = 0; k < 3; ++k)
				thumbDeg[k] += (surfacePose->thumbCurlDeg[k] - thumbDeg[k]) * surfAlpha;
			thumbSplays[0] = surfacePose->thumbSplayDeg[0] * surfAlpha;
			thumbSplays[1] = baseThumbSplay + (surfacePose->thumbSplayDeg[1] - baseThumbSplay) * surfAlpha;
		}
		rotateChain(thumbBones, 3, openThumb, radialThumb, thumbDeg, thumbSplays);

		// 2. Index, Middle, Ring, Pinky (Metacarpal, MCP, PIP, DIP)
		for (int f = 0; f < 4; ++f)
		{
			if (!isBareHand)
			{
				if (f >= 1)
				{
					for (int k = 0; k < 4; ++k)
					{
						const int b = fingerBones[f][k];
						if (b >= 0 && b < numBones)
							ApplyRadialFullnessToBone(backupBones[b], radialFingers[f][k], 0.50f, activeBones[b]);
					}
					continue;
				}

				const float c = curls[1];
				const float indexFactor = -2.0f + c * 2.0f;
				const float jointDeg[4] = {
					0.0f,
					indexFactor * 8.0f,
					indexFactor * 7.0f,
					indexFactor * 5.0f
				};
				rotateChain(fingerBones[0], 4, nullptr, radialFingers[0], jointDeg, nullptr);
				continue;
			}

			const float c = curls[f + 1];
			float jointDeg[4]{};
			EvalBareFingerCurlDeg(f, c, jointDeg);
			float splayDeg = ComputeBaseFingerSplayDeg(f, c, splays[f], isLeftHandMesh);
			if (applySurface)
			{
				for (int k = 0; k < 4; ++k)
					jointDeg[k] += (surfacePose->fingerCurlDeg[f][k] - jointDeg[k]) * surfAlpha;
				splayDeg += (surfacePose->fingerSplayDeg[f] - splayDeg) * surfAlpha;
			}
			const float fingerSplays[4] = { 0.0f, splayDeg, 0.0f, 0.0f };
			rotateChain(fingerBones[f], 4, openFingers[f], radialFingers[f], jointDeg, fingerSplays);
		}
	}

	void EvalFingerWorldChainFromWrist(
		const matrix3x4_t& wrist,
		const float openFinger[4][3][4],
		float tipExtent,
		const float deg[4],
		float splayDeg,
		matrix3x4_t outW[4],
		Vector outPts[5])
	{
		matrix3x4_t W_parent = wrist;
		for (int k = 0; k < 4; ++k)
		{
			matrix3x4_t T_base{}, R_delta{}, T_kin{};
			std::memcpy(&T_base, openFinger[k], sizeof(matrix3x4_t));
			BuildJointDeltaRotation(deg[k], (k == 1) ? splayDeg : 0.0f, R_delta);
			Mul3x4(T_base, R_delta, T_kin);
			Mul3x4(W_parent, T_kin, outW[k]);
			outPts[k] = Vector(outW[k][0][3], outW[k][1][3], outW[k][2][3]);
			W_parent = outW[k];
		}
		outPts[4] = TransformPoint3x4(outW[3], tipExtent, 0.0f, 0.0f);
	}

	void EvalMirroredFingerChainFromWrist(
		const matrix3x4_t& wrist,
		const float openFinger[4][3][4],
		float tipExtent,
		const float deg[4],
		float physSplayDeg,
		Vector outPts[5])
	{
		const matrix3x4_t ident(
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f);
		matrix3x4_t wLocal[4]{};
		Vector localPts[5]{};
		EvalFingerWorldChainFromWrist(ident, openFinger, tipExtent, deg, -physSplayDeg, wLocal, localPts);
		for (int i = 0; i < 5; ++i)
			outPts[i] = TransformPoint3x4(wrist, localPts[i].x, localPts[i].y, -localPts[i].z);
	}

	void EvalThumbWorldChainFromWrist(
		const matrix3x4_t& wrist,
		const float openThumb[3][3][4],
		float tipExtent,
		float thumbPalmarSign,
		float baseThumbSplay,
		const float cArr[3],
		const float pArr[2],
		matrix3x4_t outW[3],
		Vector outPts[4])
	{
		matrix3x4_t W_parent = wrist;
		const float splays[3] = {
			thumbPalmarSign * pArr[0],
			baseThumbSplay + thumbPalmarSign * pArr[1],
			0.0f
		};
		for (int k = 0; k < 3; ++k)
		{
			matrix3x4_t T_base{}, R_delta{}, T_kin{};
			std::memcpy(&T_base, openThumb[k], sizeof(matrix3x4_t));
			BuildJointDeltaRotation(cArr[k], splays[k], R_delta);
			Mul3x4(T_base, R_delta, T_kin);
			Mul3x4(W_parent, T_kin, outW[k]);
			outPts[k] = Vector(outW[k][0][3], outW[k][1][3], outW[k][2][3]);
			W_parent = outW[k];
		}
		outPts[3] = TransformPoint3x4(outW[2], tipExtent, 0.0f, 0.0f);
	}

	void EvalMirroredThumbChainFromWrist(
		const matrix3x4_t& wrist,
		const float openThumb[3][3][4],
		float tipExtent,
		float modelThumbPalmarSign,
		float physSplayDeg,
		const float cArr[3],
		const float pArr[2],
		Vector outPts[4])
	{
		const matrix3x4_t ident(
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f);
		matrix3x4_t wLocal[3]{};
		Vector localPts[4]{};
		EvalThumbWorldChainFromWrist(
			ident, openThumb, tipExtent, modelThumbPalmarSign, -physSplayDeg, cArr, pArr, wLocal, localPts);
		for (int i = 0; i < 4; ++i)
			outPts[i] = TransformPoint3x4(wrist, localPts[i].x, localPts[i].y, -localPts[i].z);
	}

	float EvaluateFlashlightGripBlend(bool overhandGrip)
	{
		const float target = overhandGrip ? 1.0f : 0.0f;
		std::lock_guard<std::mutex> lock(s_FlashlightGripAnimMutex);
		const auto now = std::chrono::steady_clock::now();

		if (!s_FlashlightGripAnim.initialized || s_FlashlightGripAnim.snapPending)
		{
			s_FlashlightGripAnim.blend = target;
			s_FlashlightGripAnim.initialized = true;
			s_FlashlightGripAnim.snapPending = false;
			s_FlashlightGripAnim.hasTime = true;
			s_FlashlightGripAnim.lastTime = now;
		}
		else
		{
			const float dt = s_FlashlightGripAnim.hasTime
				? ClampF(std::chrono::duration<float>(now - s_FlashlightGripAnim.lastTime).count(), 0.0f, 0.1f)
				: 0.0f;
			s_FlashlightGripAnim.lastTime = now;
			s_FlashlightGripAnim.hasTime = true;

			constexpr float kFlipDurationSec = 0.130f;
			const float maxStep = dt / kFlipDurationSec;
			const float diff = target - s_FlashlightGripAnim.blend;
			if (std::fabs(diff) <= maxStep)
				s_FlashlightGripAnim.blend = target;
			else
				s_FlashlightGripAnim.blend += (diff > 0.0f) ? maxStep : -maxStep;
		}

		const float t = ClampF(s_FlashlightGripAnim.blend, 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	void SyncFlashlightGripWhenBare(bool overhandGrip)
	{
		const float target = overhandGrip ? 1.0f : 0.0f;
		std::lock_guard<std::mutex> lock(s_FlashlightGripAnimMutex);
		s_FlashlightGripAnim.blend = target;
		s_FlashlightGripAnim.initialized = true;
		s_FlashlightGripAnim.snapPending = false;
		s_FlashlightGripAnim.hasTime = false;
	}
}

namespace VRHands
{
	using namespace VRHandsInternal;

	const char* SelectBareHandModel(Game* game, int* outModelIndex)
	{
		static const char* s_RightHandFallbacks[] = {
			"models/weapons/v_phone.mdl",
			"models/weapons/v_camera.mdl",
			"models/weapons/v_light.mdl",
			"models/weapons/v_superlight.mdl"
		};
		if (game && game->m_ModelInfo)
		{
			for (const char* candidateMdl : s_RightHandFallbacks)
			{
				const int idx = game->m_ModelInfo->GetModelIndex(candidateMdl);
				if (idx != -1)
				{
					if (outModelIndex)
						*outModelIndex = idx;
					return candidateMdl;
				}
			}
		}
		if (outModelIndex)
			*outModelIndex = -1;
		return "models/weapons/v_light.mdl";
	}

	bool IsUsingPhoneBareHandRig(Game* game)
	{
		if (!game || !game->m_ModelInfo)
			return true;
		return game->m_ModelInfo->GetModelIndex("models/weapons/v_phone.mdl") != -1;
	}

	void ResetFlashlightGripAnim()
	{
		std::lock_guard<std::mutex> lock(s_FlashlightGripAnimMutex);
		s_FlashlightGripAnim.snapPending = true;
		s_FlashlightGripAnim.hasTime = false;
		Game* game = Game::Get();
		if (game && game->m_VR)
		{
			s_FlashlightGripAnim.blend = game->m_VR->m_FlashlightOverhandGrip ? 1.0f : 0.0f;
			s_FlashlightGripAnim.initialized = true;
		}
		else
		{
			s_FlashlightGripAnim.initialized = false;
		}
	}

	bool ComputeHandGripPose(
		VR* vr,
		bool physicalLeftHand,
		const Vector& eyePosition,
		VRHandGripPose& outPose,
		bool applyVisualPhysics)
	{
		outPose = VRHandGripPose{};
		if (!vr || !vr->m_IsVREnabled)
			return false;

		const unsigned long long nowMs = GetTickCount64();
		matrix3x4_t modelToWorld{}, wristToWorld{};
		bool usePhoneOpen = false;
		bool isLeftModelRig = false;
		bool mirrorLocalZ = false;
		Vector fwd, left, up;
		if (!ComputeRawControllerWristPose(
			vr, physicalLeftHand, eyePosition, nowMs,
			modelToWorld, wristToWorld, usePhoneOpen, isLeftModelRig, mirrorLocalZ, fwd, left, up))
		{
			return false;
		}

		if (applyVisualPhysics)
		{
			matrix3x4_t visualWrist{};
			if (ReadVisualWristSlot(physicalLeftHand ? 1 : 0, visualWrist, nullptr, nowMs, 250ULL))
			{
				wristToWorld = visualWrist;
			}
			else if (vr->m_IsHoldingObject)
			{
				HeldHandPhysicsFeedback fb{};
				if (GetHeldHandPhysicsFeedback(fb, 250ULL) && fb.holdingLeftHand == physicalLeftHand)
				{
					matrix3x4_t coupledWrist{};
					float alpha = 0.0f;
					ComputeCoupledHeldWrist(fb, wristToWorld, coupledWrist, alpha);
					if (alpha > 0.001f)
					{
						const Vector coupledPos(coupledWrist[0][3], coupledWrist[1][3], coupledWrist[2][3]);
						SlerpOrtho3x4(wristToWorld, coupledWrist, alpha, coupledPos, wristToWorld);
					}
				}
			}
		}

		// Calibrated palmar VVD skin surface and closed-hand grip-hollow center, respecting mirrorLocalZ.
		const float zSign = mirrorLocalZ ? -1.0f : 1.0f;
		const float psx = isLeftModelRig ? 3.92f : 3.88f;
		const float psy = isLeftModelRig ? 0.50f : (usePhoneOpen ? 0.76f : 0.48f);
		const float psz = (isLeftModelRig ? -0.42f : 0.22f) * zSign;
		const float gx  = isLeftModelRig ? 3.92f : 3.88f;
		const float gy  = isLeftModelRig ? 0.92f : (usePhoneOpen ? 1.16f : 0.90f);
		const float gz  = (isLeftModelRig ? -0.42f : 0.22f) * zSign;

		const Vector localPinch(
			isLeftModelRig ? 4.85f : 4.80f,
			isLeftModelRig ? 1.32f : (usePhoneOpen ? 1.44f : 1.18f),
			(isLeftModelRig ? -0.78f : 0.55f) * zSign);

		outPose.wristToWorld = wristToWorld;
		outPose.wristWorldPos = Vector(wristToWorld[0][3], wristToWorld[1][3], wristToWorld[2][3]);
		outPose.palmSkinLocal = Vector(psx, psy, psz);
		outPose.palmSkinWorldPos = TransformPoint3x4(wristToWorld, psx, psy, psz);
		outPose.gripWorldPos = TransformPoint3x4(wristToWorld, gx, gy, gz);
		outPose.pinchWorldPos = TransformPoint3x4(wristToWorld, localPinch.x, localPinch.y, localPinch.z);
		outPose.fingerDistalDir = NormalizeSafe(
			Vector(wristToWorld[0][0], wristToWorld[1][0], wristToWorld[2][0]), fwd);
		outPose.palmOutwardNormal = NormalizeSafe(
			Vector(wristToWorld[0][1], wristToWorld[1][1], wristToWorld[2][1]), up);
		const float thumbSign = physicalLeftHand ? -1.0f : 1.0f;
		outPose.thumbRadialDir = NormalizeSafe(
			Vector(wristToWorld[0][2] * thumbSign, wristToWorld[1][2] * thumbSign, wristToWorld[2][2] * thumbSign), left);
		outPose.isLeftHandMesh = physicalLeftHand;
		outPose.isLeftModelRig = isLeftModelRig;
		outPose.mirrorLocalZ = mirrorLocalZ;
		outPose.usePhoneOpenTable = usePhoneOpen;
		outPose.valid = true;
		return true;
	}

	void EvaluateFingerWorldChain(
		const VRHandGripPose& handPose,
		int fingerIdx,
		float curl01,
		float splay01,
		Vector outJoints[5],
		float outRadii[4])
	{
		if (!outJoints)
			return;

		const float c = ClampF(curl01, 0.0f, 1.0f);
		const float s = ClampF(splay01, -1.0f, 1.0f);
		const bool isLeftPhys = handPose.isLeftHandMesh;
		const bool baseLeftModel = handPose.isLeftModelRig;
		const bool mirrorZ = handPose.mirrorLocalZ;

		static constexpr float kThumbRadii[4]  = { 0.56f, 0.46f, 0.41f, 0.39f };
		static constexpr float kFingerRadii[4][4] = {
			{ 0.54f, 0.44f, 0.39f, 0.35f },
			{ 0.54f, 0.44f, 0.39f, 0.35f },
			{ 0.50f, 0.42f, 0.37f, 0.33f },
			{ 0.48f, 0.39f, 0.34f, 0.30f }
		};

		const int fClamped = (fingerIdx < 0) ? 0 : ((fingerIdx > 4) ? 4 : fingerIdx);
		const float tipX = baseLeftModel ? kLeftTipExtent[fClamped] : kRightTipExtent[fClamped];

		if (fClamped == 0)
		{
			if (outRadii)
			{
				for (int i = 0; i < 4; ++i)
					outRadii[i] = kThumbRadii[i];
			}

			const auto& openThumb = handPose.usePhoneOpenTable
				? s_OpenPhoneRightThumb
				: (baseLeftModel ? s_OpenCamLeftThumb : s_OpenCamRightThumb);
			float jointDeg[3]{};
			EvalBareThumbCurlDeg(c, jointDeg, baseLeftModel);
			const float physSplayDeg = ComputeBaseThumbSplayDeg(s, isLeftPhys);

			if (mirrorZ)
			{
				constexpr float kZeroPitch[2] = { 0.0f, 0.0f };
				Vector p4[4]{};
				EvalMirroredThumbChainFromWrist(
					handPose.wristToWorld, openThumb, tipX, baseLeftModel ? 1.0f : -1.0f, physSplayDeg, jointDeg, kZeroPitch, p4);
				outJoints[0] = p4[0];
				outJoints[1] = p4[1];
				outJoints[2] = p4[2];
				outJoints[3] = (p4[2] + p4[3]) * 0.5f;
				outJoints[4] = p4[3];
				return;
			}

			matrix3x4_t W_parent = handPose.wristToWorld;
			matrix3x4_t W_bone[3]{};
			for (int k = 0; k < 3; ++k)
			{
				matrix3x4_t T_base{}, R_delta{}, T_kin{};
				std::memcpy(&T_base, openThumb[k], sizeof(matrix3x4_t));
				BuildJointDeltaRotation(jointDeg[k], (k == 1) ? physSplayDeg : 0.0f, R_delta);
				Mul3x4(T_base, R_delta, T_kin);
				Mul3x4(W_parent, T_kin, W_bone[k]);
				W_parent = W_bone[k];
			}

			outJoints[0] = Vector(W_bone[0][0][3], W_bone[0][1][3], W_bone[0][2][3]);
			outJoints[1] = Vector(W_bone[1][0][3], W_bone[1][1][3], W_bone[1][2][3]);
			outJoints[2] = Vector(W_bone[2][0][3], W_bone[2][1][3], W_bone[2][2][3]);
			outJoints[3] = TransformPoint3x4(W_bone[2], tipX * 0.5f, 0.0f, 0.0f);
			outJoints[4] = TransformPoint3x4(W_bone[2], tipX, 0.0f, 0.0f);
			return;
		}

		const int f = fClamped - 1;
		if (outRadii)
		{
			for (int i = 0; i < 4; ++i)
				outRadii[i] = kFingerRadii[f][i];
		}

		float jointDeg[4]{};
		EvalBareFingerCurlDeg(f, c, jointDeg);
		const float splayDeg = ComputeBaseFingerSplayDeg(f, c, s, isLeftPhys);
		const auto& openFingers = handPose.usePhoneOpenTable
			? s_OpenPhoneRightFingers
			: (baseLeftModel ? s_OpenCamLeftFingers : s_OpenCamRightFingers);

		if (mirrorZ)
		{
			EvalMirroredFingerChainFromWrist(handPose.wristToWorld, openFingers[f], tipX, jointDeg, splayDeg, outJoints);
			return;
		}

		matrix3x4_t W_tmp[4]{};
		EvalFingerWorldChainFromWrist(handPose.wristToWorld, openFingers[f], tipX, jointDeg, splayDeg, W_tmp, outJoints);
	}

	void ApplyEquippedPhoneTilt(
		Vector& ioVmOrigin,
		Vector& ioFwd,
		Vector& ioRight,
		Vector& ioUp,
		QAngle* outAngles,
		bool leftHanded)
	{
		const float sideSign = leftHanded ? -1.0f : 1.0f;
		const Vector kPivotLocal(19.615f, -8.040f * sideSign, -6.931f);
		const Vector kAxisLocal(-0.3313f * sideSign, -0.9435f, -0.0040f * sideSign);
		constexpr float kPhoneTiltDeg = 25.0f;

		const Vector oldLeft(-ioRight.x, -ioRight.y, -ioRight.z);
		const Vector pivotWorld = ioVmOrigin + (ioFwd * kPivotLocal.x) + (oldLeft * kPivotLocal.y) + (ioUp * kPivotLocal.z);
		const Vector axisWorld = NormalizeSafe(
			(ioFwd * kAxisLocal.x) + (oldLeft * kAxisLocal.y) + (ioUp * kAxisLocal.z),
			ioRight);

		ioFwd = NormalizeSafe(VectorRotate(ioFwd, axisWorld, kPhoneTiltDeg), ioFwd);
		const Vector rotRight = VectorRotate(ioRight, axisWorld, kPhoneTiltDeg);
		ioRight = NormalizeSafe(rotRight - ioFwd * DotProduct(rotRight, ioFwd), ioRight);
		const Vector newLeft(-ioRight.x, -ioRight.y, -ioRight.z);
		ioUp = NormalizeSafe(CrossProduct(ioFwd, newLeft), ioUp);
		ioVmOrigin = pivotWorld - ((ioFwd * kPivotLocal.x) + (newLeft * kPivotLocal.y) + (ioUp * kPivotLocal.z));

		if (outAngles)
		{
			const matrix3x4_t tiltedM(ioFwd, newLeft, ioUp, ioVmOrigin);
			Vector unusedPos;
			Matrix3x4ToAngles(tiltedM, unusedPos, *outAngles);
		}
	}
}
