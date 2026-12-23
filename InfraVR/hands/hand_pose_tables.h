#pragma once

#include "../core/hand_mirror_math.h"
#include "../sdk/vector.h"

namespace VRHandsInternal
{
	// Calibrated orthonormal model-space Forearm & Wrist (Hand) poses for bare VR hands:
	// - s_CamRightForearm / s_CamRightHand: v_camera.mdl, v_light.mdl, v_superlight.mdl on vm0
	// - s_PhoneRightForearm / s_CamRightHand: v_phone.mdl on vm0 (zero-twist parent relative to v_phone bind)
	// - s_LightLeftForearm / s_LightLeftHand: v_light.mdl, v_superlight.mdl on vm1
	inline const matrix3x4_t s_CamRightForearm(
		 0.415297f,  0.830889f,  0.370340f,  13.040969f,
		 0.382359f, -0.528837f,  0.757716f, -13.045389f,
		 0.825428f, -0.173074f, -0.537322f, -15.618577f
	);

	inline const matrix3x4_t s_PhoneRightForearm(
		 0.390161f,  0.919338f, -0.050911f,  13.348797f,
		 0.332921f, -0.089306f,  0.938716f, -12.439932f,
		 0.858451f, -0.383200f, -0.340911f, -16.023053f
	);

	inline const matrix3x4_t& s_CamRightHand = VRHandMirror::kCamRightHand;

	inline const matrix3x4_t s_LightLeftForearm(
		 0.130612f,  0.984364f, -0.118186f,  14.806366f,
		-0.128550f,  0.135015f,  0.982469f,   8.091601f,
		 0.983064f, -0.113129f,  0.144175f, -16.022509f
	);

	inline const matrix3x4_t& s_LightLeftHand = VRHandMirror::kLightLeftHand;

	// Arch-preserving open-rest local transforms for v_camera.mdl, v_light.mdl, and v_superlight.mdl:
	// Keeps exact per-bone local translations from the MDL hierarchy, blends palm metacarpals (Finger0..4)
	// with the model's bind arch to eliminate opposing knuckle S-kinks, and aligns phalanges to a natural
	// extended posture without >180-degree antipodal wrap.
	inline constexpr float s_OpenCamLeftThumb[3][3][4] = {
		{ // Bip001 L Finger0
			{   0.771190f,   0.554765f,   0.312253f,   0.795398f },
			{   0.240286f,   0.200551f,  -0.949759f,  -0.000595f },
			{  -0.589516f,   0.807474f,   0.021361f,  -0.745692f },
		},
		{ // Bip001 L Finger01 (untwisted open orientation matching v_phone L Finger01)
			{   0.981750f,  -0.188060f,   0.028278f,   2.960720f },
			{   0.181653f,   0.971347f,   0.153252f,   0.000003f },
			{  -0.056288f,  -0.145318f,   0.987782f,  -0.000003f },
		},
		{ // Bip001 L Finger02
			{   0.990548f,  -0.136670f,  -0.011661f,   1.025919f },
			{   0.136954f,   0.990162f,   0.028689f,   0.000001f },
			{   0.007626f,  -0.030015f,   0.999520f,  -0.000003f },
		},
	};

