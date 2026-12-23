//========= Copyright Valve Corporation, All rights reserved. ============//

#pragma once

#include <cmath>
#include <cstdio>
#include "usercmd.h"
#include "material.h"

class CBaseEntity;
struct player_info_t;

#define IN_ATTACK		(1 << 0)
#define IN_JUMP			(1 << 1)
#define IN_DUCK			(1 << 2)
#define IN_FORWARD		(1 << 3)
#define IN_BACK			(1 << 4)
#define IN_USE			(1 << 5)
#define IN_CANCEL		(1 << 6)
#define IN_LEFT			(1 << 7)
#define IN_RIGHT		(1 << 8)
#define IN_MOVELEFT		(1 << 9)
#define IN_MOVERIGHT	(1 << 10)
#define IN_ATTACK2		(1 << 11)
#define IN_RUN			(1 << 12)
#define IN_RELOAD		(1 << 13)
#define IN_ALT1			(1 << 14)
#define IN_ALT2			(1 << 15)
#define IN_SCORE		(1 << 16)   // Used by client.dll for when scoreboard is held down
#define IN_SPEED		(1 << 17)	// Player is holding the speed key
#define IN_WALK			(1 << 18)	// Player holding walk key
#define IN_ZOOM			(1 << 19)	// Zoom key for HUD zoom
#define IN_WEAPON1		(1 << 20)	// weapon defines these bits
#define IN_WEAPON2		(1 << 21)	// weapon defines these bits
#define IN_BULLRUSH		(1 << 22)
#define IN_GRENADE1		(1 << 23)	// grenade 1
#define IN_GRENADE2		(1 << 24)	// grenade 2
#define	IN_LOOKSPIN		(1 << 25)

#define MAX_LINEAR_SPEED 175

struct Rect_t
{
	int x, y;
	int width, height;
};

class IClientEntityList
{
public:
	// Get IClientNetworkable interface for specified entity
	virtual void* GetClientNetworkable(int entnum) = 0;
	virtual void* GetClientNetworkableFromHandle(int hEnt) = 0;
	virtual void* GetClientUnknownFromHandle(int hEnt) = 0;
	virtual void* GetClientEntity(int entnum) = 0;
	virtual void* GetClientEntityFromHandle(int hEnt) = 0;
	virtual int NumberOfEntities(bool bIncludeNonNetworkable) = 0;
	virtual int GetHighestEntityIndex(void) = 0;
	virtual void SetMaxEntities(int maxents) = 0;
	virtual int GetMaxEntities() = 0;
};

struct AudioState_t
{
	Vector m_Origin;
	QAngle m_Angles;
	bool m_bIsUnderwater;
};
static_assert(sizeof(AudioState_t) == 0x1C);

class IEngineClient
{
public:
	virtual void *GetIntersectingSurfaces() = 0;
	virtual void *GetLightForPoint() = 0;
	virtual void *TraceLineMaterialAndLighting() = 0;
	virtual void *ParseFile() = 0;
	virtual void *CopyLocalFile() = 0;
	virtual void *GetScreenSize() = 0;
	virtual void *ServerCmd() = 0;
	virtual void ClientCmd(const char *szCmdString) = 0;
	virtual bool GetPlayerInfo(int ent_num, player_info_t *pinfo) = 0;
	virtual int GetPlayerForUserID(int userID) = 0;
	virtual void TextMessageGet(char const*) = 0;
	virtual bool Con_IsVisible() = 0;
	virtual int GetLocalPlayer(void) = 0;
	virtual int fn13() = 0;
	virtual int fn14() = 0;
	virtual int fn15() = 0;
	virtual int fn16() = 0;
	virtual int fn17() = 0;
	virtual void GetViewAngles(QAngle &angle) = 0;
	virtual void SetViewAngles(QAngle &angle) = 0;
	virtual void *sub_1005D230() = 0;
	virtual void *sub_1005D280() = 0;
	virtual void *sub_1005D2A0() = 0;
	virtual void *sub_1005D2C0() = 0;
	virtual void *sub_1005D2D0() = 0;
	virtual bool IsInGame() = 0;
	virtual void *sub_1005F150() = 0;
	virtual void *sub_1005D2F0() = 0;
	virtual void *sub_1005D300() = 0;
	virtual void *sub_1005D350() = 0;
	virtual void *sub_1005D3B0() = 0;
	virtual void *sub_1005D430() = 0;
	virtual void *sub_1005D460() = 0;
	virtual void *sub_1005D5A0() = 0;
	virtual void *sub_1005D4F0() = 0;
	virtual void *sub_1005D5B0() = 0;
	virtual void *sub_1005D5C0() = 0;
	virtual void *sub_1005D5D0() = 0;
	virtual void *sub_1005D5E0() = 0;
	virtual void *sub_1005D600() = 0;
	virtual void *sub_1005D620() = 0;
	virtual void *sub_1005D640() = 0;
	virtual void *sub_1005D710() = 0;
	virtual void *sub_1005D720() = 0;
	virtual void *sub_1005D790() = 0;
	virtual void *sub_1005D7C0() = 0;
	virtual void *sub_1005D840() = 0;
	virtual void *sub_1005D880() = 0;
	virtual void *sub_1005D890() = 0;
	virtual void *sub_1005D8A0() = 0;
	virtual void *sub_1005D8D0() = 0;
	virtual void *sub_1005F160() = 0;
	virtual const char *GetLevelName(void) = 0;
	virtual const char *GetLevelNameShort(void) = 0;
	virtual void *sub_1005DAA0() = 0;
	virtual void *sub_1005DAB0() = 0;
	virtual void *sub_1005DAC0() = 0;
	virtual void *sub_1005DAE0() = 0;
	virtual void *sub_1005DB40() = 0;
	virtual void *sub_1005DB70() = 0;
	virtual void *sub_1005DBA0() = 0;
	virtual void SetAudioState(const AudioState_t &audioState) = 0;
	virtual void *sub_1005DBE0() = 0;
	virtual void *sub_1005DC10() = 0;
	virtual void *sub_1005DC40() = 0;
	virtual void *sub_1005DC60() = 0;
	virtual void *sub_1005DC80() = 0;
	virtual void *sub_1005DCA0() = 0;
	virtual void *sub_1005D7E0() = 0;
	virtual void *sub_1005DCC0() = 0;
	virtual void *sub_1005DCE0() = 0;
	virtual void *sub_1005DD00() = 0;
	virtual void *sub_1005DD20() = 0;
	virtual void *sub_1005DD40() = 0;
	virtual void *sub_100606A0() = 0;
	virtual void *sub_10060670() = 0;
	virtual void *sub_1005DAD0() = 0;
	virtual void *sub_1005D7B0() = 0;
	virtual void *sub_1005DD50() = 0;
	virtual void *sub_1005DD60() = 0;
	virtual void *sub_1005DD70() = 0;
	virtual void *sub_1005DDE0() = 0;
	virtual void *sub_1005DDF0() = 0;
	virtual void *sub_1005DE00() = 0;
	virtual void *sub_1005DE10() = 0;
	virtual void *sub_1005DE20() = 0;
	virtual bool IsPaused() = 0;
	virtual void *sub_1005DD90() = 0;
	virtual void *sub_1005DDA0() = 0;
	virtual void *sub_1005DE30() = 0;
	virtual bool IsLevelMainMenuBackground() = 0;
	virtual void *sub_1005D910() = 0;
	virtual void *sub_1005D9B0() = 0;
	virtual void *sub_1005DE40() = 0;
	virtual void *sub_1005F1C0() = 0;
	virtual void *sub_1005DE80() = 0;
	virtual void *sub_1005DE90() = 0;
	virtual void *sub_1005DEB0() = 0;
	virtual void *sub_1005CB30() = 0;
	virtual void *sub_1005CB40() = 0;
	virtual void *sub_1005DF00() = 0;
	virtual void *sub_1005DF20() = 0;
	virtual void *sub_1005CF70() = 0;
	virtual void *sub_1005D000() = 0;
	virtual void ClientCmd_Unrestricted(const char *szCmdString) = 0;
};

