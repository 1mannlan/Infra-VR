#pragma once

#include "../core/hook_util.h"
#include "../engine/cvar.h"
#include "../engine/offsets.h"
#include "../sdk/sdk.h"

#include <cstdint>

class Game;
class VR;
class CUserCmd;
struct edict_t;
class ITexture;
struct ModelRenderInfo_t;

typedef void(__thiscall* tDrawViewModels)(void* ecx, CViewSetup& viewViewmodel, bool drawViewmodel);
typedef void(__thiscall* tRenderView)(void* ecx, CViewSetup& setup, CViewSetup& hudViewSetup, int nClearFlags, int whatToDraw);
typedef bool(__thiscall* tCreateMove)(void* ecx, float flInputSampleTime, CUserCmd* cmd);
typedef void(__thiscall* tCalcViewModelView)(void* ecx, const Vector& eyePosition, const QAngle& eyeAngles);
typedef float(__thiscall* tProcessUsercmds)(void* ecx, edict_t* player, void* buf, int numcmds, int totalcmds, int dropped_packets, bool ignore, bool paused);
typedef double(__thiscall* tGetFOV)(void* ecx);
typedef double(__thiscall* tGetDefaultFOV)(void* ecx);
typedef double(__thiscall* tGetViewModelFOV)(void* ecx);
typedef QAngle&(__thiscall* tEyeAngles)(void* ecx);
typedef Vector*(__thiscall* tEyePosition)(void* ecx, Vector* eyePos);
typedef void(__thiscall* tUpdateFlashlight)(void* ecx);
typedef void(__thiscall* tDrawModelExecute)(void* ecx, void* ctx, void* state, const ModelRenderInfo_t& info, void* pCustomBoneToWorld);
typedef bool(__thiscall* tUpdateObject)(void* ecx, void* pPlayer, float flError, bool bIsTeleport);
typedef bool(__thiscall* tUpdateObjectVM)(void* ecx, void* pPlayer, float flError);
typedef void*(__thiscall* tFindUseEntity)(void* ecx);
typedef void*(__thiscall* tClientFindUseEntity)(void* ecx);
typedef Vector*(__thiscall* tWeapon_ShootPosition)(void* ecx, Vector* eyePos);
typedef bool(__thiscall* tCHudCrosshair_ShouldDraw)(void* ecx);
typedef int(__thiscall* tEntindex)(void* ecx);
typedef void(__thiscall* tCameraPrimaryAttack)(void* ecx);
typedef void(__thiscall* tCameraSecondaryAttack)(void* ecx);
typedef void(__thiscall* tCameraItemPostFrame)(void* ecx);
typedef void(__thiscall* tHandsItemPostFrame)(void* ecx);
typedef double(__thiscall* tGetCarryDistance)(void* ecx);
typedef void(__thiscall* tGrabControllerSetTargetPosition)(void* ecx, const Vector& target, const QAngle& targetOrientation, bool bIsTeleport);
typedef double(__thiscall* tGetCarryVerticalOffset)(void* ecx, void* pObject);
typedef bool(__thiscall* tViewModelShouldDraw)(void* ecx);
typedef void(__thiscall* tFlashlightHideThink)(void* ecx);
typedef bool(__thiscall* tReloadFlashlight)(void* ecx);
typedef QAngle&(__thiscall* tClientEyeAngles)(void* ecx);
typedef Vector*(__thiscall* tClientEyePosition)(void* ecx, Vector* eyePos);
typedef void(__thiscall* tClientCameraThink)(void* ecx);
typedef void(__thiscall* tClientShutdown)(void* ecx);
typedef void(__thiscall* tGetCursorPosition)(void* ecx, int* pX, int* pY);
typedef bool(__thiscall* tVGuiScreenGetCursorPos)(void* ecx, int* pX, int* pY);
typedef void*(__cdecl* tFindVGuiScreenUnderCursor)(const Vector& vecOrigin, const QAngle& vecAngles, float flFOV);
typedef bool(__thiscall* tCameraShouldFlash)(void* ecx);
typedef void(__thiscall* tCameraOnPhotoTaken)(void* ecx);
typedef void(__thiscall* tCameraFlashlightUpdateLight)(void* ecx, Vector pos, float qx, float qy, float qz, float qw);
typedef void(__thiscall* tCameraScreenOnTick)(void* ecx);
typedef void(__thiscall* tCloseCaptionProcess)(void* ecx, const wchar_t* stream, int itemHash, float duration, bool fromPlayer, bool direct);
typedef void(__thiscall* tTextureDownload)(void* ecx, void* pRect, int nAdditionalCreationFlags);
typedef void(__thiscall* tLevelInitPreEntity)(void* ecx, const char* mapName);
typedef void(__thiscall* tLevelShutdown)(void* ecx);
typedef bool(__thiscall* tSurfaceIsCursorLocked)(void* ecx);
typedef bool(__thiscall* tPanelIsMouseInputEnabled)(void* ecx, unsigned int vguiPanel);
typedef void(__thiscall* tPanelPaintTraverse)(void* ecx, unsigned int vguiPanel, bool forceRepaint, bool allowForce);
typedef void(__thiscall* tGetBackBufferDimensions)(void* ecx, int& width, int& height);
typedef void(__thiscall* tDepthRange)(void* ecx, float zNear, float zFar);
typedef void(__thiscall* tRenderGlowEffects)(void* ecx, const CViewSetup* pSetup, int nSplitScreenSlot, int arg3);
typedef void(__thiscall* tComputeShadowDepthTextures)(void* ecx, const CViewSetup& pView);
typedef void(__thiscall* tUnlockAllShadowDepthTextures)(void* ecx);
typedef void(__thiscall* tDetermineWaterRenderInfo)(void* ecx, void* fogVolumeInfo, void* outWaterInfo);
typedef void(__thiscall* tWaterPassDrawInternal)(void* ecx);
typedef bool(__thiscall* tBaseAnimatingGetAttachmentAngles)(void* ecx, int number, Vector& origin, QAngle& angles);
typedef bool(__thiscall* tBaseAnimatingGetAttachmentMatrix)(void* ecx, int number, matrix3x4_t& matrix);
typedef void(__cdecl* tFormatViewModelAttachment)(void* player, Vector& pos, bool bInverse);
typedef void(__thiscall* tFlashlightUpdateLight)(void* thisptr, Vector pos, float qx, float qy, float qz, float qw);

