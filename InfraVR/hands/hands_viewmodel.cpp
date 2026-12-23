#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "hand_pose_tables.h"
#include "../core/log.h"
#include "../core/vr_config_bounds.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_entities.h"
#include "../engine/source_materials.h"
#include "../vr/vr_session.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

namespace VRHands
{
	using namespace VRHandsInternal;

	ViewModelLensInfo GetViewModelLensSnapshot()
	{
		LensSnapshotEntry entry{};
		if (!s_LensSnapshotSlot.Read(entry))
			return ViewModelLensInfo{};

		const unsigned long long nowMs = GetTickCount64();
		constexpr unsigned long long kMaxLensAgeMs = 60ULL;
		const bool flashlightFresh = (entry.flashlightTickMs != 0ULL) && !IsTickExpired(nowMs, entry.flashlightTickMs, kMaxLensAgeMs);
		const bool cameraFresh = (entry.cameraTickMs != 0ULL) && !IsTickExpired(nowMs, entry.cameraTickMs, kMaxLensAgeMs);

		ViewModelLensInfo info{};
		if (flashlightFresh)
		{
			info.updated = entry.info.updated;
			info.pos = entry.info.pos;
			info.normal = entry.info.normal;
			info.tailUpdated = entry.info.tailUpdated;
			info.isSuperLight = entry.info.isSuperLight;
			info.tailPos = entry.info.tailPos;
			info.tailNormal = entry.info.tailNormal;
			info.tailAxisU = entry.info.tailAxisU;
			info.tailAxisV = entry.info.tailAxisV;
			info.tailCapRadius = entry.info.tailCapRadius;
		}
		if (cameraFresh)
		{
			info.cameraUpdated = entry.info.cameraUpdated;
			info.camFlashPos = entry.info.camFlashPos;
			info.camFlashNormal = entry.info.camFlashNormal;
			info.camLedPos = entry.info.camLedPos;
			info.camLedNormal = entry.info.camLedNormal;
			info.camBodyPos = entry.info.camBodyPos;
		}
		return info;
	}