class IModelInfo
{
public:
	virtual	~IModelInfo(void) { }
	// Returns model_t* pointer for a model given a precached or dynamic model index.
	virtual void *GetModel(int modelindex) = 0;

	// Returns index of model by name for precached or known dynamic models.
	// Does not adjust reference count for dynamic models.
	virtual int	GetModelIndex(const char *name) const = 0;

	// Returns name of model
	virtual char *GetModelName(void *model) const = 0;
};

struct model_t;

struct ModelRenderInfo_t
{
	Vector origin;
	QAngle angles;
	void *pRenderable;
	model_t *pModel;
	const matrix3x4_t *pModelToWorld;
	const matrix3x4_t *pLightingOffset;
	const Vector *pLightingOrigin;
	int flags;
	int entity_index;
	int skin;
	int body;
	int hitboxset;
	float weight;
	uint16_t instance;
	uint16_t pad_0046;

	ModelRenderInfo_t()
	{
		origin = Vector(0.0f, 0.0f, 0.0f);
		angles = QAngle(0.0f, 0.0f, 0.0f);
		pRenderable = NULL;
		pModel = NULL;
		pModelToWorld = NULL;
		pLightingOffset = NULL;
		pLightingOrigin = NULL;
		flags = 0;
		entity_index = 0;
		skin = 0;
		body = 0;
		hitboxset = 0;
		weight = 1.0f;
		instance = 0xFFFFu;
		pad_0046 = 0u;
	}
};
static_assert(sizeof(ModelRenderInfo_t) == 0x48, "ModelRenderInfo_t size mismatch with engine.dll (0x48 bytes)");


enum MotionBlurMode_t
{
	MOTION_BLUR_DISABLE = 1,
	MOTION_BLUR_GAME = 2,			// Game uses real-time inter-frame data
	MOTION_BLUR_SFM = 3				// Use SFM data passed in CViewSetup structure
};

class VMatrix;

class CViewSetup
{
public:
	inline char* STR() {
		thread_local static char errorString[512];
		sprintf_s(errorString, 512, "X: %i, Y: %i, W: %i, H: %i, FOV: %.1f (VM: %.1f)", x, y, width, height, fov, fovViewmodel);
		return errorString;
	}

	int32_t x; //0x0000
	int32_t y; //0x0004
	int32_t width; //0x0008
	int32_t height; //0x000C
	char pad_0010[72]; //0x0010
	float fov; //0x0058
	float fovViewmodel; //0x005C
	Vector origin; //0x0060
	Vector angles; //0x006C
	float zNear; //0x0078
	float zFar; //0x007C
	float zNearViewmodel; //0x0080
	float zFarViewmodel; //0x0084
	float m_flAspectRatio; //0x0088
	float m_flNearBlurDepth; //0x008C
	float m_flNearFocusDepth; //0x0090
	float m_flFarFocusDepth; //0x0094
	float m_flFarBlurDepth; //0x0098
	float m_flNearBlurRadius; //0x009C
	float m_flFarBlurRadius; //0x00A0
	int m_nDoFQuality; //0x00A4
	MotionBlurMode_t m_nMotionBlurMode; //0x00A8
	char pad_00ac[68]; //0x00AC
	int32_t m_EdgeBlur; //0x00F0
}; //Size: 0x00F4
static_assert(sizeof(CViewSetup) == 0x00F4);

class IBaseClientDLL
{
public:
	virtual int				Connect(void* appSystemFactory, void *pGlobals) = 0;

	virtual int				Disconnect(void) = 0;

	// run other init code here
	virtual int				Init(void* appSystemFactory, void *pGlobals) = 0;

	virtual void			PostInit() = 0;

	// Called once when the client DLL is being unloaded
	virtual void			Shutdown(void) = 0;

	// Called at the start of each level change
	virtual void			LevelInitPreEntity(char const *pMapName) = 0;
	// Called at the start of a new level, after the entities have been received and created
	virtual void			LevelInitPostEntity() = 0;

	virtual void			LevelFastReload(void) = 0;

	// Called at the end of a level
	virtual void			LevelShutdown(void) = 0;

	// Request a pointer to the list of client datatable classes
	virtual void *GetAllClasses(void) = 0;

	// Called once per level to re-initialize any hud element drawing stuff
	virtual int				HudVidInit(void) = 0;
	// Called by the engine when gathering user input
	virtual void			HudProcessInput(bool bActive) = 0;
	// Called oncer per frame to allow the hud elements to think
	virtual void			HudUpdate(bool bActive) = 0;
	// Reset the hud elements to their initial states
	virtual void			HudReset(void) = 0;
	// Display a hud text message
	virtual void			HudText(const char *message) = 0;

	// Mouse Input Interfaces
	// Activate the mouse (hides the cursor and locks it to the center of the screen)
	virtual void			IN_ActivateMouse(void) = 0;
	// Deactivates the mouse (shows the cursor and unlocks it)
	virtual void			IN_DeactivateMouse(void) = 0;
	// This is only called during extra sound updates and just accumulates mouse x, y offets and recenters the mouse.
	//  This call is used to try to prevent the mouse from appearing out of the side of a windowed version of the engine if 
	//  rendering or other processing is taking too long
	virtual void			IN_Accumulate(void) = 0;
	// Reset all key and mouse states to their initial, unpressed state
	virtual void			IN_ClearStates(void) = 0;
	// If key is found by name, returns whether it's being held down in isdown, otherwise function returns false
	virtual bool			IN_IsKeyDown(const char *name, bool &isdown) = 0;
	// Notify the client that the mouse was wheeled while in game - called prior to executing any bound commands.
	virtual void			IN_OnMouseWheeled(int nDelta) = 0;
	// Raw keyboard signal, if the client .dll returns 1, the engine processes the key as usual, otherwise,
	//  if the client .dll returns 0, the key is swallowed.
	virtual int				IN_KeyEvent(void) = 0;

