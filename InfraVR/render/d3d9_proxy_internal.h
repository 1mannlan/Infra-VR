#pragma once

#include "d3d9_proxy.h"
#include "subtitles_overlay.h"

#include "../core/config.h"
#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/game.h"
#include "../engine/memstack_patch.h"
#include "../vr/vr_session.h"

#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace D3D9ProxyInternal
{
	using FnDirect3DCreate9    = IDirect3D9* (WINAPI*)(UINT);
	using FnDirect3DCreate9Ex  = HRESULT (WINAPI*)(UINT, IDirect3D9Ex**);
	using FnShaderValidator    = void* (WINAPI*)();
	using FnPSGPError          = void (WINAPI*)(void*, UINT, UINT);
	using FnPSGPSampleTexture  = void (WINAPI*)(void*, UINT, float(*const)[4], UINT, float(*const)[4]);
	using FnD3DPERF_BeginEvent = int (WINAPI*)(D3DCOLOR, LPCWSTR);
	using FnD3DPERF_EndEvent   = int (WINAPI*)();
	using FnD3DPERF_GetStatus  = DWORD (WINAPI*)();
	using FnD3DPERF_QueryRep   = BOOL (WINAPI*)();
	using FnD3DPERF_SetMarker  = void (WINAPI*)(D3DCOLOR, LPCWSTR);
	using FnD3DPERF_SetOptions = void (WINAPI*)(DWORD);
	using FnD3DPERF_SetRegion  = void (WINAPI*)(D3DCOLOR, LPCWSTR);
	using FnDebugSetLevel      = int (WINAPI*)();
	using FnDebugSetMute       = void (WINAPI*)();
	using FnShim               = int (WINAPI*)(UINT);

	struct BackendExports
	{
		FnDirect3DCreate9    create9 = nullptr;
		FnDirect3DCreate9Ex  create9Ex = nullptr;
		FnShaderValidator    validator = nullptr;
		FnPSGPError          psgpError = nullptr;
		FnPSGPSampleTexture  psgpSample = nullptr;
		FnD3DPERF_BeginEvent beginEvent = nullptr;
		FnD3DPERF_EndEvent   endEvent = nullptr;
		FnD3DPERF_GetStatus  getStatus = nullptr;
		FnD3DPERF_QueryRep   queryRepeat = nullptr;
		FnD3DPERF_SetMarker  setMarker = nullptr;
		FnD3DPERF_SetOptions setOptions = nullptr;
		FnD3DPERF_SetRegion  setRegion = nullptr;
		FnDebugSetLevel      debugLevel = nullptr;
		FnDebugSetMute       debugMute = nullptr;
		FnShim               shim = nullptr;
	};

	extern std::atomic<bool> s_FlatFallbackMode;
	extern std::atomic<bool> s_OpenVRInitAttempted;
	extern std::atomic<bool> s_BackendReady;
	extern HMODULE           s_BackendModule;
	extern bool              s_BackendIsSystemD3D9;
	extern BackendExports    s_Backend;

	std::mutex&          GetProxyInitMutex();
	std::mutex&          GetVrSurfaceMutex();
	bool                 EnsureBackendLoaded(bool preferSystemFallback);
	bool                 PrepareCreate9Backend(bool& outFlatFallback);
	D3DMULTISAMPLE_TYPE  ClampResetMsaa(D3DMULTISAMPLE_TYPE req);

	class ProxyDirect3D9Ex;

	class ProxyDirect3DDevice9Ex final : public IDirect3DDevice9Ex
	{
	public:
		ProxyDirect3DDevice9Ex(
			ProxyDirect3D9Ex*     parent,
			UINT                  adapter,
			HWND                  focusWindow,
			IDirect3DDevice9*     realDevice,
			IDirect3DDevice9Ex*   realDeviceEx,
			ID3D9VkInteropDevice* interopDevice,
			D3DMULTISAMPLE_TYPE   initialRequestedMsaa,
			bool                  extended);
		~ProxyDirect3DDevice9Ex();

		// IUnknown
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
		ULONG   STDMETHODCALLTYPE AddRef() override;
		ULONG   STDMETHODCALLTYPE Release() override;

		// IDirect3DDevice9
		HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return m_Real->TestCooperativeLevel(); }
		UINT    STDMETHODCALLTYPE GetAvailableTextureMem() override { return m_Real->GetAvailableTextureMem(); }
		HRESULT STDMETHODCALLTYPE EvictManagedResources() override { return m_Real->EvictManagedResources(); }
		HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** ppD3D9) override;
		HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* pCaps) override { return m_Real->GetDeviceCaps(pCaps); }
		HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode) override { return m_Real->GetDisplayMode(iSwapChain, pMode); }
		HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParameters) override { return m_Real->GetCreationParameters(pParameters); }
		HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT XHotSpot, UINT YHotSpot, IDirect3DSurface9* pCursorBitmap) override { return m_Real->SetCursorProperties(XHotSpot, YHotSpot, pCursorBitmap); }
		void    STDMETHODCALLTYPE SetCursorPosition(int X, int Y, DWORD Flags) override { m_Real->SetCursorPosition(X, Y, Flags); }
		BOOL    STDMETHODCALLTYPE ShowCursor(BOOL bShow) override { return m_Real->ShowCursor(bShow); }
		HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DSwapChain9** ppSwapChain) override { return m_Real->CreateAdditionalSwapChain(pPresentationParameters, ppSwapChain); }
		HRESULT STDMETHODCALLTYPE GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** ppSwapChain) override { return m_Real->GetSwapChain(iSwapChain, ppSwapChain); }
		UINT    STDMETHODCALLTYPE GetNumberOfSwapChains() override { return m_Real->GetNumberOfSwapChains(); }
		HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pPresentationParameters) override;
		HRESULT STDMETHODCALLTYPE Present(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion) override;
		HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT iSwapChain, UINT iBackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface9** ppBackBuffer) override { return m_Real->GetBackBuffer(iSwapChain, iBackBuffer, Type, ppBackBuffer); }
		HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus) override { return m_Real->GetRasterStatus(iSwapChain, pRasterStatus); }
		HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL bEnableDialogs) override { return m_Real->SetDialogBoxMode(bEnableDialogs); }
		void    STDMETHODCALLTYPE SetGammaRamp(UINT iSwapChain, DWORD Flags, CONST D3DGAMMARAMP* pRamp) override { m_Real->SetGammaRamp(iSwapChain, Flags, pRamp); }
		void    STDMETHODCALLTYPE GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) override { m_Real->GetGammaRamp(iSwapChain, pRamp); }
		HRESULT STDMETHODCALLTYPE CreateTexture(UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DTexture9** ppTexture, HANDLE* pSharedHandle) override;
		HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DVolumeTexture9** ppVolumeTexture, HANDLE* pSharedHandle) override { return m_Real->CreateVolumeTexture(Width, Height, Depth, Levels, Usage, Format, Pool, ppVolumeTexture, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DCubeTexture9** ppCubeTexture, HANDLE* pSharedHandle) override { return m_Real->CreateCubeTexture(EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT Length, DWORD Usage, DWORD FVF, D3DPOOL Pool, IDirect3DVertexBuffer9** ppVertexBuffer, HANDLE* pSharedHandle) override { return m_Real->CreateVertexBuffer(Length, Usage, FVF, Pool, ppVertexBuffer, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT Length, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DIndexBuffer9** ppIndexBuffer, HANDLE* pSharedHandle) override { return m_Real->CreateIndexBuffer(Length, Usage, Format, Pool, ppIndexBuffer, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override { return m_Real->CreateRenderTarget(Width, Height, Format, MultiSample, MultisampleQuality, Lockable, ppSurface, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override { return m_Real->CreateDepthStencilSurface(Width, Height, Format, MultiSample, MultisampleQuality, Discard, ppSurface, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* pSourceSurface, CONST RECT* pSourceRect, IDirect3DSurface9* pDestinationSurface, CONST POINT* pDestPoint) override { return m_Real->UpdateSurface(pSourceSurface, pSourceRect, pDestinationSurface, pDestPoint); }
		HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* pSourceTexture, IDirect3DBaseTexture9* pDestinationTexture) override { return m_Real->UpdateTexture(pSourceTexture, pDestinationTexture); }
		HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* pRenderTarget, IDirect3DSurface9* pDestSurface) override;
		HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT iSwapChain, IDirect3DSurface9* pDestSurface) override { return m_Real->GetFrontBufferData(iSwapChain, pDestSurface); }
		HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* pSourceSurface, CONST RECT* pSourceRect, IDirect3DSurface9* pDestSurface, CONST RECT* pDestRect, D3DTEXTUREFILTERTYPE Filter) override;
		HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* pSurface, CONST RECT* pRect, D3DCOLOR color) override;
		HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override { return m_Real->CreateOffscreenPlainSurface(Width, Height, Format, Pool, ppSurface, pSharedHandle); }
		HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9* pRenderTarget) override;
		HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9** ppRenderTarget) override;
		HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil) override;
		HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface) override;
		HRESULT STDMETHODCALLTYPE BeginScene() override
		{
			const HRESULT hr = m_Real->BeginScene();
			if (SUCCEEDED(hr))
				m_InScene.store(true, std::memory_order_release);
			return hr;
		}
		HRESULT STDMETHODCALLTYPE EndScene() override
		{
			m_InScene.store(false, std::memory_order_release);
			return m_Real->EndScene();
		}
		HRESULT STDMETHODCALLTYPE Clear(DWORD Count, CONST D3DRECT* pRects, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil) override
		{
			if (Flags & D3DCLEAR_TARGET)
				MarkActiveMsaaRtDirtyFast();
			return m_Real->Clear(Count, pRects, Flags, Color, Z, Stencil);
		}
		HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX* pMatrix) override { return m_Real->SetTransform(State, pMatrix); }
		HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE State, D3DMATRIX* pMatrix) override { return m_Real->GetTransform(State, pMatrix); }
		HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX* pMatrix) override { return m_Real->MultiplyTransform(State, pMatrix); }
		HRESULT STDMETHODCALLTYPE SetViewport(CONST D3DVIEWPORT9* pViewport) override { return m_Real->SetViewport(pViewport); }
		HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* pViewport) override { return m_Real->GetViewport(pViewport); }
		HRESULT STDMETHODCALLTYPE SetMaterial(CONST D3DMATERIAL9* pMaterial) override { return m_Real->SetMaterial(pMaterial); }
		HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* pMaterial) override { return m_Real->GetMaterial(pMaterial); }
		HRESULT STDMETHODCALLTYPE SetLight(DWORD Index, CONST D3DLIGHT9* pLight) override { return m_Real->SetLight(Index, pLight); }
		HRESULT STDMETHODCALLTYPE GetLight(DWORD Index, D3DLIGHT9* pLight) override { return m_Real->GetLight(Index, pLight); }
		HRESULT STDMETHODCALLTYPE LightEnable(DWORD Index, BOOL Enable) override { return m_Real->LightEnable(Index, Enable); }
		HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD Index, BOOL* pEnable) override { return m_Real->GetLightEnable(Index, pEnable); }
		HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD Index, CONST float* pPlane) override { return m_Real->SetClipPlane(Index, pPlane); }
		HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD Index, float* pPlane) override { return m_Real->GetClipPlane(Index, pPlane); }
		HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE State, DWORD Value) override;
		HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE State, DWORD* pValue) override { return m_Real->GetRenderState(State, pValue); }
		HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE Type, IDirect3DStateBlock9** ppSB) override { return m_Real->CreateStateBlock(Type, ppSB); }
		HRESULT STDMETHODCALLTYPE BeginStateBlock() override { return m_Real->BeginStateBlock(); }
		HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** ppSB) override { return m_Real->EndStateBlock(ppSB); }
		HRESULT STDMETHODCALLTYPE SetClipStatus(CONST D3DCLIPSTATUS9* pClipStatus) override { return m_Real->SetClipStatus(pClipStatus); }
		HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* pClipStatus) override { return m_Real->GetClipStatus(pClipStatus); }
		HRESULT STDMETHODCALLTYPE GetTexture(DWORD Stage, IDirect3DBaseTexture9** ppTexture) override { return m_Real->GetTexture(Stage, ppTexture); }
		HRESULT STDMETHODCALLTYPE SetTexture(DWORD Stage, IDirect3DBaseTexture9* pTexture) override;
		HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD* pValue) override { return m_Real->GetTextureStageState(Stage, Type, pValue); }
		HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD Value) override { return m_Real->SetTextureStageState(Stage, Type, Value); }
		HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD* pValue) override { return m_Real->GetSamplerState(Sampler, Type, pValue); }
		HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD Value) override { return m_Real->SetSamplerState(Sampler, Type, Value); }
		HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* pNumPasses) override { return m_Real->ValidateDevice(pNumPasses); }
		HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT PaletteNumber, CONST PALETTEENTRY* pEntries) override { return m_Real->SetPaletteEntries(PaletteNumber, pEntries); }
		HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT PaletteNumber, PALETTEENTRY* pEntries) override { return m_Real->GetPaletteEntries(PaletteNumber, pEntries); }
		HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT PaletteNumber) override { return m_Real->SetCurrentTexturePalette(PaletteNumber); }
		HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* PaletteNumber) override { return m_Real->GetCurrentTexturePalette(PaletteNumber); }
		HRESULT STDMETHODCALLTYPE SetScissorRect(CONST RECT* pRect) override { return m_Real->SetScissorRect(pRect); }
		HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* pRect) override { return m_Real->GetScissorRect(pRect); }
		HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL bSoftware) override { return m_Real->SetSoftwareVertexProcessing(bSoftware); }
		BOOL    STDMETHODCALLTYPE GetSoftwareVertexProcessing() override { return m_Real->GetSoftwareVertexProcessing(); }
		HRESULT STDMETHODCALLTYPE SetNPatchMode(float nSegments) override { return m_Real->SetNPatchMode(nSegments); }
		float   STDMETHODCALLTYPE GetNPatchMode() override { return m_Real->GetNPatchMode(); }
		HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE PrimitiveType, UINT StartVertex, UINT PrimitiveCount) override { MarkActiveMsaaRtDirtyFast(); return m_Real->DrawPrimitive(PrimitiveType, StartVertex, PrimitiveCount); }
		HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE PrimitiveType, INT BaseVertexIndex, UINT MinVertexIndex, UINT NumVertices, UINT startIndex, UINT primCount) override { MarkActiveMsaaRtDirtyFast(); return m_Real->DrawIndexedPrimitive(PrimitiveType, BaseVertexIndex, MinVertexIndex, NumVertices, startIndex, primCount); }
		HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE PrimitiveType, UINT PrimitiveCount, CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride) override { MarkActiveMsaaRtDirtyFast(); return m_Real->DrawPrimitiveUP(PrimitiveType, PrimitiveCount, pVertexStreamZeroData, VertexStreamZeroStride); }
		HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE PrimitiveType, UINT MinVertexIndex, UINT NumVertices, UINT PrimitiveCount, CONST void* pIndexData, D3DFORMAT IndexDataFormat, CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride) override { MarkActiveMsaaRtDirtyFast(); return m_Real->DrawIndexedPrimitiveUP(PrimitiveType, MinVertexIndex, NumVertices, PrimitiveCount, pIndexData, IndexDataFormat, pVertexStreamZeroData, VertexStreamZeroStride); }
		HRESULT STDMETHODCALLTYPE ProcessVertices(UINT SrcStartIndex, UINT DestIndex, UINT VertexCount, IDirect3DVertexBuffer9* pDestBuffer, IDirect3DVertexDeclaration9* pVertexDecl, DWORD Flags) override { return m_Real->ProcessVertices(SrcStartIndex, DestIndex, VertexCount, pDestBuffer, pVertexDecl, Flags); }
		HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(CONST D3DVERTEXELEMENT9* pVertexElements, IDirect3DVertexDeclaration9** ppDecl) override { return m_Real->CreateVertexDeclaration(pVertexElements, ppDecl); }
		HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl) override { return m_Real->SetVertexDeclaration(pDecl); }
		HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl) override { return m_Real->GetVertexDeclaration(ppDecl); }
		HRESULT STDMETHODCALLTYPE SetFVF(DWORD FVF) override { return m_Real->SetFVF(FVF); }
		HRESULT STDMETHODCALLTYPE GetFVF(DWORD* pFVF) override { return m_Real->GetFVF(pFVF); }
		HRESULT STDMETHODCALLTYPE CreateVertexShader(CONST DWORD* pFunction, IDirect3DVertexShader9** ppShader) override { return m_Real->CreateVertexShader(pFunction, ppShader); }
		HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* pShader) override { return m_Real->SetVertexShader(pShader); }
		HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** ppShader) override { return m_Real->GetVertexShader(ppShader); }
		HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT StartRegister, CONST float* pConstantData, UINT Vector4fCount) override { return m_Real->SetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
		HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT StartRegister, float* pConstantData, UINT Vector4fCount) override { return m_Real->GetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
		HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT StartRegister, CONST int* pConstantData, UINT Vector4iCount) override { return m_Real->SetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
		HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT StartRegister, int* pConstantData, UINT Vector4iCount) override { return m_Real->GetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
		HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT StartRegister, CONST BOOL* pConstantData, UINT BoolCount) override { return m_Real->SetVertexShaderConstantB(StartRegister, pConstantData, BoolCount); }
		HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) override { return m_Real->GetVertexShaderConstantB(StartRegister, pConstantData, BoolCount); }
		HRESULT STDMETHODCALLTYPE SetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9* pStreamData, UINT OffsetInBytes, UINT Stride) override { return m_Real->SetStreamSource(StreamNumber, pStreamData, OffsetInBytes, Stride); }
		HRESULT STDMETHODCALLTYPE GetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9** ppStreamData, UINT* pOffsetInBytes, UINT* pStride) override { return m_Real->GetStreamSource(StreamNumber, ppStreamData, pOffsetInBytes, pStride); }
		HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT StreamNumber, UINT Setting) override { return m_Real->SetStreamSourceFreq(StreamNumber, Setting); }
		HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT StreamNumber, UINT* pSetting) override { return m_Real->GetStreamSourceFreq(StreamNumber, pSetting); }
		HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* pIndexData) override { return m_Real->SetIndices(pIndexData); }
		HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** ppIndexData) override { return m_Real->GetIndices(ppIndexData); }
		HRESULT STDMETHODCALLTYPE CreatePixelShader(CONST DWORD* pFunction, IDirect3DPixelShader9** ppShader) override { return m_Real->CreatePixelShader(pFunction, ppShader); }
		HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* pShader) override { return m_Real->SetPixelShader(pShader); }
		HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** ppShader) override { return m_Real->GetPixelShader(ppShader); }
		HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT StartRegister, CONST float* pConstantData, UINT Vector4fCount) override { return m_Real->SetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
		HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT StartRegister, float* pConstantData, UINT Vector4fCount) override { return m_Real->GetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
		HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT StartRegister, CONST int* pConstantData, UINT Vector4iCount) override { return m_Real->SetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
		HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT StartRegister, int* pConstantData, UINT Vector4iCount) override { return m_Real->GetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
		HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT StartRegister, CONST BOOL* pConstantData, UINT BoolCount) override { return m_Real->SetPixelShaderConstantB(StartRegister, pConstantData, BoolCount); }
		HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) override { return m_Real->GetPixelShaderConstantB(StartRegister, pConstantData, BoolCount); }
		HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT Handle, CONST float* pNumSegs, CONST D3DRECTPATCH_INFO* pRectPatchInfo) override { return m_Real->DrawRectPatch(Handle, pNumSegs, pRectPatchInfo); }
		HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT Handle, CONST float* pNumSegs, CONST D3DTRIPATCH_INFO* pTriPatchInfo) override { return m_Real->DrawTriPatch(Handle, pNumSegs, pTriPatchInfo); }
		HRESULT STDMETHODCALLTYPE DeletePatch(UINT Handle) override { return m_Real->DeletePatch(Handle); }
		HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE Type, IDirect3DQuery9** ppQuery) override { return m_Real->CreateQuery(Type, ppQuery); }

		// IDirect3DDevice9Ex
		HRESULT STDMETHODCALLTYPE SetConvolutionMonoKernel(UINT width, UINT height, float* rows, float* columns) override { return m_RealEx ? m_RealEx->SetConvolutionMonoKernel(width, height, rows, columns) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE ComposeRects(IDirect3DSurface9* pSrc, IDirect3DSurface9* pDst, IDirect3DVertexBuffer9* pSrcRectDescs, UINT NumRects, IDirect3DVertexBuffer9* pDstRectDescs, D3DCOMPOSERECTSOP Operation, int Xoffset, int Yoffset) override { return m_RealEx ? m_RealEx->ComposeRects(pSrc, pDst, pSrcRectDescs, NumRects, pDstRectDescs, Operation, Xoffset, Yoffset) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE PresentEx(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags) override;
		HRESULT STDMETHODCALLTYPE GetGPUThreadPriority(INT* pPriority) override { return m_RealEx ? m_RealEx->GetGPUThreadPriority(pPriority) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE SetGPUThreadPriority(INT Priority) override { return m_RealEx ? m_RealEx->SetGPUThreadPriority(Priority) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE WaitForVBlank(UINT iSwapChain) override { return m_RealEx ? m_RealEx->WaitForVBlank(iSwapChain) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE CheckResourceResidency(IDirect3DResource9** pResourceArray, UINT32 NumResources) override { return m_RealEx ? m_RealEx->CheckResourceResidency(pResourceArray, NumResources) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT MaxLatency) override { return m_RealEx ? m_RealEx->SetMaximumFrameLatency(MaxLatency) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) override { return m_RealEx ? m_RealEx->GetMaximumFrameLatency(pMaxLatency) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE CheckDeviceState(HWND hDestinationWindow) override { return m_RealEx ? m_RealEx->CheckDeviceState(hDestinationWindow) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE CreateRenderTargetEx(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) override { return m_RealEx ? m_RealEx->CreateRenderTargetEx(Width, Height, Format, MultiSample, MultisampleQuality, Lockable, ppSurface, pSharedHandle, Usage) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurfaceEx(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) override { return m_RealEx ? m_RealEx->CreateOffscreenPlainSurfaceEx(Width, Height, Format, Pool, ppSurface, pSharedHandle, Usage) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE CreateDepthStencilSurfaceEx(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) override { return m_RealEx ? m_RealEx->CreateDepthStencilSurfaceEx(Width, Height, Format, MultiSample, MultisampleQuality, Discard, ppSurface, pSharedHandle, Usage) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE ResetEx(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode) override;
		HRESULT STDMETHODCALLTYPE GetDisplayModeEx(UINT iSwapChain, D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) override { return m_RealEx ? m_RealEx->GetDisplayModeEx(iSwapChain, pMode, pRotation) : E_NOTIMPL; }

	public:
		struct SurfaceDeathNotifier
		{
			std::mutex              mutex;
			ProxyDirect3DDevice9Ex* device = nullptr;
		};

		struct DeferredSurfaceReleases
		{
			IDirect3DSurface9* msaa = nullptr;
			IDirect3DTexture9* subTex = nullptr;
			IDirect3DSurface9* waterMsaaSurf = nullptr;
			IDirect3DSurface9* waterMsaaDs = nullptr;
		};

		DeferredSurfaceReleases OnTrackedSurfaceReleased(IDirect3DSurface9* surface);

	private:
		struct MsaaEyeSlot
		{
			IDirect3DSurface9*  msaaSurface = nullptr;
			IDirect3DTexture9*  parentTexture = nullptr;
			uint32_t            width = 0;
			uint32_t            height = 0;
			D3DFORMAT           format = D3DFMT_UNKNOWN;
			D3DMULTISAMPLE_TYPE msaaType = D3DMULTISAMPLE_NONE;
			int                 fastSlotIndex = -1;
		};

		struct FastMsaaSlot
		{
			IDirect3DSurface9*                   resolved = nullptr;
			std::atomic<IDirect3DBaseTexture9*>  texture{ nullptr };
			IDirect3DSurface9*                   msaaSurface = nullptr;
			std::atomic<bool>                    dirty{ false };
		};

		struct WaterTrackedSlot
		{
			std::atomic<IDirect3DSurface9*> origSurf{ nullptr };
			uint32_t                        width = 0u;
			uint32_t                        height = 0u;
			D3DFORMAT                       format = D3DFMT_UNKNOWN;
		};

		class DeviceBridge final : public D3D9Proxy::Bridge
		{
		public:
			explicit DeviceBridge(ProxyDirect3DDevice9Ex& owner) : m_Owner(owner) {}

			IDirect3DDevice9* GetRawDevice() const override { return m_Owner.m_Real.Get(); }
			bool AcquireSurfaceVulkanData(IDirect3DSurface9* surface, SharedTextureHolder& outHolder) override;
			bool PrepareSurfaceForSubmit(IDirect3DSurface9* surface, SharedTextureHolder& inOutHolder) override;
			void RestoreSurfaceAfterSubmit(IDirect3DSurface9* surface, const SharedTextureHolder& holder) override;
			void FlushRenderingCommands() override;
			void LockSubmissionQueue() override;
			void ReleaseSubmissionQueue() override;
			void WaitDeviceIdle() override;
			void ReleaseTrackedVrResources() override;
			void ReleaseWaterMsaaResources() override { m_Owner.ReleaseWaterMsaaResources(); }
			void ResetEyesRenderedFlag() noexcept override { m_Owner.m_EyesRenderedSincePresent.store(false, std::memory_order_release); }
			void SetWaterRtCaptureSlot(int slot) noexcept override { m_Owner.m_WaterRtCaptureSlot.store(slot, std::memory_order_release); }
			bool IsWaterRtCaptured() const noexcept override { return m_Owner.m_WaterRtCaptured.load(std::memory_order_acquire); }
			bool TryAddRefBridge() override;
			void ReleaseBridge() override;

		private:
			Microsoft::WRL::ComPtr<ID3D9VkInteropTexture> QueryInteropTexture(IDirect3DSurface9* surface);
			bool AcquireSurfaceVulkanDataFromInterop(ID3D9VkInteropTexture* interopTex, SharedTextureHolder& outHolder);
			void TransitionSurfaceLayout(ID3D9VkInteropTexture* interopTex, VkImageLayout oldLayout, VkImageLayout newLayout);

			ProxyDirect3DDevice9Ex& m_Owner;
		};

		void MarkActiveMsaaRtDirtyFast() noexcept
		{
			const int idx = m_ActiveMsaaSlotIndex.load(std::memory_order_acquire);
			if (idx >= 0 && idx < 2)
			{
				if (!m_EyeFastSlots[idx].dirty.load(std::memory_order_relaxed))
					m_EyeFastSlots[idx].dirty.store(true, std::memory_order_release);
			}
			else if (m_ActiveWaterMsaa.load(std::memory_order_acquire))
			{
				if (!m_WaterMsaaDirty.load(std::memory_order_relaxed))
					m_WaterMsaaDirty.store(true, std::memory_order_release);
			}
		}

		void SyncFastSlotsLocked();
		void AttachSurfaceDeathSentinel(IDirect3DSurface9* surface);
		bool BlitTextureSurfaceToMsaa(IDirect3DSurface9* srcSurface, CONST RECT* pSrcRect, IDirect3DSurface9* dstMsaa, uint32_t dstW, uint32_t dstH, CONST RECT* pDstRect);

		void CheckMultiGpuAdapterMismatch(UINT adapter);
		void ReleaseTrackedVrResources();
		void ReleaseWaterMsaaResources();
		void CaptureWaterRenderTarget(int slotIndex, IDirect3DSurface9* surface);
		void SyncAlphaToCoverageForCurrentRt(bool onMsaaEyeRt);
		void ResyncAtocShadowState(bool savedAppAtoc, bool savedForcedAtoc);
		void DetachAndReleaseVrSurfaces(VR* vr);
		void ResolveEyeSurfaceIfDirty(IDirect3DSurface9* resolvedSurface);
		void ResolveAllDirtyEyeSurfaces();
		IDirect3DSurface9* ResolveDepthStencilForCurrentRt0(IDirect3DSurface9* requestedDs);
		HRESULT HandleResetCommon(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode, bool useEx);
		HRESULT HandlePresentCommon(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags, bool useEx);

		std::atomic<ULONG>                             m_RefCount{ 1 };
		Microsoft::WRL::ComPtr<ProxyDirect3D9Ex>       m_ParentD3D9;
		Microsoft::WRL::ComPtr<IDirect3DDevice9>       m_Real;
		Microsoft::WRL::ComPtr<IDirect3DDevice9Ex>     m_RealEx;
		Microsoft::WRL::ComPtr<ID3D9VkInteropDevice>   m_InteropDevice;
		HWND                  m_FocusWindow = nullptr;
		bool                  m_Extended = false;
		D3DMULTISAMPLE_TYPE   m_LastRequestedResetAA = D3DMULTISAMPLE_FORCE_DWORD;
		std::atomic<uint32_t> m_PresentCheckCounter{ 0u };
		std::atomic<uint32_t> m_ClearDesktopFrames{ 2u };
		std::atomic<bool>     m_InScene{ false };
		std::atomic<bool>     m_OwnsVrResources{ false };

		std::shared_ptr<SurfaceDeathNotifier> m_DeathNotifier;

		std::mutex m_StateMutex;
		std::unordered_map<IDirect3DSurface9*, MsaaEyeSlot>           m_MsaaEyeRts;
		std::unordered_map<IDirect3DBaseTexture9*, IDirect3DSurface9*> m_TextureToResolvedSurface;
		std::array<FastMsaaSlot, 2> m_EyeFastSlots{};
		std::atomic<int>            m_ActiveMsaaSlotIndex{ -1 };
		std::atomic<bool>           m_HasMsaaFastSlots{ false };
		std::atomic<IDirect3DSurface9*> m_TrackedEyeSurfaces[2]{ nullptr, nullptr };
		std::atomic<bool>           m_EyesRenderedSincePresent{ false };
		std::atomic<bool>           m_InInternalPresentDraw{ false };
		std::atomic<int>               m_WaterRtCaptureSlot{ 0 };
		std::atomic<bool>              m_WaterRtCaptured{ false };
		std::array<WaterTrackedSlot, 2> m_WaterTrackedSlots{};
		IDirect3DSurface9*             m_WaterMsaaSurf = nullptr;
		IDirect3DSurface9*             m_WaterMsaaDepthStencil = nullptr;
		uint32_t                       m_WaterMsaaW = 0u;
		uint32_t                       m_WaterMsaaH = 0u;
		D3DFORMAT                      m_WaterMsaaFmt = D3DFMT_UNKNOWN;
		D3DFORMAT                      m_WaterMsaaDsFmt = D3DFMT_UNKNOWN;
		D3DMULTISAMPLE_TYPE            m_WaterMsaaType = D3DMULTISAMPLE_NONE;
		IDirect3DSurface9*             m_ActiveWaterResolvedTarget = nullptr;
		std::atomic<bool>              m_ActiveWaterMsaa{ false };
		std::atomic<bool>              m_WaterMsaaDirty{ false };
		std::atomic<bool>              m_AlphaTestEnabled{ false };
		std::atomic<bool>              m_AppAtocActive{ false };
		std::atomic<bool>              m_ForcedAtocActive{ false };
		IDirect3DSurface9*    m_LogicalRt0 = nullptr;
		IDirect3DSurface9*    m_LogicalDepthStencil = nullptr;
		IDirect3DSurface9*    m_ImplicitAutoDepthStencil = nullptr;
		IDirect3DSurface9*    m_VrMsaaDepthStencil = nullptr;
		uint32_t              m_VrMsaaDepthStencilW = 0u;
		uint32_t              m_VrMsaaDepthStencilH = 0u;
		D3DFORMAT             m_VrMsaaDepthStencilFmt = D3DFMT_UNKNOWN;
		D3DMULTISAMPLE_TYPE   m_VrMsaaDepthStencilType = D3DMULTISAMPLE_NONE;
		IDirect3DStateBlock9* m_BlitStateBlock = nullptr;
		IDirect3DSurface9*    m_TrackedSubtitlesSurface = nullptr;
		HRESULT               m_LastPresentError = S_OK;
		bool                  m_HasExplicitDepthStencil = false;

		DeviceBridge m_Bridge{ *this };
	};

	class ProxyDirect3D9Ex final : public IDirect3D9Ex
	{
	public:
		ProxyDirect3D9Ex(IDirect3D9* realD3D9, IDirect3D9Ex* realD3D9Ex, bool extended);
		~ProxyDirect3D9Ex();

		IDirect3D9* GetRawD3D9() const { return m_Real.Get(); }

		// IUnknown
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
		ULONG   STDMETHODCALLTYPE AddRef() override;
		ULONG   STDMETHODCALLTYPE Release() override;

		// IDirect3D9
		HRESULT  STDMETHODCALLTYPE RegisterSoftwareDevice(void* pInitializeFunction) override { return m_Real->RegisterSoftwareDevice(pInitializeFunction); }
		UINT     STDMETHODCALLTYPE GetAdapterCount() override { return m_Real->GetAdapterCount(); }
		HRESULT  STDMETHODCALLTYPE GetAdapterIdentifier(UINT Adapter, DWORD Flags, D3DADAPTER_IDENTIFIER9* pIdentifier) override { return m_Real->GetAdapterIdentifier(Adapter, Flags, pIdentifier); }
		UINT     STDMETHODCALLTYPE GetAdapterModeCount(UINT Adapter, D3DFORMAT Format) override { return m_Real->GetAdapterModeCount(Adapter, Format); }
		HRESULT  STDMETHODCALLTYPE EnumAdapterModes(UINT Adapter, D3DFORMAT Format, UINT Mode, D3DDISPLAYMODE* pMode) override { return m_Real->EnumAdapterModes(Adapter, Format, Mode, pMode); }
		HRESULT  STDMETHODCALLTYPE GetAdapterDisplayMode(UINT Adapter, D3DDISPLAYMODE* pMode) override { return m_Real->GetAdapterDisplayMode(Adapter, pMode); }
		HRESULT  STDMETHODCALLTYPE CheckDeviceType(UINT Adapter, D3DDEVTYPE DevType, D3DFORMAT AdapterFormat, D3DFORMAT BackBufferFormat, BOOL bWindowed) override { return m_Real->CheckDeviceType(Adapter, DevType, AdapterFormat, BackBufferFormat, bWindowed); }
		HRESULT  STDMETHODCALLTYPE CheckDeviceFormat(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, DWORD Usage, D3DRESOURCETYPE RType, D3DFORMAT CheckFormat) override { return m_Real->CheckDeviceFormat(Adapter, DeviceType, AdapterFormat, Usage, RType, CheckFormat); }
		HRESULT  STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SurfaceFormat, BOOL Windowed, D3DMULTISAMPLE_TYPE MultiSampleType, DWORD* pQualityLevels) override { return m_Real->CheckDeviceMultiSampleType(Adapter, DeviceType, SurfaceFormat, Windowed, MultiSampleType, pQualityLevels); }
		HRESULT  STDMETHODCALLTYPE CheckDepthStencilMatch(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, D3DFORMAT RenderTargetFormat, D3DFORMAT DepthStencilFormat) override { return m_Real->CheckDepthStencilMatch(Adapter, DeviceType, AdapterFormat, RenderTargetFormat, DepthStencilFormat); }
		HRESULT  STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SourceFormat, D3DFORMAT TargetFormat) override { return m_Real->CheckDeviceFormatConversion(Adapter, DeviceType, SourceFormat, TargetFormat); }
		HRESULT  STDMETHODCALLTYPE GetDeviceCaps(UINT Adapter, D3DDEVTYPE DeviceType, D3DCAPS9* pCaps) override { return m_Real->GetDeviceCaps(Adapter, DeviceType, pCaps); }
		HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT Adapter) override { return m_Real->GetAdapterMonitor(Adapter); }
		HRESULT  STDMETHODCALLTYPE CreateDevice(UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DDevice9** ppReturnedDeviceInterface) override;

		// IDirect3D9Ex
		UINT    STDMETHODCALLTYPE GetAdapterModeCountEx(UINT Adapter, CONST D3DDISPLAYMODEFILTER* pFilter) override { return m_RealEx ? m_RealEx->GetAdapterModeCountEx(Adapter, pFilter) : 0; }
		HRESULT STDMETHODCALLTYPE EnumAdapterModesEx(UINT Adapter, CONST D3DDISPLAYMODEFILTER* pFilter, UINT Mode, D3DDISPLAYMODEEX* pMode) override { return m_RealEx ? m_RealEx->EnumAdapterModesEx(Adapter, pFilter, Mode, pMode) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE GetAdapterDisplayModeEx(UINT Adapter, D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) override { return m_RealEx ? m_RealEx->GetAdapterDisplayModeEx(Adapter, pMode, pRotation) : E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE CreateDeviceEx(UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode, IDirect3DDevice9Ex** ppReturnedDeviceInterface) override;
		HRESULT STDMETHODCALLTYPE GetAdapterLUID(UINT Adapter, LUID* pLUID) override { return m_RealEx ? m_RealEx->GetAdapterLUID(Adapter, pLUID) : E_NOTIMPL; }

	private:
		HRESULT CreateDeviceInternal(
			UINT                   Adapter,
			D3DDEVTYPE             DeviceType,
			HWND                   hFocusWindow,
			DWORD                  BehaviorFlags,
			D3DPRESENT_PARAMETERS* pPresentationParameters,
			D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
			void**                 ppOutDevice,
			bool                   useEx);

		std::atomic<ULONG>                   m_RefCount{ 1 };
		Microsoft::WRL::ComPtr<IDirect3D9>   m_Real;
		Microsoft::WRL::ComPtr<IDirect3D9Ex> m_RealEx;
		bool                                 m_Extended = false;
	};
}
