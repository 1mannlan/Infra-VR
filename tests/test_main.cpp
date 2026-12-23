#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "../InfraVR/core/atomic_file.h"
#include "../InfraVR/core/calibration_logic.h"
#include "../InfraVR/core/config.h"
#include "../InfraVR/core/finger_hysteresis.h"
#include "../InfraVR/core/hook_util.h"
#include "../InfraVR/core/log.h"
#include "../InfraVR/core/seqlock.h"
#include "../InfraVR/core/version.h"
#include "../InfraVR/core/vr_math.h"
#include "../InfraVR/engine/memstack_patch.h"
#include "../InfraVR/engine/sigscanner.h"
#include "../InfraVR/engine/source_entities.h"
#include "../InfraVR/gameplay/vr_camera_flash.h"
#include "../InfraVR/hands/hands_internal.h"
#include "../InfraVR/render/d3d9_proxy.h"
#include "../InfraVR/render/subtitles_overlay.h"
#include "../InfraVR/render/vpk_wav_parser.h"
#include "../InfraVR/sdk/sdk.h"
#include "../InfraVR/sdk/usercmd.h"
#include "../InfraVR/sdk/vector.h"
#include "../InfraVR/vr/vr_session.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
	int g_Passed = 0;
	int g_Failed = 0;

	void Check(bool cond, const char* expr, const char* file, int line)
	{
		if (cond)
		{
			++g_Passed;
		}
		else
		{
			++g_Failed;
			std::fprintf(stderr, "[FAIL] %s (%s:%d)\n", expr, file, line);
		}
	}

	bool Near(float a, float b, float eps = 1e-4f)
	{
		return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
	}

	void WriteLe32(std::vector<uint8_t>& buf, uint32_t v)
	{
		buf.push_back(static_cast<uint8_t>(v & 0xFFu));
		buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
		buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
		buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
	}

	void WriteLe16(std::vector<uint8_t>& buf, uint16_t v)
	{
		buf.push_back(static_cast<uint8_t>(v & 0xFFu));
		buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
	}

	void WriteTag(std::vector<uint8_t>& buf, const char* tag)
	{
		buf.push_back(static_cast<uint8_t>(tag[0]));
		buf.push_back(static_cast<uint8_t>(tag[1]));
		buf.push_back(static_cast<uint8_t>(tag[2]));
		buf.push_back(static_cast<uint8_t>(tag[3]));
	}

	std::filesystem::path MakeUniqueTempDir(const char* prefix)
	{
		static std::atomic<uint32_t> s_Seq{ 0u };
		const uint32_t seq = ++s_Seq;
		const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
		return std::filesystem::temp_directory_path() /
			(std::string(prefix ? prefix : "infra_vr_test_") + "_" + std::to_string(pid) + "_" + std::to_string(seq));
	}

	struct ScopedTempDir
	{
		std::filesystem::path path;

		explicit ScopedTempDir(const char* prefix)
			: path(MakeUniqueTempDir(prefix))
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
			std::filesystem::create_directories(path, ec);
		}

		~ScopedTempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}

		ScopedTempDir(const ScopedTempDir&) = delete;
		ScopedTempDir& operator=(const ScopedTempDir&) = delete;
	};

	struct ScopedTestGameRoot
	{
		std::filesystem::path root;

		explicit ScopedTestGameRoot(const char* prefix)
			: root(MakeUniqueTempDir(prefix))
		{
			std::error_code ec;
			std::filesystem::remove_all(root, ec);
			std::filesystem::create_directories(root, ec);
			VRLog::SetGameRootOverrideForTests(root);
		}

		~ScopedTestGameRoot()
		{
			VRLog::ClearGameRootOverrideForTests();
			std::error_code ec;
			std::filesystem::remove_all(root, ec);
		}

		ScopedTestGameRoot(const ScopedTestGameRoot&) = delete;
		ScopedTestGameRoot& operator=(const ScopedTestGameRoot&) = delete;
	};

	void AppendNullStr(std::vector<uint8_t>& buf, const char* s)
	{
		if (s)
			buf.insert(buf.end(), s, s + std::strlen(s));
		buf.push_back(0);
	}

	std::vector<uint8_t> BuildValidPcmWav(uint32_t sampleRate, uint16_t channels, uint16_t bitsPerSample, size_t frames)
	{
		const uint16_t blockAlign = static_cast<uint16_t>(channels * (bitsPerSample / 8u));
		const uint32_t byteRate = sampleRate * blockAlign;
		const uint32_t dataBytes = static_cast<uint32_t>(frames * blockAlign);
		std::vector<uint8_t> wav;
		WriteTag(wav, "RIFF");
		WriteLe32(wav, 36u + dataBytes);
		WriteTag(wav, "WAVE");
		WriteTag(wav, "fmt ");
		WriteLe32(wav, 16u);
		WriteLe16(wav, 1u); // PCM
		WriteLe16(wav, channels);
		WriteLe32(wav, sampleRate);
		WriteLe32(wav, byteRate);
		WriteLe16(wav, blockAlign);
		WriteLe16(wav, bitsPerSample);
		WriteTag(wav, "data");
		WriteLe32(wav, dataBytes);
		for (size_t i = 0; i < frames * channels; ++i)
		{
			const int16_t sample = static_cast<int16_t>((i & 1u) ? 4000 : -4000);
			WriteLe16(wav, static_cast<uint16_t>(sample));
		}
		return wav;
	}
}

#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

static void TestConfigParsingAndRoundtrip()
{
	// Default values policy for v0.2.0 features and logging
	{
		VRConfig def{};
		CHECK(def.antiAliasing == 8u);
		CHECK(def.effectiveAntiAliasing == 8u);
		CHECK(def.renderWindow == 0u);
		CHECK(def.mirrorFill == false);
		CHECK(def.realCrouch == true);
		CHECK(Near(def.subtitlesMinDuration, 3.0f));
		CHECK(def.vrPostProcessing == false);
		CHECK(def.skipIntro == false);
		CHECK(def.touchToOpenDoors == false);
		CHECK(def.enableDebugLog == false);
		CHECK(def.inventoryMode == InventoryMode::Holster);
		CHECK(def.spatialAudioMode == SpatialAudioMode::SteamAudio);
		CHECK(!VRLog::IsFileLoggingEnabled());

		VRConfig heightRejectCfg{};
		std::istringstream heightRejectIss("MeasuredEyeHeightCm=40\n");
		VRConfigUtil::ParseConfigStream(heightRejectIss, heightRejectCfg);
		CHECK(Near(heightRejectCfg.measuredEyeHeightCm, 0.0f));
	}

	const std::string rawBom =
		"\xEF\xBB\xBF"
		"TurnSpeed=NaN\n"
		"VRScale=inf\n"
		"MaxEyeResolution=99999\n"
		"DXVKTextureMemoryMB=8\n"
		"CameraFlashBlindingStrength=-2.5\n"
		"RealCrouch=oFf\n"
		"RealCrouchDropCm=120\n"
		"MeasuredEyeHeightCm=168.5\n"
		"SubtitlesMinDuration=42.5\n"
		"MoveRelativeTo=HaNd\n"
		"LeftHanded=TrUe # test\n"
		"RightHandPosOffsetX=0\n"
		"RightHandPosOffsetY=0\n"
		"RightHandPosOffsetZ=0\n";

	std::istringstream iss(rawBom);
	VRConfig cfg{};
	VRConfigUtil::ParseConfigStream(iss, cfg);

	CHECK(Near(cfg.turnSpeed, 0.15f));
	CHECK(Near(cfg.vrScale, 43.2f));
	CHECK(cfg.maxEyeResolution == 4096);
	CHECK(cfg.dxvkTextureMemoryMB == 32);
	CHECK(Near(cfg.cameraFlashBlindingStrength, 0.0f));
	CHECK(cfg.realCrouch == false);
	CHECK(Near(cfg.realCrouchDropCm, 70.0f));
	CHECK(Near(cfg.measuredEyeHeightCm, 168.5f));
	CHECK(Near(cfg.subtitlesMinDuration, 10.0f));
	CHECK(cfg.moveRelativeTo == MoveRelativeToMode::Hand);

	// SubtitlesMinDuration edge clamping and effective duration helper
	{
		VRConfig subCfg{};
		std::istringstream subIss("SubtitlesMinDuration=-2.5\n");
		VRConfigUtil::ParseConfigStream(subIss, subCfg);
		CHECK(Near(subCfg.subtitlesMinDuration, 0.0f));

		VRConfig subNanCfg{};
		std::istringstream subNanIss("SubtitlesMinDuration=NaN\n");
		VRConfigUtil::ParseConfigStream(subNanIss, subNanCfg);
		CHECK(Near(subNanCfg.subtitlesMinDuration, 3.0f));

		CHECK(Near(InfraRender::ComputeEffectiveSubtitleDuration(0.6f, 0.0f, 3.0f), 3.0f));
		CHECK(Near(InfraRender::ComputeEffectiveSubtitleDuration(0.0f, 0.0f, 3.0f), 3.0f));
		CHECK(Near(InfraRender::ComputeEffectiveSubtitleDuration(0.6f, 1.0f, 3.0f), 2.0f));
		CHECK(Near(InfraRender::ComputeEffectiveSubtitleDuration(6.5f, 0.0f, 3.0f), 6.5f));
		CHECK(Near(InfraRender::ComputeEffectiveSubtitleDuration(0.6f, 0.0f, 0.0f), 0.6f));
		CHECK(Near(InfraRender::ComputeEffectiveSubtitleDuration(-1.0f, 0.0f, 3.0f), -1.0f));
		CHECK(std::isnan(InfraRender::ComputeEffectiveSubtitleDuration(std::numeric_limits<float>::quiet_NaN(), 0.0f, 3.0f)));
	}
	CHECK(cfg.leftHanded == true);
	CHECK(cfg.hasRightHandPosCalibration == true);

	CHECK(Near(VRConfigUtil::ParseLengthToCm("175cm", 0.0f, true), 175.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("+175cm", 0.0f, true), 175.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("5'9\"", 0.0f, true), 175.26f, 0.02f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("+5'9\"", 0.0f, true), 175.26f, 0.02f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("5'+9\"", 0.0f, true), 175.26f, 0.02f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("1.80", 0.0f, true), 180.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("auto", 82.0f, false), 0.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("+inf", 82.0f, false), 82.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("+inf cm", 82.0f, false), 82.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("-inf", 82.0f, false), 82.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("+-10cm", 82.0f, false), 82.0f));
	CHECK(Near(VRConfigUtil::ParseLengthToCm("nan", 82.0f, false), 82.0f));

	// Plus-prefix & +Inf rejection in config keys + R8-02 unified InventoryMode (holster | classic + legacy migration)
	{
		VRConfig invCfg{};
		std::istringstream invIss(
			"MeasuredEyeHeightCm=+168.5\n"
			"TurnSpeed=+inf\n"
			"InventoryMode=holster\n");
		VRConfigUtil::ParseConfigStream(invIss, invCfg);
		CHECK(Near(invCfg.measuredEyeHeightCm, 168.5f));
		CHECK(Near(invCfg.turnSpeed, 0.15f));
		CHECK(invCfg.inventoryMode == InventoryMode::Holster);

		// ParseInventoryMode / InventoryModeToString
		CHECK(VRConfigUtil::ParseInventoryMode("holster") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("belt") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("true") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("1") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("on") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("yes") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("unknown_value") == InventoryMode::Holster);
		CHECK(VRConfigUtil::ParseInventoryMode("classic") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("off") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("false") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("0") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("no") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("none") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("disabled") == InventoryMode::Classic);
		CHECK(VRConfigUtil::ParseInventoryMode("buttons") == InventoryMode::Classic);
		CHECK(std::strcmp(VRConfigUtil::InventoryModeToString(InventoryMode::Holster), "holster") == 0);
		CHECK(std::strcmp(VRConfigUtil::InventoryModeToString(InventoryMode::Classic), "classic") == 0);

		// Direct InventoryMode=classic
		{
			VRConfig classicCfg{};
			std::istringstream classicIss("InventoryMode=ClAsSiC\n");
			VRConfigUtil::ParseConfigStream(classicIss, classicCfg);
			CHECK(classicCfg.inventoryMode == InventoryMode::Classic);
		}

		// Removed v0.1.0 inventory keys are ignored (InventoryMode stays default holster)
		{
			VRConfig legacyIgnored{};
			std::istringstream legacyIss(
				"BatteryInventoryMode=off\n"
				"BeltHolsterEnabled=false\n"
				"ButtonToolEquip=true\n");
			VRConfigUtil::ParseConfigStream(legacyIss, legacyIgnored);
			CHECK(legacyIgnored.inventoryMode == InventoryMode::Holster);
		}
	}

	const std::filesystem::path tmpRoot = MakeUniqueTempDir("infra_vr_test_cfg");
	std::error_code ec;
	std::filesystem::remove_all(tmpRoot, ec);
	std::filesystem::create_directories(tmpRoot / "VR", ec);

	{
		std::ofstream prof(tmpRoot / "VR" / "controller_profiles.txt", std::ios::trunc);
		prof << "[knuckles]\n"
			 << "RightHandPosOffsetX=-6.5\n"
			 << "RightHandPosOffsetY=-13.0\n"
			 << "RightHandPosOffsetZ=1.7\n";
	}

	cfg.inventoryMode = InventoryMode::Classic;
	CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", cfg));
	{
		std::ifstream savedIn(tmpRoot / "VR" / "config.txt");
		const std::string savedText((std::istreambuf_iterator<char>(savedIn)), std::istreambuf_iterator<char>());
		CHECK(savedText.find("InventoryMode=classic") != std::string::npos);
		CHECK(savedText.find("BatteryInventoryMode=") == std::string::npos);
		CHECK(savedText.find("BeltHolsterEnabled=") == std::string::npos);
		CHECK(savedText.find("ButtonToolEquip=") == std::string::npos);
		CHECK(savedText.find("AllowQuickReload=") == std::string::npos);
	}
	const VRConfig reloaded = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
	CHECK(reloaded.inventoryMode == InventoryMode::Classic);
	CHECK(reloaded.hasRightHandPosCalibration == true);
	CHECK(Near(reloaded.rightHandPosOffset.x, 0.0f));
	CHECK(Near(reloaded.rightHandPosOffset.y, 0.0f));
	CHECK(Near(reloaded.rightHandPosOffset.z, 0.0f));
	CHECK(Near(reloaded.measuredEyeHeightCm, 168.5f));
	CHECK(reloaded.moveRelativeTo == MoveRelativeToMode::Hand);
	CHECK(reloaded.leftHanded == true);

	// controller_profiles.txt merge must NOT lock has*Calibration=true on uncalibrated config.txt
	{
		std::ofstream blankCfg(tmpRoot / "VR" / "config.txt", std::ios::trunc);
		blankCfg << "LeftHanded=false\n";
	}
	const VRConfig profOnly = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
	CHECK(profOnly.hasRightHandPosCalibration == false);
	CHECK(Near(profOnly.rightHandPosOffset.x, -6.5f));
	CHECK(Near(profOnly.rightHandPosOffset.y, -13.0f));
	CHECK(Near(profOnly.rightHandPosOffset.z, 1.7f));

	std::filesystem::remove_all(tmpRoot, ec);
}

static void TestVpkWavSecurityAndFuzz()
{
	CHECK(!VpkWavParser::IsSafeVpkComponent(nullptr, true));
	CHECK(!VpkWavParser::IsSafeVpkComponent("", true));
	CHECK(!VpkWavParser::IsSafeVpkComponent("../escape", true));
	CHECK(!VpkWavParser::IsSafeVpkComponent("foo/../bar", true));
	CHECK(!VpkWavParser::IsSafeVpkComponent("\\leading", true));
	CHECK(!VpkWavParser::IsSafeVpkComponent("/leading", true));
	CHECK(!VpkWavParser::IsSafeVpkComponent("a/b", false));
	CHECK(VpkWavParser::IsSafeVpkComponent("ui/click.wav", true));
	CHECK(VpkWavParser::IsSafeVpkComponent("click", false));

	VpkWavParser::PcmWavInfo info{};
	CHECK(!VpkWavParser::ParsePcmWav(std::vector<uint8_t>{ 1, 2, 3, 4 }, info));

	// Overflow chunk size attack (0xFFFFFFFF) must fail cleanly without OOB read
	std::vector<uint8_t> overflowWav;
	WriteTag(overflowWav, "RIFF");
	WriteLe32(overflowWav, 100u);
	WriteTag(overflowWav, "WAVE");
	WriteTag(overflowWav, "fmt ");
	WriteLe32(overflowWav, 0xFFFFFFFFu);
	CHECK(!VpkWavParser::ParsePcmWav(overflowWav, info));

	// Zero blockAlign divide-by-zero / frame corruption check
	std::vector<uint8_t> badAlign = BuildValidPcmWav(44100u, 2u, 16u, 32u);
	badAlign[32] = 0; // blockAlign lo = 0
	badAlign[33] = 0;
	CHECK(!VpkWavParser::ParsePcmWav(badAlign, info));

	// Valid WAV parsing with duration cap + fades
	const std::vector<uint8_t> valid = BuildValidPcmWav(44100u, 2u, 16u, 44100u);
	CHECK(VpkWavParser::ParsePcmWav(valid, info, 0.5f, 0.25f, 0.05f, 0.05f));
	CHECK(info.format.nChannels == 2);
	CHECK(info.format.nSamplesPerSec == 44100);
	CHECK(info.pcmBytes.size() == 11025u * 4u);

	// Malformed VPK directory tree fuzz checks (overflow treeSize, truncated tree, OOB preloadBytes)
	{
		const std::filesystem::path vpkTmpDir = MakeUniqueTempDir("infra_vr_test_vpk");
		std::error_code ec;
		std::filesystem::create_directories(vpkTmpDir, ec);
		auto makeReq = [](std::vector<uint8_t>& outBuf) {
			std::vector<VpkWavParser::VpkFileRequest> reqs(1);
			reqs[0].ext = "wav";
			reqs[0].dir = "ui";
			reqs[0].name = "click";
			reqs[0].outBytes = &outBuf;
			return reqs;
		};

		// 1. directoryTreeSize = 0xFFFFFFFF (> kMaxVpkTreeBytes)
		{
			const std::filesystem::path p = vpkTmpDir / "overflow_tree_dir.vpk";
			std::vector<uint8_t> raw;
			WriteLe32(raw, 0x55AA1234u);
			WriteLe32(raw, 1u);
			WriteLe32(raw, 0xFFFFFFFFu);
			std::ofstream f(p, std::ios::binary | std::ios::trunc);
			f.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
			f.close();
			std::vector<uint8_t> out;
			auto reqs = makeReq(out);
			CHECK(!VpkWavParser::ReadFilesFromVpk(p, reqs));
		}

		// 2. Truncated directory tree (claims 64 bytes, ends after 10 bytes)
		{
			const std::filesystem::path p = vpkTmpDir / "truncated_tree_dir.vpk";
			std::vector<uint8_t> raw;
			WriteLe32(raw, 0x55AA1234u);
			WriteLe32(raw, 1u);
			WriteLe32(raw, 64u);
			for (int i = 0; i < 10; ++i)
				raw.push_back(0);
			std::ofstream f(p, std::ios::binary | std::ios::trunc);
			f.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
			f.close();
			std::vector<uint8_t> out;
			auto reqs = makeReq(out);
			CHECK(!VpkWavParser::ReadFilesFromVpk(p, reqs));
		}

		// 3. Corrupt VPK entry claiming preloadBytes = 65535 > remaining tree bytes
		{
			const std::filesystem::path p = vpkTmpDir / "bad_preload_dir.vpk";
			std::vector<uint8_t> tree;
			const char* strings[] = { "wav", "ui", "click" };
			for (const char* s : strings)
			{
				for (const char* c = s; *c; ++c)
					tree.push_back(static_cast<uint8_t>(*c));
				tree.push_back(0);
			}
			// VPKDirectoryEntry (18 bytes): crc(4), preloadBytes=0xFFFF(2), archiveIndex(2), offset(4), length(4), terminator=0xFFFF(2)
			WriteLe32(tree, 0u);
			tree.push_back(0xFFu); tree.push_back(0xFFu); // preloadBytes = 65535
			tree.push_back(0xFFu); tree.push_back(0x7Fu); // archiveIndex = 0x7FFF
			WriteLe32(tree, 0u);
			WriteLe32(tree, 0u);
			tree.push_back(0xFFu); tree.push_back(0xFFu); // terminator
			tree.push_back(0); tree.push_back(0);

			std::vector<uint8_t> raw;
			WriteLe32(raw, 0x55AA1234u);
			WriteLe32(raw, 1u);
			WriteLe32(raw, static_cast<uint32_t>(tree.size()));
			raw.insert(raw.end(), tree.begin(), tree.end());
			std::ofstream f(p, std::ios::binary | std::ios::trunc);
			f.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
			f.close();
			std::vector<uint8_t> out;
			auto reqs = makeReq(out);
			CHECK(!VpkWavParser::ReadFilesFromVpk(p, reqs));
		}

		std::filesystem::remove_all(vpkTmpDir, ec);
	}
}