class Hooks
{
public:
	Hooks() = default;
	explicit Hooks(Game* game);
	~Hooks();

	int initSourceHooks();
	bool IsReady() const noexcept;
	void Activate() noexcept;
	void ShutdownAndDrain(bool& outDetoursDrained, bool& outAudioDrained);

	static inline Game* m_Game = nullptr;
	static inline VR*   m_VR   = nullptr;

	// Engine / View / Input
	static inline Hook<tRenderView>                hkRenderView;
	static inline Hook<tDrawViewModels>            hkDrawViewModels;
	static inline Hook<tCreateMove>                hkCreateMove;
	static inline Hook<tCalcViewModelView>         hkCalcViewModelView;
	static inline Hook<tProcessUsercmds>           hkProcessUsercmds;
	static inline Hook<tGetFOV>                    hkGetFOV;
	static inline Hook<tGetDefaultFOV>             hkGetDefaultFOV;
	static inline Hook<tGetViewModelFOV>           hkGetViewModelFOV;
	static inline Hook<tEyeAngles>                 hkEyeAngles;
	static inline Hook<tEyePosition>               hkEyePosition;
	static inline Hook<tUpdateFlashlight>          hkUpdateFlashlight;
	static inline Hook<tDrawModelExecute>          hkDrawModelExecute;
	static inline Hook<tUpdateObject>              hkUpdateObject;
	static inline Hook<tUpdateObjectVM>            hkUpdateObjectVM;
	static inline Hook<tFindUseEntity>             hkFindUseEntity;
	static inline Hook<tClientFindUseEntity>       hkClientFindUseEntity;
	static inline Hook<tWeapon_ShootPosition>      hkWeapon_ShootPosition;
	static inline Hook<tCHudCrosshair_ShouldDraw>  hkCHudCrosshair_ShouldDraw;
	static inline Hook<tCameraPrimaryAttack>       hkCameraPrimaryAttack;
	static inline Hook<tCameraSecondaryAttack>     hkCameraSecondaryAttack;
	static inline Hook<tCameraItemPostFrame>       hkCameraItemPostFrame;
	static inline Hook<tHandsItemPostFrame>        hkHandsItemPostFrame;
	static inline Hook<tGetCarryDistance>          hkGetCarryDistance;
	static inline Hook<tGrabControllerSetTargetPosition> hkGrabControllerSetTargetPosition;
	static inline Hook<tGetCarryVerticalOffset>    hkGetCarryVerticalOffset;
	static inline Hook<tViewModelShouldDraw>       hkViewModelShouldDraw;
	static inline Hook<tFlashlightHideThink>       hkFlashlightHideThink;
	static inline Hook<tReloadFlashlight>          hkReloadFlashlight;
	static inline Hook<tClientEyeAngles>           hkClientEyeAngles;
	static inline Hook<tClientEyePosition>         hkClientEyePosition;
	static inline Hook<tClientCameraThink>         hkClientCameraThink;
	static inline Hook<tGetCursorPosition>         hkGetCursorPosition;
	static inline Hook<tVGuiScreenGetCursorPos>    hkVGuiScreenGetCursorPos;
	static inline Hook<tFindVGuiScreenUnderCursor> hkFindVGuiScreenUnderCursor;
	static inline Hook<tCameraShouldFlash>         hkCameraShouldFlash;
	static inline Hook<tCameraOnPhotoTaken>        hkCameraOnPhotoTaken;
	static inline Hook<tCameraFlashlightUpdateLight> hkCameraFlashlightUpdateLight;
	static inline Hook<tCameraScreenOnTick>        hkCameraScreenOnTick;
	static inline Hook<tCloseCaptionProcess>       hkCloseCaptionProcess;
	static inline Hook<tTextureDownload>           hkTextureDownload;