	// This function is called once per tick to create the player CUserCmd (used for prediction/physics simulation of the player)
	// Because the mouse can be sampled at greater than the tick interval, there is a separate input_sample_frametime, which
	//  specifies how much additional mouse / keyboard simulation to perform.
	virtual void			CreateMove(
		int sequence_number,			// sequence_number of this cmd
		float input_sample_frametime,	// Frametime for mouse input sampling
		bool active) = 0;				// True if the player is active (not paused)

// If the game is running faster than the tick_interval framerate, then we do extra mouse sampling to avoid jittery input
//  This code path is much like the normal move creation code, except no move is created
	virtual void			ExtraMouseSample(float frametime, bool active) = 0;

	// Encode the delta (changes) between the CUserCmd in slot from vs the one in slot to.  The game code will have
	//  matching logic to read the delta.
	virtual bool			WriteUsercmdDeltaToBuffer(void) = 0;
	// Demos need to be able to encode/decode CUserCmds to memory buffers, so these functions wrap that
	virtual void			EncodeUserCmdToBuffer(void) = 0;
	virtual void			DecodeUserCmdFromBuffer(void) = 0;

	// Set up and render one or more views (e.g., rear view window, etc.).  This called into RenderView below
	virtual void			View_Render(void) = 0;

	// Allow engine to expressly render a view (e.g., during timerefresh)
	// See IVRenderView.h, PushViewFlags_t for nFlags values
	virtual void			RenderView(const CViewSetup &view, int nClearFlags, int whatToDraw) = 0;
};

class IMaterial
{
public:
	virtual const char *GetName() const = 0;
	virtual const char *GetTextureGroupName() const = 0;
	virtual void * GetPreviewImageProperties(int *width, int *height, ImageFormat *imageFormat, bool *isTranslucent) const = 0;
	virtual void* GetPreviewImage(unsigned char *data, int width, int height, ImageFormat imageFormat) const = 0;
	virtual int				GetMappingWidth() = 0;
	virtual int				GetMappingHeight() = 0;
	virtual int				GetNumAnimationFrames() = 0;
	virtual bool			InMaterialPage(void) = 0;
	virtual	void			GetMaterialOffset(float *pOffset) = 0;
	virtual void			GetMaterialScale(float *pScale) = 0;
	virtual IMaterial *GetMaterialPage(void) = 0;
	virtual void *FindVar(const char *varName, bool *found, bool complain = true) = 0;
	virtual void			IncrementReferenceCount(void) = 0;
	virtual void			DecrementReferenceCount(void) = 0;
	virtual int 			GetEnumerationID(void) const = 0;
	virtual void			GetLowResColorSample(float s, float t, float *color) const = 0;
	virtual void			RecomputeStateSnapshots() = 0;
	virtual bool			IsTranslucent() = 0;
	virtual bool			IsAlphaTested() = 0;
	virtual bool			IsVertexLit() = 0;
	virtual uint64_t		GetVertexFormat() const = 0;
	virtual bool			HasProxy(void) const = 0;
	virtual bool			UsesEnvCubemap(void) = 0;
	virtual bool			NeedsTangentSpace(void) = 0;
	virtual bool			NeedsPowerOfTwoFrameBufferTexture(bool bCheckSpecificToThisFrame = true) = 0;
	virtual bool			NeedsFullFrameBufferTexture(bool bCheckSpecificToThisFrame = true) = 0;
	virtual bool			NeedsSoftwareSkinning(void) = 0;
	virtual void			AlphaModulate(float alpha) = 0;
	virtual void			ColorModulate(float r, float g, float b) = 0;
	virtual void			SetMaterialVarFlag(MaterialVarFlags_t flag, bool on) = 0;
	virtual bool			GetMaterialVarFlag(MaterialVarFlags_t flag) const = 0;

	// Gets material reflectivity
	virtual void			GetReflectivity(Vector &reflect) = 0;

	// Gets material property flags
	virtual bool			GetPropertyFlag(void) = 0;

	// Is the material visible from both sides?
	virtual bool			IsTwoSided() = 0;

	// Sets the shader associated with the material
	virtual void			SetShader(const char *pShaderName) = 0;

	// Can't be const because the material might have to precache itself.
	virtual int				GetNumPasses(void) = 0;

	// Can't be const because the material might have to precache itself.
	virtual int				GetTextureMemoryBytes(void) = 0;

	// Meant to be used with materials created using CreateMaterial
	// It updates the materials to reflect the current values stored in the material vars
	virtual void			Refresh() = 0;

	// GR - returns true is material uses lightmap alpha for blending
	virtual bool			NeedsLightmapBlendAlpha(void) = 0;

	// returns true if the shader doesn't do lighting itself and requires
	// the data that is sent to it to be prelighted
	virtual bool			NeedsSoftwareLighting(void) = 0;

	// Gets at the shader parameters
	virtual int				ShaderParamCount() const = 0;
	virtual void **GetShaderParams(void) = 0;

	// Returns true if this is the error material you get back from IMaterialSystem::FindMaterial if
	// the material can't be found.
	virtual bool			IsErrorMaterial() const = 0;

	virtual void			SetUseFixedFunctionBakedLighting(bool bEnable) = 0;

	// Gets the current alpha modulation
	virtual float			GetAlphaModulation() = 0;
	virtual void			GetColorModulation(float *r, float *g, float *b) = 0;

	// Binary-verified against INFRA bin/materialsystem.dll CMaterial vtable (RVA 0x92C5C):
	//   slot 46 (+0xB8, 0x06FE0): IsTranslucentUnderModulation(float)
	//   slot 52 (+0xD0, 0x04510): CallBindProxy(void*)
	//   slot 53 (+0xD4, 0x04280): RefreshPreservingMaterialVars() -> Uncache(true) + Precache()
	//   slot 54 (+0xD8, 0x041A0): WasReloadedFromWhitelist()
	//   slot 55 (+0xDC, 0x2FE80): GetReferenceCount()
	// (CheckProxyReplacement does not exist in INFRA's Portal 2-branch IMaterial vtable.)
	virtual bool			IsTranslucentUnderModulation(float flAlphaModulation = 1.0f) const = 0;

	// fast find that stores the index of the found var in the string table in local cache
	virtual void *FindVarFast(char const *pVarName, unsigned int *pToken) = 0;

	// Sets new VMT shader parameters for the material
	virtual void			SetShaderAndParams(void) = 0;
	virtual const char *GetShaderName() const = 0;

	virtual void			DeleteIfUnreferenced() = 0;

	virtual bool			IsSpriteCard() = 0;

	virtual void			CallBindProxy(void *proxyData) = 0;

	virtual void			RefreshPreservingMaterialVars() = 0;

	virtual bool			WasReloadedFromWhitelist() = 0;

	virtual int				GetReferenceCount() const = 0;
};

class IRefCounted
{
public:
	virtual int AddRef() = 0;
	virtual int Release() = 0;
};