static void TestMathAndRealCrouch()
{
	CHECK(Near(VRMath::WrapAngle180(std::numeric_limits<float>::quiet_NaN()), 0.0f));
	CHECK(Near(VRMath::WrapAngle180(std::numeric_limits<float>::infinity()), 0.0f));
	CHECK(Near(VRMath::WrapAngle180(181.0f), -179.0f));
	CHECK(Near(VRMath::WrapAngle180(-181.0f), 179.0f));
	CHECK(Near(VRMath::SmoothStep01(-1.0f), 0.0f));
	CHECK(Near(VRMath::SmoothStep01(0.5f), 0.5f));
	CHECK(Near(VRMath::SmoothStep01(2.0f), 1.0f));

	matrix3x4_t m{};
	m[0][0] = 0.0f;  m[0][1] = -1.0f; m[0][2] = 0.0f; m[0][3] = 10.0f;
	m[1][0] = 1.0f;  m[1][1] = 0.0f;  m[1][2] = 0.0f; m[1][3] = -25.0f;
	m[2][0] = 0.0f;  m[2][1] = 0.0f;  m[2][2] = 1.0f; m[2][3] = 42.0f;
	matrix3x4_t inv{}, id{};
	VRMath::InvertRigidMatrix3x4(m, inv);
	VRMath::MultiplyMatrix3x4(m, inv, id);
	CHECK(Near(id[0][0], 1.0f) && Near(id[1][1], 1.0f) && Near(id[2][2], 1.0f));
	CHECK(Near(id[0][3], 0.0f) && Near(id[1][3], 0.0f) && Near(id[2][3], 0.0f));

	// AngleToQuaternion: unit norm, pure yaw, and equivalence to AngleMatrix
	{
		float qYaw[4]{};
		VRMath::AngleToQuaternion(QAngle(0.0f, 90.0f, 0.0f), qYaw);
		const float s45 = std::sin(45.0f * VRMath::kDegToRad);
		const float c45 = std::cos(45.0f * VRMath::kDegToRad);
		CHECK(Near(qYaw[0], 0.0f) && Near(qYaw[1], 0.0f) && Near(qYaw[2], s45) && Near(qYaw[3], c45));

		const QAngle ang(15.0f, -35.0f, 25.0f);
		float q[4]{};
		VRMath::AngleToQuaternion(ang, q);
		const float normSq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
		CHECK(Near(normSq, 1.0f));

		matrix3x4_t rot{};
		VRMath::AngleMatrix(ang, rot);
		const float r00 = 1.0f - 2.0f * (q[1] * q[1] + q[2] * q[2]);
		const float r10 = 2.0f * (q[0] * q[1] + q[2] * q[3]);
		const float r20 = 2.0f * (q[0] * q[2] - q[1] * q[3]);
		const float r21 = 2.0f * (q[1] * q[2] + q[0] * q[3]);
		const float r22 = 1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]);
		CHECK(Near(r00, rot[0][0]) && Near(r10, rot[1][0]) && Near(r20, rot[2][0]));
		CHECK(Near(r21, rot[2][1]) && Near(r22, rot[2][2]));
	}

	// OrthonormalizeControllerBasis: orthonormal right-handed frame + degenerate fallback
	{
		Vector outF{}, outR{}, outU{};
		VRMath::OrthonormalizeControllerBasis(
			Vector(2.0f, 0.2f, 0.0f),
			Vector(0.3f, -2.0f, 0.1f),
			Vector(0.0f, 0.0f, 1.0f),
			QAngle(0.0f, 0.0f, 0.0f),
			outF, outR, outU);
		CHECK(Near(VRMath::Len3(outF), 1.0f));
		CHECK(Near(VRMath::Len3(outR), 1.0f));
		CHECK(Near(VRMath::Len3(outU), 1.0f));
		CHECK(Near(VRMath::Dot3(outF, outR), 0.0f));
		CHECK(Near(VRMath::Dot3(outF, outU), 0.0f));
		CHECK(Near(VRMath::Dot3(outR, outU), 0.0f));
		CHECK(Near(VRMath::Dot3(VRMath::Cross3(outF, -outR), outU), 1.0f));

		Vector fbF(0.0f, 0.0f, 0.0f), fbR(0.0f, 0.0f, 0.0f), fbU(0.0f, 0.0f, 0.0f);
		const QAngle fbAng(10.0f, 45.0f, -5.0f);
		VRMath::OrthonormalizeControllerBasis(
			Vector(0.0f, 0.0f, 0.0f), Vector(0.0f, 0.0f, 0.0f), Vector(0.0f, 0.0f, 0.0f),
			fbAng, fbF, fbR, fbU);
		Vector expF(0.0f, 0.0f, 0.0f), expR(0.0f, 0.0f, 0.0f), expU(0.0f, 0.0f, 0.0f);
		QAngle::AngleVectors(fbAng, &expF, &expR, &expU);
		CHECK(Near(fbF.x, expF.x) && Near(fbF.y, expF.y) && Near(fbF.z, expF.z));
		CHECK(Near(fbR.x, expR.x) && Near(fbR.y, expR.y) && Near(fbR.z, expR.z));
		CHECK(Near(fbU.x, expU.x) && Near(fbU.y, expU.y) && Near(fbU.z, expU.z));
	}

	// RealCrouch state machine & hysteresis
	VRMath::RealCrouchState st{};
	CHECK(!VRMath::UpdateRealCrouch(st, 1.70f, false, 35.0f, 5.0f, true));
	CHECK(!VRMath::UpdateRealCrouch(st, 1.70f, true, 35.0f, 5.0f, true));
	CHECK(st.hasStandingBaseline && Near(st.standingHeightM, 1.70f));
	CHECK(!VRMath::UpdateRealCrouch(st, 1.50f, true, 35.0f, 5.0f, true)); // 20cm drop
	CHECK(VRMath::UpdateRealCrouch(st, 1.34f, true, 35.0f, 5.0f, true));  // 36cm drop -> crouch
	CHECK(VRMath::UpdateRealCrouch(st, 1.38f, true, 35.0f, 5.0f, true));  // 32cm drop > 30cm stand threshold -> stay crouched
	CHECK(!VRMath::UpdateRealCrouch(st, 1.42f, true, 35.0f, 5.0f, true)); // 28cm drop <= 30cm -> stand up
	CHECK(!VRMath::UpdateRealCrouch(st, 1.20f, true, 35.0f, 5.0f, false)); // disabled

	// Single upward spike must not irreversibly ratchet standingHeightM upward
	VRMath::RealCrouchState spikeSt{};
	CHECK(!VRMath::UpdateRealCrouch(spikeSt, 1.70f, true, 35.0f, 5.0f, true));
	CHECK(!VRMath::UpdateRealCrouch(spikeSt, 1.95f, true, 35.0f, 5.0f, true));
	CHECK(Near(spikeSt.standingHeightM, 1.70f));
	CHECK(VRMath::UpdateRealCrouch(spikeSt, 1.34f, true, 35.0f, 5.0f, true));

	// Proportional eye resolution clamping preserves aspect ratio on asymmetric panels
	uint32_t outW = 0, outH = 0;
	VRMath::ClampEyeResolutionProportional(2400u, 3000u, 1.5f, 3584u, outW, outH);
	CHECK(outH == 3584u && outW <= 3584u && (outW & 1u) == 0u && (outH & 1u) == 0u);
	CHECK(Near(static_cast<float>(outW) / static_cast<float>(outH), 2400.0f / 3000.0f, 0.005f));
}

static void TestSeqlockConcurrency()
{
	struct Packet
	{
		uint32_t a = 0;
		uint32_t b = 7;
		uint32_t c = 0x5A5A5A5Au;
	};

	SeqlockSlot<Packet> slot{};
	std::atomic<bool> readerReady{ false };
	std::atomic<bool> done{ false };
	std::atomic<int> torn{ 0 };
	std::atomic<uint64_t> reads{ 0 };

	std::thread writer([&]() {
		while (!readerReady.load(std::memory_order_acquire))
			std::this_thread::yield();
		for (uint32_t i = 1; i <= 250000u; ++i)
		{
			Packet p{};
			p.a = i;
			p.b = i * 3u + 7u;
			p.c = i ^ 0x5A5A5A5Au;
			slot.Write(p);
		}
		done.store(true, std::memory_order_release);
	});

	std::thread reader([&]() {
		uint32_t prevA = 0;
		readerReady.store(true, std::memory_order_release);
		while (!done.load(std::memory_order_acquire))
		{
			Packet p{};
			if (slot.TryRead(p))
			{
				reads.fetch_add(1, std::memory_order_relaxed);
				if (p.b != p.a * 3u + 7u || p.c != (p.a ^ 0x5A5A5A5Au) || p.a < prevA)
					torn.fetch_add(1, std::memory_order_relaxed);
				prevA = p.a;
			}
		}
		Packet finalP{};
		if (slot.TryRead(finalP))
		{
			reads.fetch_add(1, std::memory_order_relaxed);
			if (finalP.b != finalP.a * 3u + 7u || finalP.c != (finalP.a ^ 0x5A5A5A5Au) || finalP.a < prevA)
				torn.fetch_add(1, std::memory_order_relaxed);
		}
	});

	writer.join();
	reader.join();
	CHECK(torn.load() == 0);
	CHECK(reads.load() > 0u);

	// MutexSlot multi-producer / reader concurrency
	{
		MutexSlot<Packet> mslot{};
		std::atomic<bool> startWriters{ false };
		std::atomic<int> writersDone{ 0 };
		std::atomic<int> slotTorn{ 0 };
		std::atomic<uint64_t> slotReads{ 0 };

		auto runWriter = [&](uint32_t offset) {
			while (!startWriters.load(std::memory_order_acquire))
				std::this_thread::yield();
			for (uint32_t i = 1; i <= 50000u; ++i)
			{
				const uint32_t a = offset + i;
				Packet p{};
				p.a = a;
				p.b = a * 3u + 7u;
				p.c = a ^ 0x5A5A5A5Au;
				mslot.Write(p);
			}
			writersDone.fetch_add(1, std::memory_order_release);
		};

		std::thread w1(runWriter, 100000u);
		std::thread w2(runWriter, 200000u);
		std::thread slotReader([&]() {
			startWriters.store(true, std::memory_order_release);
			while (writersDone.load(std::memory_order_acquire) < 2)
			{
				Packet p{};
				if (mslot.Read(p))
				{
					slotReads.fetch_add(1, std::memory_order_relaxed);
					if (p.b != p.a * 3u + 7u || p.c != (p.a ^ 0x5A5A5A5Au))
						slotTorn.fetch_add(1, std::memory_order_relaxed);
				}
			}
			Packet last{};
			if (mslot.Read(last))
			{
				slotReads.fetch_add(1, std::memory_order_relaxed);
				if (last.b != last.a * 3u + 7u || last.c != (last.a ^ 0x5A5A5A5Au))
					slotTorn.fetch_add(1, std::memory_order_relaxed);
			}
		});

		w1.join();
		w2.join();
		slotReader.join();
		CHECK(slotTorn.load() == 0);
		CHECK(slotReads.load() > 0u);
		mslot.Clear();
		Packet afterClear{};
		CHECK(!mslot.Read(afterClear));
	}
}

static void TestMirrorEHandleFlashAndSigScanner()
{
	// ComputeMirrorCropRect
	const RECT full = D3D9Proxy::ComputeMirrorCropRect(2000, 2000, 1920, 1080, false);
	CHECK(full.left == 0 && full.top == 0 && full.right == 2000 && full.bottom == 2000);

	const RECT wide = D3D9Proxy::ComputeMirrorCropRect(2000, 2000, 1920, 1080, true);
	CHECK(wide.left == 0 && wide.right == 2000 && (wide.bottom - wide.top) == 1125 && wide.top == 437);

	const RECT tall = D3D9Proxy::ComputeMirrorCropRect(2000, 2000, 1080, 1920, true);
	CHECK(tall.top == 0 && tall.bottom == 2000 && (tall.right - tall.left) == 1125 && tall.left == 437);

	const RECT zeroSafe = D3D9Proxy::ComputeMirrorCropRect(2000, 2000, 0, 1080, true);
	CHECK(zeroSafe.right == 2000 && zeroSafe.bottom == 2000);

	// SourceEntities::DecodeEHandleIndex (16-bit entity index, no 12-bit 0x0FFF aliasing)
	CHECK(SourceEntities::DecodeEHandleIndex(SourceEntities::kInvalidEHandle) == -1);
	CHECK(SourceEntities::DecodeEHandleIndex(0x00010000u) == -1); // index 0
	CHECK(SourceEntities::DecodeEHandleIndex(0x00021000u) == 4096); // > 4095 valid with 8192 limit
	CHECK(SourceEntities::DecodeEHandleIndex(0x00012000u) == -1);   // 8192 out of bounds

	// VRCameraFlash::EvaluateSafetyExposure (incl. NaN / Inf guards)
	CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 20.0f, 1.0f, 1.0f, 0.0f, true, true), 0.0f));
	CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 20.0f, 1.0f, 1.0f, 1.0f, false, true), 0.0f));
	CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 95.0f, 1.0f, 1.0f, 1.0f, true, true), 0.0f));
	const float fullExp = VRCameraFlash::EvaluateSafetyExposure(1.0f, 30.0f, 1.0f, 1.0f, 1.0f, true, true);
	const float dampExp = VRCameraFlash::EvaluateSafetyExposure(1.0f, 30.0f, 1.0f, 1.0f, 1.0f, true, false);
	CHECK(fullExp > 0.8f && fullExp <= 1.0f);
	CHECK(Near(dampExp, 0.0f));
	{
		const float qnan = std::numeric_limits<float>::quiet_NaN();
		const float pinf = std::numeric_limits<float>::infinity();
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(qnan, 30.0f, 1.0f, 1.0f, 1.0f, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, qnan, 1.0f, 1.0f, 1.0f, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 30.0f, qnan, 1.0f, 1.0f, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 30.0f, 1.0f, qnan, 1.0f, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 30.0f, 1.0f, 1.0f, qnan, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(pinf, 30.0f, 1.0f, 1.0f, 1.0f, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, pinf, 1.0f, 1.0f, 1.0f, true, true), 0.0f));
		CHECK(Near(VRCameraFlash::EvaluateSafetyExposure(1.0f, 30.0f, 1.0f, 1.0f, pinf, true, true), 0.0f));
		const auto glareNaN = VRCameraFlash::EvaluateGlareCurveFactors(qnan, 1.0f, 1.0f);
		CHECK(Near(glareNaN.faceFactor, 0.0f) && Near(glareNaN.steepFace, 0.0f) &&
		      Near(glareNaN.distFactor, 0.0f) && Near(glareNaN.lookFactor, 0.0f));
	}

	// SigScanner::FindSignatureInBuffer & bounds checks
	const uint8_t buf[] = { 0x90, 0x55, 0x8B, 0xEC, 0x11, 0x55, 0x8B, 0xEC, 0x99, 0xC3 };
	int matches = 0;
	const int idx = SigScanner::FindSignatureInBuffer(buf, sizeof(buf), "55 8B EC ? 55", 1, &matches);
	CHECK(idx == 2 && matches == 1);
	CHECK(SigScanner::FindSignatureInBuffer(buf, sizeof(buf), "55 8B EC", 0, &matches) == 1 && matches == 2);
	CHECK(SigScanner::FindSignatureInBuffer(buf, sizeof(buf), "DE AD BE EF") == -1);
	CHECK(SigScanner::ParsePattern(nullptr).empty());
	CHECK(SigScanner::ParsePattern("ZZ").empty());
	CHECK(SigScanner::ParsePattern("123").empty());
	CHECK(SigScanner::FindSignatureInBuffer(nullptr, 10, "55") == -1);
	CHECK(SigScanner::FindSignatureInBuffer(buf, 2, "55 8B EC") == -1);
	CHECK(SigScanner::FindSignatureInBuffer(buf, sizeof(buf), "55 8B EC", 100) == -1);
	CHECK(SigScanner::FindSignatureInBuffer(buf, sizeof(buf), "55 8B EC", -100) == -1);
	CHECK(!SigScanner::IsReadableMemoryRange(nullptr, 4u));
	CHECK(!SigScanner::IsReadableMemoryRange(buf, 0u));
	CHECK(!SigScanner::IsWithinModuleImage(0u, 0u, 4u, false));
	{
		std::vector<uint8_t> peImg(0x1000u, 0u);
		auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(peImg.data());
		dos->e_magic = IMAGE_DOS_SIGNATURE;
		dos->e_lfanew = 0x80;
		auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(peImg.data() + dos->e_lfanew);
		nt->Signature = IMAGE_NT_SIGNATURE;
		nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
		nt->OptionalHeader.SizeOfImage = 0x10000u;
		const uintptr_t base = reinterpret_cast<uintptr_t>(peImg.data());
		CHECK(SigScanner::IsWithinModuleImage(base, 0x1000u, 16u, false));
		CHECK(!SigScanner::IsWithinModuleImage(base, 0xFFF8u, 16u, false));
		CHECK(!SigScanner::IsWithinModuleImage(base, 0x10000u, 1u, false));
		CHECK(!SigScanner::IsWithinModuleImage(base, 0x1000u, (std::numeric_limits<size_t>::max)(), false));
	}

	// D3D9Proxy::ComputeMirrorPillarboxRect & MirrorFill=false clamping (bbW=1, bbH=1, no lo > hi)
	{
		const RECT pbSquare = D3D9Proxy::ComputeMirrorPillarboxRect(2000, 2000, 1920, 1080);
		CHECK(pbSquare.left == 420 && pbSquare.right == 1500 && pbSquare.top == 0 && pbSquare.bottom == 1080);
		const RECT pbPortrait = D3D9Proxy::ComputeMirrorPillarboxRect(1800, 2000, 1920, 1080);
		CHECK(pbPortrait.left == 474 && pbPortrait.right == 1446 && pbPortrait.top == 0 && pbPortrait.bottom == 1080);
		const RECT pbLetterbox = D3D9Proxy::ComputeMirrorPillarboxRect(2000, 1000, 1280, 1024);
		CHECK(pbLetterbox.left == 0 && pbLetterbox.right == 1280 && pbLetterbox.top == 192 && pbLetterbox.bottom == 832);
		const RECT pbZero = D3D9Proxy::ComputeMirrorPillarboxRect(0, 2000, 1280, 720);
		CHECK(pbZero.left == 0 && pbZero.top == 0 && pbZero.right == 1280 && pbZero.bottom == 720);

		// Test real D3D9Proxy::ClampMirrorDestRect production implementation + SharedTextureHolder copy/move safety
		const RECT tinyDst = D3D9Proxy::ClampMirrorDestRect(pbSquare, 1920u, 1080u, 1u, 1u);
		CHECK(tinyDst.left >= 0 && tinyDst.left <= tinyDst.right && tinyDst.right <= 1);
		CHECK(tinyDst.top >= 0 && tinyDst.top <= tinyDst.bottom && tinyDst.bottom <= 1);

		const RECT extremeAspect{ 1919, 1079, 1920, 1080 };
		const RECT extremeTiny = D3D9Proxy::ClampMirrorDestRect(extremeAspect, 1920u, 1080u, 1u, 1u);
		CHECK(extremeTiny.left == 0 && extremeTiny.right == 1 && extremeTiny.top == 0 && extremeTiny.bottom == 1);

		const RECT sameDims = D3D9Proxy::ClampMirrorDestRect(RECT{ -10, -5, 1300, 740 }, 1280u, 720u, 1280u, 720u);
		CHECK(sameDims.left == 0 && sameDims.top == 0 && sameDims.right == 1280 && sameDims.bottom == 720);

		SharedTextureHolder srcHolder{};
		srcHolder.m_VulkanData.m_nImage = 0x1234ULL;
		srcHolder.m_VRTexture.handle = &srcHolder.m_VulkanData;
		srcHolder.m_VRTexture.eType = vr::TextureType_Vulkan;
		SharedTextureHolder copyHolder(srcHolder);
		CHECK(copyHolder.IsValidVulkan());
		CHECK(copyHolder.m_VRTexture.handle == &copyHolder.m_VulkanData);
		CHECK(copyHolder.m_VRTexture.handle != &srcHolder.m_VulkanData);
		SharedTextureHolder assignHolder{};
		assignHolder = copyHolder;
		CHECK(assignHolder.m_VRTexture.handle == &assignHolder.m_VulkanData);
		SharedTextureHolder moveHolder(std::move(assignHolder));
		CHECK(moveHolder.m_VRTexture.handle == &moveHolder.m_VulkanData);
	}
}