	inline constexpr float s_OpenCamLeftFingers[4][4][3][4] = {
		{
			{ // Bip001 L Finger1
				{  0.944078f,  0.322925f,  0.066601f,  0.795393f },
				{ -0.325786f,  0.944697f,  0.037563f, -0.000293f },
				{ -0.050788f, -0.057160f,  0.997072f, -0.372848f },
			},
			{ // Bip001 L Finger11 (straight extended MCP: yaw +5.5 deg toward pinky, pitch -1.5 deg)
				{  0.943071f, -0.293473f, -0.156488f,  3.850655f },
				{  0.291122f,  0.955921f, -0.038271f,  0.000000f },
				{  0.160821f, -0.009464f,  0.986937f,  0.000001f },
			},
			{ // Bip001 L Finger12 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.364190f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000002f },
				{  0.000000f,  0.000000f,  1.000000f, -0.000001f },
			},
			{ // Bip001 L Finger13 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.876814f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000002f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
		},
		{
			{ // Bip001 L Finger2
				{  0.956580f,  0.290517f, -0.023534f,  0.795401f },
				{ -0.276815f,  0.930802f,  0.238707f, -0.000001f },
				{  0.091254f, -0.221828f,  0.970806f,  0.000002f },
			},
			{ // Bip001 L Finger21 (straight extended MCP: yaw +2.5 deg toward pinky, pitch -1.5 deg)
				{  0.966566f, -0.256168f, -0.011149f,  3.807300f },
				{  0.256103f,  0.966624f, -0.007037f,  0.000002f },
				{  0.012579f,  0.003946f,  0.999912f,  0.000000f },
			},
			{ // Bip001 L Finger22 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.606142f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000008f },
				{  0.000000f,  0.000000f,  1.000000f, -0.000003f },
			},
			{ // Bip001 L Finger23 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.073047f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000003f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
		},
		{
			{ // Bip001 L Finger3
				{  0.962184f,  0.224879f, -0.153724f,  0.795402f },
				{ -0.193110f,  0.961134f,  0.197308f,  0.000299f },
				{  0.192120f, -0.160161f,  0.968214f,  0.372846f },
			},
			{ // Bip001 L Finger31 (straight extended MCP: yaw +0.0 deg, pitch -1.5 deg)
				{  0.966909f, -0.199642f,  0.158837f,  3.722622f },
				{  0.199642f,  0.979737f,  0.016122f,  0.000003f },
				{ -0.158836f,  0.016122f,  0.987173f,  0.000000f },
			},
			{ // Bip001 L Finger32 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.460087f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000005f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000002f },
			},
			{ // Bip001 L Finger33 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.986087f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000010f },
				{  0.000000f,  0.000000f,  1.000000f, -0.000001f },
			},
		},
		{
			{ // Bip001 L Finger4
				{  0.973849f,  0.181197f, -0.137063f,  0.795405f },
				{ -0.021567f,  0.674281f,  0.738160f,  0.000595f },
				{  0.226171f, -0.715900f,  0.660556f,  0.745696f },
			},
			{ // Bip001 L Finger41 (straight extended MCP: yaw +6.5 deg toward pinky, pitch +0.0 deg)
				{  0.993192f, -0.098931f,  0.061499f,  3.316574f },
				{  0.098989f,  0.995086f,  0.002107f,  0.000003f },
				{ -0.061405f,  0.003995f,  0.998105f, -0.000001f },
			},
			{ // Bip001 L Finger42 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.075447f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000003f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
			{ // Bip001 L Finger43 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.717947f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000008f },
				{  0.000000f,  0.000000f,  1.000000f, -0.000003f },
			},
		},
	};

	inline constexpr float s_OpenCamRightThumb[3][3][4] = {
		{ // Bip001 R Finger0
			{   0.745354f,   0.597800f,  -0.295098f,   0.795405f },
			{   0.291232f,   0.106205f,   0.950739f,  -0.000600f },
			{   0.599692f,  -0.794579f,  -0.094938f,   0.745694f },
		},
		{ // Bip001 R Finger01
			{   0.982190f,  -0.187546f,  -0.011356f,   2.651910f },
			{   0.187424f,   0.982217f,  -0.011060f,  -0.000001f },
			{   0.013229f,   0.008735f,   0.999874f,   0.000002f },
		},
		{ // Bip001 R Finger02
			{   0.995246f,  -0.097381f,   0.001145f,   1.025906f },
			{   0.097388f,   0.995178f,  -0.011654f,   0.000002f },
			{  -0.000005f,   0.011710f,   0.999931f,   0.000002f },
		},
	};

	inline constexpr float s_OpenCamRightFingers[4][4][3][4] = {
		{
			{ // Bip001 R Finger1
				{  0.956200f,  0.263901f, -0.126640f,  0.795398f },
				{ -0.248464f,  0.960480f,  0.125478f, -0.000298f },
				{  0.154749f, -0.088516f,  0.983980f,  0.372849f },
			},
			{ // Bip001 R Finger11 (straight extended MCP: yaw -5.5 deg toward pinky, pitch -1.5 deg)
				{  0.943148f, -0.248375f,  0.220862f,  3.850672f },
				{  0.245934f,  0.968505f,  0.038935f,  0.000001f },
				{ -0.223576f,  0.017598f,  0.974526f, -0.000001f },
			},
			{ // Bip001 R Finger12 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.193111f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000004f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
			{ // Bip001 R Finger13 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.876812f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000007f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
		},
		{
			{ // Bip001 R Finger2
				{  0.976248f,  0.215183f, -0.025221f,  0.795395f },
				{ -0.216598f,  0.966650f, -0.136649f,  0.000005f },
				{ -0.005024f,  0.138866f,  0.990298f, -0.000001f },
			},
			{ // Bip001 R Finger21 (straight extended MCP: yaw -2.5 deg toward pinky, pitch -1.5 deg)
				{  0.980873f, -0.183816f,  0.064023f,  3.807308f },
				{  0.183545f,  0.982958f,  0.010136f,  0.000001f },
				{ -0.064793f,  0.001808f,  0.997895f,  0.000002f },
			},
			{ // Bip001 R Finger22 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.391960f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000013f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
			{ // Bip001 R Finger23 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.726546f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000002f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
		},
		{
			{ // Bip001 R Finger3
				{  0.986092f,  0.157142f,  0.054117f,  0.795399f },
				{ -0.149363f,  0.980706f, -0.126117f,  0.000300f },
				{ -0.072891f,  0.116280f,  0.990538f, -0.372844f },
			},
			{ // Bip001 R Finger31 (straight extended MCP: yaw +0.0 deg, pitch -1.5 deg)
				{  0.989664f, -0.131417f, -0.057400f,  3.550786f },
				{  0.131416f,  0.991319f, -0.003791f, -0.000001f },
				{  0.057400f, -0.003791f,  0.998344f,  0.000000f },
			},
			{ // Bip001 R Finger32 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.460092f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000001f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000004f },
			},
			{ // Bip001 R Finger33 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.986076f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000001f },
				{  0.000000f,  0.000000f,  1.000000f, -0.000001f },
			},
		},
		{
			{ // Bip001 R Finger4
				{  0.987628f,  0.034860f,  0.152893f,  0.795403f },
				{  0.004850f,  0.967722f, -0.251972f,  0.000596f },
				{ -0.156741f,  0.249596f,  0.955580f, -0.745691f },
			},
			{ // Bip001 R Finger41 (straight extended MCP: yaw -6.5 deg toward pinky, pitch +0.0 deg)
				{  0.999023f, -0.006390f, -0.043733f,  3.369550f },
				{  0.006381f,  0.999980f, -0.000352f,  0.000001f },
				{  0.043735f,  0.000072f,  0.999043f,  0.000005f },
			},
			{ // Bip001 R Finger42 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.964716f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000005f },
				{  0.000000f,  0.000000f,  1.000000f, -0.000002f },
			},
			{ // Bip001 R Finger43 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.662460f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000000f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
		},
	};

	// Native open-rest local transforms for v_phone.mdl (relaxed open hand at curl = 0.0).
	inline constexpr float s_OpenPhoneRightThumb[3][3][4] = {
		{ // Bip001 R Finger0
			{   0.706251f,   0.604233f,  -0.368935f,   0.795413f },
			{   0.363868f,   0.137220f,   0.921288f,  -0.000595f },
			{   0.607297f,  -0.784904f,  -0.122949f,   0.745692f },
		},
		{ // Bip001 R Finger01
			{   0.983823f,  -0.174108f,   0.042166f,   2.651912f },
			{   0.173948f,   0.984727f,   0.007455f,   0.000000f },
			{  -0.042820f,  -0.000000f,   0.999083f,  -0.000005f },
		},
		{ // Bip001 R Finger02
			{   0.996154f,  -0.087621f,   0.000000f,   1.025909f },
			{   0.087621f,   0.996154f,   0.000000f,  -0.000001f },
			{  -0.000000f,   0.000000f,   1.000000f,  -0.000000f },
		},
	};

	inline constexpr float s_OpenPhoneRightFingers[4][4][3][4] = {
		{
			{ // Bip001 R Finger1
				{  0.989995f,  0.109722f, -0.088717f,  0.795403f },
				{ -0.109355f,  0.993962f,  0.008999f, -0.000304f },
				{  0.089168f,  0.000793f,  0.996016f,  0.372847f },
			},
			{ // Bip001 R Finger11 (straight extended MCP: yaw -5.5 deg toward pinky, pitch -1.5 deg)
				{  0.979418f, -0.083824f,  0.183606f,  3.850656f },
				{  0.083085f,  0.996473f,  0.011741f,  0.000006f },
				{ -0.183945f,  0.003756f,  0.982928f,  0.000000f },
			},
			{ // Bip001 R Finger12 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.193108f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000001f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
			{ // Bip001 R Finger13 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.876813f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000000f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
		},
		{
			{ // Bip001 R Finger2
				{  0.995849f,  0.079692f,  0.043976f,  0.795409f },
				{ -0.068980f,  0.975994f, -0.206587f,  0.000001f },
				{ -0.059383f,  0.202696f,  0.977439f, -0.000001f },
			},
			{ // Bip001 R Finger21 (straight extended MCP: yaw -2.5 deg toward pinky, pitch -1.5 deg)
				{  0.998955f, -0.045195f, -0.006746f,  3.807313f },
				{  0.045202f,  0.998979f,  0.000782f,  0.000003f },
				{  0.006706f, -0.001088f,  0.999975f,  0.000000f },
			},
			{ // Bip001 R Finger22 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.391960f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000004f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
			{ // Bip001 R Finger23 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.726544f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000002f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
		},
		{
			{ // Bip001 R Finger3
				{  0.989049f,  0.004398f,  0.147521f,  0.795403f },
				{  0.015074f,  0.991318f, -0.130620f,  0.000300f },
				{ -0.146814f,  0.131413f,  0.980396f, -0.372845f },
			},
			{ // Bip001 R Finger31 (straight extended MCP: yaw +0.0 deg, pitch -1.5 deg)
				{  0.988315f,  0.021553f, -0.150889f,  3.550782f },
				{ -0.021553f,  0.999766f,  0.001636f, -0.000002f },
				{  0.150890f,  0.001635f,  0.988549f,  0.000000f },
			},
			{ // Bip001 R Finger32 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  1.460090f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000001f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
			{ // Bip001 R Finger33 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.986084f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000004f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
		},
		{
			{ // Bip001 R Finger4
				{  0.963609f, -0.085556f,  0.253254f,  0.795407f },
				{  0.147790f,  0.959947f, -0.238031f,  0.000592f },
				{ -0.222746f,  0.266798f,  0.937658f, -0.745695f },
			},
			{ // Bip001 R Finger41 (straight extended MCP: yaw -6.5 deg toward pinky, pitch +0.0 deg)
				{  0.982630f,  0.114257f, -0.146230f,  3.369553f },
				{ -0.115209f,  0.993339f,  0.001972f, -0.000004f },
				{  0.145481f,  0.014910f,  0.989249f,  0.000000f },
			},
			{ // Bip001 R Finger42 (straight PIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.964713f },
				{  0.000000f,  1.000000f,  0.000000f,  0.000000f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000000f },
			},
			{ // Bip001 R Finger43 (straight DIP)
				{  1.000000f,  0.000000f,  0.000000f,  0.662461f },
				{  0.000000f,  1.000000f,  0.000000f, -0.000001f },
				{  0.000000f,  0.000000f,  1.000000f,  0.000001f },
			},
		},
	};

	inline constexpr float s_RadialPhoneRightThumb[3][4] = {
		{ +0.1833f, +0.1855f, 1.0600f, 1.0600f }, // Bip001 R Finger0
		{ +0.1042f, -0.0205f, 1.1000f, 1.1300f }, // Bip001 R Finger01
		{ -0.0128f, +0.0207f, 1.1500f, 1.1800f }, // Bip001 R Finger02
	};

	inline constexpr float s_RadialPhoneRightFingers[4][4][4] = {
		{
			{ +0.0211f, -0.2736f, 1.0400f, 1.0400f }, // Bip001 R Finger1
			{ +0.0640f, -0.0076f, 1.1300f, 1.1200f }, // Bip001 R Finger11
			{ +0.0130f, +0.0032f, 1.1700f, 1.1700f }, // Bip001 R Finger12
			{ -0.0613f, -0.0183f, 1.1700f, 1.1700f }, // Bip001 R Finger13
		},
		{
			{ +0.1626f, -0.0411f, 1.0400f, 1.0400f }, // Bip001 R Finger2
			{ +0.0308f, +0.0080f, 1.1300f, 1.1200f }, // Bip001 R Finger21
			{ +0.0347f, -0.0065f, 1.1700f, 1.1700f }, // Bip001 R Finger22
			{ -0.0128f, -0.0108f, 1.1700f, 1.1700f }, // Bip001 R Finger23
		},
		{
			{ +0.3256f, -0.5156f, 1.0400f, 1.0400f }, // Bip001 R Finger3
			{ -0.0257f, +0.0184f, 1.1600f, 1.1400f }, // Bip001 R Finger31
			{ -0.0056f, -0.0154f, 1.2200f, 1.2200f }, // Bip001 R Finger32
			{ -0.0431f, +0.0121f, 1.2200f, 1.2200f }, // Bip001 R Finger33
		},
		{
			{ +0.1166f, -0.2648f, 1.0400f, 1.0400f }, // Bip001 R Finger4
			{ +0.0468f, +0.1333f, 1.1600f, 1.1400f }, // Bip001 R Finger41
			{ +0.0090f, +0.0095f, 1.2200f, 1.2200f }, // Bip001 R Finger42
			{ -0.0124f, +0.0226f, 1.2200f, 1.2200f }, // Bip001 R Finger43
		},
	};

	// Per-bone cross-sectional fullness parameters [cy, cz, sy, sz] measured from VVD shaft centroids.
	// Applied strictly post-kinematically (activeBones[b] = W_kin[b] * S_local[b]) so child joint centers
	// never translate and skin never stretches along local +X.
	inline constexpr float s_RadialLeftThumb[3][4] = {
		{  0.4161f, -0.0487f, 1.0200f, 1.0200f }, // Bip001 L Finger0
		{ -0.0219f,  0.1096f, 1.1000f, 1.1300f }, // Bip001 L Finger01
		{ -0.1957f,  0.1091f, 1.1500f, 1.1800f }, // Bip001 L Finger02
	};

	inline constexpr float s_RadialLeftFingers[4][4][4] = {
		{
			{ -0.0143f,  0.3681f, 1.0400f, 1.0400f }, // Bip001 L Finger1
			{  0.0198f, -0.1583f, 1.1300f, 1.1200f }, // Bip001 L Finger11
			{ -0.0820f, -0.1247f, 1.1700f, 1.1700f }, // Bip001 L Finger12
			{ -0.1747f, -0.1081f, 1.1700f, 1.1700f }, // Bip001 L Finger13
		},
		{
			{  0.2678f,  0.6544f, 1.0400f, 1.0400f }, // Bip001 L Finger2
			{ -0.0852f, -0.1490f, 1.1300f, 1.1200f }, // Bip001 L Finger21
			{ -0.1283f, -0.1301f, 1.1700f, 1.1700f }, // Bip001 L Finger22
			{ -0.0999f, -0.1024f, 1.1700f, 1.1700f }, // Bip001 L Finger23
		},
		{
			{ -0.0833f,  0.1187f, 1.0400f, 1.0400f }, // Bip001 L Finger3
			{ -0.1045f, -0.2198f, 1.1600f, 1.1400f }, // Bip001 L Finger31
			{ -0.1267f, -0.1664f, 1.2200f, 1.2200f }, // Bip001 L Finger32
			{ -0.1400f, -0.1739f, 1.2200f, 1.2200f }, // Bip001 L Finger33
		},
		{
			{  0.1071f,  0.1215f, 1.0400f, 1.0400f }, // Bip001 L Finger4
			{ -0.1359f, -0.1702f, 1.1600f, 1.1400f }, // Bip001 L Finger41
			{ -0.1620f, -0.1574f, 1.2200f, 1.2200f }, // Bip001 L Finger42
			{ -0.1019f, -0.1758f, 1.2200f, 1.2200f }, // Bip001 L Finger43
		},
	};

	inline constexpr float s_RadialRightThumb[3][4] = {
		{  0.3501f,  0.4426f, 1.0600f, 1.0600f }, // Bip001 R Finger0
		{  0.1339f, -0.0102f, 1.1000f, 1.1300f }, // Bip001 R Finger01
		{  0.0339f,  0.0468f, 1.1500f, 1.1800f }, // Bip001 R Finger02
	};

	inline constexpr float s_RadialRightFingers[4][4][4] = {
		{
			{ -0.0907f, -0.4737f, 1.0400f, 1.0400f }, // Bip001 R Finger1
			{  0.0858f, -0.0105f, 1.1300f, 1.1200f }, // Bip001 R Finger11
			{  0.0690f, -0.0408f, 1.1700f, 1.1700f }, // Bip001 R Finger12
			{ -0.0357f, -0.0546f, 1.1700f, 1.1700f }, // Bip001 R Finger13
		},
		{
			{  0.1618f, -0.8531f, 1.0400f, 1.0400f }, // Bip001 R Finger2
			{  0.0256f, -0.0116f, 1.1300f, 1.1200f }, // Bip001 R Finger21
			{  0.0753f, -0.0458f, 1.1700f, 1.1700f }, // Bip001 R Finger22
			{ -0.0364f, -0.0458f, 1.1700f, 1.1700f }, // Bip001 R Finger23
		},
		{
			{ -0.1533f, -0.4051f, 1.0400f, 1.0400f }, // Bip001 R Finger3
			{ -0.0146f, -0.0071f, 1.1600f, 1.1400f }, // Bip001 R Finger31
			{ -0.0121f, -0.0535f, 1.2200f, 1.2200f }, // Bip001 R Finger32
			{ -0.0714f, -0.0238f, 1.2200f, 1.2200f }, // Bip001 R Finger33
		},
		{
			{  0.2222f, -0.2470f, 1.0400f, 1.0400f }, // Bip001 R Finger4
			{  0.0132f, -0.0271f, 1.1600f, 1.1400f }, // Bip001 R Finger41
			{  0.0059f, -0.0509f, 1.2200f, 1.2200f }, // Bip001 R Finger42
			{ -0.0320f, -0.0206f, 1.2200f, 1.2200f }, // Bip001 R Finger43
		},
	};
}
