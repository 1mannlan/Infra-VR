#include "inventory_internal.h"
#include "../core/hand_mirror_math.h"
#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_materials.h"
#include "../engine/source_trace.h"
#include "../hands/vr_hands.h"
#include "../render/screen_quad.h"
#include "../sdk/sdk.h"
#include "../sdk/trace.h"
#include "../vr/vr_session.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
	using VRMath::Dot3;
	using VRMath::Len3;
	using namespace VRInventoryInternal;

	inline constexpr float kDeg2Rad = VRMath::kDegToRad;
	inline constexpr uint32_t kDmeRingCount = 16u;

	bool IsLineOfSightClear(IEngineTrace* trace, const Vector& from, const Vector& to)
	{
		if (!trace)
			return true;
		const Vector delta = to - from;
		const float dist = Len3(delta);
		if (dist <= 0.5f)
			return true;

		CTraceFilterWorldOnly filter;
		CGameTrace tr;
		Ray_t ray;
		ray.Init(from, to);
		trace->TraceRay(ray, CONTENTS_SOLID, &filter, &tr);
		if (!tr.startsolid && (1.0f - tr.fraction) * dist > 1.0f)
			return false;
		return true;
	}

	bool ProjectWorldToEyeScreen(
		const CViewSetup& eyeView,
		float viewW,
		float viewH,
		const Vector& worldPos,
		float& outSx,
		float& outSy,
		float* outZ = nullptr,
		float aspectOverride = 0.0f)
	{
		const float aspect = VRMath::ResolveOverlayProjectionAspect(
			aspectOverride, eyeView.m_flAspectRatio, viewW, viewH);
		return VRMath::ProjectWorldToEyeScreen(
			eyeView.origin,
			QAngle(eyeView.angles.x, eyeView.angles.y, eyeView.angles.z),
			eyeView.fov,
			viewW,
			viewH,
			worldPos,
			outSx,
			outSy,
			outZ,
			aspect);
	}

	struct LocalDrawModelState
	{
		void* m_pStudioHdr = nullptr;
		void* m_pStudioHWData = nullptr;
		void* m_pRenderable = nullptr;
		const matrix3x4_t* m_pModelToWorld = nullptr;
		uint32_t m_decals = 0;
		int m_drawFlags = 0;
		int m_lod = 0;
	};
	static_assert(sizeof(LocalDrawModelState) == 28, "LocalDrawModelState size mismatch");

	class StubClientRenderable;

	class StubClientUnknown
	{
	public:
		uint32_t m_refEHandle = 0xFFFFFFFFu;
		StubClientRenderable* m_pRenderable = nullptr;

		virtual ~StubClientUnknown() = default;                                       // 0 (+0x00)
		virtual void SetRefEHandle(const uint32_t& handle) { m_refEHandle = handle; } // 1 (+0x04)
		virtual const uint32_t& GetRefEHandle() const { return m_refEHandle; }        // 2 (+0x08)
		virtual void* GetCollideable() { return nullptr; }                            // 3 (+0x0C)
		virtual void* GetClientNetworkable() { return nullptr; }                      // 4 (+0x10)
		virtual void* GetClientRenderable() { return m_pRenderable; }                 // 5 (+0x14)
		virtual void* GetIClientEntity() { return nullptr; }                          // 6 (+0x18)
		virtual void* GetBaseEntity() { return nullptr; }                             // 7 (+0x1C)
		virtual void* GetClientThinkable() { return nullptr; }                        // 8 (+0x20)
		virtual void* GetClientAlphaProperty() { return nullptr; }                    // 9 (+0x24)
	};

	class StubClientRenderable
	{
	public:
		Vector m_origin{ 0.0f, 0.0f, 0.0f };
		QAngle m_angles{ 0.0f, 0.0f, 0.0f };
		model_t* m_pModel = nullptr;
		matrix3x4_t m_transform{};
		uint16_t m_renderHandle = 0xFFFFu;
		Vector m_mins{ -16.0f, -16.0f, -16.0f };
		Vector m_maxs{  16.0f,  16.0f,  16.0f };
		StubClientUnknown m_unknown{};

		virtual void* GetIClientUnknown() { m_unknown.m_pRenderable = this; return &m_unknown; }          // 0
		virtual const Vector& GetRenderOrigin() { return m_origin; }                                      // 1
		virtual const QAngle& GetRenderAngles() { return m_angles; }                                      // 2
		virtual bool ShouldDraw() { return true; }                                                        // 3
		virtual int GetRenderFlags() { return 0; }                                                        // 4
		virtual void Unused() {}                                                                          // 5
		virtual uint16_t GetShadowHandle() const { return 0xFFFFu; }                                      // 6
		virtual uint16_t& RenderHandle() { return m_renderHandle; }                                       // 7
		virtual const model_t* GetModel() const { return m_pModel; }                                      // 8
		virtual int DrawModel(int, const void*) { return 1; }                                             // 9
		virtual int GetBody() { return 0; }                                                               // 10
		virtual void GetColorModulation(float* c) { if (c) { c[0] = 1.0f; c[1] = 1.0f; c[2] = 1.0f; } }   // 11
		virtual bool LODTest() { return true; }                                                           // 12
		virtual bool SetupBones(matrix3x4_t* pBoneToWorldOut, int nMaxBones, int, float)                  // 13
		{
			if (pBoneToWorldOut && nMaxBones > 0)
			{
				for (int i = 0; i < nMaxBones; ++i)
					pBoneToWorldOut[i] = m_transform;
			}
			return true;
		}
		virtual void SetupWeights(const matrix3x4_t*, int, float*, float*) {}                             // 14
		virtual void DoAnimationEvents() {}                                                               // 15
		virtual void* GetPVSNotifyInterface() { return nullptr; }                                         // 16
		virtual void GetRenderBounds(Vector& mins, Vector& maxs) { mins = m_mins; maxs = m_maxs; }        // 17
		virtual void GetRenderBoundsWorldspace(Vector& mins, Vector& maxs) { mins = m_origin + m_mins; maxs = m_origin + m_maxs; } // 18
		virtual void GetShadowRenderBounds(Vector& mins, Vector& maxs, int) { mins = m_mins; maxs = m_maxs; } // 19
		virtual bool ShouldReceiveProjectedTextures(int) { return true; }                                 // 20
		virtual bool GetShadowCastDistance(float*, int) const { return false; }                           // 21
		virtual bool GetShadowCastDirection(Vector*, int) const { return false; }                         // 22
		virtual bool IsShadowDirty() { return false; }                                                    // 23
		virtual void MarkShadowDirty(bool) {}                                                             // 24
		virtual StubClientRenderable* GetShadowParent() { return nullptr; }                               // 25
		virtual StubClientRenderable* FirstShadowChild() { return nullptr; }                              // 26
		virtual StubClientRenderable* NextShadowPeer() { return nullptr; }                                // 27
		virtual int ShadowCastType() { return 0; }                                                        // 28
		virtual void CreateModelInstance() {}                                                             // 29
		virtual uint16_t GetModelInstance() { return 0xFFFFu; }                                           // 30
		virtual const matrix3x4_t& RenderableToWorldTransform() { return m_transform; }                   // 31
		virtual int LookupAttachment(const char*) { return -1; }                                          // 32
		virtual bool GetAttachment(int, Vector& absOrigin, QAngle& absAngles)                             // 33
		{
			absOrigin = m_origin;
			absAngles = m_angles;
			return false;
		}
		virtual bool GetAttachment(int, matrix3x4_t& matrix) { matrix = m_transform; return false; }      // 34
		virtual float* GetRenderClipPlane() { return nullptr; }                                           // 35
		virtual int GetSkin() { return 0; }                                                               // 36
		virtual void OnThreadedDrawSetup() {}                                                             // 37
		virtual bool UsesFlexDelayedWeights() { return false; }                                           // 38
		virtual void RecordToolMessage() {}                                                               // 39
		virtual bool ShouldDrawForSplitScreenUser(int) { return true; }                                   // 40
		virtual uint8_t OverrideAlphaModulation(uint8_t nAlpha) { return nAlpha; }                        // 41
		virtual uint8_t OverrideShadowModulation(uint8_t nAlpha) { return nAlpha; }                       // 42
	};

	struct ResolvedWorldModel
	{
		model_t* pModel = nullptr;
		void* pStudioHdr = nullptr;
		void* pStudioHWData = nullptr;
		int numBones = 0;
		bool valid = false;
	};

	const char* ModelKindToPath(ModelKind kind)
	{
		switch (kind)
		{
		case ModelKind::Flashlight:      return kModelFlashlight;
		case ModelKind::SuperFlashlight: return kModelSuperFlashlight;
		case ModelKind::Camera:          return kModelCamera;
		case ModelKind::Phone:           return kModelPhone;
		case ModelKind::DBattery:        return kModelDBattery;
		case ModelKind::AABattery:       return kModelAABattery;
		case ModelKind::DBatterySingle:  return kModelDBatterySingle;
		case ModelKind::AABatterySingle: return kModelAABatterySingle;
		default:                         return nullptr;
		}
	}

	// Per-map cache of immutable model handles (NEVER caches pStudioHdr* or pStudioHWData* across frames due to datacache LRU).
	struct CachedModelMetadata
	{
		bool               populated = false;
		bool               usedFallback = false;
		bool               primaryMissing = false;
		uintptr_t          baseClient = 0;
		model_t*           pModel = nullptr;
		uint16_t           cacheHandle = 0xFFFFu;
		void*              mdlCache = nullptr;
		unsigned long long lastFailMs = 0ULL;
		unsigned long long lastWarmMs = 0ULL;
		unsigned long long lastFallbackRetryMs = 0ULL;
		bool               lastWarmOk = false;
	};

	std::mutex          s_ModelCacheMutex;
	uint64_t            s_ModelCacheGeneration = 0ULL;
	CachedModelMetadata s_ModelCache[static_cast<size_t>(ModelKind::Count)]{};

	// Binary-verified against INFRA bin/datacache.dll (CMDLCache vtable RVA 0x2C1F4) and client.dll MDLCACHE_CRITICAL_SECTION:
	//   slot 14 (+0x38, RVA 0x0C170): IMDLCache::GetHardwareData(MDLHandle_t)
	//   slot 30 (+0x78, RVA 0x050B0): IMDLCache::BeginLock() -> CDataCacheSection::BeginFrameLocking (+0x3C, RVA 0x022D0) on sections 0..2
	//   slot 31 (+0x7C, RVA 0x050E0): IMDLCache::EndLock()   -> CDataCacheSection::EndFrameLocking   (+0x48, RVA 0x02430) on sections 0..2
	//   slot 33 (+0x84, RVA 0x0C220): IMDLCache::FinishPendingLoads() -> completes in-flight async .vvd/.dx90.vtx reads
	// Both BeginFrameLocking/EndFrameLocking maintain a per-thread nested lock counter (reentrant).
	void FinishMdlCachePendingLoads(void* mdlCache) noexcept
	{
		if (!mdlCache)
			return;
		using FnFinishPendingLoads = void(__thiscall*)(void*);
		static SigScanner::VtableSlotCache<> s_FinishPendingCache;
		if (auto fnFinish = s_FinishPendingCache.Resolve<FnFinishPendingLoads>(mdlCache, 33u, 4u))
			fnFinish(mdlCache);
	}

	bool IsStudioHdrErrorModel(const void* pStudioHdr, const char* requestedPath) noexcept
	{
		if (!pStudioHdr)
			return true;
		if (requestedPath && std::strstr(requestedPath, "error.mdl") != nullptr)
			return false;
		// studiohdr_t::name[64] begins at byte offset 12 (0x0C).
		char nameBuf[65]{};
		std::memcpy(nameBuf, reinterpret_cast<const uint8_t*>(pStudioHdr) + 12, 64);
		nameBuf[64] = '\0';
		return (std::strstr(nameBuf, "error.mdl") != nullptr) ||
		       (std::strstr(nameBuf, "ERROR.MDL") != nullptr);
	}
	class ScopedMdlCacheLock
	{
	public:
		explicit ScopedMdlCacheLock(void* mdlCache) noexcept
		{
			static SigScanner::VtableSlotCache<> s_BeginCache;
			static SigScanner::VtableSlotCache<> s_EndCache;
			auto fnBeginLock = s_BeginCache.Resolve<FnVoid>(mdlCache, 30u, 4u);
			auto fnEndLock   = s_EndCache.Resolve<FnVoid>(mdlCache, 31u, 4u);
			if (!fnBeginLock || !fnEndLock)
				return;
			fnBeginLock(mdlCache);
			m_MdlCache = mdlCache;
			m_FnEndLock = fnEndLock;
		}

		~ScopedMdlCacheLock() noexcept
		{
			if (m_MdlCache && m_FnEndLock)
				m_FnEndLock(m_MdlCache);
		}

		ScopedMdlCacheLock(const ScopedMdlCacheLock&) = delete;
		ScopedMdlCacheLock& operator=(const ScopedMdlCacheLock&) = delete;

	private:
		using FnVoid = void(__thiscall*)(void*);
		void*  m_MdlCache = nullptr;
		FnVoid m_FnEndLock = nullptr;
	};

	void* QueryHardwareDataFresh(void* mdlCache, uint16_t cacheHandle)
	{
		if (!mdlCache || cacheHandle == 0xFFFFu)
			return nullptr;
		typedef void* (__thiscall* tGetHardwareData)(void* thisptr, uint16_t handle);
		static SigScanner::VtableSlotCache<> s_HwDataCache;
		auto fnGetHardwareData = s_HwDataCache.Resolve<tGetHardwareData>(mdlCache, 14u, 4u);
		if (!fnGetHardwareData)
			return nullptr;
		void* pHWData = fnGetHardwareData(mdlCache, cacheHandle);
		if (!SigScanner::IsPlausibleUserPtr(pHWData, sizeof(void*)))
			return nullptr;
		return pHWData;
	}

	bool QueryStudioHdrFresh(Game* game, const model_t* pModel, void*& outStudioHdr, int& outNumBones)
	{
		outStudioHdr = nullptr;
		outNumBones = 0;
		if (!game || !game->m_ModelInfo || !pModel)
			return false;
		typedef void* (__thiscall* tGetStudiomodel)(void* thisptr, const model_t* model);
		static SigScanner::VtableSlotCache<> s_StudioModelCache;
		auto fnGetStudiomodel = s_StudioModelCache.Resolve<tGetStudiomodel>(game->m_ModelInfo, 30u, 4u);
		if (!fnGetStudiomodel)
			return false;
		void* pStudioHdr = fnGetStudiomodel(game->m_ModelInfo, pModel);
		if (!SigScanner::IsPlausibleUserPtr(pStudioHdr, 160u))
			return false;
		const int numBones = *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(pStudioHdr) + 156);
		if (numBones < 1 || numBones > 128)
			return false;
		outStudioHdr = pStudioHdr;
		outNumBones = numBones;
		return true;
	}

	bool PopulateModelMetadata(Game* game, const char* modelPath, CachedModelMetadata& outMeta, bool* outResolvedErrorModel = nullptr)
	{
		outMeta = CachedModelMetadata{};
		if (outResolvedErrorModel)
			*outResolvedErrorModel = false;
		if (!game || !game->m_ModelInfo || !game->m_BaseClient || !modelPath || !modelPath[0])
			return false;

		if (!SigScanner::IsReadableMemoryRange(game->m_ModelInfo, sizeof(void*)))
			return false;
		void** miVtbl = *reinterpret_cast<void***>(game->m_ModelInfo);
		if (!miVtbl || !SigScanner::IsReadableMemoryRange(miVtbl, sizeof(void*) * 43u))
			return false;

		model_t* pModel = nullptr;
		const int idx = game->m_ModelInfo->GetModelIndex(modelPath);
		if (idx > 0)
			pModel = static_cast<model_t*>(game->m_ModelInfo->GetModel(idx));
		if (!pModel && miVtbl[41] && SigScanner::IsExecutableCodePtr(miVtbl[41], 4u))
		{
			typedef model_t* (__thiscall* tFindOrLoadModel)(void* thisptr, const char* name);
			auto fnFindOrLoadModel = reinterpret_cast<tFindOrLoadModel>(miVtbl[41]);
			pModel = fnFindOrLoadModel(game->m_ModelInfo, modelPath);
		}
		if (!pModel)
		{
			VRLog::Debug("InventoryModel '%s': FindOrLoadModel failed (idx=%d)", modelPath, idx);
			return false;
		}

		if (!miVtbl[42] || !SigScanner::IsExecutableCodePtr(miVtbl[42], 4u))
			return false;
		typedef uint16_t (__thiscall* tGetCacheHandle)(void* thisptr, const model_t* model);
		auto fnGetCacheHandle = reinterpret_cast<tGetCacheHandle>(miVtbl[42]);

		const uint16_t cacheHandle = fnGetCacheHandle(game->m_ModelInfo, pModel);
		if (cacheHandle == 0xFFFFu)
		{
			VRLog::Debug("InventoryModel '%s': GetCacheHandle returned 0xFFFF (pModel=%p, idx=%d)", modelPath, pModel, idx);
			return false;
		}

		void* mdlCache = game->GetInterface("datacache.dll", "MDLCache004");
		if (!mdlCache && SigScanner::IsWithinModuleRange(game->m_BaseClient, Offsets::ClientRva::MDLCacheGlobal, sizeof(void*)))
		{
			const void* ptrAddr = reinterpret_cast<const void*>(game->m_BaseClient + Offsets::ClientRva::MDLCacheGlobal);
			if (SigScanner::IsReadableMemoryRange(ptrAddr, sizeof(void*)))
				mdlCache = *reinterpret_cast<void* const*>(ptrAddr);
		}
		if (!mdlCache)
		{
			VRLog::Debug("InventoryModel '%s': MDLCache004 unavailable", modelPath);
			return false;
		}

		// Pre-warm and validate both studio header (bone count) and hardware data (.vvd/.vtx)
		// exclusively while holding ScopedMdlCacheLock on the main thread.
		// Non-precached custom models (e.g. models/vr/battery_*_single.mdl) can queue async .vvd/.dx90.vtx reads
		// when mod_load_mesh_async is enabled; FinishPendingLoads() drains them synchronously before validating.
		{
			ScopedMdlCacheLock mdlLock(mdlCache);
			void* warmStudioHdr = nullptr;
			int warmNumBones = 0;
			if (!QueryStudioHdrFresh(game, pModel, warmStudioHdr, warmNumBones))
			{
				VRLog::Debug("InventoryModel '%s': QueryStudioHdrFresh failed (handle=0x%X)", modelPath, static_cast<unsigned>(cacheHandle));
				return false;
			}
			if (IsStudioHdrErrorModel(warmStudioHdr, modelPath))
			{
				VRLog::Debug("InventoryModel '%s': resolved to error.mdl (handle=0x%X)", modelPath, static_cast<unsigned>(cacheHandle));
				if (outResolvedErrorModel)
					*outResolvedErrorModel = true;
				return false;
			}
			void* warmHWData = QueryHardwareDataFresh(mdlCache, cacheHandle);
			int attemptsUsed = 0;
			for (int attempt = 0; !warmHWData && attempt < 3; ++attempt)
			{
				FinishMdlCachePendingLoads(mdlCache);
				warmHWData = QueryHardwareDataFresh(mdlCache, cacheHandle);
				attemptsUsed = attempt + 1;
			}
			if (!warmHWData)
			{
				VRLog::Debug("InventoryModel '%s': GetHardwareData returned null after %d FinishPendingLoads (handle=0x%X)",
					modelPath, attemptsUsed, static_cast<unsigned>(cacheHandle));
				return false;
			}
			VRLog::Debug("InventoryModel '%s': OK (bones=%d, handle=0x%X, idx=%d, finishCalls=%d)",
				modelPath, warmNumBones, static_cast<unsigned>(cacheHandle), idx, attemptsUsed);
		}

		outMeta.populated = true;
		outMeta.baseClient = game->m_BaseClient;
		outMeta.pModel = pModel;
		outMeta.cacheHandle = cacheHandle;
		outMeta.mdlCache = mdlCache;
		return true;
	}

	ResolvedWorldModel ResolveCachedWorldModel(Game* game, ModelKind kind)
	{
		ResolvedWorldModel out{};
		const size_t kIdx = static_cast<size_t>(kind);
		if (!game || !game->m_BaseClient || kIdx == 0u || kIdx >= static_cast<size_t>(ModelKind::Count))
			return out;

		CachedModelMetadata meta{};
		{
			std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
			const CachedModelMetadata& slot = s_ModelCache[kIdx];
			if (!slot.populated || slot.baseClient != game->m_BaseClient)
				return out;
			meta = slot;
		}

		// Always fetch studio header & hardware data fresh per frame (datacache LRU may evict stale pointers).
		void* pStudioHdr = nullptr;
		int numBones = 0;
		if (!QueryStudioHdrFresh(game, meta.pModel, pStudioHdr, numBones))
			return out;
		void* pHWData = QueryHardwareDataFresh(meta.mdlCache, meta.cacheHandle);
		if (!pHWData)
			return out;

		out.pModel = meta.pModel;
		out.pStudioHdr = pStudioHdr;
		out.pStudioHWData = pHWData;
		out.numBones = numBones;
		out.valid = true;
		return out;
	}

	void DrawAtlasCell(
		IMatRenderContext* ctx,
		IMaterial* atlasMat,
		int viewW,
		int viewH,
		int dstX,
		int dstY,
		int dstW,
		int dstH,
		int srcX,
		int srcY,
		int srcCellSize)
	{
		if (dstW <= 0 || dstH <= 0)
			return;
		if (dstX + dstW < 0 || dstY + dstH < 0 || dstX >= viewW || dstY >= viewH)
			return;

		constexpr int kAtlasScale = 2;
		InfraRender::DrawScreenSpaceQuad(
			nullptr,
			nullptr,
			atlasMat,
			dstX,
			dstY,
			dstW,
			dstH,
			kAtlasSize,
			kAtlasSize,
			viewW,
			viewH,
			false,
			static_cast<float>(srcX * kAtlasScale + 2),
			static_cast<float>(srcY * kAtlasScale + 2),
			static_cast<float>((srcX + srcCellSize) * kAtlasScale - 3),
			static_cast<float>((srcY + srcCellSize) * kAtlasScale - 3),
			ctx);
	}

	void GetDigitCell(char ch, int& outX, int& outY)
	{
		if (ch >= '0' && ch <= '3')
		{
			outX = (ch - '0') * 128;
			outY = 0;
		}
		else if (ch >= '4' && ch <= '7')
		{
			outX = (ch - '4') * 128;
			outY = 128;
		}
		else if (ch == '8' || ch == '9')
		{
			outX = (ch - '8') * 128;
			outY = 256;
		}
		else
		{
			outX = 256;
			outY = 256;
		}
	}

	// All DME state, stubs, lighting transforms, and 128-bone arrays live in 16-slot static ring buffers
	// so mat_queue_mode 2 worker threads never dereference expired stack addresses.
	StubClientRenderable   s_DmeStubs[kDmeRingCount][kMaxRenderItems]{};
	matrix3x4_t            s_DmeLightingMats[kDmeRingCount][kMaxRenderItems]{};
	matrix3x4_t            s_DmeBoneMats[kDmeRingCount][kMaxRenderItems][128]{};
	LocalDrawModelState    s_DmeStates[kDmeRingCount][kMaxRenderItems]{};
	std::atomic<uint32_t>  s_DmeRingCounter{ 0u };
	PinnedMaterialSlot     s_AtlasMatSlot;
}