class IMatRenderContext : public IRefCounted
{
public:
	virtual void BeginRender() = 0;
	virtual void EndRender() = 0;
	virtual void Flush(bool flushHardware = false) = 0;
	virtual void BindLocalCubemap() = 0;
	virtual void SetRenderTarget(ITexture *pTexture) = 0;
	virtual ITexture *GetRenderTarget() = 0;
	virtual void GetRenderTargetDimensions(int& width, int& height) const = 0;
	virtual void Bind() = 0;
	virtual void BindLightmapPage() = 0;
	virtual void DepthRange(float flMinZ, float flMaxZ) = 0;
	virtual void ClearBuffers(bool bClearColor, bool bClearDepth, bool bClearStencil = false) = 0;
	virtual void ReadPixels() = 0;
	virtual void SetLightingState() = 0;
	virtual void SetLights() = 0;
	virtual void SetAmbientLightCube() = 0;
	virtual void CopyRenderTargetToTexture(ITexture* pTexture) = 0;
	virtual void SetFrameBufferCopyTexture() = 0;
	virtual void GetFrameBufferCopyTexture() = 0;
	virtual void MatrixMode() = 0;
	virtual void PushMatrix() = 0;
	virtual void PopMatrix() = 0;
	virtual void sub_10028460() = 0;
	virtual void sub_10028410() = 0;
	virtual void sub_10028500() = 0;
	virtual void sub_100284B0() = 0;
	virtual void sub_100285E0() = 0;
	virtual void sub_10028590() = 0;
	virtual void sub_1002CE30() = 0;
	virtual void sub_1002CDF0() = 0;
	virtual void sub_10028670() = 0;
	virtual void sub_100286A0() = 0;
	virtual void sub_10028710() = 0;
	virtual void sub_100287F0() = 0;
	virtual void sub_10028850() = 0;
	virtual void sub_100288B0() = 0;
	virtual void sub_10028910() = 0;
	virtual void Viewport(int x, int y, int width, int height) = 0;
	virtual void GetViewport(int& x, int& y, int& width, int& height) = 0;
	virtual void sub_10016F00() = 0;
	virtual void sub_100173B0() = 0;
	virtual void sub_100173E0() = 0;
	virtual void sub_10027A10() = 0;
	virtual void sub_10027A40() = 0;
	virtual void sub_10027A70() = 0;
	virtual void sub_10023C90() = 0;
	virtual void sub_10023CA0() = 0;
	virtual void sub_10023D40() = 0;
	virtual void sub_10027B60() = 0;
	virtual void sub_10023DE0() = 0;
	virtual void sub_10023E10() = 0;
	virtual void sub_10027AD0() = 0;
	virtual void sub_10027B00() = 0;
	virtual void sub_10027B30() = 0;
	virtual void sub_100279E0() = 0;
	virtual void sub_10014420() = 0;
	virtual void sub_10016F30() = 0;
	virtual void sub_10023EC0() = 0;
	virtual void sub_10014450() = 0;
	virtual void sub_10014480() = 0;
	virtual void sub_100144A0() = 0;
	virtual void sub_100144C0() = 0;
	virtual void sub_100144E0() = 0;
	virtual void sub_10023EB0() = 0;
	virtual void sub_10014510() = 0;
	virtual void sub_10014550() = 0;
	virtual void sub_10014570() = 0;
	virtual void sub_10014590() = 0;
	virtual void sub_100145E0() = 0;
	virtual void sub_10016F60() = 0;
	virtual void sub_10016F80() = 0;
	virtual void sub_10016FB0() = 0;
	virtual void sub_10016FE0() = 0;
	//virtual void sub_10017000();
	virtual void ClearColor4ub(unsigned char r, unsigned char g, unsigned char b, unsigned char a) = 0;
	virtual void sub_100170E0() = 0;
	virtual void sub_100172C0() = 0;
	virtual void sub_10028DF0() = 0;
	virtual void sub_100143C0() = 0;
	virtual void sub_10027C20() = 0;
	virtual void sub_100172F0() = 0;
	virtual void sub_10017320() = 0;
	virtual void sub_10017350() = 0;
	virtual void sub_10027C60() = 0;
	virtual void sub_10017C70() = 0;
	virtual void sub_10027CA0() = 0;
	virtual void sub_10014400() = 0;
	virtual void sub_1002AC30() = 0;
	virtual void sub_10017420() = 0;
	virtual void sub_10027D40() = 0;
	virtual void sub_100148D0() = 0;
	virtual void sub_10017380() = 0;
	virtual void sub_10014630() = 0;
	virtual void sub_10017450() = 0;
	virtual void sub_10017480() = 0;
	virtual void nullsub_22() = 0;
	virtual void sub_1002B990() = 0;
	virtual void sub_1002B990_1() = 0;
	virtual void sub_1002B990_2() = 0;
	virtual void UnlockRenderData() = 0;
	virtual void sub_100290F0() = 0;
	virtual void sub_10029100() = 0;
	virtual void sub_1002A400() = 0;
	virtual void sub_10024150() = 0;
	virtual void GetWindowSize(int &, int &) = 0;
	virtual void DrawScreenSpaceRectangle(
		IMaterial* pMaterial,
		int destx, int desty, int width, int height,
		float src_texture_x0, float src_texture_y0,
		float src_texture_x1, float src_texture_y1,
		int src_texture_width, int src_texture_height,
		void* pClientRenderable = nullptr,
		int nXDice = 1, int nYDice = 1) = 0;
	virtual void sub_10027EA0() = 0;
	virtual void PushRenderTargetAndViewport() = 0;
	virtual void PushRenderTargetAndViewport(ITexture*) = 0;
	virtual void PushRenderTargetAndViewport(ITexture*, int, int, int, int) = 0;
	virtual void PushRenderTargetAndViewport(ITexture*, ITexture*, int, int, int, int) = 0;
	virtual void PopRenderTargetAndViewport() = 0;
	virtual void sub_10017610() = 0;
	virtual void CopyRenderTargetToTextureEx(ITexture*, int, Rect_t*, Rect_t*) = 0;
	virtual void sub_10028030() = 0;
	virtual void sub_10028770() = 0;
	virtual void sub_10017640() = 0;
	virtual void sub_100176E0() = 0;
	virtual void sub_10017820() = 0;
	virtual void sub_10017870() = 0;
	virtual void sub_100178B0() = 0;
	virtual void sub_10027620() = 0;
	virtual void sub_100179A0() = 0;
	virtual void sub_10017A20() = 0;
	virtual void sub_10023F80() = 0;
	virtual void sub_10023EF0() = 0;
	virtual void sub_10023F70() = 0;
	virtual void sub_10017A40() = 0;
	virtual void sub_10014770() = 0;
	virtual void sub_10025190() = 0;
	virtual void sub_10017A60() = 0;
	virtual void sub_10014870() = 0;
	virtual void sub_10017B10() = 0;
	virtual void sub_10027D00() = 0;
	virtual void sub_10023E40() = 0;
	virtual void sub_10023E80() = 0;
	virtual void sub_100192A0() = 0;
	virtual void sub_10017CB0() = 0;
	virtual void sub_10019310() = 0;
	virtual void sub_10028970() = 0;
	virtual void sub_100289A0() = 0;
	virtual void sub_10028A40() = 0;
	virtual void sub_10028AE0() = 0;
	virtual void sub_10023C70() = 0;
	virtual void sub_1002AB00() = 0;
	virtual void sub_1002AB30() = 0;
	virtual void sub_10017F60() = 0;
	virtual void sub_10014B10() = 0;
	virtual void sub_100178F0() = 0;
	virtual void sub_10017C50() = 0;
	virtual void sub_10027940() = 0;
	virtual void sub_10017AD0() = 0;
	virtual void sub_10017D30() = 0;
	virtual void sub_10017D50() = 0;
	virtual void nullsub_23() = 0;
	virtual void sub_100147C0() = 0;
	virtual void sub_10014810() = 0;
	virtual void sub_10014860() = 0;
	virtual void sub_10015060() = 0;
	virtual void sub_100250F0() = 0;
	virtual void sub_10027AA0() = 0;
	virtual void sub_10014350() = 0;
	virtual void sub_10023C80() = 0;
	virtual void sub_10014360() = 0;
	virtual void sub_10017DA0() = 0;
	virtual void sub_10024560() = 0;
	virtual void sub_100245B0() = 0;
	virtual void sub_10024600() = 0;
	virtual void sub_10024650() = 0;
	virtual void sub_100246A0() = 0;
	virtual void sub_10017DF0() = 0;
	virtual void sub_10017DD0() = 0;
	virtual void sub_10017E90() = 0;
	virtual void sub_10017F30() = 0;
	virtual void sub_10017FD0() = 0;
	virtual void sub_10018090() = 0;
	virtual void sub_10018130() = 0;
	virtual void sub_10014B40() = 0;
	virtual void sub_10017780() = 0;
	virtual void sub_10018180() = 0;
	virtual void sub_10028B00() = 0;
	virtual void sub_10028B00_1() = 0;
	virtual void sub_10028B00_2() = 0;
	virtual void sub_10028B00_3() = 0;
	virtual void sub_10028B00_4() = 0;
	virtual void OverrideAlphaWriteEnable(bool bEnable, bool bAlphaWriteEnable) = 0;
};