static void TestVectorZeroInitNaNAndVideoConfig()
{
	// CR-10: Vector/QAngle default zero-initialization layout and values
	static_assert(sizeof(Vector) == 12, "Vector layout");
	static_assert(sizeof(QAngle) == 12, "QAngle layout");
	Vector zv{};
	QAngle za{};
	CHECK(Near(zv.x, 0.0f) && Near(zv.y, 0.0f) && Near(zv.z, 0.0f));
	CHECK(Near(za.x, 0.0f) && Near(za.y, 0.0f) && Near(za.z, 0.0f));

	// CR-30: ProjectWorldToEyeScreen NaN guard
	float sx = 0.0f, sy = 0.0f, sz = 0.0f;
	const float qnan = std::numeric_limits<float>::quiet_NaN();
	CHECK(!VRMath::ProjectWorldToEyeScreen(Vector(0, 0, 0), QAngle(0, 0, 0), 90.0f, 1920.0f, 1080.0f, Vector(qnan, 0, 0), sx, sy, &sz));
	CHECK(VRMath::ProjectWorldToEyeScreen(Vector(0, 0, 0), QAngle(0, 0, 0), 90.0f, 1920.0f, 1080.0f, Vector(100, 0, 0), sx, sy, &sz));
	CHECK(Near(sx, 960.0f, 1.0f) && Near(sy, 540.0f, 1.0f) && sz > 1.0f);

	// CR-57: EnsureVRWindowedVideoConfig + // comment ignoring + video.txt.vr_bak
	const std::filesystem::path root = MakeUniqueTempDir("infra_vr_test_video");
	std::error_code ec;
	std::filesystem::create_directories(root / "infra" / "cfg", ec);
	const std::filesystem::path videoPath = root / "infra" / "cfg" / "video.txt";
	{
		std::ofstream vid(videoPath, std::ios::trunc);
		vid << "\"VideoConfig\"\n"
			<< "{\n"
			<< "\t// \"setting.fullscreen\" \"99\"\n"
			<< "\t\"setting.fullscreen\"\t\t\"1\"\n"
			<< "\t\"setting.nowindowborder\"\t\t\"1\"\n"
			<< "\t\"setting.defaultres\"\t\t\"3840\"\n"
			<< "\t\"setting.defaultresheight\"\t\t\"2160\"\n"
			<< "\t\"setting.mat_queue_mode\"\t\t\"-1\"\n"
			<< "}\n";
	}

	VRConfig cfg{};
	cfg.desktopWindowWidth = 1600;
	cfg.desktopWindowHeight = 900;
	cfg.multiThreadedRendering = true;
	CHECK(VRConfigUtil::EnsureVRWindowedVideoConfig(cfg, root));
	CHECK(std::filesystem::exists(root / "infra" / "cfg" / "video.txt.vr_bak", ec));

	{
		std::ifstream updated(videoPath);
		std::string all((std::istreambuf_iterator<char>(updated)), std::istreambuf_iterator<char>());
		CHECK(all.find("\"setting.fullscreen\"\t\t\"0\"") != std::string::npos);
		CHECK(all.find("\"setting.nowindowborder\"\t\t\"0\"") != std::string::npos);
		CHECK(all.find("\"setting.defaultres\"\t\t\"1600\"") != std::string::npos);
		CHECK(all.find("\"setting.defaultresheight\"\t\t\"900\"") != std::string::npos);
		CHECK(all.find("\"setting.mat_queue_mode\"\t\t\"0\"") != std::string::npos);
		CHECK(all.find("// \"setting.fullscreen\" \"99\"") != std::string::npos);
	}
	std::filesystem::remove_all(root, ec);

	// R2-47: EnsureVRWindowedVideoConfig appends missing required keys + MSAA floor check
	{
		const std::filesystem::path msaaRoot = MakeUniqueTempDir("infra_vr_test_msaa");
		std::filesystem::create_directories(msaaRoot / "infra" / "cfg", ec);
		std::filesystem::create_directories(msaaRoot / "VR", ec);
		const std::filesystem::path minVideoPath = msaaRoot / "infra" / "cfg" / "video.txt";
		{
			std::ofstream vid(minVideoPath, std::ios::trunc);
			vid << "\"VideoConfig\"\n"
				<< "{\n"
				<< "\t\"setting.fullscreen\"\t\t\"1\"\n"
				<< "\t\"setting.mat_antialias\"\t\t\"8\"\n"
				<< "}\n";
		}

		CHECK(VRConfigUtil::EnsureVRWindowedVideoConfig(cfg, msaaRoot));
		{
			std::ifstream updated(minVideoPath);
			std::string all((std::istreambuf_iterator<char>(updated)), std::istreambuf_iterator<char>());
			const size_t closeBrace = all.rfind('}');
			CHECK(closeBrace != std::string::npos);
			auto checkPairBeforeClose = [&](const char* pairStr) {
				const size_t pos = all.find(pairStr);
				CHECK(pos != std::string::npos && closeBrace != std::string::npos && pos < closeBrace);
			};
			checkPairBeforeClose("\"setting.fullscreen\"\t\t\"0\"");
			checkPairBeforeClose("\"setting.nowindowborder\"\t\t\"0\"");
			checkPairBeforeClose("\"setting.defaultres\"\t\t\"1600\"");
			checkPairBeforeClose("\"setting.defaultresheight\"\t\t\"900\"");
			checkPairBeforeClose("\"setting.mat_vsync\"\t\t\"0\"");
			checkPairBeforeClose("\"setting.mat_queue_mode\"\t\t\"0\"");
			checkPairBeforeClose("\"setting.mat_antialias\"\t\t\"8\"");
		}

		{
			std::ofstream c(msaaRoot / "VR" / "config.txt", std::ios::trunc);
			c << "AntiAliasing=2\n";
		}
		const VRConfig aaFloorCfg = VRConfigUtil::LoadFromGameDirectory("default", msaaRoot);
		CHECK(aaFloorCfg.effectiveAntiAliasing == 8u);

		{
			std::ofstream c(msaaRoot / "VR" / "config.txt", std::ios::trunc);
			c << "AntiAliasing=0\n";
		}
		const VRConfig aaZeroCfg = VRConfigUtil::LoadFromGameDirectory("default", msaaRoot);
		CHECK(aaZeroCfg.effectiveAntiAliasing == 0u);

		std::filesystem::remove_all(msaaRoot, ec);
	}

	// CR-42 / CR-57 / R2-47: Bidirectional parity between dist/VR/config.txt and VRConfigUtil::GetKnownConfigKeys()
	std::filesystem::path distCfgPath;
	for (const char* cand : { "dist\\VR\\config.txt", "..\\dist\\VR\\config.txt", "..\\..\\dist\\VR\\config.txt" })
	{
		if (std::filesystem::exists(cand, ec))
		{
			distCfgPath = cand;
			break;
		}
	}
	if (distCfgPath.empty())
	{
		const std::filesystem::path exeDir = VRLog::GetCurrentModuleDirectory();
		for (const wchar_t* rel : { L"..\\dist\\VR\\config.txt", L"..\\..\\dist\\VR\\config.txt", L"..\\..\\..\\dist\\VR\\config.txt" })
		{
			const std::filesystem::path cand = exeDir / rel;
			if (std::filesystem::exists(cand, ec))
			{
				distCfgPath = cand;
				break;
			}
		}
	}
	CHECK(!distCfgPath.empty());
	if (!distCfgPath.empty())
	{
		const auto& known = VRConfigUtil::GetKnownConfigKeys();
		auto isKnown = [&](const std::string& k) {
			for (const char* kk : known)
			{
				if (_stricmp(kk, k.c_str()) == 0)
					return true;
			}
			return false;
		};
		auto isOptionalCalibrationKey = [](const char* k) {
			return std::strncmp(k, "RightHandPosOffset", 18) == 0 ||
				std::strncmp(k, "RightHandAngOffset", 18) == 0 ||
				std::strncmp(k, "LeftHandPosOffset", 17) == 0 ||
				std::strncmp(k, "LeftHandAngOffset", 17) == 0 ||
				std::strncmp(k, "CameraPosOffset", 15) == 0 ||
				std::strncmp(k, "CameraAngOffset", 15) == 0 ||
				std::strncmp(k, "FlashlightPosOffset", 19) == 0 ||
				std::strncmp(k, "FlashlightAngOffset", 19) == 0 ||
				std::strncmp(k, "FlashlightOverhandPosOffset", 27) == 0 ||
				std::strncmp(k, "FlashlightOverhandAngOffset", 27) == 0 ||
				std::strncmp(k, "PhonePosOffset", 14) == 0 ||
				std::strncmp(k, "PhoneAngOffset", 14) == 0;
		};

		CHECK(isKnown("InventoryMode"));
		CHECK(!isKnown("ButtonToolEquip"));
		CHECK(!isKnown("BatteryInventoryMode"));
		CHECK(!isKnown("BeltHolsterEnabled"));
		CHECK(!isKnown("AllowQuickReload"));
		CHECK(!isKnown("ShowHands"));
		CHECK(!isKnown("ViewmodelPosCustomOffsetX"));
		CHECK(!isKnown("ViewmodelAngCustomOffsetX"));

		std::vector<std::string> diskKeys;
		std::ifstream in(distCfgPath);
		std::string line;
		while (std::getline(in, line))
		{
			size_t hashPos = line.find('#');
			if (hashPos != std::string::npos)
				line.resize(hashPos);
			size_t eqPos = line.find('=');
			if (eqPos == std::string::npos)
				continue;
			std::string key = line.substr(0, eqPos);
			while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
			size_t start = 0;
			while (start < key.size() && (key[start] == ' ' || key[start] == '\t')) ++start;
			key = key.substr(start);
			if (!key.empty())
			{
				CHECK(isKnown(key));
				diskKeys.push_back(key);
			}
		}

		auto onDisk = [&](const char* k) {
			for (const std::string& dk : diskKeys)
			{
				if (_stricmp(dk.c_str(), k) == 0)
					return true;
			}
			return false;
		};
		CHECK(onDisk("InventoryMode"));
		CHECK(!onDisk("ButtonToolEquip"));
		CHECK(!onDisk("BatteryInventoryMode"));
		CHECK(!onDisk("BeltHolsterEnabled"));
		CHECK(!onDisk("AllowQuickReload"));
		CHECK(!onDisk("ShowHands"));
		for (const char* kk : known)
		{
			if (!isOptionalCalibrationKey(kk))
				CHECK(onDisk(kk));
		}
	}

	// Verify additive tool calibration offsets (Camera / Flashlight underhand & overhand / Phone) parse & save round-trip.
	{
		const std::string toolCfgText =
			"CameraPosOffsetX=1.5\nCameraPosOffsetY=-0.5\nCameraPosOffsetZ=2.0\n"
			"CameraAngOffsetX=-10.0\nCameraAngOffsetY=4.0\nCameraAngOffsetZ=-3.0\n"
			"FlashlightPosOffsetX=-1.0\nFlashlightPosOffsetY=0.75\nFlashlightPosOffsetZ=0.25\n"
			"FlashlightAngOffsetX=-12.5\nFlashlightAngOffsetY=2.5\nFlashlightAngOffsetZ=5.0\n"
			"FlashlightOverhandPosOffsetX=1.25\nFlashlightOverhandPosOffsetY=-2.0\nFlashlightOverhandPosOffsetZ=0.5\n"
			"FlashlightOverhandAngOffsetX=8.0\nFlashlightOverhandAngOffsetY=-6.5\nFlashlightOverhandAngOffsetZ=3.5\n"
			"PhonePosOffsetX=0.5\nPhonePosOffsetY=-1.25\nPhonePosOffsetZ=1.0\n"
			"PhoneAngOffsetX=15.0\nPhoneAngOffsetY=-5.0\nPhoneAngOffsetZ=0.0\n";
		std::istringstream iss(toolCfgText);
		VRConfig parsed{};
		VRConfigUtil::ParseConfigStream(iss, parsed);
		CHECK(parsed.hasCameraPosCalibration && parsed.hasCameraAngCalibration);
		CHECK(parsed.hasFlashlightPosCalibration && parsed.hasFlashlightAngCalibration);
		CHECK(parsed.hasFlashlightOverhandPosCalibration && parsed.hasFlashlightOverhandAngCalibration);
		CHECK(parsed.hasPhonePosCalibration && parsed.hasPhoneAngCalibration);
		CHECK(std::fabs(parsed.cameraPosOffset.x - 1.5f) < 1e-4f);
		CHECK(std::fabs(parsed.cameraAngOffset.x + 10.0f) < 1e-4f);
		CHECK(std::fabs(parsed.flashlightPosOffset.y - 0.75f) < 1e-4f);
		CHECK(std::fabs(parsed.flashlightAngOffset.x + 12.5f) < 1e-4f);
		CHECK(std::fabs(parsed.flashlightOverhandPosOffset.x - 1.25f) < 1e-4f);
		CHECK(std::fabs(parsed.flashlightOverhandAngOffset.y + 6.5f) < 1e-4f);
		CHECK(std::fabs(parsed.phonePosOffset.y + 1.25f) < 1e-4f);
		CHECK(std::fabs(parsed.phoneAngOffset.x - 15.0f) < 1e-4f);

		ScopedTempDir tmpDir("infra_vr_test_toolcal");
		const std::filesystem::path tmpCfg = tmpDir.path / "config.txt";
		CHECK(VRConfigUtil::SaveConfigToFile(tmpCfg, parsed));
		VRConfig reloaded{};
		{
			std::ifstream savedIn(tmpCfg);
			VRConfigUtil::ParseConfigStream(savedIn, reloaded);
		}
		CHECK(reloaded.hasCameraPosCalibration && reloaded.hasCameraAngCalibration);
		CHECK(reloaded.hasFlashlightPosCalibration && reloaded.hasFlashlightAngCalibration);
		CHECK(reloaded.hasFlashlightOverhandPosCalibration && reloaded.hasFlashlightOverhandAngCalibration);
		CHECK(reloaded.hasPhonePosCalibration && reloaded.hasPhoneAngCalibration);
		CHECK(std::fabs(reloaded.cameraPosOffset.z - 2.0f) < 1e-4f);
		CHECK(std::fabs(reloaded.flashlightAngOffset.z - 5.0f) < 1e-4f);
		CHECK(std::fabs(reloaded.flashlightOverhandPosOffset.y + 2.0f) < 1e-4f);
		CHECK(std::fabs(reloaded.flashlightOverhandAngOffset.z - 3.5f) < 1e-4f);
		CHECK(std::fabs(reloaded.phoneAngOffset.y + 5.0f) < 1e-4f);
	}
}

static void TestPatchingProfilerAndCriticalLog()
{
	// CR-15 / CR-57: Synthetic PE32 PatchMaterialSystemStackBudgetsInImage
	{
		constexpr size_t kImgSize = 0x120000u;
		std::vector<uint8_t> img(kImgSize, 0);
		auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(img.data());
		dos->e_magic = IMAGE_DOS_SIGNATURE;
		dos->e_lfanew = 0x80;
		auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(img.data() + dos->e_lfanew);
		nt->Signature = IMAGE_NT_SIGNATURE;
		nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
		nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(kImgSize);

		const uint8_t kRenderPat[11] = { 0x85u, 0xC0u, 0x75u, 0x05u, 0xBEu, 0x00u, 0x80u, 0x89u, 0x00u, 0x6Au, 0x20u };
		std::memcpy(img.data() + InfraVRMemPatch::kRenderDataInitRva, kRenderPat, sizeof(kRenderPat));

		const uint8_t kQueuePat[16] = {
			0x68u, 0x00u, 0x00u, 0x04u, 0x00u,
			0x68u, 0x00u, 0x00u, 0x01u, 0x00u,
			0x68u, 0x00u, 0x00u, 0x80u, 0x00u, 0x8Du
		};
		std::memcpy(img.data() + InfraVRMemPatch::kCallQueueInitRva, kQueuePat, sizeof(kQueuePat));

		CHECK(InfraVRMemPatch::PatchMaterialSystemStackBudgetsInImage(
			reinterpret_cast<uintptr_t>(img.data()), kImgSize, false, false));

		uint32_t patchedRender = 0, patchedQueue = 0;
		std::memcpy(&patchedRender, img.data() + InfraVRMemPatch::kRenderDataInitRva + 5u, sizeof(patchedRender));
		std::memcpy(&patchedQueue, img.data() + InfraVRMemPatch::kCallQueueInitRva + 11u, sizeof(patchedQueue));
		CHECK(patchedRender == InfraVRMemPatch::kStereoRenderDataReserve);
		CHECK(patchedQueue == InfraVRMemPatch::kStereoCallQueueReserve);

		std::vector<uint8_t> badImg(256, 0);
		CHECK(!InfraVRMemPatch::PatchMaterialSystemStackBudgetsInImage(
			reinterpret_cast<uintptr_t>(badImg.data()), badImg.size(), false, false));
	}

	// CR-15 / CR-57: SafePatchSite rejects non-executable memory and restores executable code cleanly
	{
		void* mem = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
		CHECK(mem != nullptr);
		if (mem)
		{
			auto* bytes = static_cast<uint8_t*>(mem);
			bytes[0] = 0x8Bu;
			bytes[1] = 0x0Du;
			const uint8_t orig[2] = { 0x8Bu, 0x0Du };
			const uint8_t patch[2] = { 0xEBu, 0x34u };
			const uint8_t wrongOrig[2] = { 0x90u, 0x90u };

			SafePatchSite site;
			CHECK(!site.Apply(mem, patch, sizeof(patch), orig, "test_nonexec", false));

			DWORD oldProt = 0;
			CHECK(VirtualProtect(mem, 4096, PAGE_EXECUTE_READ, &oldProt) != FALSE);
			CHECK(!site.Apply(mem, patch, sizeof(patch), wrongOrig, "test_mismatch", false));
			CHECK(site.Apply(mem, patch, sizeof(patch), orig, "test_exec", false));
			CHECK(bytes[0] == 0xEBu && bytes[1] == 0x34u);
			site.Restore();
			CHECK(bytes[0] == 0x8Bu && bytes[1] == 0x0Du);

			// R2-41 / R2-47: SafePatchSite on PAGE_EXECUTE (execute-only before VirtualProtect)
			CHECK(VirtualProtect(mem, 4096, PAGE_EXECUTE, &oldProt) != FALSE);
			CHECK(site.Apply(mem, patch, sizeof(patch), orig, "test_exec_only", false));
			site.Restore();
			CHECK(VirtualProtect(mem, 4096, PAGE_READONLY, &oldProt) != FALSE);
			CHECK(bytes[0] == 0x8Bu && bytes[1] == 0x0Du);

			VirtualFree(mem, 0, MEM_RELEASE);
		}
	}

	// LogCriticalError writes VR/infra_vr_error.log even with EnableDebugLog=false
	{
		ScopedTestGameRoot testRoot("infra_vr_test_log");
		std::error_code ec;
		CHECK(!VRLog::IsFileLoggingEnabled());
		VRLog::LogCriticalError("InfraVR_Tests critical error marker");
		const std::filesystem::path errLog = VRLog::ResolveGameRelativePathW(L"VR\\infra_vr_error.log");
		CHECK(errLog == (testRoot.root / L"VR" / L"infra_vr_error.log"));
		CHECK(!errLog.empty() && std::filesystem::exists(errLog, ec));
		{
			std::ifstream in(errLog);
			const std::string errTxt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			CHECK(errTxt.find("InfraVR_Tests critical error marker") != std::string::npos);
		}
	}
}

static void TestAtomicFileVpkAndPathConfinement()
{
	// R2-47: VRFile::AtomicWriteFileW
	{
		const std::filesystem::path tmpDir = MakeUniqueTempDir("infra_vr_test_atomic");
		std::error_code ec;
		std::filesystem::remove_all(tmpDir, ec);
		const std::filesystem::path target = tmpDir / "nested" / "config.txt";

		CHECK(!VRFile::AtomicWriteFileW(std::filesystem::path{}, "ignored"));
		CHECK(VRFile::AtomicWriteFileW(target, "first-atomic-payload"));
		{
			std::ifstream in(target, std::ios::binary);
			const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			CHECK(got == "first-atomic-payload");
		}
		CHECK(VRFile::AtomicWriteFileW(target, "v2"));
		{
			std::ifstream in(target, std::ios::binary);
			const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			CHECK(got == "v2");
		}
		size_t fileCount = 0;
		for (const auto& entry : std::filesystem::directory_iterator(target.parent_path(), ec))
		{
			(void)entry;
			++fileCount;
		}
		CHECK(fileCount == 1u);

		std::filesystem::remove_all(tmpDir, ec);
	}

	// R2-47: Synthetic VPK v1 and v2 directory parsing
	{
		const std::filesystem::path vpkDir = MakeUniqueTempDir("infra_vr_test_vpk");
		std::error_code ec;
		std::filesystem::remove_all(vpkDir, ec);
		std::filesystem::create_directories(vpkDir, ec);

		// VPK v1 with preload + embedded data (archiveIndex == 0x7FFF)
		{
			std::vector<uint8_t> tree;
			AppendNullStr(tree, "wav");
			AppendNullStr(tree, "vr/splash");
			AppendNullStr(tree, "clip1");
			WriteLe32(tree, 0u);          // CRC
			WriteLe16(tree, 4u);          // preloadBytes
			WriteLe16(tree, 0x7FFFu);     // embedded in _dir.vpk
			WriteLe32(tree, 0u);          // entryOffset
			WriteLe32(tree, 4u);          // entryLength
			WriteLe16(tree, 0xFFFFu);     // terminator
			tree.push_back('R'); tree.push_back('I'); tree.push_back('F'); tree.push_back('F');
			tree.push_back(0);            // end of names
			tree.push_back(0);            // end of dirs
			tree.push_back(0);            // end of exts

			std::vector<uint8_t> vpk;
			WriteLe32(vpk, 0x55AA1234u);
			WriteLe32(vpk, 1u);
			WriteLe32(vpk, static_cast<uint32_t>(tree.size()));
			vpk.insert(vpk.end(), tree.begin(), tree.end());
			vpk.push_back('W'); vpk.push_back('A'); vpk.push_back('V'); vpk.push_back('E');

			const std::filesystem::path v1Path = vpkDir / "pakv1_dir.vpk";
			{
				std::ofstream out(v1Path, std::ios::binary);
				out.write(reinterpret_cast<const char*>(vpk.data()), static_cast<std::streamsize>(vpk.size()));
			}

			std::vector<uint8_t> extracted;
			CHECK(VpkWavParser::ReadFileFromVpk(v1Path, "wav", "vr/splash", "clip1", extracted));
			const std::string s(extracted.begin(), extracted.end());
			CHECK(s == "RIFFWAVE");
		}

		// VPK v2 with external chunk (_000.vpk) + embedded data (0x7FFF)
		{
			std::vector<uint8_t> tree;
			AppendNullStr(tree, "wav");
			AppendNullStr(tree, "vr");
			AppendNullStr(tree, "a");
			WriteLe32(tree, 0u);          // CRC
			WriteLe16(tree, 0u);          // preloadBytes
			WriteLe16(tree, 0u);          // archiveIndex = 0 -> pakv2_000.vpk
			WriteLe32(tree, 2u);          // entryOffset
			WriteLe32(tree, 5u);          // entryLength
			WriteLe16(tree, 0xFFFFu);
			AppendNullStr(tree, "b");
			WriteLe32(tree, 0u);          // CRC
			WriteLe16(tree, 2u);          // preloadBytes
			WriteLe16(tree, 0x7FFFu);     // embedded
			WriteLe32(tree, 0u);          // entryOffset
			WriteLe32(tree, 2u);          // entryLength
			WriteLe16(tree, 0xFFFFu);
			tree.push_back('B'); tree.push_back('E');
			tree.push_back(0);            // end of names
			tree.push_back(0);            // end of dirs
			tree.push_back(0);            // end of exts

			std::vector<uint8_t> vpk;
			WriteLe32(vpk, 0x55AA1234u);
			WriteLe32(vpk, 2u);
			WriteLe32(vpk, static_cast<uint32_t>(tree.size()));
			WriteLe32(vpk, 0u); // fileDataSectionSize
			WriteLe32(vpk, 0u); // archiveMD5SectionSize
			WriteLe32(vpk, 0u); // otherMD5SectionSize
			WriteLe32(vpk, 0u); // signatureSectionSize
			vpk.insert(vpk.end(), tree.begin(), tree.end());
			vpk.push_back('T'); vpk.push_back('A');

			const std::filesystem::path v2Path = vpkDir / "pakv2_dir.vpk";
			{
				std::ofstream out(v2Path, std::ios::binary);
				out.write(reinterpret_cast<const char*>(vpk.data()), static_cast<std::streamsize>(vpk.size()));
			}
			{
				std::ofstream chunk(vpkDir / "pakv2_000.vpk", std::ios::binary);
				const char chunkBytes[] = { 'X', 'Y', 'A', 'L', 'P', 'H', 'A' };
				chunk.write(chunkBytes, sizeof(chunkBytes));
			}

			std::vector<uint8_t> outA, outB;
			std::vector<VpkWavParser::VpkFileRequest> reqs = {
				{ "wav", "vr", "a", &outA, false },
				{ "wav", "vr", "b", &outB, false }
			};
			CHECK(VpkWavParser::ReadFilesFromVpk(v2Path, reqs));
			CHECK(reqs[0].found && std::string(outA.begin(), outA.end()) == "ALPHA");
			CHECK(reqs[1].found && std::string(outB.begin(), outB.end()) == "BETA");

			const std::filesystem::path badVpkPath = vpkDir / "bad_dir.vpk";
			{
				std::ofstream badOut(badVpkPath, std::ios::binary);
				const char badBytes[] = { 0x12, 0x34, 0x56, 0x78, 1, 0, 0, 0, 4, 0, 0, 0 };
				badOut.write(badBytes, sizeof(badBytes));
			}
			std::vector<uint8_t> badRes;
			CHECK(!VpkWavParser::ReadFileFromVpk(badVpkPath, "wav", "vr", "a", badRes));
		}

		std::filesystem::remove_all(vpkDir, ec);
	}

	// R2-40 / R2-47: ResolveGameRelativePathW traversal confinement
	{
		ScopedTestGameRoot pathRoot("infra_vr_test_path");
		CHECK(VRLog::ResolveGameRelativePathW(L"").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"\\foo").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"/foo").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"D:foo").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"D:\\foo").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"..").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"../escape").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"VR\\..\\escape").empty());
		CHECK(VRLog::ResolveGameRelativePathW(L"VR\\config.txt") == (pathRoot.root / L"VR" / L"config.txt"));
	}
}