	// VTable lifecycle hooks
	static inline Hook<tClientShutdown>            hkClientShutdown;
	static inline Hook<tLevelInitPreEntity>        hkLevelInitPreEntity;
	static inline Hook<tLevelShutdown>             hkLevelShutdown;
	static inline Hook<tSurfaceIsCursorLocked>     hkSurfaceIsCursorLocked;
	static inline Hook<tPanelIsMouseInputEnabled>  hkPanelIsMouseInputEnabled;
	static inline Hook<tPanelPaintTraverse>        hkPanelPaintTraverse;
	static inline Hook<tGetBackBufferDimensions>   hkGetBackBufferDimensions;
	static inline Hook<tRenderGlowEffects>         hkRenderGlowEffects;
	static inline Hook<tComputeShadowDepthTextures> hkComputeShadowDepthTextures;
	static inline Hook<tUnlockAllShadowDepthTextures> hkUnlockAllShadowDepthTextures;
	static inline Hook<tDetermineWaterRenderInfo>  hkDetermineWaterRenderInfo;
	static inline Hook<tWaterPassDrawInternal>     hkWaterReflectionViewDrawInternal;
	static inline Hook<tWaterPassDrawInternal>     hkWaterRefractionViewDrawInternal;
	static inline Hook<tBaseAnimatingGetAttachmentAngles> hkBaseAnimatingGetAttachmentAngles;
	static inline Hook<tBaseAnimatingGetAttachmentMatrix> hkBaseAnimatingGetAttachmentMatrix;
	static inline Hook<tFormatViewModelAttachment>        hkFormatViewModelAttachment;
	static inline Hook<tFlashlightUpdateLight>            hkFlashlightUpdateLight;

	static inline tEntindex EntityIndex = nullptr;