	void SyncViewModelMaterialFlags(IMaterialSystem* matSys, bool phoneEquipped, bool resetHandMatCheck)
	{
		if (!matSys)
			return;

		static PinnedMaterialSlot s_AlwaysHiddenMats[4];
		static const char* const s_AlwaysHiddenViewmodelMaterials[4] = {
			"models/characters/player_body_work",
			"models/weapons/v_camera/maglite",
			"models/weapons/v_light/camera",
			"models/weapons/v_superlight/camera"
		};
		static PinnedMaterialSlot s_VisibleViewmodelMats[6];
		static const char* const s_VisibleViewmodelMaterialNames[6] = {
			"models/weapons/v_camera/camera",
			"models/weapons/v_light/maglite",
			"models/weapons/v_superlight/led_flashlight",
			"models/weapons/v_superlight/led_flashlight_backplate",
			"models/weapons/v_superlight/led_flashlight_backplate_skin1",
			"models/weapons/v_superlight/led_flashlight_backplate_skin2"
		};
		static PinnedMaterialSlot s_HandMat;
		static PinnedMaterialSlot s_PhoneMatSlot;

		static IMaterialSystem* s_LastMatSys = nullptr;
		static IMaterial*       s_AppliedHidden[4]{};
		static IMaterial*       s_AppliedVisible[6]{};
		static IMaterial*       s_AppliedHandMat = nullptr;
		static IMaterial*       s_AppliedPhoneMat = nullptr;
		static IMaterial*       s_FailedHiddenMat[4]{};
		static IMaterial*       s_FailedVisibleMat[6]{};
		static IMaterial*       s_FailedHandMat = nullptr;
		static IMaterial*       s_FailedPhoneMat = nullptr;
		static unsigned long long s_RetryHiddenMs[4]{};
		static unsigned long long s_RetryVisibleMs[6]{};
		static unsigned long long s_RetryHandMs = 0ULL;
		static unsigned long long s_RetryPhoneMs = 0ULL;
		static bool             s_HasLastPhoneEquipped = false;
		static bool             s_LastPhoneEquipped = false;
		static bool             s_HasFailedPhoneEquipped = false;
		static bool             s_FailedPhoneEquipped = false;
		static IMaterial*       s_PatchedHandMat = nullptr;

		if (matSys != s_LastMatSys)
		{
			for (auto& slot : s_AlwaysHiddenMats) slot.Release();
			for (auto& slot : s_VisibleViewmodelMats) slot.Release();
			s_HandMat.Release();
			s_PhoneMatSlot.Release();
		}

		if (resetHandMatCheck || matSys != s_LastMatSys)
		{
			s_LastMatSys = matSys;
			for (auto& p : s_AppliedHidden) p = nullptr;
			for (auto& p : s_AppliedVisible) p = nullptr;
			for (auto& p : s_FailedHiddenMat) p = nullptr;
			for (auto& p : s_FailedVisibleMat) p = nullptr;
			for (auto& t : s_RetryHiddenMs) t = 0ULL;
			for (auto& t : s_RetryVisibleMs) t = 0ULL;
			s_AppliedHandMat = nullptr;
			s_AppliedPhoneMat = nullptr;
			s_FailedHandMat = nullptr;
			s_FailedPhoneMat = nullptr;
			s_RetryHandMs = 0ULL;
			s_RetryPhoneMs = 0ULL;
			s_HasLastPhoneEquipped = false;
			s_HasFailedPhoneEquipped = false;
			s_PatchedHandMat = nullptr;
		}

		const unsigned long long nowMs = GetTickCount64();
		std::optional<ScopedMaterialSystemLock> matLock;
		auto ensureMatLock = [&]() -> bool {
			if (!matLock.has_value())
				matLock.emplace(matSys);
			return matLock->IsLocked();
		};

		auto syncSlotFlagOnce = [&](PinnedMaterialSlot& slot, IMaterial*& applied, IMaterial*& failedMat, unsigned long long& lastFailMs, const char* name, bool noDraw) -> IMaterial* {
			IMaterial* m = slot.Get(matSys, name, "Model textures");
			if (!m)
			{
				applied = nullptr;
				failedMat = nullptr;
				lastFailMs = 0ULL;
				return nullptr;
			}
			if (m != applied)
			{
				if (m == failedMat && lastFailMs != 0ULL && nowMs >= lastFailMs && (nowMs - lastFailMs) < 1000ULL)
					return nullptr;
				if (!ensureMatLock())
				{
					failedMat = m;
					lastFailMs = nowMs;
					return nullptr;
				}
				if (SafeSetMaterialVarFlag(m, MATERIAL_VAR_NO_DRAW, noDraw))
				{
					applied = m;
					failedMat = nullptr;
					lastFailMs = 0ULL;
				}
				else
				{
					failedMat = m;
					lastFailMs = nowMs;
					return nullptr;
				}
			}
			else
			{
				failedMat = nullptr;
				lastFailMs = 0ULL;
			}
			return applied;
		};

		for (size_t i = 0; i < 4; ++i)
			syncSlotFlagOnce(s_AlwaysHiddenMats[i], s_AppliedHidden[i], s_FailedHiddenMat[i], s_RetryHiddenMs[i], s_AlwaysHiddenViewmodelMaterials[i], true);

		for (size_t i = 0; i < 6; ++i)
			syncSlotFlagOnce(s_VisibleViewmodelMats[i], s_AppliedVisible[i], s_FailedVisibleMat[i], s_RetryVisibleMs[i], s_VisibleViewmodelMaterialNames[i], false);

		IMaterial* mat = syncSlotFlagOnce(s_HandMat, s_AppliedHandMat, s_FailedHandMat, s_RetryHandMs, "models/characters/player_hands", false);
		if (!mat)
			s_PatchedHandMat = nullptr;

		if (mat && mat != s_PatchedHandMat && ensureMatLock())
		{
			// Event-driven matte VR shading patch (runs on initial load, IMaterial* reload,
			// IMaterialSystem change, or level transition without periodic mat_queue_mode 2 lock polling).

			typedef void(__thiscall* tSetFloatValue)(void*, float);
			typedef void(__thiscall* tSetIntValue)(void*, int);
			typedef void(__thiscall* tSetVecValue)(void*, const float*, int);
			typedef void(__thiscall* tSetUndefined)(void*);

			// Binary-verified against INFRA bin/materialsystem.dll CMaterialVar vtable (RVA 0x962D4).
			auto getVarVtbl = [&](const char* name) -> std::pair<void*, const uintptr_t*>
			{
				bool found = false;
				void* var = mat->FindVar(name, &found, false);
				if (!found || !var || !SigScanner::IsReadableMemoryRange(var, sizeof(uintptr_t)))
					return { nullptr, nullptr };
				const uintptr_t vtAddr = *reinterpret_cast<const uintptr_t*>(var);
				if (!vtAddr || !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(vtAddr), SourceEntities::kCMaterialVarMinVtblSize))
					return { nullptr, nullptr };
				return { var, reinterpret_cast<const uintptr_t*>(vtAddr) };
			};

			auto setIntVar = [&](const char* name, int val) {
				auto [var, vt] = getVarVtbl(name);
				if (var && vt)
				{
					auto fnSet = *reinterpret_cast<const tSetIntValue*>(reinterpret_cast<uintptr_t>(vt) + SourceEntities::kCMaterialVarSetIntVtblOff);
					if (fnSet && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnSet)))
						fnSet(var, val);
				}
			};
			auto setFloatVar = [&](const char* name, float val) {
				auto [var, vt] = getVarVtbl(name);
				if (var && vt)
				{
					auto fnSet = *reinterpret_cast<const tSetFloatValue*>(reinterpret_cast<uintptr_t>(vt) + SourceEntities::kCMaterialVarSetFloatVtblOff);
					if (fnSet && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnSet)))
						fnSet(var, val);
				}
			};
			auto setVec3Var = [&](const char* name, float x, float y, float z) {
				auto [var, vt] = getVarVtbl(name);
				if (var && vt)
				{
					auto fnSet = *reinterpret_cast<const tSetVecValue*>(reinterpret_cast<uintptr_t>(vt) + SourceEntities::kCMaterialVarSetVecPtrVtblOff);
					if (fnSet && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnSet)))
					{
						const float v[3] = { x, y, z };
						fnSet(var, v, 3);
					}
				}
			};
			auto setUndefinedVar = [&](const char* name) {
				auto [var, vt] = getVarVtbl(name);
				if (var && vt)
				{
					auto fnUndef = *reinterpret_cast<const tSetUndefined*>(reinterpret_cast<uintptr_t>(vt) + SourceEntities::kCMaterialVarSetUndefinedVtblOff);
					if (fnUndef && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnUndef)))
						fnUndef(var);
				}
			};

			setIntVar("$phong", 0);
			setIntVar("$rimlight", 0);
			setFloatVar("$phongboost", 0.0f);
			setFloatVar("$rimlightboost", 0.0f);
			setFloatVar("$phongexponent", 0.0f);
			setFloatVar("$rimlightexponent", 0.0f);
			setVec3Var("$phongtint", 0.0f, 0.0f, 0.0f);
			setVec3Var("$phongfresnelranges", 0.0f, 0.0f, 0.0f);
			setVec3Var("$color2", 0.82f, 0.78f, 0.76f);
			setUndefinedVar("$lightwarptexture");
			setUndefinedVar("$envmap");
			// Rebuilds VertexLitGeneric static shader state (PHONG=0, RIMLIGHT=0, LIGHTWARP=0)
			// while holding reentrant IMaterialSystem::Lock().
			mat->RefreshPreservingMaterialVars();
			VRLog::Info("Patched player_hands material (%p) to matte VR shading and refreshed shader state.", mat);
			s_PatchedHandMat = mat;
		}

		IMaterial* phoneMat = s_PhoneMatSlot.Get(matSys, "models/weapons/v_phone/mobile_phone_001", "Model textures");
		if (!phoneMat)
		{
			s_AppliedPhoneMat = nullptr;
			s_FailedPhoneMat = nullptr;
			s_RetryPhoneMs = 0ULL;
			s_HasLastPhoneEquipped = false;
			s_HasFailedPhoneEquipped = false;
		}
		else if (phoneMat == s_AppliedPhoneMat && s_HasLastPhoneEquipped && s_LastPhoneEquipped == phoneEquipped)
		{
			s_FailedPhoneMat = nullptr;
			s_RetryPhoneMs = 0ULL;
			s_HasFailedPhoneEquipped = false;
		}
		else
		{
			const bool sameFailedAttempt =
				(phoneMat == s_FailedPhoneMat) &&
				s_HasFailedPhoneEquipped &&
				(s_FailedPhoneEquipped == phoneEquipped) &&
				(s_RetryPhoneMs != 0ULL) &&
				(nowMs >= s_RetryPhoneMs) &&
				((nowMs - s_RetryPhoneMs) < 1000ULL);
			if (!sameFailedAttempt)
			{
				if (ensureMatLock() && SafeSetMaterialVarFlag(phoneMat, MATERIAL_VAR_NO_DRAW, !phoneEquipped))
				{
					s_AppliedPhoneMat = phoneMat;
					s_FailedPhoneMat = nullptr;
					s_RetryPhoneMs = 0ULL;
					s_LastPhoneEquipped = phoneEquipped;
					s_HasLastPhoneEquipped = true;
					s_HasFailedPhoneEquipped = false;
				}
				else
				{
					s_FailedPhoneMat = phoneMat;
					s_FailedPhoneEquipped = phoneEquipped;
					s_HasFailedPhoneEquipped = true;
					s_RetryPhoneMs = nowMs;
				}
			}
		}
	}

	void PublishMainThreadViewModelState(const VR* vr, void* vm0Renderable, void* vm1Renderable, bool isBareRightHand)
	{
		MainThreadViewModelStatePod pod{};
		pod.active = (vm0Renderable != nullptr || vm1Renderable != nullptr);
		pod.vm0Renderable = reinterpret_cast<uintptr_t>(vm0Renderable);
		pod.vm1Renderable = reinterpret_cast<uintptr_t>(vm1Renderable);
		pod.isBareRightHand = isBareRightHand;
		if (vr)
		{
			pod.leftHanded = vr->m_LeftHanded;
			pod.flashlightEquipped = vr->m_FlashlightEquipped;
			pod.bareHandPitchOffsetDeg = vr->m_BareHandPitchOffsetDeg;
			pod.bareHandYawOffsetDeg = vr->m_BareHandYawOffsetDeg;
			std::memcpy(pod.leftCurls, vr->m_LeftFingerCurl, sizeof(pod.leftCurls));
			std::memcpy(pod.rightCurls, vr->m_RightFingerCurl, sizeof(pod.rightCurls));
			std::memcpy(pod.leftSplays, vr->m_LeftFingerSplay, sizeof(pod.leftSplays));
			std::memcpy(pod.rightSplays, vr->m_RightFingerSplay, sizeof(pod.rightSplays));
			if (pod.flashlightEquipped)
			{
				pod.flashlightFlipBlend = EvaluateFlashlightGripBlend(vr->m_FlashlightOverhandGrip);
			}
			else
			{
				SyncFlashlightGripWhenBare(vr->m_FlashlightOverhandGrip);
				pod.flashlightFlipBlend = vr->m_FlashlightOverhandGrip ? 1.0f : 0.0f;
			}
		}
		s_FastVm0Renderable.store(pod.vm0Renderable, std::memory_order_release);
		s_FastVm1Renderable.store(pod.vm1Renderable, std::memory_order_release);
		s_MainThreadVmStateSlot.Write(pod);

		const bool clearFlashlightLens = !vr || !vr->m_FlashlightEquipped;
		const bool clearCameraLens = !vr || isBareRightHand || vr->m_PhoneEquipped;
		if (clearFlashlightLens || clearCameraLens)
		{
			s_LensSnapshotSlot.Update([&](LensSnapshotEntry& entry) {
				if (clearFlashlightLens)
				{
					entry.flashlightTickMs = 0ULL;
					entry.info.updated = false;
					entry.info.tailUpdated = false;
				}
				if (clearCameraLens)
				{
					entry.cameraTickMs = 0ULL;
					entry.info.cameraUpdated = false;
				}
			});
		}
	}

	bool IsPublishedViewModelRenderableOrUnknown(const void* renderable) noexcept
	{
		const uintptr_t vm0 = s_FastVm0Renderable.load(std::memory_order_acquire);
		const uintptr_t vm1 = s_FastVm1Renderable.load(std::memory_order_acquire);
		if (vm0 == 0u && vm1 == 0u)
			return true;
		if (!renderable)
			return true;
		const uintptr_t ptr = reinterpret_cast<uintptr_t>(renderable);
		return (ptr == vm0 || ptr == vm1);
	}

	uintptr_t GetPublishedVm0Renderable() noexcept
	{
		return s_FastVm0Renderable.load(std::memory_order_acquire);
	}

	// Out-of-line slow path holding the 6 KiB backupBones[128] buffer so non-viewmodel DrawModelExecute
	// calls (500-2000+/frame) avoid both VirtualQuery syscalls and __chkstk prologue overhead.
	static __declspec(noinline) bool ApplyViewModelHandRigSlow(
		const DrawModelStateSubset* dms,
		const ModelRenderInfo_t& info,
		matrix3x4_t* activeBones,
		int numBones,
		bool isCameraVm,
		bool isPhoneVm,
		bool isLightVm,
		bool isSuperLightVm,
		const MainThreadViewModelStatePod& vmSnap,
		const float* maxFingerCurlOverride,
		ViewModelLensInfo* outLensInfo)
	{
		bool isDrawingVm0 = (isCameraVm || isPhoneVm);
		bool isBareRightHand = vmSnap.isBareRightHand;
		const bool leftHandedSnap = vmSnap.leftHanded;
		const bool flashlightEquippedSnap = vmSnap.flashlightEquipped;
		float leftCurlsSnap[5]{};
		float rightCurlsSnap[5]{};
		float leftSplaysSnap[4]{};
		float rightSplaysSnap[4]{};
		std::memcpy(leftCurlsSnap, vmSnap.leftCurls, sizeof(leftCurlsSnap));
		std::memcpy(rightCurlsSnap, vmSnap.rightCurls, sizeof(rightCurlsSnap));
		std::memcpy(leftSplaysSnap, vmSnap.leftSplays, sizeof(leftSplaysSnap));
		std::memcpy(rightSplaysSnap, vmSnap.rightSplays, sizeof(rightSplaysSnap));
		const float flashlightFlipBlendSnap = vmSnap.flashlightFlipBlend;
		if (dms->m_pRenderable)
		{
			const uintptr_t renderable = reinterpret_cast<uintptr_t>(dms->m_pRenderable);
			if (vmSnap.vm0Renderable != 0 && renderable == vmSnap.vm0Renderable)
			{
				isDrawingVm0 = true;
				isBareRightHand = (isLightVm || isSuperLightVm) ? true : vmSnap.isBareRightHand;
			}
			else if (vmSnap.vm1Renderable != 0 && renderable == vmSnap.vm1Renderable)
			{
				isDrawingVm0 = false;
			}
			else if (vmSnap.vm0Renderable != 0 || vmSnap.vm1Renderable != 0)
			{
				// Foreign/world/prop entity using a v_*.mdl asset — never hijack it as a local player viewmodel.
				return false;
			}
		}

		matrix3x4_t backupBones[128];
		std::memcpy(backupBones, activeBones, sizeof(matrix3x4_t) * numBones);

		const matrix3x4_t* pModelToWorld = dms->m_pModelToWorld ? dms->m_pModelToWorld : info.pModelToWorld;
		const unsigned long long nowMs = GetTickCount64();

		float clampBuf[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		const bool physicalLeftForHand = isDrawingVm0 ? leftHandedSnap : !leftHandedSnap;
		const float* effectiveMaxCurl = maxFingerCurlOverride;
		if (!effectiveMaxCurl && GetFingerCurlLimits(physicalLeftForHand, clampBuf))
			effectiveMaxCurl = clampBuf;

		HandSurfaceFingerPose surfacePose{};
		const HandSurfaceFingerPose* effectiveSurfacePose = nullptr;
		if (!effectiveMaxCurl &&
			ReadSurfaceFingerSlot(physicalLeftForHand ? 1 : 0, surfacePose, nowMs, 250ULL) &&
			surfacePose.blendAlpha > 0.002f)
		{
			effectiveSurfacePose = &surfacePose;
		}

		// Converts a physical-hand surface pose to opposite-handed model space when the active mesh rig is reflected.
		auto mirrorSurfacePoseForOppositeRig = [](const HandSurfaceFingerPose* src, const float curls5[5], bool toRightModel, HandSurfaceFingerPose& dst) -> const HandSurfaceFingerPose*
		{
			if (!src)
				return nullptr;
			dst = *src;
			for (int f = 0; f < 4; ++f)
				dst.fingerSplayDeg[f] = -dst.fingerSplayDeg[f];
			dst.thumbSplayDeg[0] = -dst.thumbSplayDeg[0];
			dst.thumbSplayDeg[1] = -dst.thumbSplayDeg[1];
			float srcNomThumb[3]{}, dstNomThumb[3]{};
			EvalBareThumbCurlDeg(curls5[0], srcNomThumb, toRightModel);
			EvalBareThumbCurlDeg(curls5[0], dstNomThumb, !toRightModel);
			for (int k = 0; k < 3; ++k)
				dst.thumbCurlDeg[k] = dstNomThumb[k] + (dst.thumbCurlDeg[k] - srcNomThumb[k]);
			return &dst;
		};

		auto applyVisualWristOverride = [&](int wristBone, bool cachePhoneOpen, HandSkinPreset preset, ModelToWristMode mode, bool cacheDirectMatrix = false, const matrix3x4_t* directMat = nullptr)
		{
			if (cacheDirectMatrix && directMat)
			{
				if (IsRotationBasisValid(*directMat))
					WriteModelToWristSlot(isDrawingVm0 ? 0 : 1, *directMat, cachePhoneOpen, preset, mode, nowMs);
			}
			else if (pModelToWorld && wristBone >= 0 && wristBone < numBones &&
			         IsRotationBasisValid(*pModelToWorld) && IsRotationBasisValid(backupBones[wristBone]))
			{
				matrix3x4_t mInv{}, mToWrist{};
				InvertOrtho3x4(*pModelToWorld, mInv);
				Mul3x4(mInv, backupBones[wristBone], mToWrist);
				if (IsRotationBasisValid(mToWrist))
					WriteModelToWristSlot(isDrawingVm0 ? 0 : 1, mToWrist, cachePhoneOpen, preset, mode, nowMs);
			}
		};

		ViewModelLensInfo nextLens{};

		// Compresses the forearm bone along its local +X axis anchored strictly at the wrist joint
		// so the ~5.1 cm protruding forearm stub shrinks to a clean ~1.4 cm wrist cuff with zero seam gap.
		auto shortenForearmBone = [&](int forearmBone, int wristBone)
		{
			if (forearmBone < 0 || forearmBone >= numBones || wristBone < 0 || wristBone >= numBones)
				return;
			matrix3x4_t& fa = activeBones[forearmBone];
			const matrix3x4_t& wr = activeBones[wristBone];
			if (!IsRotationBasisValid(fa) || !IsRotationBasisValid(wr))
				return;
			const Vector fPos(fa[0][3], fa[1][3], fa[2][3]);
			const Vector wPos(wr[0][3], wr[1][3], wr[2][3]);
			const Vector fX(fa[0][0], fa[1][0], fa[2][0]);
			const float wristDist = DotProduct(wPos - fPos, fX);
			if (!std::isfinite(wristDist) || wristDist < 4.0f || wristDist > 24.0f)
				return;
			constexpr float kForearmLenScale = 0.28f;
			constexpr float kForearmRadScale = 0.96f;
			const float shift = wristDist * (1.0f - kForearmLenScale);
			for (int r = 0; r < 3; ++r)
			{
				fa[r][0] *= kForearmLenScale;
				fa[r][1] *= kForearmRadScale;
				fa[r][2] *= kForearmRadScale;
				fa[r][3] += fX[r] * shift;
			}
		};

		// Optional separate bare-hand orientation fine-tune around the wrist pivot (does not affect tools).
		auto applyBareHandAngleOffset = [&](int forearmBone, int wristBone, bool isLeftModel)
		{
			const float pitchDeg = VRMath::ClampFinite(
				vmSnap.bareHandPitchOffsetDeg,
				VRConfigBounds::kBareHandAngleMinDeg,
				VRConfigBounds::kBareHandAngleMaxDeg,
				0.0f);
			const float yawDeg = VRMath::ClampFinite(
				vmSnap.bareHandYawOffsetDeg,
				VRConfigBounds::kBareHandAngleMinDeg,
				VRConfigBounds::kBareHandAngleMaxDeg,
				0.0f);
			if (std::fabs(pitchDeg) <= 0.01f && std::fabs(yawDeg) <= 0.01f)
				return;
			if (wristBone < 0 || wristBone >= numBones || !IsRotationBasisValid(backupBones[wristBone]))
				return;
			matrix3x4_t rOff{}, newWrist{};
			BuildJointDeltaRotation(pitchDeg, isLeftModel ? -yawDeg : yawDeg, rOff);
			const matrix3x4_t oldWrist = backupBones[wristBone];
			Mul3x4(oldWrist, rOff, newWrist);
			backupBones[wristBone] = newWrist;
			activeBones[wristBone] = newWrist;
			if (forearmBone >= 0 && forearmBone < numBones && IsRotationBasisValid(backupBones[forearmBone]))
			{
				matrix3x4_t invOld{}, delta{}, newFa{};
				InvertOrtho3x4(oldWrist, invOld);
				Mul3x4(newWrist, invOld, delta);
				Mul3x4(delta, backupBones[forearmBone], newFa);
				backupBones[forearmBone] = newFa;
				activeBones[forearmBone] = newFa;
			}
		};

		if (isDrawingVm0)
		{
			const auto& rCurls  = leftHandedSnap ? leftCurlsSnap  : rightCurlsSnap;
			const auto& rSplays = leftHandedSnap ? leftSplaysSnap : rightSplaysSnap;
			HandSurfaceFingerPose mirroredVm0Surf{};
			const HandSurfaceFingerPose* vm0Surf = leftHandedSnap
				? mirrorSurfacePoseForOppositeRig(effectiveSurfacePose, rCurls, true, mirroredVm0Surf)
				: effectiveSurfacePose;

			// Shared vm0 bare/equipped rig pipeline: positions bare hand wrist, runs AnimateHandRig,
			// shortens the forearm cuff first, then collapses unused bones onto the shortened cuff.
			auto rigVm0Hand = [&](
				int forearmBone,
				int wristBone,
				const matrix3x4_t& bareForearmMat,
				const matrix3x4_t& bareWristMat,
				bool bareMode,
				bool usePhoneOpen,
				bool cachePhoneOpen,
				HandSkinPreset preset,
				ModelToWristMode mode,
				const int thumbBones[3],
				const int fingerBones[4][4],
				int collapseBeforeCount,
				int collapseAfterStart,
				int extraCollapseA,
				int extraCollapseB)
			{
				if (bareMode && pModelToWorld)
				{
					Mul3x4(*pModelToWorld, bareForearmMat, backupBones[forearmBone]);
					Mul3x4(*pModelToWorld, bareWristMat,   backupBones[wristBone]);
					activeBones[forearmBone] = backupBones[forearmBone];
					activeBones[wristBone]   = backupBones[wristBone];
					applyBareHandAngleOffset(forearmBone, wristBone, false);
				}
				applyVisualWristOverride(wristBone, cachePhoneOpen, preset, mode);

				AnimateHandRig(numBones, wristBone, thumbBones, fingerBones, backupBones, activeBones,
				               rCurls, rSplays, effectiveMaxCurl, false, bareMode, usePhoneOpen, vm0Surf);
				shortenForearmBone(forearmBone, wristBone);

				const float wx = (forearmBone >= 0 && forearmBone < numBones) ? activeBones[forearmBone][0][3] : 0.0f;
				const float wy = (forearmBone >= 0 && forearmBone < numBones) ? activeBones[forearmBone][1][3] : 0.0f;
				const float wz = (forearmBone >= 0 && forearmBone < numBones) ? activeBones[forearmBone][2][3] : 0.0f;
				for (int b = 0; b < collapseBeforeCount; ++b)
					CollapseBoneToPoint(activeBones, numBones, b, wx, wy, wz);
				if (collapseAfterStart >= 0)
				{
					for (int b = collapseAfterStart; b < numBones; ++b)
						CollapseBoneToPoint(activeBones, numBones, b, wx, wy, wz);
				}
				if (extraCollapseA >= 0)
					CollapseBoneToPoint(activeBones, numBones, extraCollapseA, wx, wy, wz);
				if (extraCollapseB >= 0)
					CollapseBoneToPoint(activeBones, numBones, extraCollapseB, wx, wy, wz);
			};

			if (isCameraVm)
			{
				static constexpr int kCamRightThumb[3] = { 28, 29, 30 };
				static constexpr int kCamRightFingers[4][4] = {
					{ 24, 25, 26, 27 },
					{ 20, 21, 22, 23 },
					{ 16, 17, 18, 19 },
					{ 12, 13, 14, 15 }
				};
				rigVm0Hand(
					8, 9, s_CamRightForearm, s_CamRightHand,
					isBareRightHand, false, false, HandSkinPreset::RightCam,
					isBareRightHand ? ModelToWristMode::Bare : ModelToWristMode::Camera,
					kCamRightThumb, kCamRightFingers,
					8, 31, isBareRightHand ? 10 : -1, isBareRightHand ? 11 : -1);

				if (leftHandedSnap && pModelToWorld)
				{
					ReflectBonesAcrossModelY(*pModelToWorld, activeBones, 0, numBones - 1);
					if (outLensInfo)
						outLensInfo->flipCull = true;
				}

				if (isBareRightHand)
				{
					nextLens.cameraUpdated = false;
					if (outLensInfo)
						outLensInfo->cameraUpdated = false;
				}
				else if (numBones > 10 && IsRotationBasisValid(activeBones[10]))
				{
					const matrix3x4_t& W10 = activeBones[10];
					const Vector camBody(W10[0][3], W10[1][3], W10[2][3]);
					const Vector camFlash = TransformPoint3x4(W10, -1.65f, -0.48f, 1.08f);
					const Vector camFlashN = NormalizeSafe(Vector(-W10[0][1], -W10[1][1], -W10[2][1]), Vector(0.0f, -1.0f, 0.0f));
					const Vector camLed = TransformPoint3x4(W10, -2.05f, 0.43f, 1.25f);
					const Vector camLedN = NormalizeSafe(Vector(W10[0][1], W10[1][1], W10[2][1]), Vector(0.0f, 1.0f, 0.0f));

					nextLens.camBodyPos = camBody;
					nextLens.camFlashPos = camFlash;
					nextLens.camFlashNormal = camFlashN;
					nextLens.camLedPos = camLed;
					nextLens.camLedNormal = camLedN;
					nextLens.cameraUpdated = true;

					if (outLensInfo)
					{
						outLensInfo->camBodyPos = camBody;
						outLensInfo->camFlashPos = camFlash;
						outLensInfo->camFlashNormal = camFlashN;
						outLensInfo->camLedPos = camLed;
						outLensInfo->camLedNormal = camLedN;
						outLensInfo->cameraUpdated = true;
					}
				}
				else
				{
					nextLens.cameraUpdated = false;
					if (outLensInfo)
						outLensInfo->cameraUpdated = false;
				}
			}
			else if (isPhoneVm)
			{
				static constexpr int kPhoneRightThumb[3] = { 33, 34, 35 };
				static constexpr int kPhoneRightFingers[4][4] = {
					{ 36, 37, 38, 39 },
					{ 40, 41, 42, 43 },
					{ 44, 45, 46, 47 },
					{ 48, 49, 50, 51 }
				};
				rigVm0Hand(
					31, 32, s_PhoneRightForearm, s_CamRightHand,
					isBareRightHand, true, isBareRightHand,
					isBareRightHand ? HandSkinPreset::RightPhone : HandSkinPreset::RightCam,
					isBareRightHand ? ModelToWristMode::Bare : ModelToWristMode::Phone,
					kPhoneRightThumb, kPhoneRightFingers,
					31, -1, isBareRightHand ? 52 : -1, isBareRightHand ? 53 : -1);

				if (leftHandedSnap && pModelToWorld)
				{
					// Reflect arm/hand/chassis (0..52) across Y=0; keep bone 53 right-handed (det=+1) on mirrored screen face
					// when phone is equipped so C_VGuiScreen UI text stays legible, or include collapsed bone 53 when bare.
					const int maxRefBone = isBareRightHand ? (numBones - 1) : std::min(52, numBones - 1);
					ReflectBonesAcrossModelY(*pModelToWorld, activeBones, 0, maxRefBone);
					if (!isBareRightHand && numBones > 53 && IsRotationBasisValid(backupBones[53]))
					{
						matrix3x4_t invM{}, loc53{};
						InvertOrtho3x4(*pModelToWorld, invM);
						Mul3x4(invM, backupBones[53], loc53);
						const matrix3x4_t mirrored53 = MirrorModelWristForLeftHanded(loc53);
						Mul3x4(*pModelToWorld, mirrored53, activeBones[53]);
					}
					if (outLensInfo)
						outLensInfo->flipCull = true;
				}

				if (!isBareRightHand && numBones > 53 && IsRotationBasisValid(activeBones[53]))
				{
					const matrix3x4_t& B53 = activeBones[53];
					PhoneScreenQuad pq{};
					pq.ul = TransformPoint3x4(B53, 0.200f,  2.090f,  1.130f);
					const Vector ur = TransformPoint3x4(B53, 0.200f,  2.090f, -1.140f);
					const Vector ll = TransformPoint3x4(B53, 0.200f, -1.750f,  1.130f);
					pq.rightVec = ur - pq.ul;
					pq.downVec = ll - pq.ul;
					pq.widthLenSq = DotProduct(pq.rightVec, pq.rightVec);
					pq.heightLenSq = DotProduct(pq.downVec, pq.downVec);
					pq.normal = NormalizeSafe(
						Vector(B53[0][0], B53[1][0], B53[2][0]),
						Vector(0.0f, 0.0f, 1.0f));
					WritePhoneScreenSlot(pq, nowMs);
				}
				else
				{
					s_PhoneScreenSlot.Clear();
				}
			}
			else if (isLightVm)
			{
				static constexpr int kLightRightThumb[3] = { 27, 28, 29 };
				static constexpr int kLightRightFingers[4][4] = {
					{ 23, 24, 25, 26 },
					{ 19, 20, 21, 22 },
					{ 15, 16, 17, 18 },
					{ 11, 12, 13, 14 }
				};
				rigVm0Hand(
					8, 9, s_CamRightForearm, s_CamRightHand,
					true, false, false, HandSkinPreset::RightCam,
					ModelToWristMode::Bare,
					kLightRightThumb, kLightRightFingers,
					8, 30, 10, -1);

				if (leftHandedSnap && pModelToWorld)
				{
					ReflectBonesAcrossModelY(*pModelToWorld, activeBones, 0, numBones - 1);
					if (outLensInfo)
						outLensInfo->flipCull = true;
				}
			}
			else if (isSuperLightVm)
			{
				static constexpr int kSuperLightRightThumb[3] = { 26, 27, 28 };
				static constexpr int kSuperLightRightFingers[4][4] = {
					{ 22, 23, 24, 25 },
					{ 18, 19, 20, 21 },
					{ 14, 15, 16, 17 },
					{ 10, 11, 12, 13 }
				};
				rigVm0Hand(
					8, 9, s_CamRightForearm, s_CamRightHand,
					true, false, false, HandSkinPreset::RightSuper,
					ModelToWristMode::Bare,
					kSuperLightRightThumb, kSuperLightRightFingers,
					8, 29, -1, -1);

				if (leftHandedSnap && pModelToWorld)
				{
					ReflectBonesAcrossModelY(*pModelToWorld, activeBones, 0, numBones - 1);
					if (outLensInfo)
						outLensInfo->flipCull = true;
				}
			}

			if (!isCameraVm)
			{
				nextLens.cameraUpdated = false;
				if (outLensInfo)
					outLensInfo->cameraUpdated = false;
			}
		}
		else if (isPhoneVm)
		{
			// Bare off-hand on vm1 rendering v_phone.mdl's Right-Hand rig (bones 31..51).
			if (!pModelToWorld)
			{
				if (outLensInfo)
					outLensInfo->suppressStandardDraw = true;
				return false;
			}
			matrix3x4_t virtWrist{};
			{
				matrix3x4_t hBase = leftHandedSnap ? MirrorModelWristForLeftHanded(s_LightLeftHand) : s_LightLeftHand;
				const float pitchDeg = VRMath::ClampFinite(
					vmSnap.bareHandPitchOffsetDeg,
					VRConfigBounds::kBareHandAngleMinDeg,
					VRConfigBounds::kBareHandAngleMaxDeg,
					0.0f);
				const float yawDeg = VRMath::ClampFinite(
					vmSnap.bareHandYawOffsetDeg,
					VRConfigBounds::kBareHandAngleMinDeg,
					VRConfigBounds::kBareHandAngleMaxDeg,
					0.0f);
				if (std::fabs(pitchDeg) > 0.01f || std::fabs(yawDeg) > 0.01f)
				{
					matrix3x4_t rOff{}, hRot{};
					BuildJointDeltaRotation(pitchDeg, leftHandedSnap ? yawDeg : -yawDeg, rOff);
					Mul3x4(hBase, rOff, hRot);
					hBase = hRot;
				}
				Mul3x4(*pModelToWorld, hBase, virtWrist);
				const matrix3x4_t slotMat = leftHandedSnap ? MirrorModelWristForLeftHanded(hBase) : hBase;
				applyVisualWristOverride(32, true, HandSkinPreset::LeftPhone, ModelToWristMode::Bare, true, &slotMat);
			}

			matrix3x4_t invCamRight{}, forearmRel{};
			InvertOrtho3x4(s_CamRightHand, invCamRight);
			Mul3x4(invCamRight, s_PhoneRightForearm, forearmRel);

			backupBones[32] = virtWrist;
			activeBones[32] = virtWrist;
			Mul3x4(virtWrist, forearmRel, backupBones[31]);
			activeBones[31] = backupBones[31];

			static constexpr int kPhoneRightThumb[3] = { 33, 34, 35 };
			static constexpr int kPhoneRightFingers[4][4] = {
				{ 36, 37, 38, 39 },
				{ 40, 41, 42, 43 },
				{ 44, 45, 46, 47 },
				{ 48, 49, 50, 51 }
			};
			const auto& lCurls  = leftHandedSnap ? rightCurlsSnap  : leftCurlsSnap;
			const auto& lSplays = leftHandedSnap ? rightSplaysSnap : leftSplaysSnap;

			HandSurfaceFingerPose mirroredSurfPose{};
			const HandSurfaceFingerPose* rightSurfPose = effectiveSurfacePose;
			if (!leftHandedSnap && effectiveSurfacePose)
				rightSurfPose = mirrorSurfacePoseForOppositeRig(effectiveSurfacePose, lCurls, true, mirroredSurfPose);

			AnimateHandRig(numBones, 32, kPhoneRightThumb, kPhoneRightFingers, backupBones, activeBones,
			               lCurls, lSplays, effectiveMaxCurl, false, true, true, rightSurfPose);
			shortenForearmBone(31, 32);

			// Only reflect Z when vm1 is a physical Left Hand; in LeftHanded mode vm1 is a physical Right Hand.
			if (!leftHandedSnap)
			{
				matrix3x4_t invVirtWrist{};
				InvertOrtho3x4(virtWrist, invVirtWrist);
				for (int b = 31; b <= 51 && b < numBones; ++b)
				{
					matrix3x4_t localB{};
					Mul3x4(invVirtWrist, activeBones[b], localB);
					localB[2][0] = -localB[2][0];
					localB[2][1] = -localB[2][1];
					localB[2][2] = -localB[2][2];
					localB[2][3] = -localB[2][3];
					Mul3x4(virtWrist, localB, activeBones[b]);
				}
				if (outLensInfo)
					outLensInfo->flipCull = true;
			}

			const float wx = activeBones[31][0][3], wy = activeBones[31][1][3], wz = activeBones[31][2][3];
			for (int b = 0; b <= 30; ++b)
				CollapseBoneToPoint(activeBones, numBones, b, wx, wy, wz);
			for (int b = 52; b < numBones; ++b)
				CollapseBoneToPoint(activeBones, numBones, b, wx, wy, wz);

			nextLens.updated = false;
			nextLens.tailUpdated = false;
			if (outLensInfo)
			{
				outLensInfo->updated = false;
				outLensInfo->tailUpdated = false;
			}
		}
		else if (isLightVm || isSuperLightVm)
		{
			const bool isBareLeftHand = !flashlightEquippedSnap;
			if (isBareLeftHand && pModelToWorld)
			{
				Mul3x4(*pModelToWorld, s_LightLeftForearm, backupBones[32]);
				Mul3x4(*pModelToWorld, s_LightLeftHand,    backupBones[33]);
				activeBones[32] = backupBones[32];
				activeBones[33] = backupBones[33];
				applyBareHandAngleOffset(32, 33, true);
			}
			applyVisualWristOverride(33, false, isSuperLightVm ? HandSkinPreset::LeftSuper : HandSkinPreset::LeftLight,
				isBareLeftHand ? ModelToWristMode::Bare : ModelToWristMode::Flashlight);

			const float wx = backupBones[33][0][3], wy = backupBones[33][1][3], wz = backupBones[33][2][3];
			for (int b = 0; b <= 31; ++b)
				CollapseBoneToPoint(activeBones, numBones, b, wx, wy, wz);

			static constexpr int kLeftThumb[3] = { 52, 53, 54 };
			static constexpr int kLeftFingers[4][4] = {
				{ 48, 49, 50, 51 },
				{ 44, 45, 46, 47 },
				{ 40, 41, 42, 43 },
				{ 36, 37, 38, 39 }
			};
			const auto& lCurls  = leftHandedSnap ? rightCurlsSnap  : leftCurlsSnap;
			const auto& lSplays = leftHandedSnap ? rightSplaysSnap : leftSplaysSnap;
			HandSurfaceFingerPose mirroredVm1Surf{};
			const HandSurfaceFingerPose* vm1Surf = leftHandedSnap
				? mirrorSurfacePoseForOppositeRig(effectiveSurfacePose, lCurls, false, mirroredVm1Surf)
				: effectiveSurfacePose;

			AnimateHandRig(numBones, 33, kLeftThumb, kLeftFingers, backupBones, activeBones,
			               lCurls, lSplays, effectiveMaxCurl, true, isBareLeftHand, false, vm1Surf);
			shortenForearmBone(32, 33);

			if (isBareLeftHand)
			{
				CollapseBoneToPoint(activeBones, numBones, 34, wx, wy, wz);
				CollapseBoneToPoint(activeBones, numBones, 35, wx, wy, wz);
				CollapseBoneToPoint(activeBones, numBones, 55, wx, wy, wz);
				CollapseBoneToPoint(activeBones, numBones, 56, wx, wy, wz);
				if (leftHandedSnap && pModelToWorld)
				{
					ReflectBonesAcrossModelY(*pModelToWorld, activeBones, 0, numBones - 1);
					if (outLensInfo)
						outLensInfo->flipCull = true;
				}
				nextLens.updated = false;
				nextLens.tailUpdated = false;
				if (outLensInfo)
				{
					outLensInfo->updated = false;
					outLensInfo->tailUpdated = false;
				}
			}
			else
			{
				const int propBone  = isSuperLightVm ? 55 : 34;
				const int childBone = isSuperLightVm ? 56 : 35;

				const Vector localPivot = isSuperLightVm
					? Vector(0.0f, 0.0f, 6.100f)
					: Vector(-0.1565f, 0.2275f, 0.3510f);
				const Vector localBarrel = isSuperLightVm
					? Vector(0.0f, 0.0f, -1.0f)
					: NormalizeSafe(Vector(0.0831f, -0.9892f, -0.1201f), Vector(0.0f, -1.0f, 0.0f));
				const Vector localLens = isSuperLightVm
					? Vector(0.0f, 0.0f, -0.25f)
					: Vector(0.350f, -5.803f, -0.381f);
				const Vector localTail = isSuperLightVm
					? Vector(0.0f, 0.0f, 12.46f)
					: Vector(-0.68413f, 6.14524f, 1.12118f);
				const Vector localTailNorm = isSuperLightVm
					? Vector(0.0f, 0.0f, 1.0f)
					: NormalizeSafe(Vector(-0.095191f, 0.986078f, 0.136340f), Vector(0.0f, 1.0f, 0.0f));

				Vector localTailU(1.0f, 0.0f, 0.0f);
				Vector localTailV(0.0f, 1.0f, 0.0f);
				if (!isSuperLightVm)
				{
					localTailU = NormalizeSafe(
						Vector(1.0f, 0.0f, 0.0f) - localTailNorm * localTailNorm.x,
						Vector(1.0f, 0.0f, 0.0f));
					localTailV = NormalizeSafe(
						CrossProduct(localTailNorm, localTailU),
						Vector(0.0f, 0.0f, 1.0f));
				}
				const float tailRadius = isSuperLightVm ? 0.720f : 0.6867f;

				const float flipBlend = flashlightFlipBlendSnap;
				const float thetaDeg = flipBlend * 180.0f;
				const float overhandPitchDownDeg = flipBlend * 15.0f;
				if ((thetaDeg > 0.001f || overhandPitchDownDeg > 0.001f) &&
				    numBones > propBone && numBones > 33 && IsRotationBasisValid(activeBones[propBone]))
				{
					const matrix3x4_t& W_hand = backupBones[33];
					const matrix3x4_t& W_prop = activeBones[propBone];
					const Vector pivotWorld = TransformPoint3x4(W_prop, localPivot.x, localPivot.y, localPivot.z);
					const Vector barrelWorld = NormalizeSafe(RotateVec3x4(W_prop, localBarrel), Vector(1.0f, 0.0f, 0.0f));
					const Vector palmOutward(W_hand[0][1], W_hand[1][1], W_hand[2][1]);
					const Vector handDistal(W_hand[0][0], W_hand[1][0], W_hand[2][0]);
					Vector orthoAxis = palmOutward - barrelWorld * DotProduct(palmOutward, barrelWorld);
					if (DotProduct(orthoAxis, orthoAxis) <= 1e-4f)
						orthoAxis = handDistal - barrelWorld * DotProduct(handDistal, barrelWorld);
					const Vector axisWorld = NormalizeSafe(orthoAxis, Vector(0.0f, 0.0f, 1.0f));

					auto rotateBoneAroundAxis = [&](int b, const Vector& rotAxis, float rotDeg)
					{
						if (b < 0 || b >= numBones || !IsRotationBasisValid(activeBones[b]))
							return;
						matrix3x4_t& M = activeBones[b];
						const Vector col0 = VectorRotate(Vector(M[0][0], M[1][0], M[2][0]), rotAxis, rotDeg);
						const Vector col1 = VectorRotate(Vector(M[0][1], M[1][1], M[2][1]), rotAxis, rotDeg);
						const Vector col2 = VectorRotate(Vector(M[0][2], M[1][2], M[2][2]), rotAxis, rotDeg);
						const Vector pos(M[0][3], M[1][3], M[2][3]);
						const Vector newPos = pivotWorld + VectorRotate(pos - pivotWorld, rotAxis, rotDeg);
						M = matrix3x4_t(col0, col1, col2, newPos);
						backupBones[b] = M;
					};

					if (thetaDeg > 0.001f)
					{
						rotateBoneAroundAxis(propBone, axisWorld, thetaDeg);
						rotateBoneAroundAxis(childBone, axisWorld, thetaDeg);
					}

					if (overhandPitchDownDeg > 0.001f)
					{
						const Vector flippedBarrel = NormalizeSafe(
							RotateVec3x4(activeBones[propBone], localBarrel),
							Vector(1.0f, 0.0f, 0.0f));
						const Vector handDistalUnit = NormalizeSafe(handDistal, Vector(0.0f, 0.0f, -1.0f));
						const Vector downPerp = handDistalUnit - flippedBarrel * DotProduct(handDistalUnit, flippedBarrel);
						if (DotProduct(downPerp, downPerp) > 1e-4f)
						{
							const Vector downUnit = NormalizeSafe(downPerp, Vector(0.0f, 0.0f, -1.0f));
							const Vector pitchAxis = NormalizeSafe(CrossProduct(flippedBarrel, downUnit), axisWorld);
							rotateBoneAroundAxis(propBone, pitchAxis, overhandPitchDownDeg);
							rotateBoneAroundAxis(childBone, pitchAxis, overhandPitchDownDeg);
						}
					}
				}

				if (leftHandedSnap && pModelToWorld)
				{
					ReflectBonesAcrossModelY(*pModelToWorld, activeBones, 0, numBones - 1);
					if (outLensInfo)
						outLensInfo->flipCull = true;
				}

				if (numBones > propBone && IsRotationBasisValid(activeBones[propBone]))
				{
					const matrix3x4_t& W_final = activeBones[propBone];
					const Vector lensPos = TransformPoint3x4(W_final, localLens.x, localLens.y, localLens.z);
					const Vector lensNorm = NormalizeSafe(RotateVec3x4(W_final, localBarrel), Vector(1.0f, 0.0f, 0.0f));
					const Vector tailCenter = TransformPoint3x4(W_final, localTail.x, localTail.y, localTail.z);
					const Vector tailNorm = NormalizeSafe(RotateVec3x4(W_final, localTailNorm), Vector(0.0f, 0.0f, -1.0f));
					const Vector tailU = NormalizeSafe(RotateVec3x4(W_final, localTailU), Vector(1.0f, 0.0f, 0.0f));
					const Vector tailV = NormalizeSafe(RotateVec3x4(W_final, localTailV), Vector(0.0f, 1.0f, 0.0f));

					nextLens.pos = lensPos;
					nextLens.normal = lensNorm;
					nextLens.isSuperLight = isSuperLightVm;
					nextLens.tailPos = tailCenter;
					nextLens.tailNormal = tailNorm;
					nextLens.tailAxisU = tailU;
					nextLens.tailAxisV = tailV;
					nextLens.tailCapRadius = tailRadius;
					nextLens.updated = true;
					nextLens.tailUpdated = true;

					if (outLensInfo)
					{
						outLensInfo->pos = lensPos;
						outLensInfo->normal = lensNorm;
						outLensInfo->isSuperLight = isSuperLightVm;
						outLensInfo->tailPos = tailCenter;
						outLensInfo->tailNormal = tailNorm;
						outLensInfo->tailAxisU = tailU;
						outLensInfo->tailAxisV = tailV;
						outLensInfo->tailCapRadius = tailRadius;
						outLensInfo->updated = true;
						outLensInfo->tailUpdated = true;
					}
				}
				else
				{
					nextLens.updated = false;
					nextLens.tailUpdated = false;
					if (outLensInfo)
					{
						outLensInfo->updated = false;
						outLensInfo->tailUpdated = false;
					}
				}
			}
		}

		UpdateViewModelLensSnapshot(nowMs, isDrawingVm0, [&](ViewModelLensInfo& dst)
		{
			if (isDrawingVm0)
			{
				dst.cameraUpdated  = nextLens.cameraUpdated;
				dst.camFlashPos    = nextLens.camFlashPos;
				dst.camFlashNormal = nextLens.camFlashNormal;
				dst.camLedPos      = nextLens.camLedPos;
				dst.camLedNormal   = nextLens.camLedNormal;
				dst.camBodyPos     = nextLens.camBodyPos;
			}
			else
			{
				dst.updated       = nextLens.updated;
				dst.pos           = nextLens.pos;
				dst.normal        = nextLens.normal;
				dst.tailUpdated   = nextLens.tailUpdated;
				dst.isSuperLight  = nextLens.isSuperLight;
				dst.tailPos       = nextLens.tailPos;
				dst.tailNormal    = nextLens.tailNormal;
				dst.tailAxisU     = nextLens.tailAxisU;
				dst.tailAxisV     = nextLens.tailAxisV;
				dst.tailCapRadius = nextLens.tailCapRadius;
			}
		});
		return true;
	}

	bool ApplyViewModelHandRig(
		VR* vr,
		Game* game,
		void* dmsState,
		const ModelRenderInfo_t& info,
		matrix3x4_t* activeBones,
		const float* maxFingerCurlOverride,
		ViewModelLensInfo* outLensInfo,
		const char* preResolvedModelName)
	{
		if (outLensInfo)
			*outLensInfo = ViewModelLensInfo{};

		static std::atomic<bool> s_HadActiveRig{ true };
		if (!vr || !vr->m_IsVREnabled)
		{
			if (s_HadActiveRig.exchange(false, std::memory_order_acq_rel))
			{
				s_LensSnapshotSlot.Clear();
				s_PhoneScreenSlot.Clear();
			}
			return false;
		}
		if (!game || !game->m_ModelInfo || !dmsState || !info.pModel || !activeBones)
			return false;

		// Fast path: filter by model name BEFORE touching VirtualQuery or allocating backupBones[128].
		const char* rawModelName = preResolvedModelName
			? preResolvedModelName
			: game->m_ModelInfo->GetModelName(const_cast<model_t*>(info.pModel));
		if (!rawModelName || std::strncmp(rawModelName, "models/weapons/v_", 17) != 0)
			return false;

		const char* vmSub = rawModelName + 17;
		const bool isCameraVm     = (std::strncmp(vmSub, "camera.mdl", 10) == 0);
		const bool isPhoneVm      = (!isCameraVm && std::strncmp(vmSub, "phone.mdl", 9) == 0);
		const bool isLightVm      = (!isCameraVm && !isPhoneVm && std::strncmp(vmSub, "light.mdl", 9) == 0);
		const bool isSuperLightVm = (!isCameraVm && !isPhoneVm && !isLightVm && std::strncmp(vmSub, "superlight.mdl", 14) == 0);
		if (!isCameraVm && !isPhoneVm && !isLightVm && !isSuperLightVm)
			return false;

		const DrawModelStateSubset* dms = static_cast<const DrawModelStateSubset*>(dmsState);
		const int numBones = SigScanner::IsPlausibleUserPtr(dms->m_pStudioHdr, SourceEntities::kStudioHdrNumBonesOffset + sizeof(int))
			? *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(dms->m_pStudioHdr) + SourceEntities::kStudioHdrNumBonesOffset)
			: 0;
		if (numBones < 36 || numBones > 128)
			return false;

		s_HadActiveRig.store(true, std::memory_order_release);

		MainThreadViewModelStatePod vmSnap{};
		if (!s_MainThreadVmStateSlot.Read(vmSnap) || !vmSnap.active)
		{
			if (outLensInfo)
				outLensInfo->suppressStandardDraw = true;
			return false;
		}

		return ApplyViewModelHandRigSlow(
			dms, info, activeBones, numBones,
			isCameraVm, isPhoneVm, isLightVm, isSuperLightVm,
			vmSnap, maxFingerCurlOverride, outLensInfo);
	}
}