static void TestFingerHysteresisAndObbSweep()
{
	// VRFingerHysteresis::ComputeFingerCurlMetrics & StepFingerCurlHysteresis
	{
		const VRFingerHysteresis::FingerCurlMetrics emptyM = VRFingerHysteresis::ComputeFingerCurlMetrics(nullptr);
		CHECK(Near(emptyM.meanMRP, 0.0f) && emptyM.count70 == 0);

		const float qnan = std::numeric_limits<float>::quiet_NaN();
		const float nanCurls[5] = { 0.0f, 0.0f, qnan, 0.80f, 0.80f };
		const VRFingerHysteresis::FingerCurlMetrics nanM = VRFingerHysteresis::ComputeFingerCurlMetrics(nanCurls);
		CHECK(Near(nanM.meanMRP, (0.80f + 0.80f) / 3.0f, 1e-3f) && nanM.count70 == 2);

		const VRFingerHysteresis::FingerCurlHysteresisConfig cfg{};
		bool armed = false;
		bool latched = false;

		// Must arm at <= armMaxMeanMRP before engaging
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ 0.85f, 3 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::None);
		CHECK(!armed && !latched);

		// Arm with open fingers
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ 0.45f, 0 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::None);
		CHECK(armed && !latched);

		// Insufficient count70 must not engage
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ 0.80f, 1 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::None);
		CHECK(armed && !latched);

		// Engage when armed + meanMRP >= 0.76 + count70 >= 2
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ 0.80f, 2 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::Engaged);
		CHECK(!armed && latched);

		// NaN metric must be ignored cleanly without clearing latch
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ qnan, 0 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::None);
		CHECK(!armed && latched);

		// Hysteresis band: 0.45 > 0.42 stays latched
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ 0.45f, 0 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::None);
		CHECK(latched);

		// Release below 0.42
		CHECK(VRFingerHysteresis::StepFingerCurlHysteresis({ 0.40f, 0 }, cfg, armed, latched) ==
			VRFingerHysteresis::FingerCurlHysteresisEvent::Released);
		CHECK(armed && !latched);
	}

	// VRHandsInternal splay math (from hands_internal.h)
	{
		const float sLeft = VRHandsInternal::ComputeBaseFingerSplayDeg(0, 0.0f, 0.5f, true);
		const float sRight = VRHandsInternal::ComputeBaseFingerSplayDeg(0, 0.0f, 0.5f, false);
		CHECK(Near(sLeft, -sRight));
		CHECK(Near(VRHandsInternal::PhysicalSplayToEvalSplay(sLeft, true), -sLeft));
		CHECK(Near(VRHandsInternal::ComputeBaseThumbSplayDeg(0.5f, true), -5.0f));

		// Verify open-hand spread sign (curl01=0) vs fist inward squeeze (curl01=1) and fingerSlot weights
		CHECK(Near(VRHandsInternal::ComputeBaseFingerSplayDeg(0, 0.0f, 0.0f, false), -0.75f));
		CHECK(Near(VRHandsInternal::ComputeBaseFingerSplayDeg(0, 1.0f, 0.0f, false),  0.75f));
		CHECK(Near(VRHandsInternal::ComputeBaseFingerSplayDeg(1, 0.0f, 1.0f, false), -3.7625f));
		CHECK(Near(VRHandsInternal::ComputeBaseFingerSplayDeg(2, 0.0f, 1.0f, false),  3.7625f));
		CHECK(Near(VRHandsInternal::ComputeBaseFingerSplayDeg(3, 0.0f, 1.0f, false), 10.75f));
		CHECK(Near(VRHandsInternal::ComputeBaseFingerSplayDeg(3, 1.0f, 0.0f, true),   0.75f));
	}

	// Real VRMath::SweepSphereAgainstLocalOBB production implementation + NaN miss (2.0f)
	{
		const Vector mins(-1.0f, -1.0f, -1.0f);
		const Vector maxs( 1.0f,  1.0f,  1.0f);
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(0, 0, 0), Vector(5, 0, 0), mins, maxs, 0.5f), 0.0f));
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(-3.0f, 0, 0), Vector(3.0f, 0, 0), mins, maxs, 0.5f), 0.25f));
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(-3.0f, 5.0f, 0), Vector(3.0f, 5.0f, 0), mins, maxs, 0.5f), 2.0f));
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(-3.0f, 0, 0), Vector(-5.0f, 0, 0), mins, maxs, 0.5f), 2.0f));

		const float qnan = std::numeric_limits<float>::quiet_NaN();
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(qnan, 0, 0), Vector(3, 0, 0), mins, maxs, 0.5f), 2.0f));
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(-3, 0, 0), Vector(qnan, 0, 0), mins, maxs, 0.5f), 2.0f));
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(-3, 0, 0), Vector(3, 0, 0), Vector(qnan, 0, 0), maxs, 0.5f), 2.0f));
		CHECK(Near(VRMath::SweepSphereAgainstLocalOBB(Vector(-3, 0, 0), Vector(3, 0, 0), mins, maxs, qnan), 2.0f));
	}
}

static void TestR8Regressions()
{
	// R8-05: SharedTextureHolder reset behavior (error-path clearing prevents stale VkImage submission)
	{
		SharedTextureHolder empty{};
		CHECK(!empty.IsValidVulkan());
		CHECK(empty.m_VRTexture.handle == nullptr);
		CHECK(empty.m_VulkanData.m_nImage == 0ULL);
		CHECK(empty.m_LastLayout == VK_IMAGE_LAYOUT_UNDEFINED);

		SharedTextureHolder populated{};
		populated.m_VulkanData.m_nImage = 0xCAFEBABEULL;
		populated.m_VulkanData.m_nWidth = 1024u;
		populated.m_VulkanData.m_nHeight = 1024u;
		populated.m_VRTexture.handle = &populated.m_VulkanData;
		populated.m_VRTexture.eType = vr::TextureType_Vulkan;
		populated.m_LastLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		CHECK(populated.IsValidVulkan());

		// Resetting via assignment of default-constructed SharedTextureHolder{} clears all stale state
		populated = SharedTextureHolder{};
		CHECK(!populated.IsValidVulkan());
		CHECK(populated.m_VRTexture.handle == nullptr);
		CHECK(populated.m_VulkanData.m_nImage == 0ULL);
		CHECK(populated.m_VulkanData.m_nWidth == 0u);
		CHECK(populated.m_VulkanData.m_nHeight == 0u);
		CHECK(populated.m_LastLayout == VK_IMAGE_LAYOUT_UNDEFINED);

		// Copy/move of a cleared holder must keep handle == nullptr (never rebind &m_VulkanData)
		SharedTextureHolder copiedEmpty(populated);
		CHECK(!copiedEmpty.IsValidVulkan());
		CHECK(copiedEmpty.m_VRTexture.handle == nullptr);
		SharedTextureHolder movedEmpty(std::move(copiedEmpty));
		CHECK(!movedEmpty.IsValidVulkan());
		CHECK(movedEmpty.m_VRTexture.handle == nullptr);
	}

	// R8-14: VR::ComputeProjectionBounds finite validation across all 8 raw values & upright fallback (vMin=0, vMax=1)
	{
		vr::VRTextureBounds_t bounds[2]{};
		float tanX = 0.0f, tanY = 0.0f;

		// Valid asymmetric projection
		CHECK(VR::ComputeProjectionBounds(
			-1.2f, 0.8f, -1.0f, 1.0f,
			-0.8f, 1.2f, -1.0f, 1.0f,
			bounds, tanX, tanY));
		CHECK(Near(tanX, 1.2f) && Near(tanY, 1.0f));
		CHECK(Near(bounds[0].uMin, 0.0f) && Near(bounds[0].uMax, 0.5f + 0.5f * (0.8f / 1.2f)));
		CHECK(Near(bounds[0].vMin, 0.0f) && Near(bounds[0].vMax, 1.0f));
		CHECK(Near(bounds[1].uMin, 0.5f - 0.5f * (0.8f / 1.2f)) && Near(bounds[1].uMax, 1.0f));
		CHECK(Near(bounds[1].vMin, 0.0f) && Near(bounds[1].vMax, 1.0f));

		// Partial NaN in EVERY one of the 8 raw projection slots must trigger upright symmetric 90-deg fallback
		const float qnan = std::numeric_limits<float>::quiet_NaN();
		for (int nanSlot = 0; nanSlot < 8; ++nanSlot)
		{
			float vals[8] = { -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f };
			vals[nanSlot] = qnan;
			vr::VRTextureBounds_t fbBounds[2]{};
			float fbTanX = 0.0f, fbTanY = 0.0f;
			CHECK(!VR::ComputeProjectionBounds(
				vals[0], vals[1], vals[2], vals[3],
				vals[4], vals[5], vals[6], vals[7],
				fbBounds, fbTanX, fbTanY));
			CHECK(Near(fbTanX, 1.0f) && Near(fbTanY, 1.0f));
			CHECK(Near(fbBounds[0].uMin, 0.0f) && Near(fbBounds[0].uMax, 1.0f));
			CHECK(Near(fbBounds[0].vMin, 0.0f) && Near(fbBounds[0].vMax, 1.0f));
			CHECK(Near(fbBounds[1].uMin, 0.0f) && Near(fbBounds[1].uMax, 1.0f));
			CHECK(Near(fbBounds[1].vMin, 0.0f) && Near(fbBounds[1].vMax, 1.0f));
		}

		// Zero / degenerate FOV must also fall back to upright vMin=0, vMax=1
		vr::VRTextureBounds_t zeroBounds[2]{};
		float zTanX = 0.0f, zTanY = 0.0f;
		CHECK(!VR::ComputeProjectionBounds(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, zeroBounds, zTanX, zTanY));
		CHECK(Near(zTanX, 1.0f) && Near(zTanY, 1.0f));
		CHECK(Near(zeroBounds[0].vMin, 0.0f) && Near(zeroBounds[0].vMax, 1.0f));
		CHECK(Near(zeroBounds[1].vMin, 0.0f) && Near(zeroBounds[1].vMax, 1.0f));
	}

	// R8-17: VR::IsFiniteHmdMatrix34 rejects NaN/Inf in any of the 12 elements
	{
		vr::HmdMatrix34_t validMat{};
		validMat.m[0][0] = 1.0f; validMat.m[1][1] = 1.0f; validMat.m[2][2] = 1.0f;
		validMat.m[0][3] = 0.25f; validMat.m[1][3] = 1.65f; validMat.m[2][3] = -0.4f;
		CHECK(VR::IsFiniteHmdMatrix34(validMat));

		const float qnan = std::numeric_limits<float>::quiet_NaN();
		const float pinf = std::numeric_limits<float>::infinity();
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 4; ++c)
			{
				vr::HmdMatrix34_t badNan = validMat;
				badNan.m[r][c] = qnan;
				CHECK(!VR::IsFiniteHmdMatrix34(badNan));

				vr::HmdMatrix34_t badInf = validMat;
				badInf.m[r][c] = (c & 1) ? -pinf : pinf;
				CHECK(!VR::IsFiniteHmdMatrix34(badInf));
			}
		}
	}

	// R8-19: VRHandsInternal::FallbackDtTracker keeps per-hand timestamps independent
	{
		VRHandsInternal::FallbackDtTracker tracker{};
		float leftCurls[5]{};
		float rightCurls[5]{};
		constexpr float kDefaultDt = 1.0f / 90.0f;
		const auto t0 = std::chrono::steady_clock::now();

		// First frame: left and right updated 20us apart both start at defaultDt
		CHECK(Near(tracker.Step(&leftCurls[0], t0, kDefaultDt), kDefaultDt));
		CHECK(Near(tracker.Step(&rightCurls[0], t0 + std::chrono::microseconds(20), kDefaultDt), kDefaultDt));

		// Second frame (+11ms): right hand updated 20us after left hand MUST still get ~11ms dt (not 0.0005f)
		const auto t1 = t0 + std::chrono::milliseconds(11);
		const float dtL1 = tracker.Step(&leftCurls[0], t1, kDefaultDt);
		const float dtR1 = tracker.Step(&rightCurls[0], t1 + std::chrono::microseconds(20), kDefaultDt);
		CHECK(Near(dtL1, 0.011f, 0.0005f));
		CHECK(Near(dtR1, 0.011f, 0.0005f));

		// Third frame (+16ms): reversed call order still preserves independent per-hand dt
		const auto t2 = t1 + std::chrono::milliseconds(16);
		const float dtR2 = tracker.Step(&rightCurls[0], t2, kDefaultDt);
		const float dtL2 = tracker.Step(&leftCurls[0], t2 + std::chrono::microseconds(30), kDefaultDt);
		CHECK(Near(dtR2, 0.01598f, 0.0005f));
		CHECK(Near(dtL2, 0.01603f, 0.0005f));

		// Clamp checks on same hand: tiny dt -> 0.0005f, long valid dt (100ms) -> 0.05f, >250ms gap -> defaultDt
		CHECK(Near(tracker.Step(&leftCurls[0], t2 + std::chrono::microseconds(40), kDefaultDt), 0.0005f, 1e-5f));
		CHECK(Near(tracker.Step(&leftCurls[0], t2 + std::chrono::milliseconds(100), kDefaultDt), 0.05f, 1e-4f));
		CHECK(Near(tracker.Step(&leftCurls[0], t2 + std::chrono::milliseconds(500), kDefaultDt), kDefaultDt));

		// Reset() clears all slots so next steps return defaultDt again
		tracker.Reset();
		CHECK(Near(tracker.Step(&leftCurls[0], t2 + std::chrono::milliseconds(511), kDefaultDt), kDefaultDt));
		CHECK(Near(tracker.Step(&rightCurls[0], t2 + std::chrono::milliseconds(511), kDefaultDt), kDefaultDt));
	}

	// R8-23: VRConfigBounds UseTipDistance (1..35 cm) & UseTouchRadius (2..50 cm) constants + config edge clamping
	{
		CHECK(Near(VRConfigBounds::kUseTipDistanceMinCm, 1.0f));
		CHECK(Near(VRConfigBounds::kUseTipDistanceMaxCm, 35.0f));
		CHECK(Near(VRConfigBounds::kUseTouchRadiusMinCm, 2.0f));
		CHECK(Near(VRConfigBounds::kUseTouchRadiusMaxCm, 50.0f));

		// Values in the formerly clipped upper bands (30..35 cm, 40..50 cm) and lower band (2..3 cm) must be preserved
		{
			VRConfig edgeHi{};
			std::istringstream iss("UseTipDistance=34.5\nUseTouchRadius=48.0\n");
			VRConfigUtil::ParseConfigStream(iss, edgeHi);
			CHECK(Near(edgeHi.useTipDistanceCm, 34.5f));
			CHECK(Near(edgeHi.useTouchRadiusCm, 48.0f));

			VRConfig edgeLo{};
			std::istringstream issLo("UseTipDistance=1.5\nUseTouchRadius=2.5\n");
			VRConfigUtil::ParseConfigStream(issLo, edgeLo);
			CHECK(Near(edgeLo.useTipDistanceCm, 1.5f));
			CHECK(Near(edgeLo.useTouchRadiusCm, 2.5f));
		}

		// Out-of-range values clamp strictly to VRConfigBounds
		{
			VRConfig clampLo{};
			std::istringstream iss("UseTipDistance=0.0\nUseTouchRadius=0.5\n");
			VRConfigUtil::ParseConfigStream(iss, clampLo);
			CHECK(Near(clampLo.useTipDistanceCm, VRConfigBounds::kUseTipDistanceMinCm));
			CHECK(Near(clampLo.useTouchRadiusCm, VRConfigBounds::kUseTouchRadiusMinCm));

			VRConfig clampHi{};
			std::istringstream issHi("UseTipDistance=99.0\nUseTouchRadius=99.0\n");
			VRConfigUtil::ParseConfigStream(issHi, clampHi);
			CHECK(Near(clampHi.useTipDistanceCm, VRConfigBounds::kUseTipDistanceMaxCm));
			CHECK(Near(clampHi.useTouchRadiusCm, VRConfigBounds::kUseTouchRadiusMaxCm));
		}
	}

	// Regression: INFRA materialsystem.dll CMaterial vtable ABI (slot 53 = RefreshPreservingMaterialVars)
	{
		class MockMaterial final : public IMaterial
		{
		public:
			int refreshPreservingCalls = 0;
			int setFlagCalls = 0;
			int findVarCalls = 0;
			const char* GetName() const override { return "mock"; }
			const char* GetTextureGroupName() const override { return "Model textures"; }
			void* GetPreviewImageProperties(int*, int*, ImageFormat*, bool*) const override { return nullptr; }
			void* GetPreviewImage(unsigned char*, int, int, ImageFormat) const override { return nullptr; }
			int GetMappingWidth() override { return 0; }
			int GetMappingHeight() override { return 0; }
			int GetNumAnimationFrames() override { return 1; }
			bool InMaterialPage(void) override { return false; }
			void GetMaterialOffset(float*) override {}
			void GetMaterialScale(float*) override {}
			IMaterial* GetMaterialPage(void) override { return nullptr; }
			void* FindVar(const char*, bool* found, bool) override { ++findVarCalls; if (found) *found = true; return this; }
			void IncrementReferenceCount(void) override {}
			void DecrementReferenceCount(void) override {}
			int GetEnumerationID(void) const override { return 0; }
			void GetLowResColorSample(float, float, float*) const override {}
			void RecomputeStateSnapshots() override {}
			bool IsTranslucent() override { return false; }
			bool IsAlphaTested() override { return false; }
			bool IsVertexLit() override { return true; }
			uint64_t GetVertexFormat() const override { return 0; }
			bool HasProxy(void) const override { return false; }
			bool UsesEnvCubemap(void) override { return false; }
			bool NeedsTangentSpace(void) override { return false; }
			bool NeedsPowerOfTwoFrameBufferTexture(bool) override { return false; }
			bool NeedsFullFrameBufferTexture(bool) override { return false; }
			bool NeedsSoftwareSkinning(void) override { return false; }
			void AlphaModulate(float) override {}
			void ColorModulate(float, float, float) override {}
			void SetMaterialVarFlag(MaterialVarFlags_t, bool) override { ++setFlagCalls; }
			bool GetMaterialVarFlag(MaterialVarFlags_t) const override { return false; }
			void GetReflectivity(Vector&) override {}
			bool GetPropertyFlag(void) override { return false; }
			bool IsTwoSided() override { return false; }
			void SetShader(const char*) override {}
			int GetNumPasses(void) override { return 1; }
			int GetTextureMemoryBytes(void) override { return 0; }
			void Refresh() override {}
			bool NeedsLightmapBlendAlpha(void) override { return false; }
			bool NeedsSoftwareLighting(void) override { return false; }
			int ShaderParamCount() const override { return 0; }
			void** GetShaderParams(void) override { return nullptr; }
			bool IsErrorMaterial() const override { return false; }
			void SetUseFixedFunctionBakedLighting(bool) override {}
			float GetAlphaModulation() override { return 1.0f; }
			void GetColorModulation(float*, float*, float*) override {}
			bool IsTranslucentUnderModulation(float) const override { return false; }
			void* FindVarFast(char const*, unsigned int*) override { return nullptr; }
			void SetShaderAndParams(void) override {}
			const char* GetShaderName() const override { return "VertexLitGeneric"; }
			void DeleteIfUnreferenced() override {}
			bool IsSpriteCard() override { return false; }
			void CallBindProxy(void*) override {}
			void RefreshPreservingMaterialVars() override { ++refreshPreservingCalls; }
			bool WasReloadedFromWhitelist() override { return true; }
			int GetReferenceCount() const override { return 42; }
		};

		MockMaterial mock{};
		IMaterial* iface = &mock;
		void** vt = *reinterpret_cast<void***>(iface);

		// Verify exact binary-checked CMaterial vtable slots (materialsystem.dll RVA 0x92C5C)
		using tFindVar = void* (__thiscall*)(void*, const char*, bool*, bool);
		using tSetFlag = void(__thiscall*)(void*, MaterialVarFlags_t, bool);
		using tRefreshPreserving = void(__thiscall*)(void*);
		using tWasReloaded = bool(__thiscall*)(void*);
		using tGetRefCount = int(__thiscall*)(void*);

		bool found = false;
		CHECK(reinterpret_cast<tFindVar>(vt[11])(iface, "$flags", &found, false) == &mock && found);
		CHECK(mock.findVarCalls == 1);
		reinterpret_cast<tSetFlag>(vt[29])(iface, MATERIAL_VAR_NO_DRAW, false);
		CHECK(mock.setFlagCalls == 1);
		reinterpret_cast<tRefreshPreserving>(vt[53])(iface);
		CHECK(mock.refreshPreservingCalls == 1);
		CHECK(reinterpret_cast<tWasReloaded>(vt[54])(iface) == true);
		CHECK(reinterpret_cast<tGetRefCount>(vt[55])(iface) == 42);
	}

	// Regression: in-game 3D phone C_VGuiScreen matching (must not depend on IPanel::PaintTraverse)
	{
		// Exact "infra_phone" panel identity matches even before m_PhoneEquipped updates on the first frame
		CHECK(SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  true,  450, 750));
		CHECK(SourceEntities::IsInGamePhoneVGuiScreenMatch(false, true,  450, 750));
		CHECK(SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  true,  320, 480));
		// Equipped 450x750 fallback handles sub-screen/panel transitions without hijacking world monitors
		CHECK(SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  false, 450, 750));
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(false, false, 450, 750));
		// Non-phone world screens (CCTV / terminals / camera LCD) must never match
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  false, 700, 510));
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  false, 1024, 768));
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(false, false, 700, 510));
		// Degenerate dimensions must always be rejected
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  true,  0,   750));
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  true,  450, 0));
		CHECK(!SourceEntities::IsInGamePhoneVGuiScreenMatch(true,  true,  -1,  750));
	}

	// Regression: separated belt height calibration (L3+R3 0.8s) vs independent opposite-hand calibration (Grip+A/X 1.0s)
	{
		constexpr float cmUnits = 0.01f * 43.2f;
		constexpr float setupZ = 128.0f;

		// 1. Pitch-invariant upright belt reference & exact roundtrip drop calculation
		VRCalibration::BeltAnchorRefState ref{};
		const Vector uprightEye(0.0f, 0.0f, setupZ);
		const float refUpright = VRCalibration::ComputeBeltReferenceWorldZ(
			ref, setupZ, uprightEye, Vector(1.0f, 0.0f, 0.0f), Vector(0.0f, 0.0f, 1.0f), 0.0f, cmUnits, true);
		CHECK(ref.hasRefHeadZ);
		CHECK(Near(refUpright, setupZ, 1e-3f));

		// Looking down 45 deg and dipping head slightly must preserve upright belt reference Z (prevents belt sitting too high)
		const float sin45 = 0.70710678f;
		const Vector lookingDownEye(0.0f, 0.0f, setupZ - 8.0f * cmUnits);
		const float refLookingDown = VRCalibration::ComputeBeltReferenceWorldZ(
			ref, setupZ, lookingDownEye, Vector(sin45, 0.0f, -sin45), Vector(sin45, 0.0f, sin45), 45.0f, cmUnits, false);
		CHECK(Near(refLookingDown, setupZ, 1e-3f));

		// Calibrating with both hands averages left/right and rounds to 0.5 cm; rendered belt Z matches target hand Z
		float dropCm = 0.0f;
		const float leftZ  = setupZ - 76.0f * cmUnits;
		const float rightZ = setupZ - 80.0f * cmUnits;
		CHECK(VRCalibration::ComputeCalibratedBeltDropCm(refLookingDown, true, leftZ, true, rightZ, cmUnits, dropCm));
		CHECK(Near(dropCm, 78.0f, 1e-3f));
		CHECK(Near(refLookingDown - dropCm * cmUnits, 0.5f * (leftZ + rightZ), 1e-3f));

		// Single valid hand fallback works when opposite controller loses tracking
		CHECK(VRCalibration::ComputeCalibratedBeltDropCm(refLookingDown, false, 0.0f, true, setupZ - 73.24f * cmUnits, cmUnits, dropCm));
		CHECK(Near(dropCm, 73.0f, 1e-3f));

		// Out-of-range (hands raised near face < 25 cm, or > 125 cm, or NaN) rejected without clobbering dropCm
		const float prevDrop = dropCm;
		CHECK(!VRCalibration::ComputeCalibratedBeltDropCm(refLookingDown, true, setupZ - 10.0f * cmUnits, true, setupZ - 12.0f * cmUnits, cmUnits, dropCm));
		CHECK(!VRCalibration::ComputeCalibratedBeltDropCm(refLookingDown, true, setupZ - 140.0f * cmUnits, false, 0.0f, cmUnits, dropCm));
		CHECK(!VRCalibration::ComputeCalibratedBeltDropCm(refLookingDown, true, std::numeric_limits<float>::quiet_NaN(), false, 0.0f, cmUnits, dropCm));
		CHECK(Near(dropCm, prevDrop, 1e-4f));

		// 2. Short tap L3+R3 (150 ms) triggers recenter only and suppresses standalone L3/R3
		VRCalibration::CalibrationInputState st{};
		auto ev = VRCalibration::StepCalibrationInput(st, 150.0f, true, true, false, false, false, false, false, false);
		CHECK(!ev.triggerRecenter && !ev.triggerBeltCalibrate && !ev.activeHandCalibration);
		CHECK(ev.suppressLeftStickStandalone && ev.suppressRightStickStandalone);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, false, false, false, false, false);
		CHECK(ev.triggerRecenter && !ev.triggerBeltCalibrate && !ev.activeHandCalibration);
		CHECK(ev.suppressLeftStickStandalone && ev.suppressRightStickStandalone);

		// 3. Hold L3+R3 (800 ms) EVEN WITH BOTH GRIPS SQUEEZED (Index Knuckles) calibrates belt ONLY,
		//    never starts hand calibration.
		st = {};
		ev = VRCalibration::StepCalibrationInput(st, 400.0f, true, true, true, true, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && !ev.startedLeftHandCal && !ev.startedRightHandCal && !ev.activeHandCalibration);
		ev = VRCalibration::StepCalibrationInput(st, 400.0f, true, true, true, true, false, false, false, false);
		CHECK(ev.triggerBeltCalibrate && !ev.startedLeftHandCal && !ev.startedRightHandCal && !ev.activeHandCalibration);
		CHECK(ev.suppressLeftStickStandalone && ev.suppressRightStickStandalone);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, false, false, false, false, false);
		CHECK(!st.leftRequireStickRelease && !st.rightRequireStickRelease);

		// 4. Opposite-hand Right Hand calibration: hold Left Grip + Left A (1000 ms) -> enters calModeRight
		//    and freezes Right Hand immediately; releasing Left A unfreezes while keeping calModeRight active
		//    as long as Left Grip remains held; pressing Left A again immediately re-freezes without wait;
		//    pressing Right A does NOT interfere; releasing Left Grip finishes & saves immediately.
		st = {};
		ev = VRCalibration::StepCalibrationInput(st, 600.0f, false, false, true, false, true, false, false, false);
		CHECK(!ev.startedRightHandCal && !ev.activeHandCalibration && ev.holdingCalChordLeft);
		ev = VRCalibration::StepCalibrationInput(st, 400.0f, false, false, true, false, true, false, false, false);
		CHECK(ev.startedRightHandCal && !ev.startedLeftHandCal && st.calModeRight && !st.calModeLeft);
		CHECK(ev.activeHandCalibration && st.freezingRight && ev.freezeRightStarted);
		// Release Left A while keeping Left Grip held -> unfreezes live while calModeRight stays active!
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, true, false, false, false, false, false);
		CHECK(st.calModeRight && ev.activeHandCalibration && !st.freezingRight && ev.freezeRightEnded && !ev.finishedRightHandCal);
		// Brushing Right A while aligning the Right hand must NOT accidentally freeze Right hand
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, true, false, false, true, false, false);
		CHECK(st.calModeRight && !st.freezingRight && !ev.freezeRightStarted);
		// Press Left A again while still holding Left Grip -> immediately re-freezes without another 1s wait
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, true, false, true, false, false, false);
		CHECK(st.calModeRight && st.freezingRight && ev.freezeRightStarted && !ev.startedRightHandCal);
		// Pressing L3+R3 while in hand calibration mode must NOT trigger belt cal
		ev = VRCalibration::StepCalibrationInput(st, 900.0f, true, true, true, false, true, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && st.calModeRight && st.freezingRight);
		// Release Left A, then release Left Grip -> finishes & saves immediately ONLY on Grip release
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, true, false, false, false, false, false);
		CHECK(st.calModeRight && !st.freezingRight && ev.freezeRightEnded && !ev.finishedRightHandCal);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, false, false, false, false, false);
		CHECK(ev.finishedRightHandCal && !st.calModeRight && !st.freezingRight && !ev.activeHandCalibration);

		// 5. Opposite-hand Left Hand calibration: Right Grip + Right A (1000 ms) freezes Left Hand,
		//    stays active on Right A release while Right Grip stays held, finishes on Right Grip release
		//    (even if Right A is still held), and respects rightBlocked (holding prop/battery in right hand).
		st = {};
		ev = VRCalibration::StepCalibrationInput(st, 1100.0f, false, false, false, true, false, true, false, true);
		CHECK(!ev.startedLeftHandCal && !st.calModeLeft);
		ev = VRCalibration::StepCalibrationInput(st, 1000.0f, false, false, false, true, false, true, false, false);
		CHECK(ev.startedLeftHandCal && st.calModeLeft && !st.calModeRight && st.freezingLeft && ev.freezeLeftStarted);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, true, false, false, false, false);
		CHECK(st.calModeLeft && ev.activeHandCalibration && !st.freezingLeft && ev.freezeLeftEnded && !ev.finishedLeftHandCal);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, true, false, true, false, false);
		CHECK(st.calModeLeft && st.freezingLeft && ev.freezeLeftStarted);
		// Release Right Grip while Right A is still held -> exits immediately & cleanly
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, false, false, true, false, false);
		CHECK(ev.finishedLeftHandCal && !st.calModeLeft && !st.freezingLeft && !ev.activeHandCalibration);

		// 6. Quick R3 tap (100 ms) while gripping RightGrip (Index) must NOT suppress standalone R3 (Camera Flash)
		st = {};
		ev = VRCalibration::StepCalibrationInput(st, 100.0f, false, true, false, true, false, false, false, false);
		CHECK(!ev.startedRightHandCal && !ev.suppressRightStickStandalone);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, true, false, false, false, false);
		CHECK(!ev.suppressRightStickStandalone && !ev.activeHandCalibration);
	}
}

