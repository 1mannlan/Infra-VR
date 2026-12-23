#include "screen_quad.h"

#include "../sdk/sdk.h"

namespace InfraRender
{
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
		bool setViewportAndTarget,
		float srcX0,
		float srcY0,
		float srcX1,
		float srcY1,
		IMatRenderContext* existingCtx)
	{
		if ((!matSys && !existingCtx) || !material || width <= 0 || height <= 0 || srcTexWidth <= 0 || srcTexHeight <= 0)
			return false;

		IMatRenderContext* ctx = existingCtx ? existingCtx : matSys->GetRenderContext();
		if (!ctx)
			return false;

		if (setViewportAndTarget && renderTarget && viewportWidth > 0 && viewportHeight > 0)
		{
			ctx->SetRenderTarget(renderTarget);
			ctx->Viewport(0, 0, viewportWidth, viewportHeight);
		}

		const float endX = (srcX1 >= 0.0f) ? srcX1 : static_cast<float>(srcTexWidth - 1);
		const float endY = (srcY1 >= 0.0f) ? srcY1 : static_cast<float>(srcTexHeight - 1);

		ctx->DrawScreenSpaceRectangle(
			material,
			destX, destY, width, height,
			srcX0, srcY0, endX, endY,
			srcTexWidth, srcTexHeight,
			nullptr, 1, 1);

		if (!existingCtx)
			ctx->Release();
		return true;
	}
}