class IHandleEntity
{
public:
	virtual ~IHandleEntity() {}
	virtual void SetRefEHandle(const uint32_t& handle) = 0;
	virtual const uint32_t& GetRefEHandle() const = 0;
};

class IServerUnknown : public IHandleEntity
{
public:
	// Gets the interface to the collideable + networkable representation of the entity
	virtual void *GetCollideable() = 0;
	virtual void *GetNetworkable() = 0;
	virtual void *GetBaseEntity() = 0;
};

class IClientUnknown : public IHandleEntity
{
public:
	virtual void *GetCollideable() = 0;
	virtual void *GetClientNetworkable() = 0;
	virtual void *GetClientRenderable() = 0;
	virtual void *GetIClientEntity() = 0;
	virtual void *GetBaseEntity() = 0;
	virtual void *GetClientThinkable() = 0;
	virtual void *GetClientAlphaProperty() = 0;
};

class IClientEntity : public IClientUnknown
{
public:
	virtual Vector &GetAbsOrigin() = 0;
	virtual QAngle &GetAbsAngles() = 0;
	virtual void *GetMouth() = 0;
	virtual bool GetSoundSpatialization() = 0;
	virtual bool IsBlurred() = 0;
};

class C_BaseEntity : public IClientEntity
{
public:
	virtual ~C_BaseEntity() = 0;
	virtual void *GetDataDescMap() = 0;
	virtual void *YouForgotToImplementOrDeclareClientClass() = 0;
	virtual void *GetPredDescMap() = 0;
	virtual void *FireBullets() = 0;
	virtual void *sub_1001A1E0() = 0;
	virtual void *sub_100194A0() = 0;
	virtual void *sub_1001B830() = 0;
	virtual void *sub_1001A1F0() = 0;
	virtual void *sub_1001A200() = 0;
	virtual void *TraceAttack() = 0;
	virtual void *sub_1001A210() = 0;
	virtual void *sub_1001A230() = 0;
	virtual void *sub_1001A2D0() = 0;
	virtual void *sub_1001A2F0() = 0;
	virtual void *sub_1001A300() = 0;
	virtual void *nullsub_7() = 0;
	virtual void *nullsub_170() = 0;
	virtual void *nullsub_70() = 0;
	virtual void *nullsub_171() = 0;
	virtual void *nullsub_172() = 0;
	virtual void *sub_1001A010() = 0;
	virtual void *sub_10019FA0() = 0;
	virtual void *KeyValue() = 0;
	virtual void *GetKeyValue () = 0;
	virtual void *nullsub_173() = 0;
	virtual void *sub_100487C0() = 0;
	virtual void *loc_1001EA50() = 0;
	virtual void *fn0() = 0;
	virtual void *sub_1004CBC0() = 0;
	virtual void *sub_10019530() = 0;
	virtual void *sub_10042370() = 0;
	virtual void *sub_10042380() = 0;
	virtual void *sub_10043470() = 0;
	virtual void *sub_100430D0() = 0;
	virtual void *sub_1004CD20() = 0;
	virtual void *sub_10049060() = 0;
	virtual void *nullsub_174() = 0;
	virtual void *fn1() = 0;
	virtual void *sub_100427B0() = 0;
	virtual void *sub_10043280() = 0;
	virtual void *sub_100474F0() = 0;
	virtual void *OnRestore() = 0;
	virtual void *sub_100432A0() = 0;
	virtual void *sub_10019950() = 0;
	virtual void *sub_10044FE0() = 0;
	virtual void *sub_10047500() = 0;
	virtual void *sub_1001A150() = 0;
	virtual void *sub_1001A120() = 0;
	virtual void *sub_1001DA90() = 0;
	virtual void *sub_10043E80() = 0;
	virtual void *sub_100421C0() = 0;
	virtual void *sub_100495A0() = 0;
	virtual void *sub_100495E0() = 0;
	virtual void *sub_10019830() = 0;
	virtual void *sub_10019850() = 0;
	virtual void *sub_1001BEE0() = 0;
	virtual void *nullsub_175() = 0;
	virtual void *sub_10019810() = 0;
	virtual void *sub_100197F0() = 0;
	virtual void *sub_100425D0() = 0;
	virtual void *sub_10048AF0() = 0;
	virtual void *locret_1001EA80() = 0;
	virtual void *sub_10042B10() = 0;
	virtual void *fn2() = 0;
	virtual void *fn3() = 0;
	virtual void *sub_10042B30() = 0;
	virtual void *sub_10042B40() = 0;
	virtual void *sub_10042B80() = 0;
	virtual void *sub_100195B0() = 0;
	virtual void *sub_100195C0() = 0;
	virtual void *sub_100195D0() = 0;
	virtual void *sub_100195E0() = 0;
	virtual void *sub_100195F0() = 0;
	virtual void *sub_10019600() = 0;
	virtual void *sub_100420C0() = 0;
	virtual void *sub_100445A0() = 0;
	virtual void *sub_1004D170() = 0;
	virtual void *loc_1001EA90() = 0;
	virtual void *sub_10019610() = 0;
	virtual void *sub_100428C0() = 0;
	virtual void *sub_10042780() = 0;
	virtual void *sub_10042520() = 0;
	virtual void *sub_100475B0() = 0;
	virtual void *nullsub_13() = 0;
	virtual void *sub_100465F0() = 0;
	virtual void *sub_10042790() = 0;
	virtual void *sub_1004ED10() = 0;
	virtual void *sub_10044690() = 0;
	virtual void *nullsub_9() = 0;
	virtual void *nullsub_10() = 0;
	virtual void *sub_10047260() = 0;
	virtual void *sub_1004DDB0() = 0;
	virtual void *sub_10042880() = 0;
	virtual void *sub_10044700() = 0;
	virtual void *sub_1004B620() = 0;
	virtual void *sub_10042620() = 0;
	virtual void *sub_10042910() = 0;
	virtual void *nullsub_176() = 0;
	virtual void *sub_10044A50() = 0;
	virtual void *nullsub_177() = 0;
	virtual void *sub_10019650() = 0;
	virtual void *sub_10019660() = 0;
	virtual void *sub_10019670() = 0;
	virtual void *sub_100467C0() = 0;
	virtual void *sub_10043070() = 0;
	virtual void *sub_1004C1C0() = 0;
	virtual void *sub_100471C0() = 0;
	virtual void *sub_100461B0() = 0;
	virtual void *sub_1004E2D0() = 0;
	virtual void *sub_100491E0() = 0;
	virtual void *sub_1001A0D0() = 0;
	virtual void *sub_1001A8D0() = 0;
	virtual void *sub_1001A950() = 0;
	virtual void *sub_10019680() = 0;
	virtual void *sub_10019690() = 0;
	virtual void *sub_10043420() = 0;
	virtual void *sub_100196B0() = 0;
	virtual void *sub_1004C230() = 0;
	virtual void *sub_100196C0() = 0;
	virtual void *sub_100196D0() = 0;
	virtual void *sub_101653F0() = 0;
	virtual void *nullsub_22() = 0;
	virtual void *sub_10164EC0() = 0;
	virtual void *nullsub_178() = 0;
	virtual void *sub_10165410() = 0;
	virtual void *nullsub_179() = 0;
	virtual void *sub_101686F0() = 0;
	virtual void *infra_pad_142() = 0;
	virtual void *infra_pad_143() = 0;
	virtual void *infra_pad_144() = 0;
	virtual void *infra_pad_145() = 0;
	virtual void *infra_pad_146() = 0;
	virtual void *infra_pad_147() = 0;
	virtual void *infra_pad_148() = 0;
	virtual bool IsPlayer() = 0;
	virtual bool IsBaseCombatCharacter() = 0;
	virtual void *MyCombatCharacterPointer() = 0;
	virtual bool IsNPC() = 0;
	virtual void *sub_10019750() = 0;
	virtual void *sub_10019760() = 0;
	virtual void *sub_1001E000() = 0;
	virtual void *sub_1001E010() = 0;
	virtual void *sub_10019770() = 0;
	virtual void *sub_10019780() = 0;
	virtual Vector EyePosition() = 0;
	virtual const QAngle &EyeAngles() = 0;
	virtual const QAngle &LocalEyeAngles() = 0;
	virtual void *sub_10019E10() = 0;
	virtual void *sub_1001A090() = 0;
	virtual void *GetViewOffset() = 0;
	virtual void *SetViewOffset() = 0;
	virtual void *GetGroundVelocityToApply() = 0;
	virtual void *ShouldInterpolate() = 0;
	virtual void *BoneMergeFastCullBloat() = 0;
	virtual void *sub_10043080() = 0;
	virtual void *GetShadowUseOtherEntity() = 0;
	virtual void *SetShadowUseOtherEntity() = 0;
	virtual void *sub_100197E0() = 0;
	virtual void *loc_1001EAC0() = 0;
	virtual void *nullsub_180() = 0;
};

