#pragma once

class IMaterial;
class IMaterialSystem;
class IMatRenderContext;
class ITexture;

namespace InfraRender
{
	// Draws a textured screen-space quad via IMatRenderContext::DrawScreenSpaceRectangle
	// onto the specified render target or active context.
	bool DrawScreenSpaceQuad(
		IMaterialSystem* matSys,
		ITexture* renderTarget,
		IMaterial* material,
		int destX,
		int destY,
		int width,
		int height,
		int srcTexWidth,
		int srcTexHeight,
		int viewportWidth,
		int viewportHeight,
		bool setViewportAndTarget = true,
		float srcX0 = 0.0f,
		float srcY0 = 0.0f,
		float srcX1 = -1.0f,
		float srcY1 = -1.0f,
		IMatRenderContext* existingCtx = nullptr);
}