namespace VRInventoryInternal
{
	void ClearModelCache()
	{
		std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
		++s_ModelCacheGeneration;
		for (auto& entry : s_ModelCache)
			entry = CachedModelMetadata{};
	}

	bool EnsureModelMetadataCachedAndWarm(Game* game, ModelKind kind)
	{
		const size_t kIdx = static_cast<size_t>(kind);
		if (!game || !game->m_BaseClient || kIdx == 0u || kIdx >= static_cast<size_t>(ModelKind::Count))
			return false;

		const unsigned long long nowMs = GetTickCount64();
		uint64_t genBefore = 0ULL;
		CachedModelMetadata existingMeta{};
		bool alreadyPopulated = false;
		{
			std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
			genBefore = s_ModelCacheGeneration;
			const CachedModelMetadata& slot = s_ModelCache[kIdx];
			if (slot.populated && slot.baseClient == game->m_BaseClient)
			{
				if (slot.lastWarmOk && slot.lastWarmMs != 0ULL &&
				    nowMs >= slot.lastWarmMs && (nowMs - slot.lastWarmMs) < 250ULL)
				{
					return true;
				}
				existingMeta = slot;
				alreadyPopulated = true;
			}
			else if (slot.baseClient == game->m_BaseClient && slot.lastFailMs != 0ULL &&
			         nowMs >= slot.lastFailMs && (nowMs - slot.lastFailMs) < 2000ULL)
			{
				return false;
			}
		}

		if (alreadyPopulated)
		{
			// If we fell back due to a transient async-load miss (not error.mdl), retry the primary model
			// periodically so loose single-battery models recover instead of sticking to the pack fallback all map.
			if (existingMeta.usedFallback && !existingMeta.primaryMissing &&
			    nowMs >= existingMeta.lastFallbackRetryMs &&
			    (nowMs - existingMeta.lastFallbackRetryMs) >= 2000ULL)
			{
				const char* primaryPath = ModelKindToPath(kind);
				CachedModelMetadata primaryMeta{};
				bool primaryErrorModel = false;
				if (primaryPath && PopulateModelMetadata(game, primaryPath, primaryMeta, &primaryErrorModel))
				{
					std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
					if (s_ModelCacheGeneration == genBefore)
					{
						primaryMeta.usedFallback = false;
						primaryMeta.primaryMissing = false;
						primaryMeta.lastWarmMs = nowMs;
						primaryMeta.lastWarmOk = true;
						s_ModelCache[kIdx] = primaryMeta;
					}
					return true;
				}
				std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
				if (s_ModelCacheGeneration == genBefore && s_ModelCache[kIdx].populated)
				{
					s_ModelCache[kIdx].lastFallbackRetryMs = nowMs;
					if (primaryErrorModel)
						s_ModelCache[kIdx].primaryMissing = true;
				}
			}

			// Pre-warm at ~4 Hz on the main thread so datacache LRU eviction never triggers a miss on the DME render worker.
			ScopedMdlCacheLock mdlLock(existingMeta.mdlCache);
			void* pStudioHdr = nullptr;
			int numBones = 0;
			const bool warmOk =
				QueryStudioHdrFresh(game, existingMeta.pModel, pStudioHdr, numBones) &&
				(QueryHardwareDataFresh(existingMeta.mdlCache, existingMeta.cacheHandle) != nullptr);
			{
				std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
				if (s_ModelCacheGeneration == genBefore && s_ModelCache[kIdx].populated)
				{
					s_ModelCache[kIdx].lastWarmMs = nowMs;
					s_ModelCache[kIdx].lastWarmOk = warmOk;
				}
			}
			return warmOk;
		}

		const char* path = ModelKindToPath(kind);
		if (!path)
			return false;

		CachedModelMetadata meta{};
		bool primaryErrorModel = false;
		bool ok = PopulateModelMetadata(game, path, meta, &primaryErrorModel);
		bool usedFallback = false;
		if (!ok)
		{
			if (kind == ModelKind::SuperFlashlight)
				ok = PopulateModelMetadata(game, kModelFlashlight, meta);
			else if (kind == ModelKind::DBatterySingle)
				ok = PopulateModelMetadata(game, kModelDBattery, meta);
			else if (kind == ModelKind::AABatterySingle)
				ok = PopulateModelMetadata(game, kModelAABattery, meta);
			usedFallback = ok;
		}

		std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
		if (s_ModelCacheGeneration != genBefore)
			return false;
		if (ok)
		{
			meta.usedFallback = usedFallback;
			meta.primaryMissing = usedFallback && primaryErrorModel;
			meta.lastFallbackRetryMs = nowMs;
			meta.lastWarmMs = nowMs;
			meta.lastWarmOk = true;
			s_ModelCache[kIdx] = meta;
			return true;
		}
		s_ModelCache[kIdx].populated = false;
		s_ModelCache[kIdx].usedFallback = false;
		s_ModelCache[kIdx].baseClient = game->m_BaseClient;
		s_ModelCache[kIdx].lastFailMs = nowMs;
		return false;
	}