class C_BasePlayer : public C_BaseEntity
{
};

class CBaseEdict
{
public:
	int             m_fStateFlags = 0;
	short           m_NetworkSerialNumber = 0;
	short           m_EdictIndex = 0;
	void*           m_pNetworkable = nullptr;
	IServerUnknown* m_pUnk = nullptr;
};

struct edict_t : public CBaseEdict
{
};
static_assert(sizeof(edict_t) == 0x10u, "INFRA edict_t stride must be 16 bytes");

enum ButtonCode_t
{
	KEY_SPACE = 65,
	KEY_ESCAPE = 70,
	KEY_UP = 88, 
	KEY_LEFT,
	KEY_DOWN,
	KEY_RIGHT,
	MOUSE_LEFT = 107
};

typedef ButtonCode_t MouseCode;
typedef ButtonCode_t KeyCode;

class IInput
{
public:
	virtual ~IInput() = default;
	virtual void SetMouseFocus(void) = 0;
	virtual void SetMouseCapture(void) = 0;
	virtual void GetKeyCodeText(ButtonCode_t, char *, int) = 0;
	virtual void GetFocus(void) = 0;
	virtual void GetCalculatedFocus(void) = 0;
	virtual void GetMouseOver(void) = 0;
	virtual void SetCursorPos(int, int) = 0;
	virtual void GetCursorPos(int &, int &) = 0;
	virtual void WasMousePressed(ButtonCode_t) = 0;
	virtual void WasMouseDoublePressed(ButtonCode_t) = 0;
	virtual void IsMouseDown(ButtonCode_t) = 0;
	virtual void SetCursorOveride(void) = 0;
	virtual void GetCursorOveride(void) = 0;
	virtual void WasMouseReleased(ButtonCode_t) = 0;
	virtual void WasKeyPressed(ButtonCode_t) = 0;
	virtual void IsKeyDown(ButtonCode_t) = 0;
	virtual void WasKeyTyped(ButtonCode_t) = 0;
	virtual void WasKeyReleased(ButtonCode_t) = 0;
	virtual void GetAppModalSurface(void) = 0;
	virtual void SetAppModalSurface(void) = 0;
	virtual void ReleaseAppModalSurface(void) = 0;
	virtual void GetCursorPosition(int &, int &) = 0;
	virtual void SetIMEWindow(void *) = 0;
	virtual void GetIMEWindow(void) = 0;
	virtual void OnChangeIME(bool) = 0;
	virtual void GetCurrentIMEHandle(void) = 0;
	virtual void GetEnglishIMEHandle(void) = 0;
	virtual void GetIMELanguageName(wchar_t *, int) = 0;
	virtual void GetIMELanguageShortCode(wchar_t *, int) = 0;
	virtual void GetIMELanguageList(void) = 0;
	virtual void GetIMEConversionModes(void) = 0;
	virtual void GetIMESentenceModes(void) = 0;
	virtual void OnChangeIMEByHandle(int) = 0;
	virtual void OnChangeIMEConversionModeByHandle(int) = 0;
	virtual void OnChangeIMESentenceModeByHandle(int) = 0;
	virtual void OnInputLanguageChanged(void) = 0;
	virtual void OnIMEStartComposition(void) = 0;
	virtual void OnIMEComposition(int) = 0;
	virtual void OnIMEEndCompositionEv(void) = 0;
	virtual void OnIMEShowCandidates(void) = 0;
	virtual void OnIMEChangeCandidates(void) = 0;
	virtual void OnIMECloseCandidates(void) = 0;
	virtual void OnIMERecomputeModes(void) = 0;
	virtual void GetCandidateListCount(void) = 0;
	virtual void GetCandidate(int, wchar_t *, int) = 0;
	virtual void GetCandidateListSelectedItem(void) = 0;
	virtual void GetCandidateListPageSize(void) = 0;
	virtual void GetCandidateListPageStart(void) = 0;
	virtual void SetCandidateWindowPos(int, int) = 0;
	virtual void GetShouldInvertCompositionString(void) = 0;
	virtual void CandidateListStartsAtOne(void) = 0;
	virtual void SetCandidateListPageStart(int) = 0;
	virtual void SetMouseCaptureEx(void) = 0;
	virtual void RegisterKeyCodeUnhandledListener(void) = 0;
	virtual void UnregisterKeyCodeUnhandledListener(void) = 0;
	virtual void OnKeyCodeUnhandled(void) = 0;
	virtual void SetModalSubTree(void) = 0;
	virtual void ReleaseModalSubTree(void) = 0;
	virtual void GetModalSubTree(void) = 0;
	virtual void SetModalSubTreeReceiveMessages(bool) = 0;
	virtual void ShouldModalSubTreeReceiveMessages(void) = 0;
	virtual void GetMouseCapture(void) = 0;
	virtual void GetMouseFocus(void) = 0;
	virtual void RunFrame(void) = 0;
	virtual void UpdateMouseFocus(int, int) = 0;
	virtual void PanelDeleted(void) = 0;
	virtual void infra_input_pad0(void) = 0;
	virtual void infra_input_pad1(void) = 0;
	virtual void InternalCursorMoved(void) = 0;
	virtual void InternalMousePressed(ButtonCode_t) = 0;
	virtual void InternalMouseDoublePressed(ButtonCode_t) = 0;
	virtual void InternalMouseReleased(ButtonCode_t) = 0;
	virtual void InternalMouseWheeled(int) = 0;
	virtual void InternalKeyCodePressed(KeyCode) = 0;
	virtual void InternalKeyCodeTyped(KeyCode code) = 0;
	virtual void InternalKeyTyped(void) = 0;
	virtual void InternalKeyCodeReleased(KeyCode code) = 0;
	virtual void CreateInputContext(void) = 0;
	virtual void DestroyInputContext(int) = 0;
	virtual void AssociatePanelWithInputContext(void) = 0;
	virtual void ActivateInputContext(int) = 0;
	virtual void PostCursorMessageEv(void) = 0;
	virtual void UpdateCursorPosInternal(int, int) = 0;
	virtual void HandleExplicitSetCursor(void) = 0;
	virtual void SetKeyCodeState(ButtonCode_t, bool) = 0;
	virtual void SetMouseCodeState(void) = 0;
	virtual void UpdateButtonState(void) = 0;
	virtual void ResetInputContext(int) = 0;
	virtual void IsChildOfModalPanel(void) = 0;
};