	// Detour callbacks
	static void   __fastcall dRenderView(void* ecx, void* edx, CViewSetup& setup, CViewSetup& hudViewSetup, int nClearFlags, int whatToDraw);
	static void   __fastcall dDrawViewModels(void* ecx, void* edx, CViewSetup& viewViewmodel, bool drawViewmodel);
	static bool   __fastcall dCreateMove(void* ecx, void* edx, float flInputSampleTime, CUserCmd* cmd);
	static void   __fastcall dCalcViewModelView(void* ecx, void* edx, const Vector& eyePosition, const QAngle& eyeAngles);
	static float  __fastcall dProcessUsercmds(void* ecx, void* edx, edict_t* player, void* buf, int numcmds, int totalcmds, int dropped_packets, bool ignore, bool paused);
	static double __fastcall dGetFOV(void* ecx, void* edx);
	static double __fastcall dGetDefaultFOV(void* ecx, void* edx);
	static double __fastcall dGetViewModelFOV(void* ecx, void* edx);
	static QAngle& __fastcall dEyeAngles(void* ecx, void* edx);
	static Vector* __fastcall dEyePosition(void* ecx, void* edx, Vector* eyePos);
	static void   __fastcall dUpdateFlashlight(void* ecx, void* edx);
	static void   __fastcall dDrawModelExecute(void* ecx, void* edx, void* ctx, void* state, const ModelRenderInfo_t& info, void* pCustomBoneToWorld);
	static bool   __fastcall dUpdateObject(void* ecx, void* edx, void* pPlayer, float flError, bool bIsTeleport);
	static bool   __fastcall dUpdateObjectVM(void* ecx, void* edx, void* pPlayer, float flError);
	static void*  __fastcall dFindUseEntity(void* ecx, void* edx);
	static void*  __fastcall dClientFindUseEntity(void* ecx, void* edx);
	static Vector* __fastcall dWeapon_ShootPosition(void* ecx, void* edx, Vector* eyePos);
	static bool   __fastcall dCHudCrosshair_ShouldDraw(void* ecx, void* edx);
	static void   __fastcall dCameraPrimaryAttack(void* ecx, void* edx);
	static void   __fastcall dCameraSecondaryAttack(void* ecx, void* edx);
	static void   __fastcall dCameraItemPostFrame(void* ecx, void* edx);
	static void   __fastcall dHandsItemPostFrame(void* ecx, void* edx);
	static double __fastcall dGetCarryDistance(void* ecx, void* edx);
	static void   __fastcall dGrabControllerSetTargetPosition(void* ecx, void* edx, const Vector& target, const QAngle& targetOrientation, bool bIsTeleport);
	static double __fastcall dGetCarryVerticalOffset(void* ecx, void* edx, void* pObject);
	static bool   __fastcall dViewModelShouldDraw(void* ecx, void* edx);
	static void   __fastcall dFlashlightHideThink(void* ecx, void* edx);
	static bool   __fastcall dReloadFlashlight(void* ecx, void* edx);
	static QAngle& __fastcall dClientEyeAngles(void* ecx, void* edx);
	static Vector* __fastcall dClientEyePosition(void* ecx, void* edx, Vector* eyePos);
	static void   __fastcall dClientCameraThink(void* ecx, void* edx);
	static void   __fastcall dGetCursorPosition(void* ecx, void* edx, int* pX, int* pY);
	static bool   __fastcall dVGuiScreenGetCursorPos(void* ecx, void* edx, int* pX, int* pY);
	static void*  __cdecl    dFindVGuiScreenUnderCursor(const Vector& vecOrigin, const QAngle& vecAngles, float flFOV);
	static bool   __fastcall dCameraShouldFlash(void* ecx, void* edx);
	static void   __fastcall dCameraOnPhotoTaken(void* ecx, void* edx);
	static void   __fastcall dCameraFlashlightUpdateLight(void* ecx, void* edx, Vector pos, float qx, float qy, float qz, float qw);
	static void   __fastcall dCameraScreenOnTick(void* ecx, void* edx);
	static void   __fastcall dCloseCaptionProcess(void* ecx, void* edx, const wchar_t* stream, int itemHash, float duration, bool fromPlayer, bool direct);
	static void   __fastcall dTextureDownload(void* ecx, void* edx, void* pRect, int nAdditionalCreationFlags);
	static void   __fastcall dClientShutdown(void* ecx, void* edx);
	static void   __fastcall dLevelInitPreEntity(void* ecx, void* edx, const char* mapName);
	static void   __fastcall dLevelShutdown(void* ecx, void* edx);
	static bool   __fastcall dSurfaceIsCursorLocked(void* ecx, void* edx);
	static bool   __fastcall dPanelIsMouseInputEnabled(void* ecx, void* edx, unsigned int vguiPanel);
	static void   __fastcall dPanelPaintTraverse(void* ecx, void* edx, unsigned int vguiPanel, bool forceRepaint, bool allowForce);
	static void   __fastcall dGetBackBufferDimensions(void* ecx, void* edx, int& width, int& height);
	static void   __fastcall dRenderGlowEffects(void* ecx, void* edx, const CViewSetup* pSetup, int nSplitScreenSlot, int arg3);
	static void   __fastcall dComputeShadowDepthTextures(void* ecx, void* edx, const CViewSetup& pView);
	static void   __fastcall dUnlockAllShadowDepthTextures(void* ecx, void* edx);
	static void   __fastcall dDetermineWaterRenderInfo(void* ecx, void* edx, void* fogVolumeInfo, void* outWaterInfo);
	static void   __fastcall dWaterReflectionViewDrawInternal(void* ecx, void* edx);
	static void   __fastcall dWaterRefractionViewDrawInternal(void* ecx, void* edx);
	static bool   __fastcall dBaseAnimatingGetAttachmentAngles(void* ecx, void* edx, int number, Vector& origin, QAngle& angles);
	static bool   __fastcall dBaseAnimatingGetAttachmentMatrix(void* ecx, void* edx, int number, matrix3x4_t& matrix);
	static void   __cdecl    dFormatViewModelAttachment(void* player, Vector& pos, bool bInverse);
	static void   __fastcall dFlashlightUpdateLight(void* ecx, void* edx, Vector pos, float qx, float qy, float qz, float qw);

	static void InstallTextureDownloadHook(ITexture* pTex);
	static void EnsureDepthRangeHooked(IMatRenderContext* ctx);
	static const char* SelectBareHandModel(int* outModelIndex = nullptr);
	static void EnsureServerBareHandViewModel(void* pWeapon, void* pVm0);
	static bool ShouldUninitializeMinHookOnShutdown() noexcept;
};