	bool IsModelUsingFallback(ModelKind kind)
	{
		const size_t kIdx = static_cast<size_t>(kind);
		if (kIdx == 0u || kIdx >= static_cast<size_t>(ModelKind::Count))
			return false;
		std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
		return s_ModelCache[kIdx].populated && s_ModelCache[kIdx].usedFallback;
	}
}

namespace VRInventory
{
	void BeginEyeRender(int eye)
	{
		SharedRenderState& rs = GetSharedRenderState();
		if (eye == 1)
		{
			rs.sawViewModelCurrentFrame.store(false, std::memory_order_relaxed);
		}
		else if (eye == 0)
		{
			rs.sawViewModelLastCompletedFrame.store(
				rs.sawViewModelCurrentFrame.load(std::memory_order_relaxed),
				std::memory_order_release);
		}
		rs.activeEye.store(eye, std::memory_order_relaxed);
		rs.renderedThisEye.store(false, std::memory_order_relaxed);
		rs.sawDrawViewModelsThisEye.store(false, std::memory_order_relaxed);
		rs.sawViewModelThisEye.store(false, std::memory_order_relaxed);
	}

	bool ShouldDrawWorldModelsNow(const char* modelName, const ModelRenderInfo_t& info)
	{
		SharedRenderState& rs = GetSharedRenderState();
		if (rs.activeEye.load(std::memory_order_relaxed) == 0 || rs.inInventoryDME.load(std::memory_order_relaxed))
			return false;
		if ((info.flags & 0x1) == 0 || (info.flags & 0x48000000) != 0)
			return false;
		if (!modelName)
			return false;
		if (_strnicmp(modelName, "models/weapons/v_", 17) != 0 &&
		    _strnicmp(modelName, "models\\weapons\\v_", 17) != 0)
		{
			return false;
		}
		rs.sawViewModelThisEye.store(true, std::memory_order_relaxed);
		rs.sawViewModelCurrentFrame.store(true, std::memory_order_relaxed);
		if (rs.renderedThisEye.load(std::memory_order_relaxed) ||
		    rs.publishedRenderItemCount.load(std::memory_order_acquire) <= 0)
		{
			return false;
		}
		return true;
	}