class ISurface
{
public:
	virtual void sub_10012FD0() = 0;
	virtual void sub_100130F0() = 0;
	virtual void sub_1000A8A0() = 0;
	virtual void sub_10010D40() = 0;
	virtual void sub_10014120() = 0;
	virtual void sub_10008140() = 0;
	virtual void sub_10008060() = 0;
	virtual void sub_10008030() = 0;
	virtual void sub_10013610() = 0;
	virtual void sub_10011190() = 0;
	virtual void sub_10008210() = 0;
	virtual void sub_100081E0() = 0;
	virtual void sub_1000C930() = 0;
	virtual void sub_1000CAB0() = 0;
	virtual void sub_100083E0() = 0;
	virtual void sub_1000B840() = 0;
	virtual void sub_1000B900() = 0;
	virtual void sub_100087F0() = 0;
	virtual void sub_10008860() = 0;
	virtual void sub_10008800() = 0;
	virtual void sub_100088D0() = 0;
	virtual void sub_100088F0() = 0;
	virtual void sub_1000E870() = 0;
	virtual void sub_10008950() = 0;
	virtual void sub_1000E4E0() = 0;
	virtual void sub_10008510() = 0;
	virtual void sub_100084B0() = 0;
	virtual void sub_10008530() = 0;
	virtual void sub_10009A60() = 0;
	virtual void sub_1000D910() = 0;
	virtual void sub_100085D0() = 0;
	virtual void sub_1000D940() = 0;
	virtual void sub_10009A30() = 0;
	virtual void sub_10008490() = 0;
	virtual void sub_10008450() = 0;
	virtual void sub_1000E890() = 0;
	virtual void nullsub_28() = 0;
	virtual void sub_10008EC0() = 0;
	virtual void sub_10008D40() = 0;
	virtual void nullsub_29() = 0;
	virtual void sub_10008D60() = 0;
	virtual void sub_10008DB0() = 0;
	virtual void GetScreenSize(int& iWide, int& iTall) = 0;
	virtual void sub_10013B40() = 0;
	virtual void nullsub_31() = 0;
	virtual void sub_10013BC0() = 0;
	virtual void nullsub_32() = 0;
	virtual void nullsub_33() = 0;
	virtual void sub_10008FA0() = 0;
	virtual void sub_10009A00() = 0;
	virtual void sub_10009A00_1() = 0;
	virtual void sub_10009A00_2() = 0;
	virtual void sub_10009A00_3() = 0;
	virtual void sub_10009A00_4() = 0;
	virtual void sub_10009A00_5() = 0;
	virtual void sub_10009A00_6() = 0;
	virtual bool IsCursorVisible() = 0;
	virtual void nullsub_3() = 0;
	virtual void sub_10005A00() = 0;
	virtual void sub_1002E170() = 0;
	virtual void sub_10004550() = 0;
	virtual void sub_10005C00() = 0;
	virtual void nullsub_2_2_2() = 0;
	virtual void sub_1009F2F0() = 0;
	virtual void sub_100065F0() = 0;
	virtual void sub_10006610() = 0;
	virtual void nullsub_2_2_2_2() = 0;
	virtual void sub_1009F2F0_2() = 0;
	virtual void sub_10005AB0() = 0;
	virtual void sub_10005230() = 0;
	virtual void sub_10005240() = 0;
	virtual void sub_1000FEF0() = 0;
	virtual void sub_100052C0() = 0;
	virtual void sub_100052E0() = 0;
	virtual void sub_10005300() = 0;
	virtual void sub_10005320() = 0;
	virtual void sub_10005350() = 0;
	virtual void sub_100053A0() = 0;
	virtual void sub_1009F2F0_3() = 0;
	virtual void nullsub_4() = 0;
	virtual void sub_10005B30() = 0;
	virtual void sub_10010EF0() = 0;
	virtual void sub_10010F30() = 0;
	virtual void sub_10005A10() = 0;
	virtual void sub_10005A60() = 0;
	virtual void sub_10005BC0() = 0;
	virtual void sub_1000FA80() = 0;
	virtual void sub_10010430() = 0;
	virtual void sub_10010630() = 0;
	virtual void sub_1000BA90() = 0;
	virtual void sub_10005CE0() = 0;
	virtual void sub_10005B90() = 0;
	virtual void sub_100058B0() = 0;
	virtual void sub_10006630() = 0;
	virtual void sub_10010E10() = 0;
	virtual void sub_10006660() = 0;
	virtual void sub_10006980() = 0;
	virtual void sub_1002E170_2() = 0;
	virtual void sub_10006990() = 0;
	virtual void sub_100069B0() = 0;
	virtual void sub_10008190() = 0;
	virtual void sub_1000A400() = 0;
	virtual void sub_10004710() = 0;
	virtual void sub_1000AA10() = 0;
	virtual void sub_1000AB40() = 0;
	virtual void sub_1000DDA0() = 0;
	virtual void infra_surface_pad0() = 0;
	virtual bool IsCursorLocked() = 0;
	virtual void sub_10005940() = 0;
	virtual void sub_10004A70() = 0;
	virtual void sub_100055F0() = 0;
	virtual void sub_10007470() = 0;
	virtual void sub_10007650() = 0;
	virtual void sub_100069D0() = 0;
	virtual void sub_100064F0() = 0;
	virtual void OnScreenSizeChanged(int nOldWidth, int nOldHeight) = 0;
	virtual void sub_100069E0() = 0;
	virtual void sub_10007410() = 0;
	virtual void PaintTraverseEx(unsigned int panel, bool paintPopups = false) = 0;
	virtual void sub_10005EA0() = 0;
	virtual void sub_10006A00() = 0;
	virtual void sub_10004760() = 0;
	virtual void sub_10009830() = 0;
	virtual void sub_10006580() = 0;
	virtual void sub_100054E0() = 0;
	virtual void sub_10005280() = 0;
	virtual void sub_10010170() = 0;
	virtual void sub_10011380() = 0;
	virtual void sub_100109C0() = 0;
	virtual void sub_10005400() = 0;
	virtual void sub_100114A0() = 0;
	virtual void sub_10005560() = 0;
	virtual void sub_1000B400() = 0;
	virtual void sub_10005410() = 0;
	virtual bool ForceScreenSizeOverride(bool bState, int wide, int tall) = 0;
	virtual bool ForceScreenPosOffset(bool bState, int x, int y) = 0;
	virtual void OffsetAbsPos(int& x, int& y) = 0;
	virtual void SetAbsPosForContext(int id, int x, int y) = 0;
	virtual void GetAbsPosForContext(int id, int& x, int& y) = 0;
	virtual void ResetFontCaches() = 0;
	virtual bool IsScreenSizeOverrideActive() = 0;
};
#ifndef INFRAVR_IBASEINTERFACE_DEFINED
#define INFRAVR_IBASEINTERFACE_DEFINED
class IBaseInterface
{
public:
	virtual ~IBaseInterface() {}
};
#endif