static void TestR9Regressions()
{
	const float qNaN = std::numeric_limits<float>::quiet_NaN();
	const float posInf = std::numeric_limits<float>::infinity();
	const float negInf = -std::numeric_limits<float>::infinity();

	// R9-35: edict_t layout stride must match INFRA's verified 0x10-byte CGlobalVarsBase::pEdicts stride
	static_assert(sizeof(edict_t) == 0x10u, "edict_t size mismatch");
	CHECK(sizeof(edict_t) == 0x10u);

	// R9-40: ParseSpatialAudioMode coverage (all aliases & unknown fallback)
	CHECK(VRConfigUtil::ParseSpatialAudioMode("steam_audio") == SpatialAudioMode::SteamAudio);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("STEAM_AUDIO") == SpatialAudioMode::SteamAudio);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("native") == SpatialAudioMode::Native);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("NATIVE") == SpatialAudioMode::Native);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("off") == SpatialAudioMode::Native);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("  DiSaBlEd  ") == SpatialAudioMode::Native);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("") == SpatialAudioMode::SteamAudio);
	CHECK(VRConfigUtil::ParseSpatialAudioMode("unknown_mode") == SpatialAudioMode::SteamAudio);
	CHECK(std::strcmp(VRConfigUtil::SpatialAudioModeToString(SpatialAudioMode::SteamAudio), "steam_audio") == 0);
	CHECK(std::strcmp(VRConfigUtil::SpatialAudioModeToString(SpatialAudioMode::Native), "native") == 0);

	// R9-37 & R9-40: ComputeProjectionBounds rejects NaN, +/-Inf, inverted frusta, and extreme tan values
	{
		vr::VRTextureBounds_t bounds[2]{};
		float tanX = 0.0f, tanY = 0.0f;
		// Valid symmetric OpenVR frustum (l_left < l_right, l_top < l_bottom)
		CHECK(VR::ComputeProjectionBounds(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(bounds[0].uMin >= 0.0f && bounds[0].uMax <= 1.0f && bounds[0].uMin < bounds[0].uMax);
		CHECK(bounds[0].vMin >= 0.0f && bounds[0].vMax <= 1.0f && bounds[0].vMin < bounds[0].vMax);
		CHECK(bounds[1].uMin >= 0.0f && bounds[1].uMax <= 1.0f && bounds[1].uMin < bounds[1].uMax);
		CHECK(bounds[1].vMin >= 0.0f && bounds[1].vMax <= 1.0f && bounds[1].vMin < bounds[1].vMax);
		// Non-finite inputs
		CHECK(!VR::ComputeProjectionBounds(qNaN, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(!VR::ComputeProjectionBounds(negInf, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(!VR::ComputeProjectionBounds(-1.0f, posInf, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		// Inverted left >= right or top >= bottom or zero span
		CHECK(!VR::ComputeProjectionBounds(1.0f, -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(!VR::ComputeProjectionBounds(0.5f, 0.5f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(!VR::ComputeProjectionBounds(-1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(!VR::ComputeProjectionBounds(-1.0f, 1.0f, 0.0f, 0.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		// Extreme tangent magnitude (>= 100.0)
		CHECK(!VR::ComputeProjectionBounds(-120.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
		CHECK(!VR::ComputeProjectionBounds(-1.0f, 1.0f, -1.0f, 105.0f, -1.0f, 1.0f, -1.0f, 1.0f, bounds, tanX, tanY));
	}

	// R9-14 & R9-40: Calibration edge cases (NaN/negative dt, simultaneous opposite clutches ignored, BeltAnchorRef NaN rejection)
	{
		VRCalibration::CalibrationInputState st{};
		// NaN, negative, and +Inf dt must clamp to 0 and never advance timers or produce NaN
		auto ev = VRCalibration::StepCalibrationInput(st, qNaN, true, true, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && st.stickChordHoldMs == 0.0f);
		ev = VRCalibration::StepCalibrationInput(st, -500.0f, true, true, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && st.stickChordHoldMs == 0.0f);
		ev = VRCalibration::StepCalibrationInput(st, posInf, true, true, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && st.stickChordHoldMs == 0.0f);

		// Holding BOTH hands' Grip+A simultaneously must not activate either hand's calibration mode
		st = {};
		ev = VRCalibration::StepCalibrationInput(st, 1200.0f, false, false, true, true, true, true, false, false);
		CHECK(!ev.startedLeftHandCal && !ev.startedRightHandCal && !ev.activeHandCalibration);
		// Once in calModeRight (Left Grip+A), Right Hand freezes immediately and squeezing Right Grip+A does not switch modes
		ev = VRCalibration::StepCalibrationInput(st, 1000.0f, false, false, true, false, true, false, false, false);
		CHECK(ev.startedRightHandCal && st.calModeRight && st.freezingRight && ev.freezeRightStarted);
		ev = VRCalibration::StepCalibrationInput(st, 1200.0f, false, false, true, true, true, true, false, false);
		CHECK(st.calModeRight && !st.calModeLeft && !ev.startedLeftHandCal);
		ev = VRCalibration::StepCalibrationInput(st, 16.0f, false, false, false, false, false, false, false, false);
		CHECK(ev.finishedRightHandCal && !st.calModeRight && !st.freezingRight && !ev.activeHandCalibration);

		// ComputeBeltReferenceWorldZ must NEVER poison refHeadRelZ with NaN/Inf
		VRCalibration::BeltAnchorRefState ref{};
		const Vector fwd(1.0f, 0.0f, 0.0f);
		const Vector up(0.0f, 0.0f, 1.0f);
		const float badZ = VRCalibration::ComputeBeltReferenceWorldZ(ref, 10.0f, Vector(0.0f, 0.0f, qNaN), fwd, up, 0.0f, 0.432f);
		CHECK(!ref.hasRefHeadZ && std::isfinite(badZ));
		const float goodZ = VRCalibration::ComputeBeltReferenceWorldZ(ref, 10.0f, Vector(0.0f, 0.0f, 70.0f), fwd, up, 0.0f, 0.432f);
		CHECK(ref.hasRefHeadZ && std::fabs(ref.refHeadRelZ - 60.0f) < 1e-3f && std::fabs(goodZ - 70.0f) < 1e-3f);
		// Subsequent NaN head Z must preserve prior valid refHeadRelZ instead of poisoning it
		const float afterBad = VRCalibration::ComputeBeltReferenceWorldZ(ref, 10.0f, Vector(0.0f, 0.0f, qNaN), fwd, up, 0.0f, 0.432f);
		CHECK(ref.hasRefHeadZ && std::fabs(ref.refHeadRelZ - 60.0f) < 1e-3f && std::fabs(afterBad - 70.0f) < 1e-3f);
	}

	// R9-08: Monotonic cross-thread IsTickExpired must treat pod.tickMs >= nowMs as fresh (age 0), never expired
	{
		CHECK(!VRHandsInternal::IsTickExpired(1000ULL, 1016ULL, 250ULL)); // writer ahead by 1 Windows tick
		CHECK(!VRHandsInternal::IsTickExpired(1000ULL, 1000ULL, 250ULL));
		CHECK(!VRHandsInternal::IsTickExpired(1250ULL, 1000ULL, 250ULL));
		CHECK(VRHandsInternal::IsTickExpired(1251ULL, 1000ULL, 250ULL));
		CHECK(!VRHandsInternal::IsTickExpired(9999ULL, 1000ULL, 0ULL));   // maxAgeMs == 0 disables expiry
	}

	// R9-24: HandEntityClassCache 1024-slot hash table handles 256 unique entities in O(1) without eviction
	{
		VRHandsInternal::HandEntityClassCache cache{};
		for (uintptr_t i = 1; i <= 256; ++i)
		{
			auto* fakeEnt = reinterpret_cast<IHandleEntity*>(0x100000u + i * 0x180u);
			const auto cls = (i % 3 == 0)
				? VRHandsInternal::HandTraceEntityClass::AlwaysIgnore
				: ((i % 3 == 1) ? VRHandsInternal::HandTraceEntityClass::PhysicsProp : VRHandsInternal::HandTraceEntityClass::AlwaysSolid);
			cache.Insert(fakeEnt, cls);
		}
		int hits = 0;
		for (uintptr_t i = 1; i <= 256; ++i)
		{
			auto* fakeEnt = reinterpret_cast<IHandleEntity*>(0x100000u + i * 0x180u);
			VRHandsInternal::HandTraceEntityClass got{};
			const auto expected = (i % 3 == 0)
				? VRHandsInternal::HandTraceEntityClass::AlwaysIgnore
				: ((i % 3 == 1) ? VRHandsInternal::HandTraceEntityClass::PhysicsProp : VRHandsInternal::HandTraceEntityClass::AlwaysSolid);
			if (cache.Lookup(fakeEnt, got) && got == expected)
				++hits;
		}
		CHECK(hits == 256);
	}

	// R9-18: SafePatchSite restoreOnDestruct=false and Disarm() suppress unsafe destructor restore
	{
		auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
		CHECK(page != nullptr);
		if (page)
		{
			const uint8_t expected[4] = { 0x90u, 0x90u, 0x90u, 0x90u };
			const uint8_t replacement[4] = { 0x66u, 0x90u, 0x66u, 0x90u };
			std::memcpy(page, expected, 4u);
			DWORD oldProt = 0;
			CHECK(VirtualProtect(page, 4096u, PAGE_EXECUTE_READ, &oldProt) != FALSE);

			{
				SafePatchSite site(false);
				CHECK(site.Apply(page, replacement, 4u, expected, "TestR9NoDestruct", false));
				CHECK(page[0] == 0x66u && page[1] == 0x90u);
			}
			// restoreOnDestruct == false must leave bytes intact on destructor
			CHECK(page[0] == 0x66u && page[1] == 0x90u);

			// Reset buffer and test Disarm() on a restoreOnDestruct=true site
			CHECK(VirtualProtect(page, 4096u, PAGE_READWRITE, &oldProt) != FALSE);
			std::memcpy(page, expected, 4u);
			CHECK(VirtualProtect(page, 4096u, PAGE_EXECUTE_READ, &oldProt) != FALSE);
			{
				SafePatchSite site(true);
				CHECK(site.Apply(page, replacement, 4u, expected, "TestR9Disarm", false));
				site.Disarm();
			}
			CHECK(page[0] == 0x66u && page[1] == 0x90u);

			// Also verify default restoreOnDestruct=true restores cleanly when NOT disarmed
			CHECK(VirtualProtect(page, 4096u, PAGE_READWRITE, &oldProt) != FALSE);
			std::memcpy(page, expected, 4u);
			CHECK(VirtualProtect(page, 4096u, PAGE_EXECUTE_READ, &oldProt) != FALSE);
			{
				SafePatchSite site(true);
				CHECK(site.Apply(page, replacement, 4u, expected, "TestR9Restore", false));
				CHECK(page[0] == 0x66u && page[1] == 0x90u);
			}
			CHECK(page[0] == 0x90u && page[1] == 0x90u);

			VirtualFree(page, 0, MEM_RELEASE);
		}
	}
}

static void TestR10Regressions()
{
	// R10-C7: SweepSphereAgainstLocalOBB must return miss (2.0f) for inverted bounds or negative padRadius
	{
		const Vector start(-5.0f, 0.0f, 0.0f);
		const Vector end(5.0f, 0.0f, 0.0f);
		const float invX = VRMath::SweepSphereAgainstLocalOBB(start, end, Vector(2.0f, -1.0f, -1.0f), Vector(-2.0f, 1.0f, 1.0f), 0.1f);
		CHECK(invX > 1.5f);
		const float negPad = VRMath::SweepSphereAgainstLocalOBB(start, end, Vector(-1.0f, -1.0f, -1.0f), Vector(1.0f, 1.0f, 1.0f), -0.5f);
		CHECK(negPad > 1.5f);
		const float validHit = VRMath::SweepSphereAgainstLocalOBB(start, end, Vector(-1.0f, -1.0f, -1.0f), Vector(1.0f, 1.0f, 1.0f), 0.5f);
		CHECK(validHit >= 0.0f && validHit <= 1.0f);
	}
}

static void TestR11Regressions()
{
	// R11-P1-03: SweepSphereAgainstLocalOBB must reject inverted OBBs BEFORE adding padRadius and guard float overflow
	{
		const Vector start(0.0f, 0.0f, 0.0f);
		const Vector end(1.0f, 0.0f, 0.0f);
		const float paddedInverted = VRMath::SweepSphereAgainstLocalOBB(
			start, end, Vector(1.0f, 1.0f, 1.0f), Vector(-1.0f, -1.0f, -1.0f), 2.0f);
		CHECK(paddedInverted > 1.5f);

		const float huge = std::numeric_limits<float>::max();
		const float overflowPad = VRMath::SweepSphereAgainstLocalOBB(
			Vector(0.0f, 0.0f, 0.0f), Vector(1.0f, 0.0f, 0.0f),
			Vector(-huge, -1.0f, -1.0f), Vector(huge, 1.0f, 1.0f), huge);
		CHECK(overflowPad > 1.5f);
	}

	// R11-P4-07: HandEntityClassCache::Lookup(nullptr, ...) must return false and Insert(nullptr, ...) must be a no-op
	{
		VRHandsInternal::HandEntityClassCache cache{};
		VRHandsInternal::HandTraceEntityClass cls = VRHandsInternal::HandTraceEntityClass::AlwaysSolid;
		CHECK(!cache.Lookup(nullptr, cls));
		cache.Insert(nullptr, VRHandsInternal::HandTraceEntityClass::AlwaysIgnore);
		CHECK(!cache.Lookup(nullptr, cls));

		auto* fakeEnt = reinterpret_cast<IHandleEntity*>(static_cast<uintptr_t>(0x12345678u));
		cache.Insert(fakeEnt, VRHandsInternal::HandTraceEntityClass::PhysicsProp);
		CHECK(cache.Lookup(fakeEnt, cls));
		CHECK(cls == VRHandsInternal::HandTraceEntityClass::PhysicsProp);
		CHECK(!cache.Lookup(nullptr, cls));
	}
}

static void TestHandMirrorAndCalibrationStudio()
{
	// 1. Exact forward/inverse round-trip for both Right and Left calibrated offsets
	const Vector origRPos(-4.30339f, -9.11943f, 4.75008f);
	const QAngle origRAng(88.2305f, 77.0453f, 90.2922f);
	const Vector origLPos(-16.2125f, -5.15425f, -0.233068f);
	const QAngle origLAng(57.8193f, -174.989f, -178.485f);
	const float vrScale = 43.2f;

	{
		const matrix3x4_t mwR = VRHandMirror::ComputeWristPoseInCtrlUnits(origRPos, origRAng, true, vrScale);
		Vector rtRPos{}; QAngle rtRAng{};
		VRHandMirror::SolveOffsetFromWristPoseInCtrlUnits(mwR, true, vrScale, rtRPos, rtRAng);
		const matrix3x4_t mwR2 = VRHandMirror::ComputeWristPoseInCtrlUnits(rtRPos, rtRAng, true, vrScale);
		for (int r = 0; r < 3; ++r)
			for (int c = 0; c < 4; ++c)
				CHECK(std::fabs(mwR[r][c] - mwR2[r][c]) < 1e-3f);

		const matrix3x4_t mwL = VRHandMirror::ComputeWristPoseInCtrlUnits(origLPos, origLAng, false, vrScale);
		Vector rtLPos{}; QAngle rtLAng{};
		VRHandMirror::SolveOffsetFromWristPoseInCtrlUnits(mwL, false, vrScale, rtLPos, rtLAng);
		const matrix3x4_t mwL2 = VRHandMirror::ComputeWristPoseInCtrlUnits(rtLPos, rtLAng, false, vrScale);
		for (int r = 0; r < 3; ++r)
			for (int c = 0; c < 4; ++c)
				CHECK(std::fabs(mwL[r][c] - mwL2[r][c]) < 1e-3f);
	}

	// 2. Mirror Left -> Right & Mirror Right -> Left must converge to < 0.01 cm and < 0.05 deg
	{
		Vector mirRPos{}; QAngle mirRAng{};
		VRHandMirror::MirrorLeftToRight(origLPos, origLAng, vrScale, mirRPos, mirRAng);
		const auto mLR = VRHandMirror::ComputeHandSymmetryMetrics(mirRPos, mirRAng, origLPos, origLAng, vrScale);
		CHECK(mLR.deltaPosTotalCm < 0.01f);
		CHECK(mLR.deltaAngTotalDeg < 0.05f);

		Vector mirLPos{}; QAngle mirLAng{};
		VRHandMirror::MirrorRightToLeft(origRPos, origRAng, vrScale, mirLPos, mirLAng);
		const auto mRL = VRHandMirror::ComputeHandSymmetryMetrics(origRPos, origRAng, mirLPos, mirLAng, vrScale);
		CHECK(mRL.deltaPosTotalCm < 0.01f);
		CHECK(mRL.deltaAngTotalDeg < 0.05f);

		// Mirroring R -> L -> R must recover the exact Right wrist pose
		Vector backRPos{}; QAngle backRAng{};
		VRHandMirror::MirrorLeftToRight(mirLPos, mirLAng, vrScale, backRPos, backRAng);
		const matrix3x4_t mwOrig = VRHandMirror::ComputeWristPoseInCtrlUnits(origRPos, origRAng, true, vrScale);
		const matrix3x4_t mwBack = VRHandMirror::ComputeWristPoseInCtrlUnits(backRPos, backRAng, true, vrScale);
		for (int r = 0; r < 3; ++r)
			for (int c = 0; c < 4; ++c)
				CHECK(std::fabs(mwOrig[r][c] - mwBack[r][c]) < 2e-3f);
	}

	// 3. Symmetrize 50/50 converges to exact symmetry AND is idempotent
	{
		const auto before = VRHandMirror::ComputeHandSymmetryMetrics(origRPos, origRAng, origLPos, origLAng, vrScale);
		CHECK(before.deltaPosTotalCm > 0.5f && before.deltaAngTotalDeg > 1.0f);

		Vector symRPos{}, symLPos{}; QAngle symRAng{}, symLAng{};
		VRHandMirror::SymmetrizeAverage5050(origRPos, origRAng, origLPos, origLAng, vrScale, symRPos, symRAng, symLPos, symLAng);
		const auto after = VRHandMirror::ComputeHandSymmetryMetrics(symRPos, symRAng, symLPos, symLAng, vrScale);
		CHECK(after.deltaPosTotalCm < 0.01f);
		CHECK(after.deltaAngTotalDeg < 0.05f);

		// Midpoint position must be halfway between original R and mirrored L
		const Vector expectedMid = (before.rightCtrlCm + before.leftMirroredCtrlCm) * 0.5f;
		CHECK(VRMath::Len3(after.rightCtrlCm - expectedMid) < 0.02f);

		// Idempotence check
		Vector sym2RPos{}, sym2LPos{}; QAngle sym2RAng{}, sym2LAng{};
		VRHandMirror::SymmetrizeAverage5050(symRPos, symRAng, symLPos, symLAng, vrScale, sym2RPos, sym2RAng, sym2LPos, sym2LAng);
		CHECK(VRMath::Len3(sym2RPos - symRPos) < 0.01f);
		CHECK(VRMath::Len3(sym2LPos - symLPos) < 0.01f);
	}

	// 4. Cm & degree formatting (NaN-safe)
	{
		CHECK(VRHandMirror::FormatCm(2.54f) == "2.54 cm");
		CHECK(VRHandMirror::FormatCm(-1.25f, true) == "-1.25 cm");
		CHECK(VRHandMirror::FormatCm(std::numeric_limits<float>::quiet_NaN()) == "0.00 cm");
		CHECK(VRHandMirror::FormatDegrees(12.5f) == "12.5\xC2\xB0");
		CHECK(VRHandMirror::FormatDegrees(std::numeric_limits<float>::quiet_NaN()) == "0.0\xC2\xB0");
	}

	// 5. Studio UI button geometry: inside [0,1], strictly non-overlapping, hit-test matches each button
	{
		const auto& btns = VRHandMirror::kStudioButtons;
		for (size_t i = 0; i < btns.size(); ++i)
		{
			CHECK(btns[i].u0 >= 0.0f && btns[i].u1 <= 1.0f && btns[i].u0 < btns[i].u1);
			CHECK(btns[i].v0 >= 0.0f && btns[i].v1 <= 1.0f && btns[i].v0 < btns[i].v1);
			const float cu = 0.5f * (btns[i].u0 + btns[i].u1);
			const float cv = 0.5f * (btns[i].v0 + btns[i].v1);
			CHECK(VRHandMirror::HitTestStudioButton(cu, cv) == btns[i].action);

			for (size_t j = i + 1; j < btns.size(); ++j)
			{
				const bool overlapX = (btns[i].u0 < btns[j].u1) && (btns[j].u0 < btns[i].u1);
				const bool overlapY = (btns[i].v0 < btns[j].v1) && (btns[j].v0 < btns[i].v1);
				CHECK(!(overlapX && overlapY));
			}
		}
		CHECK(VRHandMirror::HitTestStudioButton(std::numeric_limits<float>::quiet_NaN(), 0.5f) == VRHandMirror::StudioAction::None);

		// 6. Analytic 3D ray-quad intersection hits every Studio button accurately from the front, rejects back/miss rays.
		const Vector quadCenter(0.0f, 1.50f, -0.92f);
		const Vector quadRight (1.0f, 0.0f,   0.0f);
		const Vector quadUp    (0.0f, 1.0f,   0.0f);
		const Vector quadNormal(0.0f, 0.0f,   1.0f);
		constexpr float kW = 0.72f;
		constexpr float kH = 0.45f;
		const Vector rayOrigin(0.10f, 1.35f, -0.35f);

		for (const auto& b : btns)
		{
			const float cu = 0.5f * (b.u0 + b.u1);
			const float cv = 0.5f * (b.v0 + b.v1);
			const Vector targetPt = quadCenter
				+ (quadRight * ((cu - 0.5f) * kW))
				+ (quadUp    * ((0.5f - cv) * kH));
			const Vector dir = VRMath::NormalizeSafe(targetPt - rayOrigin, Vector(0.0f, 0.0f, -1.0f));

			VRHandMirror::OverlayQuadHit hit{};
			CHECK(VRHandMirror::IntersectRayWithOverlayQuad(
				rayOrigin, dir, quadCenter, quadRight, quadUp, quadNormal, kW, kH, hit));
			CHECK(std::fabs(hit.u - cu) < 1e-4f);
			CHECK(std::fabs(hit.vTopDown - cv) < 1e-4f);
			CHECK(VRHandMirror::HitTestStudioButton(hit.u, hit.vTopDown) == b.action);
		}

		// Ray approaching from behind the panel must be rejected.
		VRHandMirror::OverlayQuadHit badHit{};
		CHECK(!VRHandMirror::IntersectRayWithOverlayQuad(
			Vector(0.0f, 1.50f, -1.50f), Vector(0.0f, 0.0f, 1.0f),
			quadCenter, quadRight, quadUp, quadNormal, kW, kH, badHit));
		// Ray missing the panel to the right must be rejected.
		CHECK(!VRHandMirror::IntersectRayWithOverlayQuad(
			Vector(0.80f, 1.50f, -0.35f), Vector(0.0f, 0.0f, -1.0f),
			quadCenter, quadRight, quadUp, quadNormal, kW, kH, badHit));

		// CR-38: NaN/+Inf width/height/origin/dir must be rejected and non-unit dir normalized accurately.
		const float kNaN = std::numeric_limits<float>::quiet_NaN();
		const float kInf = std::numeric_limits<float>::infinity();
		CHECK(!VRHandMirror::IntersectRayWithOverlayQuad(
			rayOrigin, Vector(0.0f, 0.0f, -1.0f), quadCenter, quadRight, quadUp, quadNormal, kInf, kH, badHit));
		CHECK(!VRHandMirror::IntersectRayWithOverlayQuad(
			rayOrigin, Vector(0.0f, 0.0f, -1.0f), quadCenter, quadRight, quadUp, quadNormal, kW, kNaN, badHit));
		CHECK(!VRHandMirror::IntersectRayWithOverlayQuad(
			rayOrigin, Vector(0.0f, 0.0f, 0.0f), quadCenter, quadRight, quadUp, quadNormal, kW, kH, badHit));
		VRHandMirror::OverlayQuadHit nonUnitHit{};
		CHECK(VRHandMirror::IntersectRayWithOverlayQuad(
			Vector(0.0f, 1.50f, -0.35f), Vector(0.0f, 0.0f, -5.0f),
			quadCenter, quadRight, quadUp, quadNormal, kW, kH, nonUnitHit));
		CHECK(Near(nonUnitHit.u, 0.5f, 1e-4f) && Near(nonUnitHit.vTopDown, 0.5f, 1e-4f));
	}

	// 7. CR-02 / CR-03 / CR-06 / CR-38 / CR-44: v_phone vs fallback v_camera/v_light rigs,
	//    LeftHanded=true symmetry, BareHandPitch/YawOffsetDeg, controller-space angle delta,
	//    Mat3ToQuat 4 branches, antipodal QuatSlerp, and SafeScale boundary.
	{
		// SafeScale accepts exact min/max boundaries (5.0 / 200.0) and rejects out-of-range/NaN/+Inf
		CHECK(Near(VRHandMirror::SafeScale(5.0f), 5.0f, 1e-4f));
		CHECK(Near(VRHandMirror::SafeScale(200.0f), 200.0f, 1e-4f));
		CHECK(Near(VRHandMirror::SafeScale(4.99f), 43.2f, 1e-4f));
		CHECK(Near(VRHandMirror::SafeScale(std::numeric_limits<float>::quiet_NaN()), 43.2f, 1e-4f));
		CHECK(Near(VRHandMirror::SafeScale(std::numeric_limits<float>::infinity()), 43.2f, 1e-4f));

		// Fallback v_camera/v_light rig (usePhoneBareRig = false) vs default v_phone rig (usePhoneBareRig = true)
		Vector phoneMirRPos{}, camMirRPos{};
		QAngle phoneMirRAng{}, camMirRAng{};
		VRHandMirror::MirrorLeftToRight(origLPos, origLAng, vrScale, phoneMirRPos, phoneMirRAng, true);
		VRHandMirror::MirrorLeftToRight(origLPos, origLAng, vrScale, camMirRPos, camMirRAng, false);
		const auto mPhone = VRHandMirror::ComputeHandSymmetryMetrics(phoneMirRPos, phoneMirRAng, origLPos, origLAng, vrScale, true, false);
		const auto mCam   = VRHandMirror::ComputeHandSymmetryMetrics(camMirRPos,   camMirRAng,   origLPos, origLAng, vrScale, false, false);
		CHECK(mPhone.deltaPosTotalCm < 0.01f && mPhone.deltaAngTotalDeg < 0.05f);
		CHECK(mCam.deltaPosTotalCm < 0.01f && mCam.deltaAngTotalDeg < 0.05f);
		// Cross-checking phone-mirrored offsets against fallback rig exposes the ~6.2 deg Kabsch difference
		const auto mCross = VRHandMirror::ComputeHandSymmetryMetrics(phoneMirRPos, phoneMirRAng, origLPos, origLAng, vrScale, false, false);
		CHECK(mCross.deltaAngTotalDeg > 5.0f);

		// LeftHanded=true symmetry consistency (physical Right = mirrored vm1, physical Left = mirrored vm0)
		const auto mLeftHandedSym = VRHandMirror::ComputeHandSymmetryMetrics(
			phoneMirRPos, phoneMirRAng, origLPos, origLAng, vrScale, true, true);
		CHECK(mLeftHandedSym.deltaPosTotalCm < 0.01f);
		CHECK(mLeftHandedSym.deltaAngTotalDeg < 0.05f);
		const Vector liveTipR  = VRMath::TransformPoint(mLeftHandedSym.rightPoseInCtrlUnits, VRHandMirror::GetIndexTipLocal(false, true));
		const Vector ghostTipR = VRMath::TransformPoint(mLeftHandedSym.leftMirroredInRightCtrlUnits, VRHandMirror::GetIndexTipLocal(false, true));
		CHECK(VRMath::Len3(liveTipR - ghostTipR) < 0.02f);

		// BareHandPitchOffsetDeg / BareHandYawOffsetDeg symmetry round-trip
		Vector bhRPos{}, bhLPos{}; QAngle bhRAng{}, bhLAng{};
		VRHandMirror::SymmetrizeAverage5050(
			origRPos, origRAng, origLPos, origLAng, vrScale,
			bhRPos, bhRAng, bhLPos, bhLAng, true, 12.0f, -8.5f);
		const auto mBh = VRHandMirror::ComputeHandSymmetryMetrics(
			bhRPos, bhRAng, bhLPos, bhLAng, vrScale, true, false, 12.0f, -8.5f);
		CHECK(mBh.deltaPosTotalCm < 0.01f && mBh.deltaAngTotalDeg < 0.05f);

		// CR-06: Controller-space rotation delta — pure controller +10 deg yaw perturbation must show ~+10 deg deltaYawDeg
		matrix3x4_t rotYaw10{};
		VRMath::AngleMatrix(QAngle(0.0f, 10.0f, 0.0f), rotYaw10);
		matrix3x4_t perturbedR{};
		VRMath::MultiplyMatrix3x4(rotYaw10, mPhone.rightPoseInCtrlUnits, perturbedR);
		Vector pRPos{}; QAngle pRAng{};
		VRHandMirror::SolveOffsetFromWristPoseInCtrlUnits(perturbedR, true, vrScale, pRPos, pRAng);
		const auto mYaw10 = VRHandMirror::ComputeHandSymmetryMetrics(pRPos, pRAng, origLPos, origLAng, vrScale, true, false);
		CHECK(Near(mYaw10.deltaYawDeg, 10.0f, 0.25f));
		CHECK(std::fabs(mYaw10.deltaPitchDeg) < 0.25f && std::fabs(mYaw10.deltaRollDeg) < 0.25f);

		// DUP-01 / CR-38: VRMath::Mat3ToQuat all 4 diagonal branches (0 deg, 180X, 180Y, 180Z) + antipodal QuatSlerp + non-finite guard
		const matrix3x4_t mIdent(1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0);
		const matrix3x4_t mRotX (1, 0, 0, 0,  0,-1, 0, 0,  0, 0,-1, 0);
		const matrix3x4_t mRotY (-1, 0, 0, 0, 0, 1, 0, 0,  0, 0,-1, 0);
		const matrix3x4_t mRotZ (-1, 0, 0, 0, 0,-1, 0, 0,  0, 0, 1, 0);
		for (const matrix3x4_t& mTest : { mIdent, mRotX, mRotY, mRotZ })
		{
			const VRMath::Quat4 q = VRMath::Mat3ToQuat(mTest);
			matrix3x4_t mBack{};
			VRMath::QuatToMat3(q, mBack);
			for (int r = 0; r < 3; ++r)
				for (int c = 0; c < 3; ++c)
					CHECK(Near(mTest[r][c], mBack[r][c], 1e-4f));
		}
		matrix3x4_t mInf = mIdent;
		mInf[0][0] = std::numeric_limits<float>::infinity();
		const VRMath::Quat4 qInf = VRMath::Mat3ToQuat(mInf);
		CHECK(Near(qInf.w, 1.0f) && Near(qInf.x, 0.0f) && Near(qInf.y, 0.0f) && Near(qInf.z, 0.0f));
		const VRMath::Quat4 qAntipodal = VRMath::QuatSlerp(VRMath::Quat4{ 1, 0, 0, 0 }, VRMath::Quat4{ -1, 0, 0, 0 }, 0.5f);
		CHECK(std::isfinite(qAntipodal.w) && std::fabs(std::fabs(qAntipodal.w) - 1.0f) < 1e-4f);
	}
}

static void TestReviewDeltaRegressions()
{
	// CR-37: StepCalibrationInput stick-release, leftBlocked, and 450..800 ms deadzone
	{
		VRCalibration::CalibrationInputState st{};
		// Trigger belt calibration once (hold L3+R3 >= 800 ms)
		auto ev = VRCalibration::StepCalibrationInput(st, 900.0f, true, true, false, false, false, false, false, false);
		CHECK(ev.triggerBeltCalibrate);
		CHECK(st.requireStickChordRelease);
		// Holding both sticks must NOT re-trigger belt calibration
		ev = VRCalibration::StepCalibrationInput(st, 900.0f, true, true, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && !ev.triggerRecenter);
		// Releasing only right stick must NOT allow left stick alone to trigger recenter until BOTH sticks release
		ev = VRCalibration::StepCalibrationInput(st, 50.0f, true, false, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && !ev.triggerRecenter);
		CHECK(st.requireStickChordRelease);
		// Releasing left stick clears chord release lock
		ev = VRCalibration::StepCalibrationInput(st, 50.0f, false, false, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && !ev.triggerRecenter);
		CHECK(!st.requireStickChordRelease);

		// 450..800 ms hold deadzone: releasing at 600 ms must neither recenter nor calibrate belt
		ev = VRCalibration::StepCalibrationInput(st, 600.0f, true, true, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && !ev.triggerRecenter);
		ev = VRCalibration::StepCalibrationInput(st, 20.0f, false, false, false, false, false, false, false, false);
		CHECK(!ev.triggerBeltCalibrate && !ev.triggerRecenter);

		// leftBlocked prevents opposite-hand Grip+A calibration chord on the left controller
		VRCalibration::CalibrationInputState stBlk{};
		ev = VRCalibration::StepCalibrationInput(stBlk, 1100.0f, false, false, true, false, true, false, true, false);
		CHECK(!ev.startedRightHandCal && !stBlk.calModeRight);
		// Unblocked left Grip+A starts right-hand calibration
		ev = VRCalibration::StepCalibrationInput(stBlk, 1100.0f, false, false, true, false, true, false, false, false);
		CHECK(ev.startedRightHandCal && stBlk.calModeRight);
	}

	// CR-43 & CR-44: Partial-axis user config preserves profile axes + BareHandPitch/YawOffsetDeg round-trip & clamping
	{
		ScopedTempDir tmpDir("infra_vr_test_partialcfg");
		const std::filesystem::path vrDir = tmpDir.path / "VR";
		std::error_code ec;
		std::filesystem::create_directories(vrDir, ec);
		{
			std::ofstream pf(vrDir / "controller_profiles.txt");
			pf << "[knuckles]\nRightHandPosOffsetX=1.25\nRightHandPosOffsetY=-2.5\nRightHandPosOffsetZ=3.75\n";
		}
		{
			std::ofstream cf(vrDir / "config.txt");
			cf << "RightHandPosOffsetZ=9.0\nBareHandPitchOffsetDeg=18.5\nBareHandYawOffsetDeg=-99.0\n";
		}
		const VRConfig loaded = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpDir.path);
		CHECK(loaded.hasRightHandPosCalibration);
		CHECK(Near(loaded.rightHandPosOffset.x, 1.25f, 1e-4f));
		CHECK(Near(loaded.rightHandPosOffset.y, -2.5f, 1e-4f));
		CHECK(Near(loaded.rightHandPosOffset.z, 9.0f, 1e-4f));
		CHECK(Near(loaded.bareHandPitchOffsetDeg, 18.5f, 1e-4f));
		CHECK(Near(loaded.bareHandYawOffsetDeg, VRConfigBounds::kBareHandAngleMinDeg, 1e-4f));

		const std::filesystem::path savedPath = tmpDir.path / "saved.txt";
		CHECK(VRConfigUtil::SaveConfigToFile(savedPath, loaded));
		VRConfig reloaded{};
		{
			std::ifstream in(savedPath);
			VRConfigUtil::ParseConfigStream(in, reloaded);
		}
		CHECK(Near(reloaded.bareHandPitchOffsetDeg, 18.5f, 1e-4f));
		CHECK(Near(reloaded.bareHandYawOffsetDeg, VRConfigBounds::kBareHandAngleMinDeg, 1e-4f));
	}

	// CR-58: CUserCmd layout (0x58 bytes) + copy/assign/Reset preserves/zeroes INFRA pad[27]
	{
		static_assert(sizeof(CUserCmd) == 0x58, "INFRA CUserCmd ABI size mismatch");
		CUserCmd a{};
		a.command_number = 77;
		a.buttons = IN_USE;
		a.pad[0] = 0x11;
		a.pad[12] = 0x5A;
		a.pad[26] = 0x7F;
		CUserCmd b(a);
		CHECK(b.command_number == 77 && b.buttons == IN_USE);
		CHECK(b.pad[0] == 0x11 && b.pad[12] == 0x5A && b.pad[26] == 0x7F);
		b.Reset();
		CHECK(b.command_number == 0 && b.buttons == 0);
		CHECK(b.pad[0] == 0 && b.pad[12] == 0 && b.pad[26] == 0);
	}

	// CR-61: video.txt comment containing '}' must not place inserted keys outside the block
	{
		ScopedTempDir tmpDir("infra_vr_test_videocomment");
		const std::filesystem::path cfgDir = tmpDir.path / "infra" / "cfg";
		std::error_code ec;
		std::filesystem::create_directories(cfgDir, ec);
		const std::filesystem::path videoPath = cfgDir / "video.txt";
		{
			std::ofstream vf(videoPath);
			vf << "\"VideoConfig\"\n{\n\t\"setting.fullscreen\"\t\"1\" // ignore } in comment\n}\n";
		}
		VRConfig vcfg{};
		vcfg.desktopWindowWidth = 1280;
		vcfg.desktopWindowHeight = 720;
		vcfg.antiAliasing = 4;
		CHECK(VRConfigUtil::EnsureVRWindowedVideoConfig(vcfg, tmpDir.path));
		std::string content;
		{
			std::ifstream rf(videoPath);
			std::ostringstream oss;
			oss << rf.rdbuf();
			content = oss.str();
		}
		const size_t closeBrace = content.rfind('}');
		const size_t nowinPos = content.find("\"setting.nowindowborder\"");
		CHECK(closeBrace != std::string::npos && nowinPos != std::string::npos && nowinPos < closeBrace);
	}

	// Smooth pose prediction lead (mat_queue_mode 2 framedrop jitter fix):
	// constant monotonic lead across display frequencies, clamped at 45 ms, safe on NaN/Inf/out-of-range.
	{
		const float p120 = VRMath::ComputeSmoothPosePredictionSec(1.0f / 120.0f, 0.006f);
		const float p90  = VRMath::ComputeSmoothPosePredictionSec(1.0f / 90.0f,  0.006f);
		const float p72  = VRMath::ComputeSmoothPosePredictionSec(1.0f / 72.0f,  0.008f);
		const float p60  = VRMath::ComputeSmoothPosePredictionSec(1.0f / 60.0f,  0.010f);
		CHECK(Near(p120, 0.0185f, 1e-4f));
		CHECK(Near(p90,  0.0226667f, 1e-4f));
		CHECK(Near(p72,  0.0288333f, 1e-4f));
		CHECK(Near(p60,  0.0350f, 1e-4f));
		CHECK(p120 < p90 && p90 < p72 && p72 < p60);

		// Extreme v2p clamps tightly at 45 ms to prevent IMU extrapolation overshoot
		CHECK(Near(VRMath::ComputeSmoothPosePredictionSec(1.0f / 60.0f, 0.08f), 0.045f, 1e-5f));
		// Invalid / NaN / Inf inputs fall back safely to 90 Hz / 0 v2p (= 1.5 / 90 s)
		const float expectedFallback = 1.5f / 90.0f;
		CHECK(Near(VRMath::ComputeSmoothPosePredictionSec(0.0f, -1.0f), expectedFallback, 1e-5f));
		CHECK(Near(VRMath::ComputeSmoothPosePredictionSec(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()), expectedFallback, 1e-5f));
		CHECK(Near(VRMath::ComputeSmoothPosePredictionSec(0.25f, 0.5f), expectedFallback, 1e-5f));

		// Opt-in VRPerf timer must be safe to call when file logging is disabled
		VRPerf::ScopedTimer t(VRPerf::MainThreadUpdate);
		VRPerf::RecordUs(VRPerf::Eye1RenderView, 1500ULL);
		VRPerf::MaybeLogSummary(10000ULL);
	}

	// Keypad highlight 1-frame freshness window (HudUpdate runs before RenderView increments s_RenderFrameId)
	{
		CHECK(VRMath::IsHandSelectionFreshForRender(10ULL, 10ULL));
		CHECK(VRMath::IsHandSelectionFreshForRender(10ULL, 9ULL));
		CHECK(!VRMath::IsHandSelectionFreshForRender(10ULL, 8ULL));
		CHECK(!VRMath::IsHandSelectionFreshForRender(10ULL, 11ULL));
		CHECK(VRMath::IsHandSelectionFreshForRender(1ULL, 0ULL));
		CHECK(!VRMath::IsHandSelectionFreshForRender(2ULL, 0ULL));
	}

	// Viewmodel overlay aspect resolution & fallback chain
	{
		CHECK(Near(VRMath::ResolveOverlayProjectionAspect(1.02f, 0.84f, 3006.0f, 3584.0f), 1.02f, 1e-5f));
		CHECK(Near(VRMath::ResolveOverlayProjectionAspect(0.0f,  0.98f, 3006.0f, 3584.0f), 0.98f, 1e-5f));
		CHECK(Near(VRMath::ResolveOverlayProjectionAspect(std::numeric_limits<float>::quiet_NaN(), 0.0f, 3006.0f, 3584.0f),
		           3006.0f / 3584.0f, 1e-5f));
		CHECK(Near(VRMath::ResolveOverlayProjectionAspect(-1.0f, 20.0f, 0.0f, 0.0f), 1.0f, 1e-5f));
	}

	// Index finger axial-poke stiffness (firm on keypad presses, full dorsal conformation on flat palm contact)
	{
		const float headOn = VRHandsInternal::ComputeSegmentAxialPoke(Vector(0.0f, 0.0f, 0.0f), Vector(1.0f, 0.0f, 0.0f), Vector(-1.0f, 0.0f, 0.0f));
		const float angled45 = VRHandsInternal::ComputeSegmentAxialPoke(Vector(0.0f, 0.0f, 0.0f), Vector(1.0f, 0.0f, 0.0f), Vector(-0.7071f, 0.0f, 0.7071f));
		const float parallel = VRHandsInternal::ComputeSegmentAxialPoke(Vector(0.0f, 0.0f, 0.0f), Vector(1.0f, 0.0f, 0.0f), Vector(0.0f, 0.0f, 1.0f));
		const float degenerate = VRHandsInternal::ComputeSegmentAxialPoke(Vector(1.0f, 2.0f, 3.0f), Vector(1.0f, 2.0f, 3.0f), Vector(-1.0f, 0.0f, 0.0f));
		CHECK(Near(headOn, 1.0f, 1e-4f));
		CHECK(Near(angled45, 0.7071f, 1e-3f));
		CHECK(Near(parallel, 0.0f, 1e-4f));
		CHECK(Near(degenerate, 0.0f, 1e-4f));

		CHECK(Near(VRHandsInternal::ComputeIndexAxialPokeDorsalScale(0.0f, headOn), 0.15f, 1e-4f));
		CHECK(VRHandsInternal::ComputeIndexAxialPokeDorsalScale(0.0f, angled45) < 0.25f);
		CHECK(Near(VRHandsInternal::ComputeIndexAxialPokeDorsalScale(0.0f, parallel), 1.0f, 1e-4f));
		CHECK(Near(VRHandsInternal::ComputeIndexAxialPokeDorsalScale(0.6f, headOn), 1.0f, 1e-4f));
		CHECK(Near(VRHandsInternal::ComputeIndexAxialPokeDorsalScale(std::numeric_limits<float>::quiet_NaN(), headOn), 1.0f, 1e-4f));
	}

	// Per-controller calibration isolation ([controller:knuckles] vs [controller:oculus_touch]) & scoped Reset
	{
		CHECK(VRConfigUtil::NormalizeControllerType("  Oculus_Touch ") == "oculus_touch");
		CHECK(VRConfigUtil::NormalizeControllerType("") == "default");

		{
			std::istringstream profIss("[knuckles]\nRightHandPosOffsetX=-4.7\n[default]\nRightHandPosOffsetX=0\n");
			CHECK(VRConfigUtil::HasControllerProfileSection(profIss, "knuckles"));
			profIss.clear(); profIss.seekg(0);
			CHECK(!VRConfigUtil::HasControllerProfileSection(profIss, "oculus_touch"));
			profIss.clear(); profIss.seekg(0);
			CHECK(!VRConfigUtil::HasControllerProfileSection(profIss, "default"));
		}

		const ScopedTempDir tmpGuard("infra_vr_per_ctrl_cal");
		const std::filesystem::path& tmpRoot = tmpGuard.path;
		std::error_code ec;
		std::filesystem::create_directories(tmpRoot / "VR", ec);

		{
			std::ofstream pf(tmpRoot / "VR" / "controller_profiles.txt", std::ios::trunc);
			pf << "[knuckles]\n"
			   << "RightHandPosOffsetX=-4.75\nRightHandPosOffsetY=-7.4\nRightHandPosOffsetZ=4.4\n"
			   << "LeftHandPosOffsetX=-16.25\nLeftHandPosOffsetY=-4.55\nLeftHandPosOffsetZ=-0.78\n"
			   << "[default]\n"
			   << "RightHandPosOffsetX=0\nRightHandPosOffsetY=0\nRightHandPosOffsetZ=0\n"
			   << "LeftHandPosOffsetX=0\nLeftHandPosOffsetY=0\nLeftHandPosOffsetZ=0\n";
		}

		// Save knuckles custom calibration first
		VRConfig idxCfg = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
		idxCfg.rightHandPosOffset = Vector(-3.5f, -8.0f, 3.0f);
		idxCfg.hasRightHandPosCalibration = true;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", idxCfg));

		// Switch to oculus_touch: must NOT inherit knuckles overrides, starts from [default] (0)
		VRConfig q3Cfg = VRConfigUtil::LoadFromGameDirectory("oculus_touch", tmpRoot);
		CHECK(!q3Cfg.hasRightHandPosCalibration);
		CHECK(Near(q3Cfg.rightHandPosOffset.x, 0.0f, 1e-4f));
		CHECK(q3Cfg.controllerCalibrations.count("knuckles") == 1u);

		// Calibrate oculus_touch & save: knuckles section must remain intact
		q3Cfg.rightHandPosOffset = Vector(-11.3f, -9.0f, 2.7f);
		q3Cfg.hasRightHandPosCalibration = true;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", q3Cfg));

		// Verify both controllers load independently
		const VRConfig idxReload = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
		CHECK(idxReload.hasRightHandPosCalibration);
		CHECK(Near(idxReload.rightHandPosOffset.x, -3.5f, 1e-4f));
		CHECK(idxReload.controllerCalibrations.count("oculus_touch") == 1u);

		VRConfig q3Reload = VRConfigUtil::LoadFromGameDirectory("oculus_touch", tmpRoot);
		CHECK(q3Reload.hasRightHandPosCalibration);
		CHECK(Near(q3Reload.rightHandPosOffset.x, -11.3f, 1e-4f));

		// Simulate Reset on oculus_touch only (clearing its hand flags & saving): knuckles must stay untouched!
		q3Reload.rightHandPosOffset = Vector(0.0f, 0.0f, 0.0f);
		q3Reload.hasRightHandPosCalibration = false;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", q3Reload));

		const VRConfig idxAfterQ3Reset = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
		CHECK(idxAfterQ3Reset.hasRightHandPosCalibration);
		CHECK(Near(idxAfterQ3Reset.rightHandPosOffset.x, -3.5f, 1e-4f));
		CHECK(idxAfterQ3Reset.controllerCalibrations.count("oculus_touch") == 0u);

		// Simulate Reset on knuckles: falls back cleanly to controller_profiles.txt [knuckles] project defaults
		VRConfig idxReset = idxAfterQ3Reset;
		idxReset.hasRightHandPosCalibration = false;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", idxReset));
		const VRConfig idxProjDefaults = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
		CHECK(!idxProjDefaults.hasRightHandPosCalibration);
		CHECK(Near(idxProjDefaults.rightHandPosOffset.x, -4.75f, 1e-4f));
	}

	// Regression R-01 & R-03: late controller wake preserves saved [controller:<type>] and partial per-axis inactive overrides
	{
		const ScopedTempDir tmpGuard("infra_vr_late_wake_partial");
		const std::filesystem::path& tmpRoot = tmpGuard.path;
		std::error_code ec;
		std::filesystem::create_directories(tmpRoot / "VR", ec);

		{
			std::ofstream pf(tmpRoot / "VR" / "controller_profiles.txt", std::ios::trunc);
			pf << "[knuckles]\n"
			   << "RightHandPosOffsetX=-4.75\nRightHandPosOffsetY=-7.4\nRightHandPosOffsetZ=4.4\n"
			   << "LeftHandPosOffsetX=-16.25\nLeftHandPosOffsetY=-4.55\nLeftHandPosOffsetZ=-0.78\n"
			   << "[default]\n"
			   << "RightHandPosOffsetX=0\nRightHandPosOffsetY=0\nRightHandPosOffsetZ=0\n"
			   << "LeftHandPosOffsetX=0\nLeftHandPosOffsetY=0\nLeftHandPosOffsetZ=0\n";
		}
		{
			// Manual partial per-axis override on [controller:knuckles] (only X set; Y/Z should inherit profile defaults)
			std::ofstream cf(tmpRoot / "VR" / "config.txt", std::ios::trunc);
			cf << "PlayerHeight=175\n"
			   << "[controller:knuckles]\n"
			   << "RightHandPosOffsetX=-2.5\n"
			   << "LeftHandPosOffsetX=-14.0\n"
			   << "LeftHandPosOffsetY=-3.5\n"
			   << "LeftHandPosOffsetZ=-0.25\n";
		}

		// R-03: Load as another controller ("oculus_touch") and save -> inactive [controller:knuckles] must NOT zero Y/Z
		VRConfig q3 = VRConfigUtil::LoadFromGameDirectory("oculus_touch", tmpRoot);
		q3.playerHeightCm = 180.0f;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", q3));
		const VRConfig knReload = VRConfigUtil::LoadFromGameDirectory("knuckles", tmpRoot);
		CHECK(knReload.hasRightHandPosCalibration);
		CHECK(Near(knReload.rightHandPosOffset.x, -2.5f, 1e-4f));
		CHECK(Near(knReload.rightHandPosOffset.y, -7.4f, 1e-4f));
		CHECK(Near(knReload.rightHandPosOffset.z,  4.4f, 1e-4f));
		CHECK(knReload.hasLeftHandPosCalibration);
		CHECK(Near(knReload.leftHandPosOffset.x, -14.0f, 1e-4f));

		// R-01a: Startup loaded as "default" (controllers asleep), then upgraded on SaveConfigFile for unrelated setting
		VRConfig lateWake = VRConfigUtil::LoadFromGameDirectory("default", tmpRoot);
		CHECK(!lateWake.hasRightHandPosCalibration);
		CHECK(!lateWake.hasLeftHandPosCalibration);
		lateWake.activeControllerType = "knuckles";
		VRConfigUtil::CommitActiveControllerCalibration(lateWake, true);
		CHECK(lateWake.controllerCalibrations.count("knuckles") == 1u);
		CHECK(lateWake.hasRightHandPosCalibration && lateWake.hasLeftHandPosCalibration);
		CHECK(Near(lateWake.rightHandPosOffset.x, -2.5f, 1e-4f));
		CHECK(Near(lateWake.leftHandPosOffset.x, -14.0f, 1e-4f));

		// R-01b: Startup loaded as "default", then partial right-hand edit before PollConfigReload -> merge preserves left hand
		VRConfig latePartial = VRConfigUtil::LoadFromGameDirectory("default", tmpRoot);
		latePartial.activeControllerType = "knuckles";
		latePartial.rightHandPosOffset = Vector(-1.25f, -6.0f, 3.25f);
		latePartial.hasRightHandPosCalibration = true;
		VRConfigUtil::CommitActiveControllerCalibration(latePartial, true);
		CHECK(latePartial.hasRightHandPosCalibration && latePartial.hasLeftHandPosCalibration);
		CHECK(Near(latePartial.rightHandPosOffset.x, -1.25f, 1e-4f));
		CHECK(Near(latePartial.leftHandPosOffset.x, -14.0f, 1e-4f));

		// R-01c: Normal Reset (upgradedFromDefault=false) still erases the active controller section cleanly
		VRConfig explicitReset = knReload;
		explicitReset.hasRightHandPosCalibration = false;
		explicitReset.hasLeftHandPosCalibration = false;
		VRConfigUtil::CommitActiveControllerCalibration(explicitReset, false);
		CHECK(explicitReset.controllerCalibrations.count("knuckles") == 0u);
	}

	// WaterReflections config parsing + roundtrip
	{
		CHECK(VRConfigUtil::ParseWaterReflectionMode("full") == WaterReflectionMode::Full);
		CHECK(VRConfigUtil::ParseWaterReflectionMode("WORLD") == WaterReflectionMode::WorldOnly);
		CHECK(VRConfigUtil::ParseWaterReflectionMode("cheap") == WaterReflectionMode::Cheap);
		CHECK(VRConfigUtil::ParseWaterReflectionMode("garbage") == WaterReflectionMode::WorldOnly);
		CHECK(std::string(VRConfigUtil::WaterReflectionModeToString(WaterReflectionMode::Full)) == "full");
		CHECK(std::string(VRConfigUtil::WaterReflectionModeToString(WaterReflectionMode::WorldOnly)) == "world");
		CHECK(std::string(VRConfigUtil::WaterReflectionModeToString(WaterReflectionMode::Cheap)) == "cheap");

		VRConfig cfg{};
		CHECK(cfg.waterReflections == WaterReflectionMode::WorldOnly);

		std::istringstream iss("WaterReflections=full\n");
		VRConfigUtil::ParseConfigStream(iss, cfg);
		CHECK(cfg.waterReflections == WaterReflectionMode::Full);

		const ScopedTempDir tmpGuard("infra_vr_water_cfg");
		const std::filesystem::path& tmpRoot = tmpGuard.path;
		std::error_code ec;
		std::filesystem::create_directories(tmpRoot / "VR", ec);
		cfg.waterReflections = WaterReflectionMode::Cheap;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", cfg));
		const VRConfig reloaded = VRConfigUtil::LoadFromGameDirectory("default", tmpRoot);
		CHECK(reloaded.waterReflections == WaterReflectionMode::Cheap);
	}

	// ApplyWaterReflectionModeBits
	{
		const uint8_t fullFlags = 0x02u | 0x04u | 0x08u | 0x20u; // Reflect | Refract | ReflectEntities | DrawSurface
		CHECK(VRMath::ApplyWaterReflectionModeBits(fullFlags, static_cast<int>(WaterReflectionMode::Full)) == fullFlags);
		CHECK(VRMath::ApplyWaterReflectionModeBits(fullFlags, static_cast<int>(WaterReflectionMode::WorldOnly)) == (0x02u | 0x04u | 0x20u));
		CHECK(VRMath::ApplyWaterReflectionModeBits(fullFlags, static_cast<int>(WaterReflectionMode::Cheap)) == (0x01u | 0x04u | 0x20u));
	}

	// WaterResolution sanitization, MSAA cap, config roundtrip, and Grip-held pointing button-touch predicate
	{
		CHECK(VRMath::SanitizeWaterResolution(256) == 512);
		CHECK(VRMath::SanitizeWaterResolution(512) == 512);
		CHECK(VRMath::SanitizeWaterResolution(768) == 512);
		CHECK(VRMath::SanitizeWaterResolution(1024) == 1024);
		CHECK(VRMath::SanitizeWaterResolution(1536) == 1024);
		CHECK(VRMath::SanitizeWaterResolution(2048) == 2048);
		CHECK(VRMath::SanitizeWaterResolution(4096) == 2048);

		CHECK(VRMath::ComputeWaterMsaaSamples(0u) == 0u);
		CHECK(VRMath::ComputeWaterMsaaSamples(1u) == 0u);
		CHECK(VRMath::ComputeWaterMsaaSamples(2u) == 2u);
		CHECK(VRMath::ComputeWaterMsaaSamples(4u) == 4u);
		CHECK(VRMath::ComputeWaterMsaaSamples(8u) == 8u);
		CHECK(VRMath::ComputeWaterMsaaSamples(16u) == 8u);

		VRConfig wCfg{};
		CHECK(wCfg.waterResolution == 2048);
		std::istringstream wIss("WaterResolution=1024\n");
		VRConfigUtil::ParseConfigStream(wIss, wCfg);
		CHECK(wCfg.waterResolution == 1024);
		std::istringstream wBad("WaterResolution=invalid\n");
		VRConfigUtil::ParseConfigStream(wBad, wCfg);
		CHECK(wCfg.waterResolution == 1024);

		const ScopedTempDir tmpGuard("infra_vr_water_res_cfg");
		const std::filesystem::path& tmpRoot = tmpGuard.path;
		std::error_code ec;
		std::filesystem::create_directories(tmpRoot / "VR", ec);
		wCfg.waterResolution = 512;
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", wCfg));
		const VRConfig wReloaded = VRConfigUtil::LoadFromGameDirectory("default", tmpRoot);
		CHECK(wReloaded.waterResolution == 512);

		// Physical fingertip button touch must stay allowed while holding Grip (Meta Quest 3 pointing pose)
		// as long as the hand is bare, index is extended (< 0.72), and not holding a prop/CUseController.
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, false, true, 0.0f) == true);
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, false, true, 0.45f) == true);
		// Closed fist (index curled >= 0.72), holding prop, active CUseController, busy inventory, non-bare, calibrating, or NaN -> blocked
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, false, true, 0.72f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, false, true, 0.90f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(false, true,  false, false, true, 0.0f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, true,  false, true, 0.0f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, true,  true, 0.0f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, false, false, 0.0f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(true,  false, false, false, true, 0.0f) == false);
		CHECK(VRMath::CanOpenHandTouchButtons(false, false, false, false, true, std::numeric_limits<float>::quiet_NaN()) == false);

		// Minimal-pullback keypad retraction & directional re-press guards (deep wall over-penetration)
		{
			// Finger pushes 5 cm (-2.16u) past keypad surface, updating deepest penetration without unlatching
			auto r1 = VRMath::EvaluateButtonRetraction(-2.16f, -0.20f, false);
			CHECK(Near(r1.updatedMinRawProj, -2.16f));
			CHECK(r1.retracted == false);

			// Tiny 1.5 mm tremor (+0.06u) stays latched
			auto r2 = VRMath::EvaluateButtonRetraction(-2.10f, r1.updatedMinRawProj, false);
			CHECK(Near(r2.updatedMinRawProj, -2.16f));
			CHECK(r2.retracted == false);

			// Pulling back ~4 mm (+0.17u) immediately unlatches impulse/keypad button even while still 4.6 cm inside wall
			auto r3 = VRMath::EvaluateButtonRetraction(-1.99f, r2.updatedMinRawProj, false);
			CHECK(Near(r3.updatedMinRawProj, -2.16f));
			CHECK(r3.retracted == true);

			// Momentary hold button ignores small 4 mm wavering, only unlatches on deliberate ~20 mm pullback
			auto m1 = VRMath::EvaluateButtonRetraction(-1.99f, -2.16f, true);
			CHECK(m1.retracted == false);
			auto m2 = VRMath::EvaluateButtonRetraction(-1.30f, m1.updatedMinRawProj, true);
			CHECK(m2.retracted == true);

			// After retract-unlatching at peak -1.99u:
			// Continued pullback / resting / sideways slide -> blocked (no double-fire or smear-click)
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-1.90f, -1.90f, -5.0f) == false);
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-1.99f, -1.99f,  0.0f) == false);
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-2.05f, -1.99f,  5.0f) == false); // only 1.4 mm push (< 3.2 mm)
			// Deliberate forward push >= 3.2 mm (-2.14u from -1.99u peak) with inward speed -> fires cleanly!
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-2.14f, -1.99f,  2.5f) == true);
			// Slow/reverse velocity at same position -> blocked
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-2.14f, -1.99f,  0.1f) == false);
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-2.14f, -1.99f, -2.0f) == false);
			// NaN inputs fail closed
			const float qnan = std::numeric_limits<float>::quiet_NaN();
			CHECK(VRMath::EvaluateButtonRetraction(qnan, -2.0f, false).retracted == false);
			CHECK(VRMath::CanRepressAfterButtonUnlatch(qnan, -1.99f, 5.0f) == false);
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-2.14f, qnan, 5.0f) == false);
			CHECK(VRMath::CanRepressAfterButtonUnlatch(-2.14f, -1.99f, qnan) == false);
		}

		// LeftHanded viewmodel C_VGuiScreen attachment mirroring (camera LCD & smartphone screen)
		{
			// Arbitrary non-trivial world transform for vm0
			matrix3x4_t vmToWorld{};
			VRMath::AngleMatrix(QAngle(12.0f, -65.0f, 8.0f), vmToWorld);
			vmToWorld[0][3] = 120.0f;
			vmToWorld[1][3] = -45.0f;
			vmToWorld[2][3] = 64.0f;

			// Exact v_camera.mdl bone 11 + controlpanel0_ll / controlpanel0_ur geometry (placed at right side local Y=-5.5)
			const matrix3x4_t b11Local(
				Vector(0.0f, 1.0f, 0.0f),
				Vector(-1.0f, 0.0f, 0.0f),
				Vector(0.0f, 0.0f, 1.0f),
				Vector(10.0f, -5.5f, -1.5f));
			const matrix3x4_t attLLLocal(
				Vector(-1.0f, 0.0f, 0.0f),
				Vector(0.0f, 0.0f, 1.0f),
				Vector(0.0f, 1.0f, 0.0f),
				Vector(1.800f, 0.0f, -1.300f));
			const matrix3x4_t attURLocal(
				Vector(-1.0f, 0.0f, 0.0f),
				Vector(0.0f, 0.0f, 1.0f),
				Vector(0.0f, 1.0f, 0.0f),
				Vector(-1.700f, 0.0f, 1.250f));

			matrix3x4_t llInVm{}, urInVm{}, llWorld{}, urWorld{};
			VRMath::MultiplyMatrix3x4(b11Local, attLLLocal, llInVm);
			VRMath::MultiplyMatrix3x4(b11Local, attURLocal, urInVm);
			VRMath::MultiplyMatrix3x4(vmToWorld, llInVm, llWorld);
			VRMath::MultiplyMatrix3x4(vmToWorld, urInVm, urWorld);
			const Vector urPosWorld(urWorld[0][3], urWorld[1][3], urWorld[2][3]);

			matrix3x4_t mirLL{}, mirUR{};
			CHECK(VRMath::MirrorViewModelScreenAttachment(vmToWorld, llWorld, urPosWorld, true,  mirLL));
			CHECK(VRMath::MirrorViewModelScreenAttachment(vmToWorld, llWorld, urPosWorld, false, mirUR));

			// Must be strictly right-handed (det = +1) so C_VGuiScreen UI text stays legible
			const Vector uM(mirLL[0][0], mirLL[1][0], mirLL[2][0]);
			const Vector vM(mirLL[0][1], mirLL[1][1], mirLL[2][1]);
			const Vector nM(mirLL[0][2], mirLL[1][2], mirLL[2][2]);
			CHECK(Near(VRMath::Dot3(VRMath::Cross3(uM, vM), nM), 1.0f, 1e-4f));

			// Mirrored screen width & height must match original exactly (3.500 x 2.550)
			const Vector pLLM(mirLL[0][3], mirLL[1][3], mirLL[2][3]);
			const Vector pURM(mirUR[0][3], mirUR[1][3], mirUR[2][3]);
			CHECK(Near(VRMath::Dot3(pURM - pLLM, uM), 3.500f, 1e-3f));
			CHECK(Near(VRMath::Dot3(pURM - pLLM, vM), 2.550f, 1e-3f));

			// Center of mirrored screen must sit at exact Y-reflected vm0 local position (+5.5 instead of -5.5!)
			matrix3x4_t invVm{};
			VRMath::InvertRigidMatrix3x4(vmToWorld, invVm);
			const Vector origCenterLoc = (Vector(llInVm[0][3], llInVm[1][3], llInVm[2][3]) +
			                              Vector(urInVm[0][3], urInVm[1][3], urInVm[2][3])) * 0.5f;
			const Vector mirCenterLoc  = VRMath::TransformPoint(invVm, (pLLM + pURM) * 0.5f);
			CHECK(Near(mirCenterLoc.x,  origCenterLoc.x, 1e-3f));
			CHECK(Near(mirCenterLoc.y, -origCenterLoc.y, 1e-3f));
			CHECK(Near(mirCenterLoc.z,  origCenterLoc.z, 1e-3f));

			// Degenerate (zero-size) or NaN inputs fail closed
			matrix3x4_t badOut{};
			CHECK(VRMath::MirrorViewModelScreenAttachment(vmToWorld, llWorld, Vector(llWorld[0][3], llWorld[1][3], llWorld[2][3]), true, badOut) == false);
			CHECK(VRMath::MirrorViewModelScreenAttachment(vmToWorld, llWorld, Vector(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f), true, badOut) == false);
		}

		// MoveRelativeTo=hand continuous horizontal forward direction across level, downward, and upward pitches
		{
			Vector outXY{};
			// Level hand pointing North (+Y)
			CHECK(VRMath::ComputeHandLocomotionForwardXY(Vector(0.0f, 1.0f, 0.0f), Vector(0.0f, 0.0f, 1.0f), outXY));
			CHECK(Near(outXY.x, 0.0f, 1e-4f) && Near(outXY.y, 1.0f, 1e-4f) && Near(outXY.z, 0.0f, 1e-4f));

			// Arm hanging straight down (-Z) while facing East (+X -> ptrUp = +X)
			CHECK(VRMath::ComputeHandLocomotionForwardXY(Vector(0.0f, 0.0f, -1.0f), Vector(1.0f, 0.0f, 0.0f), outXY));
			CHECK(Near(outXY.x, 1.0f, 1e-4f) && Near(outXY.y, 0.0f, 1e-4f));

			// Hand raised straight up (+Z) while facing East (+X -> ptrUp = -X, so -ptrUp = +X)
			CHECK(VRMath::ComputeHandLocomotionForwardXY(Vector(0.0f, 0.0f, 1.0f), Vector(-1.0f, 0.0f, 0.0f), outXY));
			CHECK(Near(outXY.x, 1.0f, 1e-4f) && Near(outXY.y, 0.0f, 1e-4f));

			// Steeply pitched down (80 deg) facing 45 deg NE stays smoothly aligned with NE
			const float c80 = std::cos(80.0f * VRMath::kDegToRad);
			const float s80 = std::sin(80.0f * VRMath::kDegToRad);
			const float invSqrt2 = 0.70710678f;
			CHECK(VRMath::ComputeHandLocomotionForwardXY(
				Vector(c80 * invSqrt2, c80 * invSqrt2, -s80),
				Vector(s80 * invSqrt2, s80 * invSqrt2,  c80),
				outXY));
			CHECK(Near(outXY.x, invSqrt2, 1e-3f) && Near(outXY.y, invSqrt2, 1e-3f));

			// NaN / degenerate zero vectors fail closed
			const float qnan = std::numeric_limits<float>::quiet_NaN();
			CHECK(VRMath::ComputeHandLocomotionForwardXY(Vector(qnan, 0.0f, 0.0f), Vector(0.0f, 0.0f, 1.0f), outXY) == false);
			CHECK(VRMath::ComputeHandLocomotionForwardXY(Vector(0.0f, 0.0f, 0.0f), Vector(0.0f, 0.0f, 0.0f), outXY) == false);
		}
	}

	// TouchToOpenDoors config default (OFF), parsing & roundtrip
	{
		VRConfig dCfg{};
		CHECK(dCfg.touchToOpenDoors == false);
		std::istringstream dIss("TouchToOpenDoors=true\n");
		VRConfigUtil::ParseConfigStream(dIss, dCfg);
		CHECK(dCfg.touchToOpenDoors == true);

		const ScopedTempDir tmpGuard("infra_vr_door_touch_cfg");
		const std::filesystem::path& tmpRoot = tmpGuard.path;
		std::error_code ec;
		std::filesystem::create_directories(tmpRoot / "VR", ec);
		CHECK(VRConfigUtil::SaveConfigToFile(tmpRoot / "VR" / "config.txt", dCfg));
		const VRConfig dReloaded = VRConfigUtil::LoadFromGameDirectory("default", tmpRoot);
		CHECK(dReloaded.touchToOpenDoors == true);
	}

	// Regression R-05 (gimbal-lock pole yaw continuity) & R-18 (VtableSlotCache multi-slot isolation)
	{
		// Build OpenVR HmdMatrix34_t from R_y(yaw) * R_x(pitch) where Source pitch = -openVrPitch, yaw = openVrYaw:
		// Right column = (cos(yaw), 0, -sin(yaw)), so atan2(-m[2][0], m[0][0]) recovers exact yaw at +-90 deg pitch.
		const float testYaws[] = { 0.0f, 37.0f, -115.0f, 170.0f, -170.0f };
		for (float yawDeg : testYaws)
		{
			const float yr = yawDeg * VRMath::kDegToRad;
			const float cy = std::cos(yr);
			const float sy = std::sin(yr);
			for (float sinPitch : { 1.0f, -1.0f })
			{
				vr::HmdMatrix34_t mat{};
				mat.m[0][0] = cy;  mat.m[0][1] = 0.0f; mat.m[0][2] = 0.0f;
				mat.m[1][0] = 0.0f; mat.m[1][1] = 0.0f; mat.m[1][2] = sinPitch;
				mat.m[2][0] = -sy; mat.m[2][1] = 0.0f; mat.m[2][2] = 0.0f;
				const float recoveredYaw = std::atan2(-mat.m[2][0], mat.m[0][0]) * VRMath::kRadToDeg;
				CHECK(Near(VRMath::WrapAngle180(recoveredYaw - yawDeg), 0.0f, 1e-3f));
			}
		}

		struct MockVtTarget
		{
			static int __fastcall FnSlot1(void*) { return 111; }
			static int __fastcall FnSlot2(void*) { return 222; }
			void* const* vtable;
		};
		using MockFn = int(__fastcall*)(void*);
		void* mockVt[4] = {
			nullptr,
			reinterpret_cast<void*>(&MockVtTarget::FnSlot1),
			reinterpret_cast<void*>(&MockVtTarget::FnSlot2),
			nullptr
		};
		MockVtTarget mockObj{ mockVt };
		SigScanner::VtableSlotCache<4u> cache;
		MockFn f1 = cache.Resolve<MockFn>(&mockObj, 1u, 1u);
		MockFn f2 = cache.Resolve<MockFn>(&mockObj, 2u, 1u);
		CHECK(f1 == &MockVtTarget::FnSlot1);
		CHECK(f2 == &MockVtTarget::FnSlot2);
		CHECK(f1(&mockObj) == 111);
		CHECK(f2(&mockObj) == 222);
		CHECK(cache.ResolveByOffset<MockFn>(&mockObj, 2u * sizeof(void*), 1u) == &MockVtTarget::FnSlot2);
		CHECK(cache.ResolveByOffset<MockFn>(&mockObj, sizeof(void*) + 1u, 1u) == nullptr);
	}

	// Held loose battery layouts (3x D-cells end-to-end for flashlight, 2x AA-cells side-by-side 180 deg flipped for camera)
	{
		// Verify both Right-Handed and Left-Handed hand basis frames (Cross(thumb, distal) has opposite sign on L vs R!)
		const Vector palmCenter(10.0f, 20.0f, 30.0f);
		const Vector distal(1.0f, 0.0f, 0.0f);
		const Vector palmOut(0.0f, 0.0f, 1.0f);
		const Vector thumbDirs[2] = { Vector(0.0f, 1.0f, 0.0f), Vector(0.0f, -1.0f, 0.0f) };

		for (int h = 0; h < 2; ++h)
		{
			const Vector thumb = thumbDirs[h];

			// 3x D-cells stacked end-to-end along anatomical grip axis
			const VRMath::HeldBatteryLayout dLayout = VRMath::BuildHeldBatteryLayout(true, palmCenter, thumb, distal, palmOut);
			CHECK(dLayout.count == 3);
			CHECK(Near(dLayout.cells[0].scale, VRMath::kHeldDBatteryScale, 1e-4f));
			// Total stack length (~179mm) fits inside v_light.mdl barrel (~210.5mm = 9.09u)
			const float dStackLen = 3.0f * VRMath::kSingleDBatteryRawLen * VRMath::kHeldDBatteryScale;
			CHECK(dStackLen > 7.4f && dStackLen < 8.1f);
			// Exact flush pitch between adjacent cells along stackAxis
			CHECK(Near(VRMath::Len3(dLayout.cells[1].center - dLayout.cells[0].center), VRMath::kHeldDBatteryPitch, 1e-3f));
			CHECK(Near(VRMath::Len3(dLayout.cells[2].center - dLayout.cells[1].center), VRMath::kHeldDBatteryPitch, 1e-3f));
			CHECK(Near(VRMath::Len3(dLayout.cells[1].center - dLayout.groupCenter), 0.0f, 1e-4f));
			for (int i = 0; i < 3; ++i)
			{
				const auto& c = dLayout.cells[i];
				// All 3 cells share identical polarity (+ nubs facing +stackAxis / thumb-forward)
				CHECK(VRMath::Dot3(c.axisX, -dLayout.stackAxis) > 0.999f);
				// Strictly right-handed orthonormal basis (det = +1) on BOTH left and right hands
				CHECK(Near(VRMath::Len3(c.axisX), 1.0f, 1e-4f));
				CHECK(Near(VRMath::Len3(c.axisY), 1.0f, 1e-4f));
				CHECK(Near(VRMath::Len3(c.axisZ), 1.0f, 1e-4f));
				CHECK(VRMath::Dot3(VRMath::Cross3(c.axisX, c.axisY), c.axisZ) > 0.999f);
				// Front label (+Z) always faces outward from palm on BOTH hands
				CHECK(VRMath::Dot3(c.axisZ, palmOut) > 0.85f);
			}

			// 2x AA-cells side-by-side rotated 180 deg relative to each other
			const VRMath::HeldBatteryLayout aaLayout = VRMath::BuildHeldBatteryLayout(false, palmCenter, thumb, distal, palmOut);
			CHECK(aaLayout.count == 2);
			CHECK(Near(aaLayout.cells[0].scale, VRMath::kHeldAABatteryScale, 1e-4f));
			// Diameter (~14.5mm = 0.627u) fits cleanly inside v_camera.mdl body thickness (~19.9mm = 0.859u)
			const float aaDiam = VRMath::kSingleAABatteryRawDiam * VRMath::kHeldAABatteryScale;
			CHECK(aaDiam > 0.58f && aaDiam < 0.68f);
			// Side-by-side spacing perpendicular to long axis
			const Vector sep = aaLayout.cells[1].center - aaLayout.cells[0].center;
			CHECK(Near(VRMath::Len3(sep), VRMath::kHeldAABatteryPairSpace, 1e-3f));
			CHECK(std::fabs(VRMath::Dot3(sep, aaLayout.stackAxis)) < 1e-3f);
			// Exact 180 deg rotation between cell 0 and cell 1 around palmOut (+Z)
			CHECK(VRMath::Dot3(aaLayout.cells[0].axisX, aaLayout.cells[1].axisX) < -0.999f);
			CHECK(VRMath::Dot3(aaLayout.cells[0].axisY, aaLayout.cells[1].axisY) < -0.999f);
			CHECK(VRMath::Dot3(aaLayout.cells[0].axisZ, aaLayout.cells[1].axisZ) > 0.999f);
			for (int i = 0; i < 2; ++i)
			{
				const auto& c = aaLayout.cells[i];
				CHECK(Near(VRMath::Len3(c.axisX), 1.0f, 1e-4f));
				CHECK(Near(VRMath::Len3(c.axisY), 1.0f, 1e-4f));
				CHECK(Near(VRMath::Len3(c.axisZ), 1.0f, 1e-4f));
				CHECK(VRMath::Dot3(VRMath::Cross3(c.axisX, c.axisY), c.axisZ) > 0.999f);
				CHECK(VRMath::Dot3(c.axisZ, palmOut) > 0.85f);
			}
		}

		// Finger curl limits stay within [0.3, 0.85] for natural non-clipping wrap
		float dLim[5]{}, aaLim[5]{};
		VRMath::GetHeldBatteryFingerCurlLimits(true, dLim);
		VRMath::GetHeldBatteryFingerCurlLimits(false, aaLim);
		for (int i = 0; i < 5; ++i)
		{
			CHECK(dLim[i] >= 0.30f && dLim[i] <= 0.85f);
			CHECK(aaLim[i] >= 0.50f && aaLim[i] <= 0.85f);
		}
		CHECK(dLim[0] < aaLim[0]); // Thicker 3x D-cell stack opens thumb further than slim AA pair
	}

	// LeftHanded non-stick control mirroring (Option A sticks + L3 Sprint / R3 Flash preserved, face buttons mirrored)
	{
		// Right-handed 4-button controller (Index / Quest / G2 / Cosmos)
		const auto rhStd = VRMath::ResolveNonStickControls(false, false);
		CHECK(!rhStd.flashOnLeftStickClick);
		CHECK(rhStd.sprintOnLeftStickClick);
		CHECK(!rhStd.mirroredFaceButtons);
		CHECK(!rhStd.useLeftFaceForMenuActions);
		CHECK(rhStd.pauseToggle == VRMath::FaceButtonSlot::RightB);
		CHECK(rhStd.equipCamera == VRMath::FaceButtonSlot::RightA);
		CHECK(rhStd.cameraZoom == VRMath::FaceButtonSlot::LeftA);
		CHECK(rhStd.equipOrFlipFlashlight == VRMath::FaceButtonSlot::LeftB);

		// Left-handed 4-button controller: L3=Sprint, R3=Flash (Option A stick-bound),
		// Left B=Pause/Phone, Left A=EquipCamera/MenuConfirm, Right A=CameraZoom/AltFire, Right B=Flashlight Equip/Flip Grip
		const auto lhStd = VRMath::ResolveNonStickControls(true, false);
		CHECK(!lhStd.flashOnLeftStickClick);
		CHECK(lhStd.sprintOnLeftStickClick);
		CHECK(lhStd.mirroredFaceButtons);
		CHECK(lhStd.useLeftFaceForMenuActions);
		CHECK(lhStd.pauseToggle == VRMath::FaceButtonSlot::LeftB);
		CHECK(lhStd.equipCamera == VRMath::FaceButtonSlot::LeftA);
		CHECK(lhStd.cameraZoom == VRMath::FaceButtonSlot::RightA);
		CHECK(lhStd.equipOrFlipFlashlight == VRMath::FaceButtonSlot::RightB);

		// Vive Wands / WMR: keep L3=Sprint / R3=Flash and dedicated app-menu/trackpad paths intact
		const auto rhVive = VRMath::ResolveNonStickControls(false, true);
		CHECK(!rhVive.flashOnLeftStickClick);
		CHECK(rhVive.sprintOnLeftStickClick);
		CHECK(!rhVive.mirroredFaceButtons);
		CHECK(!rhVive.useLeftFaceForMenuActions);

		const auto lhVive = VRMath::ResolveNonStickControls(true, true);
		CHECK(!lhVive.flashOnLeftStickClick);
		CHECK(lhVive.sprintOnLeftStickClick);
		CHECK(!lhVive.mirroredFaceButtons);
		CHECK(!lhVive.useLeftFaceForMenuActions);
		CHECK(lhVive.pauseToggle == VRMath::FaceButtonSlot::RightB);
	}

	// LeftHanded C_VGuiScreen attachment mirroring stays rigidly locked to reflected GPU bones
	// across arbitrary 3D hand rotations (pitch / yaw / roll).
	{
		const QAngle handAngles[4] = {
			QAngle(0.0f, 0.0f, 0.0f),
			QAngle(42.0f, -135.0f, 68.0f),
			QAngle(-65.0f, 178.0f, -110.0f),
			QAngle(15.0f, 73.0f, -145.0f),
		};
		// v_camera.mdl bone 11 controlpanel0_ll / controlpanel0_ur local attachments
		matrix3x4_t camAttLL(
			-1.0f, 0.0f, 0.0f,  1.80f,
			 0.0f, 0.0f, 1.0f,  0.00f,
			 0.0f, 1.0f, 0.0f, -1.30f);
		const Vector camAttURPos(-1.70f, 0.0f, 1.25f);
		matrix3x4_t bone11Local{};
		VRMath::AngleMatrix(QAngle(-12.0f, 24.0f, -8.0f), bone11Local);
		bone11Local[0][3] = 16.5f;
		bone11Local[1][3] = -5.2f;
		bone11Local[2][3] = -1.8f;

		for (const QAngle& ang : handAngles)
		{
			matrix3x4_t vmToWorld{};
			VRMath::AngleMatrix(ang, vmToWorld);
			vmToWorld[0][3] = 123.4f;
			vmToWorld[1][3] = -56.7f;
			vmToWorld[2][3] = 72.1f;

			matrix3x4_t bone11World{};
			VRMath::MultiplyMatrix3x4(vmToWorld, bone11Local, bone11World);
			matrix3x4_t origLLWorld{};
			VRMath::MultiplyMatrix3x4(bone11World, camAttLL, origLLWorld);
			const Vector origURWorld = VRMath::TransformPoint(bone11World, camAttURPos);

			matrix3x4_t mirLLWorld{};
			CHECK(VRMath::MirrorViewModelScreenAttachment(vmToWorld, origLLWorld, origURWorld, true, mirLLWorld));

			// Compute reflected GPU bone11 world matrix (local Y negated)
			matrix3x4_t refBone11Local = bone11Local;
			for (int c = 0; c < 4; ++c)
				refBone11Local[1][c] = -refBone11Local[1][c];
			matrix3x4_t refBone11World{};
			VRMath::MultiplyMatrix3x4(vmToWorld, refBone11Local, refBone11World);

			// Mirrored lower-left must coincide with reflected GPU lower-right corner (-1.70, 0, -1.30)
			const Vector expectedLL = VRMath::TransformPoint(refBone11World, Vector(-1.70f, 0.0f, -1.30f));
			const Vector actualLL(mirLLWorld[0][3], mirLLWorld[1][3], mirLLWorld[2][3]);
			CHECK(VRMath::Len3(actualLL - expectedLL) < 1e-3f);

			// Verify QAngle round-trip matches C_VGuiScreen::ComputePanelToWorld
			QAngle mirAng{};
			VRMath::MatrixAngles(mirLLWorld, mirAng);
			matrix3x4_t rtMat{};
			VRMath::AngleMatrix(mirAng, rtMat);
			const Vector uRt(rtMat[0][0], rtMat[1][0], rtMat[2][0]);
			const Vector vRt(rtMat[0][1], rtMat[1][1], rtMat[2][1]);
			const Vector nRt(rtMat[0][2], rtMat[1][2], rtMat[2][2]);
			CHECK(VRMath::Dot3(VRMath::Cross3(uRt, vRt), nRt) > 0.999f);
			const Vector expectedUR = VRMath::TransformPoint(refBone11World, Vector(1.80f, 0.0f, 1.25f));
			const Vector reconstructedUR = actualLL + uRt * 3.50f + vRt * 2.55f;
			CHECK(VRMath::Len3(reconstructedUR - expectedUR) < 1e-3f);
		}
	}
}

int main()
{
	TestConfigParsingAndRoundtrip();
	TestVpkWavSecurityAndFuzz();
	TestMathAndRealCrouch();
	TestSeqlockConcurrency();
	TestMirrorEHandleFlashAndSigScanner();
	TestVectorZeroInitNaNAndVideoConfig();
	TestPatchingProfilerAndCriticalLog();
	TestAtomicFileVpkAndPathConfinement();
	TestFingerHysteresisAndObbSweep();
	TestR8Regressions();
	TestR9Regressions();
	TestR10Regressions();
	TestR11Regressions();
	TestHandMirrorAndCalibrationStudio();
	TestReviewDeltaRegressions();

	std::printf("InfraVR_Tests: %d passed, %d failed\n", g_Passed, g_Failed);
	return (g_Failed == 0) ? 0 : 1;
}