	void DrawWorldModelsInDME(
		void* ecx,
		void* context,
		void* /*state*/,
		const ModelRenderInfo_t& /*pInfo*/,
		matrix3x4_t* /*pCustomBoneToWorld*/,
		FnDrawModelExecute fnOrigDme)
	{
		SharedRenderState& rs = GetSharedRenderState();
		if (rs.renderedThisEye.exchange(true, std::memory_order_acq_rel) ||
		    rs.inInventoryDME.load(std::memory_order_acquire))
		{
			return;
		}

		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!game || !vr || !vr->m_IsVREnabled || !fnOrigDme)
			return;
		if (!ecx || !context)
			return;

		RenderItem localItems[kMaxRenderItems]{};
		int itemCount = 0;
		{
			std::lock_guard<std::mutex> lock(rs.frameMutex);
			itemCount = std::min(rs.renderItemCount, kMaxRenderItems);
			for (int i = 0; i < itemCount; ++i)
				localItems[i] = rs.renderItems[i];
		}
		if (itemCount <= 0)
			return;

		struct ScopedDmeGuard
		{
			std::atomic<bool>& flag;
			~ScopedDmeGuard() { flag.store(false, std::memory_order_release); }
		};
		rs.inInventoryDME.store(true, std::memory_order_release);
		ScopedDmeGuard guard{ rs.inInventoryDME };