// Source Engine VGUI_Panel009 interface (vtable slots verified against INFRA's vgui2.dll).
class IPanel : public IBaseInterface
{
public:
	virtual void Init(unsigned int vguiPanel, void* panel) = 0;
	virtual void SetPos(unsigned int vguiPanel, int x, int y) = 0;
	virtual void GetPos(unsigned int vguiPanel, int& x, int& y) = 0;
	virtual void SetSize(unsigned int vguiPanel, int wide, int tall) = 0;
	virtual void GetSize(unsigned int vguiPanel, int& wide, int& tall) = 0;
	virtual void SetMinimumSize(unsigned int vguiPanel, int wide, int tall) = 0;
	virtual void GetMinimumSize(unsigned int vguiPanel, int& wide, int& tall) = 0;
	virtual void SetZPos(unsigned int vguiPanel, int z) = 0;
	virtual int  GetZPos(unsigned int vguiPanel) = 0;
	virtual void GetAbsPos(unsigned int vguiPanel, int& x, int& y) = 0;
	virtual void GetClipRect(unsigned int vguiPanel, int& x0, int& y0, int& x1, int& y1) = 0;
	virtual void SetInset(unsigned int vguiPanel, int left, int top, int right, int bottom) = 0;
	virtual void GetInset(unsigned int vguiPanel, int& left, int& top, int& right, int& bottom) = 0;
	virtual void SetVisible(unsigned int vguiPanel, bool state) = 0;
	virtual bool IsVisible(unsigned int vguiPanel) = 0;
	virtual void SetParent(unsigned int vguiPanel, unsigned int newParent) = 0;
	virtual int  GetChildCount(unsigned int vguiPanel) = 0;
	virtual unsigned int GetChild(unsigned int vguiPanel, int index) = 0;
	virtual void* GetChildren(unsigned int vguiPanel) = 0;
	virtual unsigned int GetParent(unsigned int vguiPanel) = 0;
	virtual void MoveToFront(unsigned int vguiPanel) = 0;
	virtual void MoveToBack(unsigned int vguiPanel) = 0;
	virtual bool HasParent(unsigned int vguiPanel, unsigned int potentialParent) = 0;
	virtual bool IsPopup(unsigned int vguiPanel) = 0;
	virtual void SetPopup(unsigned int vguiPanel, bool state) = 0;
	virtual bool IsFullyVisible(unsigned int vguiPanel) = 0;
	virtual unsigned long GetScheme(unsigned int vguiPanel) = 0;
	virtual bool IsProportional(unsigned int vguiPanel) = 0;
	virtual bool IsAutoDeleteSet(unsigned int vguiPanel) = 0;
	virtual void DeletePanel(unsigned int vguiPanel) = 0;
	virtual void SetKeyBoardInputEnabled(unsigned int vguiPanel, bool state) = 0;
	virtual void SetMouseInputEnabled(unsigned int vguiPanel, bool state) = 0;
	virtual bool IsKeyBoardInputEnabled(unsigned int vguiPanel) = 0;
	virtual bool IsMouseInputEnabled(unsigned int vguiPanel) = 0;
	virtual void Solve(unsigned int vguiPanel) = 0;
	virtual const char* GetName(unsigned int vguiPanel) = 0;
	virtual const char* GetClassName(unsigned int vguiPanel) = 0;
	virtual void SendMessage(unsigned int vguiPanel, void* params, unsigned int ifromPanel) = 0;
	virtual void Think(unsigned int vguiPanel) = 0;
	virtual void PerformApplySchemeSettings(unsigned int vguiPanel) = 0;
	virtual void PaintTraverse(unsigned int vguiPanel, bool forceRepaint, bool allowForce = true) = 0;
};