		using FnForcedMaterialOverride = void(__thiscall*)(void*, IMaterial*, int);
		static SigScanner::VtableSlotCache<> s_ForcedMatCache;
		if (auto fnForcedMat = s_ForcedMatCache.Resolve<FnForcedMaterialOverride>(ecx, 1u, 4u))
			fnForcedMat(ecx, nullptr, 0);

		const uint32_t ringSlot = s_DmeRingCounter.fetch_add(1u, std::memory_order_relaxed) & (kDmeRingCount - 1u);

		void* mdlCacheForLock = nullptr;
		{
			std::lock_guard<std::mutex> lock(s_ModelCacheMutex);
			for (size_t kIdx = 1u; kIdx < static_cast<size_t>(ModelKind::Count); ++kIdx)
			{
				if (s_ModelCache[kIdx].populated &&
				    s_ModelCache[kIdx].baseClient == game->m_BaseClient &&
				    s_ModelCache[kIdx].mdlCache != nullptr)
				{
					mdlCacheForLock = s_ModelCache[kIdx].mdlCache;
					break;
				}
			}
		}
		ScopedMdlCacheLock mdlLock(mdlCacheForLock);

		for (int i = 0; i < itemCount; ++i)
		{
			const RenderItem& item = localItems[i];
			const ResolvedWorldModel resolved = ResolveCachedWorldModel(game, item.model);
			if (!resolved.valid || resolved.numBones <= 0 || resolved.numBones > 128)
				continue;

			StubClientRenderable& stub = s_DmeStubs[ringSlot][i];
			stub = StubClientRenderable{};
			stub.m_unknown.m_pRenderable = &stub;
			stub.m_origin = item.worldCenter;
			stub.m_angles = item.worldAngles;
			stub.m_pModel = resolved.pModel;
			stub.m_transform = item.lightingM2W;

			s_DmeLightingMats[ringSlot][i] = item.lightingM2W;

			matrix3x4_t* boneMats = s_DmeBoneMats[ringSlot][i];
			for (int b = 0; b < resolved.numBones; ++b)
				boneMats[b] = item.boneToWorld;

			LocalDrawModelState& localState = s_DmeStates[ringSlot][i];
			localState = LocalDrawModelState{};
			localState.m_pStudioHdr = resolved.pStudioHdr;
			localState.m_pStudioHWData = resolved.pStudioHWData;
			localState.m_pRenderable = &stub;
			localState.m_pModelToWorld = &s_DmeLightingMats[ringSlot][i];
			localState.m_decals = 0;
			localState.m_drawFlags = 0;
			localState.m_lod = 0;

			ModelRenderInfo_t mri{};
			mri.origin = item.worldCenter;
			mri.angles = item.worldAngles;
			mri.pRenderable = &stub;
			mri.pModel = resolved.pModel;
			mri.pModelToWorld = &s_DmeLightingMats[ringSlot][i];
			mri.pLightingOffset = nullptr;
			mri.pLightingOrigin = nullptr;
			mri.flags = 0x1 | 0x400;
			mri.entity_index = -1;
			mri.skin = 0;
			mri.body = 0;
			mri.hitboxset = 0;
			mri.weight = 1.0f;
			mri.instance = 0xFFFFu;

			fnOrigDme(ecx, context, &localState, mri, boneMats);
		}
	}

	void OnDrawViewModelsComplete(
		void* modelRender,
		void* renderContext,
		bool drawViewmodel,
		FnDrawModelExecute fnOrigDme)
	{
		SharedRenderState& rs = GetSharedRenderState();
		if (!drawViewmodel || rs.activeEye.load(std::memory_order_relaxed) == 0)
			return;
		rs.sawDrawViewModelsThisEye.store(true, std::memory_order_relaxed);
		rs.sawViewModelCurrentFrame.store(true, std::memory_order_relaxed);
		if (rs.renderedThisEye.load(std::memory_order_acquire) ||
		    rs.inInventoryDME.load(std::memory_order_acquire) ||
		    rs.publishedRenderItemCount.load(std::memory_order_acquire) <= 0)
		{
			return;
		}
		if (!modelRender || !renderContext || !fnOrigDme)
			return;
		ModelRenderInfo_t dummyInfo{};
		DrawWorldModelsInDME(modelRender, renderContext, nullptr, dummyInfo, nullptr, fnOrigDme);
	}

	void DrawEyeOverlays(const CViewSetup& eyeView, ITexture* eyeTexture)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled || vr->m_In3DViewControlMenu ||
		    !game->m_MaterialSystem || !game->m_EngineClient || !eyeTexture)
		{
			return;
		}
		const bool isPaused = game->m_EngineClient->IsPaused();
		const bool phonePauseHolsterOnly = isPaused && vr->m_PhoneEquipped && !vr->Is2DSubMenuVisible();
		const bool calUiActive = vr->IsCalibrationUiActive();
		if (!game->m_EngineClient->IsInGame() ||
		    game->m_EngineClient->IsLevelMainMenuBackground() ||
		    (isPaused && !phonePauseHolsterOnly && !calUiActive))
		{
			return;
		}

		IMaterial* atlasMat = s_AtlasMatSlot.Get(game->m_MaterialSystem, "vr/vr_ui_atlas", "Other textures");
		if (!atlasMat)
			return;

		IMatRenderContext* ctx = game->m_MaterialSystem->GetRenderContext();
		if (!ctx)
			return;

		const int W = (eyeView.width > 0) ? eyeView.width : static_cast<int>(vr->m_RenderWidth);
		const int H = (eyeView.height > 0) ? eyeView.height : static_cast<int>(vr->m_RenderHeight);
		if (W <= 0 || H <= 0)
		{
			ctx->Release();
			return;
		}

		ctx->SetRenderTarget(eyeTexture);
		ctx->Viewport(0, 0, W, H);

		const float fw = static_cast<float>(W);
		const float fh = static_cast<float>(H);
		const float vmAspect = VRMath::ResolveOverlayProjectionAspect(
			vr->m_ViewModelAspect, eyeView.m_flAspectRatio, fw, fh);
		const float safeFov = VRMath::ClampFinite(eyeView.fov, 10.0f, 170.0f, 90.0f);
		const float tanX = std::tan(safeFov * 0.5f * kDeg2Rad);
		const ServerSnapshot snap = GetSnapshot();
		const VRHands::ViewModelLensInfo lensSnap = VRHands::GetViewModelLensSnapshot();

		SharedRenderState& rs = GetSharedRenderState();
		HolsterMarker localMarkers[kMaxMarkers]{};
		int markerCount = 0;
		BadgeItem localBadges[kMaxBadges]{};
		int badgeCount = 0;
		bool pulseBright = false;
		{
			std::lock_guard<std::mutex> lock(rs.frameMutex);
			markerCount = std::min(rs.markerCount, kMaxMarkers);
			for (int i = 0; i < markerCount; ++i)
				localMarkers[i] = rs.markers[i];
			badgeCount = std::min(rs.badgeCount, kMaxBadges);
			for (int i = 0; i < badgeCount; ++i)
				localBadges[i] = rs.badges[i];
			pulseBright = rs.ledPulseBright;
		}

		const bool allowBeltUiOverlays =
			rs.sawDrawViewModelsThisEye.load(std::memory_order_relaxed) ||
			rs.sawViewModelThisEye.load(std::memory_order_relaxed) ||
			rs.sawViewModelLastCompletedFrame.load(std::memory_order_relaxed);

		// 0. Hollow empty-holster / hover rings
		if (allowBeltUiOverlays && markerCount > 0)
		{
			for (int i = 0; i < markerCount; ++i)
			{
				const HolsterMarker& m = localMarkers[i];
				if (!m.active)
					continue;

				float sx = 0.0f, sy = 0.0f, z = 0.0f;
				if (!ProjectWorldToEyeScreen(eyeView, fw, fh, m.worldPos, sx, sy, &z, vmAspect))
					continue;

				const float worldToPix = (tanX > 1e-4f) ? ((fw * 0.5f) / (z * tanX)) : 1.0f;
				const float baseWorldDiam = m.hovered ? 3.2f : 2.3f;
				const int ringMax = std::max(16, static_cast<int>(fh * 0.085f));
				const int ringSize = std::clamp(static_cast<int>(std::lround(baseWorldDiam * worldToPix)), 16, ringMax);
				const int cx = static_cast<int>(std::lround(sx));
				const int cy = static_cast<int>(std::lround(sy));

				const int ringColor = m.hovered ? Color_AltSlot : Color_DimGray;
				DrawAtlasCell(ctx, atlasMat, W, H,
				              cx - ringSize / 2, cy - ringSize / 2, ringSize, ringSize,
				              ringColor * 64, 384, 64);
			}
		}

		// 1. Battery count badges at belt slots
		if (allowBeltUiOverlays && vr->m_ShowBatteryCounts && badgeCount > 0)
		{
			for (int i = 0; i < badgeCount; ++i)
			{
				const BadgeItem& b = localBadges[i];
				if (!b.active || b.count <= 0)
					continue;

				float sx = 0.0f, sy = 0.0f, z = 0.0f;
				if (!ProjectWorldToEyeScreen(eyeView, fw, fh, b.worldPos, sx, sy, &z, vmAspect))
					continue;

				const float worldToPix = (tanX > 1e-4f) ? ((fw * 0.5f) / (z * tanX)) : 1.0f;
				const int glyphMax = std::max(10, static_cast<int>(fh * 0.052f));
				const int glyphH = std::clamp(static_cast<int>(std::lround(0.95f * worldToPix)), 10, glyphMax);
				const int glyphW = glyphH;

				char text[12]{};
				std::snprintf(text, sizeof(text), "x%d", std::clamp(b.count, 0, 999));
				const int len = static_cast<int>(std::strlen(text));
				const int stepX = static_cast<int>(glyphW * 0.65f);
				const int iconSz = std::max(10, static_cast<int>(glyphH * 0.95f));
				const int padX = std::max(4, glyphH / 4);
				const int padY = std::max(3, glyphH / 6);
				const int totalW = padX * 2 + iconSz + 2 + (len - 1) * stepX + glyphW;
				const int totalH = glyphH + padY * 2;
				const int startX = static_cast<int>(std::lround(sx)) - totalW / 2;
				const int startY = static_cast<int>(std::lround(sy)) - totalH / 2;

				DrawAtlasCell(ctx, atlasMat, W, H, startX, startY, totalW, totalH, 384, 256, 128);

				const int iconCell = std::clamp(b.iconCellIdx, static_cast<int>(Icon_Flashlight), static_cast<int>(Icon_Camera));
				DrawAtlasCell(ctx, atlasMat, W, H,
				              startX + padX, startY + (totalH - iconSz) / 2, iconSz, iconSz,
				              iconCell * 64, 448, 64);

				int curX = startX + padX + iconSz + 1;
				const int glyphY = startY + padY;
				for (int ci = 0; ci < len; ++ci)
				{
					int gx = 0, gy = 0;
					GetDigitCell(text[ci], gx, gy);
					DrawAtlasCell(ctx, atlasMat, W, H, curX, glyphY, glyphW, glyphH, gx, gy, 128);
					curX += stepX;
				}
			}
		}

		// 2. Flashlight Bottom Battery Ring
		if (vr->m_ShowFlashlightBatteryRing && vr->m_FlashlightEquipped &&
		    !snap.hasSuperFlashlight && !lensSnap.isSuperLight &&
		    lensSnap.tailUpdated && snap.valid)
		{
			const Vector& tailPos    = lensSnap.tailPos;
			const Vector& tailNormal = lensSnap.tailNormal;
			const Vector& tailU      = lensSnap.tailAxisU;
			const Vector& tailV      = lensSnap.tailAxisV;
			const Vector ringCenter  = tailPos + tailNormal * 0.002f;
			const float ringRadius   = std::clamp(lensSnap.tailCapRadius * 0.56f, 0.20f, 1.00f);

			const Vector toEye = eyeView.origin - ringCenter;
			const float dist = Len3(toEye);
			if (dist >= 1.0f && (Dot3(toEye, tailNormal) / dist) > 0.12f)
			{
				if (IsLineOfSightClear(game->m_EngineTrace, eyeView.origin, ringCenter + tailNormal * 0.25f))
				{
					constexpr int kSegments = 24;
					const int pct = snap.flashlightBroken ? 0 : std::clamp(snap.flashlightBattery, 0, 100);
					const int litCount = (pct <= 0) ? 0 : std::clamp((pct * kSegments + 99) / 100, 1, kSegments);

					int activeColor = Color_Green;
					if (pct < 25)
					{
						if (pct < 15 || snap.flashlightBroken)
							activeColor = pulseBright ? Color_Red : Color_AltSlot;
						else
							activeColor = Color_Red;
					}
					else if (pct < 60)
					{
						activeColor = Color_Yellow;
					}

					const float dotWorldDiam = ringRadius * 0.25f;
					for (int seg = 0; seg < kSegments; ++seg)
					{
						const float ang = (static_cast<float>(seg) / static_cast<float>(kSegments)) * (2.0f * VRMath::kPi);
						const Vector segWorld = ringCenter + (tailV * std::cos(ang) + tailU * std::sin(ang)) * ringRadius;
						float sx = 0.0f, sy = 0.0f, z = 0.0f;
						if (!ProjectWorldToEyeScreen(eyeView, fw, fh, segWorld, sx, sy, &z, vmAspect))
							continue;

						const float worldToPix = (tanX > 1e-4f) ? ((fw * 0.5f) / (z * tanX)) : 1.0f;
						const int dotSize = std::clamp(static_cast<int>(std::lround(dotWorldDiam * worldToPix)), 3, 18);

						// At 0% battery (even when not broken), pulse empty red warning ring.
						bool isLit = (seg < litCount);
						if (snap.flashlightBroken)
							isLit = (seg % 2 == 0);
						else if (pct <= 0)
							isLit = pulseBright && ((seg % 2) == 0);

						const int colorCell = isLit ? activeColor : Color_Track;
						DrawAtlasCell(ctx, atlasMat, W, H,
						              static_cast<int>(std::lround(sx)) - dotSize / 2,
						              static_cast<int>(std::lround(sy)) - dotSize / 2,
						              dotSize, dotSize,
						              colorCell * 64, 448, 64);
					}
				}
			}
		}

		// 3. Calibration Studio Laser Pointer Beam
		if (calUiActive && vr->m_CalStudioPinned && vr->m_CalStudioHasRayBeam && !vr->m_IsCalibrating)
		{
			const Vector rayStart = vr->m_SetupOrigin + vr->m_CalStudioRayStartRel;
			const Vector rayEnd   = vr->m_SetupOrigin + vr->m_CalStudioRayHitRel;
			const Vector rayVec   = rayEnd - rayStart;
			if (VRMath::IsFiniteVec(rayStart) && VRMath::IsFiniteVec(rayEnd) && Len3(rayVec) > 0.5f)
			{
				auto drawWorldDot = [&](const Vector& worldPos, float worldDiam, int minPx, int maxPx, int colorCell) {
					float sx = 0.0f, sy = 0.0f, z = 0.0f;
					if (!ProjectWorldToEyeScreen(eyeView, fw, fh, worldPos, sx, sy, &z))
						return;
					const float worldToPix = (tanX > 1e-4f) ? ((fw * 0.5f) / (z * tanX)) : 1.0f;
					const int px = std::clamp(static_cast<int>(std::lround(worldDiam * worldToPix)), minPx, maxPx);
					DrawAtlasCell(ctx, atlasMat, W, H,
						static_cast<int>(std::lround(sx)) - px / 2,
						static_cast<int>(std::lround(sy)) - px / 2,
						px, px,
						colorCell * 64, 448, 64);
				};
				const bool hoveringBtn = vr->m_CalStudioHasRayHit &&
					(vr->m_CalStudioHovered != VRHandMirror::StudioAction::None);
				const int beamColor = hoveringBtn
					? Color_Green
					: (vr->m_CalStudioHasRayHit ? Color_AltSlot : Color_DimGray);
				constexpr int kBeamDots = 16;
				for (int i = 1; i < kBeamDots; ++i)
				{
					const float t = static_cast<float>(i) / static_cast<float>(kBeamDots);
					drawWorldDot(rayStart + rayVec * t, vr->m_CalStudioHasRayHit ? 0.20f : 0.14f, 3, 10, beamColor);
				}
				if (vr->m_CalStudioHasRayHit)
					drawWorldDot(rayEnd, hoveringBtn ? 0.48f : 0.36f, 6, 18, hoveringBtn ? Color_Green : Color_AltSlot);
			}
		}

		// 4. In-Game 3D Computer Laser Pointer & Visible Monitor Cursor Dot
		if (vr->m_InGameComputerActive && vr->m_ComputerHasQuad && !vr->Is2DSubMenuVisible() && !calUiActive)
		{
			const Vector curWorld = vr->m_ComputerCursorWorldPos;
			if (VRMath::IsFiniteVec(curWorld))
			{
				auto drawCompDot = [&](const Vector& worldPos, float worldDiam, int minPx, int maxPx, int colorCell) {
					float sx = 0.0f, sy = 0.0f, z = 0.0f;
					if (!ProjectWorldToEyeScreen(eyeView, fw, fh, worldPos, sx, sy, &z))
						return;
					const float worldToPix = (tanX > 1e-4f) ? ((fw * 0.5f) / (z * tanX)) : 1.0f;
					const int px = std::clamp(static_cast<int>(std::lround(worldDiam * worldToPix)), minPx, maxPx);
					DrawAtlasCell(ctx, atlasMat, W, H,
						static_cast<int>(std::lround(sx)) - px / 2,
						static_cast<int>(std::lround(sy)) - px / 2,
						px, px,
						colorCell * 64, 448, 64);
				};
				if (vr->m_ComputerLaserActive && VRMath::IsFiniteVec(vr->m_ComputerLaserStart))
				{
					const Vector rayVec = curWorld - vr->m_ComputerLaserStart;
					if (Len3(rayVec) > 0.5f)
					{
						constexpr int kBeamDots = 14;
						for (int i = 1; i < kBeamDots; ++i)
						{
							const float t = static_cast<float>(i) / static_cast<float>(kBeamDots);
							drawCompDot(vr->m_ComputerLaserStart + rayVec * t, 0.16f, 3, 9, Color_Cyan);
						}
					}
				}
				drawCompDot(curWorld, 0.42f, 8, 22, Color_Green);
			}
		}

		ctx->Release();
	}
}
