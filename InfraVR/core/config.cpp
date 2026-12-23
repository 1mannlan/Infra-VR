#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "config.h"
#include "atomic_file.h"
#include "log.h"
#include "vr_math.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <locale>
#include <mutex>
#include <sstream>
#include <vector>

namespace VRConfigUtil
{
	namespace
	{
		std::mutex g_GlobalConfigMutex;
		std::mutex g_EarlyLoadMutex;
		VRConfig   g_GlobalConfig{};
		bool       g_GlobalConfigLoaded = false;

		void StripUtf8Bom(std::string& line)
		{
			if (line.size() >= 3 &&
				static_cast<unsigned char>(line[0]) == 0xEF &&
				static_cast<unsigned char>(line[1]) == 0xBB &&
				static_cast<unsigned char>(line[2]) == 0xBF)
			{
				line.erase(0, 3);
			}
		}

		bool StripSuffixTrimmed(std::string& target, const char* suf)
		{
			const size_t sl = std::strlen(suf);
			if (target.size() >= sl && target.compare(target.size() - sl, sl, suf) == 0)
			{
				target = Trim(target.substr(0, target.size() - sl));
				return true;
			}
			return false;
		}

		std::string CleanConfigLine(std::string line, bool& firstLine)
		{
			if (firstLine)
			{
				StripUtf8Bom(line);
				firstLine = false;
			}
			const size_t hashPos = line.find('#');
			if (hashPos != std::string::npos)
				line.erase(hashPos);
			return Trim(line);
		}

		bool ParseBoolStrict(const std::string& raw, bool fallback)
		{
			const std::string s = ToLowerAscii(Trim(raw));
			if (s == "true" || s == "1" || s == "yes" || s == "on")
				return true;
			if (s == "false" || s == "0" || s == "no" || s == "off")
				return false;
			return fallback;
		}

		bool ParseFloatStrict(const std::string& raw, float& outVal)
		{
			const std::string t = Trim(raw);
			if (t.empty())
				return false;
			float v = 0.0f;
			const char* begin = t.data();
			const char* end = begin + t.size();
			if (*begin == '+')
			{
				++begin;
				if (begin == end || *begin == '-' || *begin == '+')
					return false;
			}
			const auto res = std::from_chars(begin, end, v);
			if (res.ec != std::errc() || res.ptr != end || !std::isfinite(v))
				return false;
			outVal = v;
			return true;
		}

		bool ParseIntStrict(const std::string& raw, long& outVal)
		{
			const std::string t = Trim(raw);
			if (t.empty())
				return false;
			long v = 0;
			const char* begin = t.data();
			const char* end = begin + t.size();
			if (*begin == '+')
			{
				++begin;
				if (begin == end || *begin == '-' || *begin == '+')
					return false;
			}
			const auto res = std::from_chars(begin, end, v, 10);
			if (res.ec != std::errc() || res.ptr != end)
				return false;
			outVal = v;
			return true;
		}

		float ParseClampedFloat(
			const std::unordered_map<std::string, std::string>& kv,
			const char* key,
			float defaultVal,
			float minVal,
			float maxVal,
			bool* outPresent = nullptr)
		{
			const auto it = kv.find(key);
			if (it == kv.end())
				return defaultVal;
			float v = defaultVal;
			if (!ParseFloatStrict(it->second, v))
				return defaultVal;
			if (outPresent)
				*outPresent = true;
			return std::clamp(v, minVal, maxVal);
		}

		int ParseClampedInt(
			const std::unordered_map<std::string, std::string>& kv,
			const char* key,
			int defaultVal,
			int minVal,
			int maxVal,
			bool* outPresent = nullptr)
		{
			const auto it = kv.find(key);
			if (it == kv.end())
				return defaultVal;
			long v = defaultVal;
			if (!ParseIntStrict(it->second, v))
				return defaultVal;
			if (outPresent)
				*outPresent = true;
			return static_cast<int>(std::clamp<long>(v, minVal, maxVal));
		}

		bool ParseBoolKey(
			const std::unordered_map<std::string, std::string>& kv,
			const char* key,
			bool defaultVal)
		{
			const auto it = kv.find(key);
			if (it == kv.end())
				return defaultVal;
			return ParseBoolStrict(it->second, defaultVal);
		}

		template <typename VecT>
		bool ParseXYZKeys(
			const std::unordered_map<std::string, std::string>& kv,
			const std::string& prefix,
			VecT& target,
			float minVal,
			float maxVal)
		{
			bool any = false;
			target.x = ParseClampedFloat(kv, (prefix + "X").c_str(), target.x, minVal, maxVal, &any);
			target.y = ParseClampedFloat(kv, (prefix + "Y").c_str(), target.y, minVal, maxVal, &any);
			target.z = ParseClampedFloat(kv, (prefix + "Z").c_str(), target.z, minVal, maxVal, &any);
			return any;
		}

		bool TryExtractQuotedPair(const std::string& line, std::string& outKey, std::string& outVal, size_t& valQuoteStart, size_t& valQuoteEnd)
		{
			// Find first quote, skipping '//' KeyValues comments before any quote.
			const size_t q0 = line.find('"');
			const size_t commentPos = line.find("//");
			if (q0 == std::string::npos || (commentPos != std::string::npos && commentPos < q0))
				return false;
			const size_t q1 = line.find('"', q0 + 1);
			if (q1 == std::string::npos)
				return false;
			outKey = line.substr(q0 + 1, q1 - q0 - 1);

			const size_t q2 = line.find('"', q1 + 1);
			if (q2 == std::string::npos || (commentPos != std::string::npos && commentPos < q2 && commentPos > q1))
			{
				valQuoteStart = std::string::npos;
				valQuoteEnd = std::string::npos;
				outVal.clear();
				return true;
			}
			const size_t q3 = line.find('"', q2 + 1);
			if (q3 == std::string::npos)
				return false;
			valQuoteStart = q2;
			valQuoteEnd = q3;
			outVal = line.substr(q2 + 1, q3 - q2 - 1);
			return true;
		}

		void ParseCalibrationFromMap(const std::unordered_map<std::string, std::string>& kv, VRControllerCalibration& cal)
		{
			cal.hasRightHandPosCalibration          = ParseXYZKeys(kv, "RightHandPosOffset",          cal.rightHandPosOffset,          VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cal.hasRightHandPosCalibration;
			cal.hasRightHandAngCalibration          = ParseXYZKeys(kv, "RightHandAngOffset",          cal.rightHandAngOffset,          VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cal.hasRightHandAngCalibration;
			cal.hasLeftHandPosCalibration           = ParseXYZKeys(kv, "LeftHandPosOffset",           cal.leftHandPosOffset,           VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cal.hasLeftHandPosCalibration;
			cal.hasLeftHandAngCalibration           = ParseXYZKeys(kv, "LeftHandAngOffset",           cal.leftHandAngOffset,           VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cal.hasLeftHandAngCalibration;
			cal.hasCameraPosCalibration             = ParseXYZKeys(kv, "CameraPosOffset",             cal.cameraPosOffset,             VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cal.hasCameraPosCalibration;
			cal.hasCameraAngCalibration             = ParseXYZKeys(kv, "CameraAngOffset",             cal.cameraAngOffset,             VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cal.hasCameraAngCalibration;
			cal.hasFlashlightPosCalibration         = ParseXYZKeys(kv, "FlashlightPosOffset",         cal.flashlightPosOffset,         VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cal.hasFlashlightPosCalibration;
			cal.hasFlashlightAngCalibration         = ParseXYZKeys(kv, "FlashlightAngOffset",         cal.flashlightAngOffset,         VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cal.hasFlashlightAngCalibration;
			cal.hasFlashlightOverhandPosCalibration = ParseXYZKeys(kv, "FlashlightOverhandPosOffset", cal.flashlightOverhandPosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cal.hasFlashlightOverhandPosCalibration;
			cal.hasFlashlightOverhandAngCalibration = ParseXYZKeys(kv, "FlashlightOverhandAngOffset", cal.flashlightOverhandAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cal.hasFlashlightOverhandAngCalibration;
			cal.hasPhonePosCalibration              = ParseXYZKeys(kv, "PhonePosOffset",              cal.phonePosOffset,              VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cal.hasPhonePosCalibration;
			cal.hasPhoneAngCalibration              = ParseXYZKeys(kv, "PhoneAngOffset",              cal.phoneAngOffset,              VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cal.hasPhoneAngCalibration;
		}

		void ParseConfigFileSections(
			std::istream& in,
			std::unordered_map<std::string, std::string>& outGlobal,
			std::map<std::string, std::unordered_map<std::string, std::string>>& outCtrlSections)
		{
			std::string rawLine;
			std::string currentCtrl;
			bool firstLine = true;
			while (std::getline(in, rawLine))
			{
				const std::string line = CleanConfigLine(std::move(rawLine), firstLine);
				if (line.empty())
					continue;
				if (line.front() == '[' && line.back() == ']')
				{
					const std::string header = ToLowerAscii(Trim(line.substr(1, line.size() - 2)));
					constexpr const char* kPrefix = "controller:";
					constexpr size_t kPrefixLen = 11u;
					if (header.size() > kPrefixLen && header.compare(0, kPrefixLen, kPrefix) == 0)
					{
						currentCtrl = NormalizeControllerType(header.substr(kPrefixLen));
					}
					else
					{
						currentCtrl.clear();
					}
					continue;
				}
				const size_t eqPos = line.find('=');
				if (eqPos == std::string::npos)
					continue;
				const std::string k = Trim(line.substr(0, eqPos));
				const std::string v = Trim(line.substr(eqPos + 1));
				if (k.empty())
					continue;
				if (currentCtrl.empty())
					outGlobal[k] = v;
				else
					outCtrlSections[currentCtrl][k] = v;
			}
		}

		VRConfig LoadFromRootInternal(const std::string& controllerType, const std::filesystem::path& root)
		{
			std::unordered_map<std::string, std::string> globalConfig;
			std::map<std::string, std::unordered_map<std::string, std::string>> ctrlSections;
			{
				std::ifstream cfgIn(root / L"VR" / L"config.txt");
				if (cfgIn.is_open())
					ParseConfigFileSections(cfgIn, globalConfig, ctrlSections);
			}

			VRConfig cfg{};
			if (!globalConfig.empty())
				ApplyConfigMap(globalConfig, cfg);

			std::string profilesText;
			{
				std::ifstream profIn(root / L"VR" / L"controller_profiles.txt");
				if (profIn.is_open())
				{
					std::ostringstream ss;
					ss << profIn.rdbuf();
					profilesText = ss.str();
				}
			}

			for (const auto& sec : ctrlSections)
			{
				VRControllerCalibration parsedCal{};
				ParseCalibrationFromMap(sec.second, parsedCal);
				if (parsedCal.HasAnyCalibration())
				{
					if (!profilesText.empty())
					{
						std::unordered_map<std::string, std::string> mergedSecMap = sec.second;
						std::istringstream profStream(profilesText);
						MergeControllerProfilesStream(profStream, sec.first, mergedSecMap);
						VRControllerCalibration mergedCal{};
						ParseCalibrationFromMap(mergedSecMap, mergedCal);
						// Preserve partial per-axis overrides by inheriting unspecified axes from controller_profiles.txt
						// while keeping has*Calibration flags strictly from the user's [controller:<type>] section.
						parsedCal.rightHandPosOffset          = mergedCal.rightHandPosOffset;
						parsedCal.rightHandAngOffset          = mergedCal.rightHandAngOffset;
						parsedCal.leftHandPosOffset           = mergedCal.leftHandPosOffset;
						parsedCal.leftHandAngOffset           = mergedCal.leftHandAngOffset;
						parsedCal.cameraPosOffset             = mergedCal.cameraPosOffset;
						parsedCal.cameraAngOffset             = mergedCal.cameraAngOffset;
						parsedCal.flashlightPosOffset         = mergedCal.flashlightPosOffset;
						parsedCal.flashlightAngOffset         = mergedCal.flashlightAngOffset;
						parsedCal.flashlightOverhandPosOffset = mergedCal.flashlightOverhandPosOffset;
						parsedCal.flashlightOverhandAngOffset = mergedCal.flashlightOverhandAngOffset;
						parsedCal.phonePosOffset              = mergedCal.phonePosOffset;
						parsedCal.phoneAngOffset              = mergedCal.phoneAngOffset;
					}
					cfg.controllerCalibrations[sec.first] = parsedCal;
				}
			}

			const std::string activeType = NormalizeControllerType(controllerType);
			cfg.activeControllerType = activeType;

			// Select active controller overrides:
			// 1. Dedicated [controller:<activeType>] section if present.
			// 2. Legacy top-level offsets ONLY when no [controller:*] sections exist yet (seamless migration).
			// 3. Otherwise clean (no overrides) so one controller's calibration never bleeds into another.
			std::unordered_map<std::string, std::string> activeUserCalMap;
			const auto secIt = ctrlSections.find(activeType);
			if (secIt != ctrlSections.end())
			{
				activeUserCalMap = secIt->second;
				VRControllerCalibration activeCal{};
				if (const auto calIt = cfg.controllerCalibrations.find(activeType); calIt != cfg.controllerCalibrations.end())
					activeCal = calIt->second;
				ApplyControllerCalibrationToConfig(activeCal, cfg);
			}
			else if (ctrlSections.empty())
			{
				activeUserCalMap = globalConfig;
			}
			else
			{
				ApplyControllerCalibrationToConfig(VRControllerCalibration{}, cfg);
			}

			// Merge controller_profiles.txt defaults for uncalibrated keys without setting has*Calibration=true
			// so SaveConfigToFile never freezes controller defaults into VR\config.txt.
			if (!profilesText.empty())
			{
				std::unordered_map<std::string, std::string> mergedMap = activeUserCalMap;
				std::istringstream profIn(profilesText);
				MergeControllerProfilesStream(profIn, activeType, mergedMap);
				VRConfig mergedCfg = cfg;
				ApplyConfigMap(mergedMap, mergedCfg);
				// Copy all 12 offset vectors from mergedCfg so partial per-axis user overrides
				// (e.g. only RightHandPosOffsetX) still inherit the remaining axes from controller_profiles.txt,
				// while keeping has*Calibration flags strictly from the active controller's user overrides.
				cfg.rightHandPosOffset          = mergedCfg.rightHandPosOffset;
				cfg.rightHandAngOffset          = mergedCfg.rightHandAngOffset;
				cfg.leftHandPosOffset           = mergedCfg.leftHandPosOffset;
				cfg.leftHandAngOffset           = mergedCfg.leftHandAngOffset;
				cfg.cameraPosOffset             = mergedCfg.cameraPosOffset;
				cfg.cameraAngOffset             = mergedCfg.cameraAngOffset;
				cfg.flashlightPosOffset         = mergedCfg.flashlightPosOffset;
				cfg.flashlightAngOffset         = mergedCfg.flashlightAngOffset;
				cfg.flashlightOverhandPosOffset = mergedCfg.flashlightOverhandPosOffset;
				cfg.flashlightOverhandAngOffset = mergedCfg.flashlightOverhandAngOffset;
				cfg.phonePosOffset              = mergedCfg.phonePosOffset;
				cfg.phoneAngOffset              = mergedCfg.phoneAngOffset;
			}

			cfg.effectiveAntiAliasing = cfg.antiAliasing;
			if (!(cfg.explicitAntiAliasing && cfg.antiAliasing == 0u))
			{
				std::ifstream vidIn(root / L"infra" / L"cfg" / L"video.txt");
				if (vidIn.is_open())
				{
					std::string vLine;
					while (std::getline(vidIn, vLine))
					{
						std::string k, v;
						size_t qs = 0, qe = 0;
						if (TryExtractQuotedPair(vLine, k, v, qs, qe) && k == "setting.mat_antialias" && qs != std::string::npos)
						{
							long vidAA = 0;
							if (ParseIntStrict(v, vidAA) && (vidAA == 2 || vidAA == 4 || vidAA == 8))
								cfg.effectiveAntiAliasing = std::max(cfg.effectiveAntiAliasing, static_cast<uint32_t>(vidAA));
						}
					}
				}
			}
			return cfg;
		}
	}

	std::string Trim(const std::string& s)
	{
		size_t start = 0;
		while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
			++start;
		size_t end = s.size();
		while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
			--end;
		return s.substr(start, end - start);
	}

	std::string ToLowerAscii(const std::string& s)
	{
		std::string out = s;
		for (char& ch : out)
			ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		return out;
	}

	std::string NormalizeControllerType(const std::string& raw)
	{
		std::string s = ToLowerAscii(Trim(raw));
		std::string out;
		out.reserve(s.size());
		for (char ch : s)
		{
			if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.')
				out.push_back(ch);
			else if (ch == ' ' || ch == '\t')
				out.push_back('_');
		}
		if (out.empty())
			return "default";
		return out;
	}

	void ExtractActiveControllerCalibration(const VRConfig& cfg, VRControllerCalibration& outCal) noexcept
	{
		outCal.rightHandPosOffset          = cfg.rightHandPosOffset;
		outCal.rightHandAngOffset          = cfg.rightHandAngOffset;
		outCal.leftHandPosOffset           = cfg.leftHandPosOffset;
		outCal.leftHandAngOffset           = cfg.leftHandAngOffset;
		outCal.cameraPosOffset             = cfg.cameraPosOffset;
		outCal.cameraAngOffset             = cfg.cameraAngOffset;
		outCal.flashlightPosOffset         = cfg.flashlightPosOffset;
		outCal.flashlightAngOffset         = cfg.flashlightAngOffset;
		outCal.flashlightOverhandPosOffset = cfg.flashlightOverhandPosOffset;
		outCal.flashlightOverhandAngOffset = cfg.flashlightOverhandAngOffset;
		outCal.phonePosOffset              = cfg.phonePosOffset;
		outCal.phoneAngOffset              = cfg.phoneAngOffset;

		outCal.hasRightHandPosCalibration          = cfg.hasRightHandPosCalibration;
		outCal.hasRightHandAngCalibration          = cfg.hasRightHandAngCalibration;
		outCal.hasLeftHandPosCalibration           = cfg.hasLeftHandPosCalibration;
		outCal.hasLeftHandAngCalibration           = cfg.hasLeftHandAngCalibration;
		outCal.hasCameraPosCalibration             = cfg.hasCameraPosCalibration;
		outCal.hasCameraAngCalibration             = cfg.hasCameraAngCalibration;
		outCal.hasFlashlightPosCalibration         = cfg.hasFlashlightPosCalibration;
		outCal.hasFlashlightAngCalibration         = cfg.hasFlashlightAngCalibration;
		outCal.hasFlashlightOverhandPosCalibration = cfg.hasFlashlightOverhandPosCalibration;
		outCal.hasFlashlightOverhandAngCalibration = cfg.hasFlashlightOverhandAngCalibration;
		outCal.hasPhonePosCalibration              = cfg.hasPhonePosCalibration;
		outCal.hasPhoneAngCalibration              = cfg.hasPhoneAngCalibration;
	}

	void ApplyControllerCalibrationToConfig(const VRControllerCalibration& cal, VRConfig& cfg) noexcept
	{
		cfg.rightHandPosOffset          = cal.rightHandPosOffset;
		cfg.rightHandAngOffset          = cal.rightHandAngOffset;
		cfg.leftHandPosOffset           = cal.leftHandPosOffset;
		cfg.leftHandAngOffset           = cal.leftHandAngOffset;
		cfg.cameraPosOffset             = cal.cameraPosOffset;
		cfg.cameraAngOffset             = cal.cameraAngOffset;
		cfg.flashlightPosOffset         = cal.flashlightPosOffset;
		cfg.flashlightAngOffset         = cal.flashlightAngOffset;
		cfg.flashlightOverhandPosOffset = cal.flashlightOverhandPosOffset;
		cfg.flashlightOverhandAngOffset = cal.flashlightOverhandAngOffset;
		cfg.phonePosOffset              = cal.phonePosOffset;
		cfg.phoneAngOffset              = cal.phoneAngOffset;

		cfg.hasRightHandPosCalibration          = cal.hasRightHandPosCalibration;
		cfg.hasRightHandAngCalibration          = cal.hasRightHandAngCalibration;
		cfg.hasLeftHandPosCalibration           = cal.hasLeftHandPosCalibration;
		cfg.hasLeftHandAngCalibration           = cal.hasLeftHandAngCalibration;
		cfg.hasCameraPosCalibration             = cal.hasCameraPosCalibration;
		cfg.hasCameraAngCalibration             = cal.hasCameraAngCalibration;
		cfg.hasFlashlightPosCalibration         = cal.hasFlashlightPosCalibration;
		cfg.hasFlashlightAngCalibration         = cal.hasFlashlightAngCalibration;
		cfg.hasFlashlightOverhandPosCalibration = cal.hasFlashlightOverhandPosCalibration;
		cfg.hasFlashlightOverhandAngCalibration = cal.hasFlashlightOverhandAngCalibration;
		cfg.hasPhonePosCalibration              = cal.hasPhonePosCalibration;
		cfg.hasPhoneAngCalibration              = cal.hasPhoneAngCalibration;
	}

	void MergeControllerCalibration(const VRControllerCalibration& incoming, VRControllerCalibration& target) noexcept
	{
		if (incoming.hasRightHandPosCalibration)          { target.rightHandPosOffset = incoming.rightHandPosOffset; target.hasRightHandPosCalibration = true; }
		if (incoming.hasRightHandAngCalibration)          { target.rightHandAngOffset = incoming.rightHandAngOffset; target.hasRightHandAngCalibration = true; }
		if (incoming.hasLeftHandPosCalibration)           { target.leftHandPosOffset = incoming.leftHandPosOffset; target.hasLeftHandPosCalibration = true; }
		if (incoming.hasLeftHandAngCalibration)           { target.leftHandAngOffset = incoming.leftHandAngOffset; target.hasLeftHandAngCalibration = true; }
		if (incoming.hasCameraPosCalibration)             { target.cameraPosOffset = incoming.cameraPosOffset; target.hasCameraPosCalibration = true; }
		if (incoming.hasCameraAngCalibration)             { target.cameraAngOffset = incoming.cameraAngOffset; target.hasCameraAngCalibration = true; }
		if (incoming.hasFlashlightPosCalibration)         { target.flashlightPosOffset = incoming.flashlightPosOffset; target.hasFlashlightPosCalibration = true; }
		if (incoming.hasFlashlightAngCalibration)         { target.flashlightAngOffset = incoming.flashlightAngOffset; target.hasFlashlightAngCalibration = true; }
		if (incoming.hasFlashlightOverhandPosCalibration) { target.flashlightOverhandPosOffset = incoming.flashlightOverhandPosOffset; target.hasFlashlightOverhandPosCalibration = true; }
		if (incoming.hasFlashlightOverhandAngCalibration) { target.flashlightOverhandAngOffset = incoming.flashlightOverhandAngOffset; target.hasFlashlightOverhandAngCalibration = true; }
		if (incoming.hasPhonePosCalibration)              { target.phonePosOffset = incoming.phonePosOffset; target.hasPhonePosCalibration = true; }
		if (incoming.hasPhoneAngCalibration)              { target.phoneAngOffset = incoming.phoneAngOffset; target.hasPhoneAngCalibration = true; }
	}

	void CommitActiveControllerCalibration(VRConfig& snapshot, bool upgradedFromDefault) noexcept
	{
		if (snapshot.activeControllerType == "default")
			return;
		VRControllerCalibration activeCal{};
		ExtractActiveControllerCalibration(snapshot, activeCal);
		auto existingIt = snapshot.controllerCalibrations.find(snapshot.activeControllerType);
		if (upgradedFromDefault && existingIt != snapshot.controllerCalibrations.end())
		{
			if (activeCal.HasAnyCalibration())
				MergeControllerCalibration(activeCal, existingIt->second);
			ApplyControllerCalibrationToConfig(existingIt->second, snapshot);
			return;
		}
		if (activeCal.HasAnyCalibration())
			snapshot.controllerCalibrations[snapshot.activeControllerType] = activeCal;
		else
			snapshot.controllerCalibrations.erase(snapshot.activeControllerType);
	}

	float ParseLengthToCm(const std::string& raw, float defaultCm, bool allowBareMeters)
	{
		std::string s = ToLowerAscii(Trim(raw));
		for (char& ch : s)
			if (ch == ',') ch = '.';

		if (s.empty() || s == "auto" || s == "default")
			return 0.0f;

		size_t ftSep = s.find('\'');
		size_t ftSepLen = 1;
		if (ftSep == std::string::npos)
		{
			ftSep = s.find("ft");
			ftSepLen = 2;
		}
		if (ftSep != std::string::npos)
		{
			float feet = 0.0f;
			if (!ParseFloatStrict(s.substr(0, ftSep), feet) || feet < 0.0f)
				return defaultCm;
			std::string rest = Trim(s.substr(ftSep + ftSepLen));
			if (!StripSuffixTrimmed(rest, "inches") && !StripSuffixTrimmed(rest, "inch") && !StripSuffixTrimmed(rest, "in"))
				StripSuffixTrimmed(rest, "\"");
			float inches = 0.0f;
			if (!rest.empty() && (!ParseFloatStrict(rest, inches) || inches < 0.0f))
				return defaultCm;
			const float cm = (feet * 12.0f + inches) * 2.54f;
			return std::isfinite(cm) ? cm : defaultCm;
		}

		float multiplier = 1.0f;
		bool hasExplicitUnit = false;
		if (StripSuffixTrimmed(s, "inches") || StripSuffixTrimmed(s, "inch") || StripSuffixTrimmed(s, "in") || StripSuffixTrimmed(s, "\""))
		{
			multiplier = 2.54f;
			hasExplicitUnit = true;
		}
		else if (StripSuffixTrimmed(s, "cm"))
		{
			multiplier = 1.0f;
			hasExplicitUnit = true;
		}
		else if (StripSuffixTrimmed(s, "mm"))
		{
			multiplier = 0.1f;
			hasExplicitUnit = true;
		}
		else if (StripSuffixTrimmed(s, "m"))
		{
			multiplier = 100.0f;
			hasExplicitUnit = true;
		}

		float val = 0.0f;
		if (!ParseFloatStrict(s, val) || val < 0.0f)
			return defaultCm;
		if (val == 0.0f)
			return 0.0f;
		if (!hasExplicitUnit && allowBareMeters && val > 0.5f && val < 3.0f)
			multiplier = 100.0f;
		const float cm = val * multiplier;
		return std::isfinite(cm) ? cm : defaultCm;
	}

	std::string FormatCmCompact(float cm)
	{
		if (!std::isfinite(cm))
			cm = 0.0f;
		char buf[32]{};
		const float rounded = std::round(cm * 10.0f) * 0.1f;
		if (std::fabs(rounded - std::round(rounded)) < 0.05f)
			std::snprintf(buf, sizeof(buf), "%ld", std::lround(rounded));
		else
			std::snprintf(buf, sizeof(buf), "%.1f", rounded);
		for (char* p = buf; *p; ++p)
			if (*p == ',') *p = '.';
		return std::string(buf);
	}

	std::string FormatInchesCompact(float cm)
	{
		if (!std::isfinite(cm))
			cm = 0.0f;
		char buf[32]{};
		std::snprintf(buf, sizeof(buf), "%.1f", cm / 2.54f);
		for (char* p = buf; *p; ++p)
			if (*p == ',') *p = '.';
		return std::string(buf);
	}

	InventoryMode ParseInventoryMode(const std::string& val)
	{
		const std::string lower = ToLowerAscii(Trim(val));
		if (lower == "classic" || lower == "off" || lower == "false" || lower == "0" ||
			lower == "no" || lower == "none" || lower == "disabled" || lower == "buttons")
			return InventoryMode::Classic;
		if (lower == "holster" || lower == "belt" || lower == "true" || lower == "1" ||
			lower == "on" || lower == "yes")
			return InventoryMode::Holster;
		return InventoryMode::Holster;
	}

	const char* InventoryModeToString(InventoryMode mode)
	{
		switch (mode)
		{
		case InventoryMode::Classic: return "classic";
		case InventoryMode::Holster:
		default:                     return "holster";
		}
	}

	CameraFlashMode ParseCameraFlashMode(const std::string& val)
	{
		const std::string lower = ToLowerAscii(Trim(val));
		if (lower == "off" || lower == "0" || lower == "false")
			return CameraFlashMode::Off;
		if (lower == "on" || lower == "1" || lower == "always")
			return CameraFlashMode::On;
		return CameraFlashMode::Auto;
	}

	const char* CameraFlashModeToString(CameraFlashMode mode)
	{
		switch (mode)
		{
		case CameraFlashMode::Off:  return "off";
		case CameraFlashMode::On:   return "on";
		case CameraFlashMode::Auto:
		default:                    return "auto";
		}
	}

	MoveRelativeToMode ParseMoveRelativeToMode(const std::string& val)
	{
		const std::string lower = ToLowerAscii(Trim(val));
		if (lower == "hand" || lower == "controller" || lower == "wand")
			return MoveRelativeToMode::Hand;
		return MoveRelativeToMode::Head;
	}

	const char* MoveRelativeToModeToString(MoveRelativeToMode mode)
	{
		return (mode == MoveRelativeToMode::Hand) ? "hand" : "head";
	}

	SpatialAudioMode ParseSpatialAudioMode(const std::string& val)
	{
		const std::string lower = ToLowerAscii(Trim(val));
		if (lower == "native" || lower == "off" || lower == "disabled")
			return SpatialAudioMode::Native;
		return SpatialAudioMode::SteamAudio;
	}

	const char* SpatialAudioModeToString(SpatialAudioMode mode)
	{
		return (mode == SpatialAudioMode::Native) ? "native" : "steam_audio";
	}

	WaterReflectionMode ParseWaterReflectionMode(const std::string& val)
	{
		const std::string lower = ToLowerAscii(Trim(val));
		if (lower == "full" || lower == "all" || lower == "entities" || lower == "high")
			return WaterReflectionMode::Full;
		if (lower == "cheap" || lower == "off" || lower == "none" || lower == "cubemap" || lower == "low" || lower == "0")
			return WaterReflectionMode::Cheap;
		if (lower == "world" || lower == "worldonly" || lower == "world_only" || lower == "medium")
			return WaterReflectionMode::WorldOnly;
		return WaterReflectionMode::WorldOnly;
	}

	const char* WaterReflectionModeToString(WaterReflectionMode mode)
	{
		switch (mode)
		{
		case WaterReflectionMode::Full:  return "full";
		case WaterReflectionMode::Cheap: return "cheap";
		case WaterReflectionMode::WorldOnly:
		default:                         return "world";
		}
	}

	void ParseKeyValueStream(std::istream& in, std::unordered_map<std::string, std::string>& outMap)
	{
		std::map<std::string, std::unordered_map<std::string, std::string>> ignoredSections;
		ParseConfigFileSections(in, outMap, ignoredSections);
	}

	void MergeControllerProfilesStream(
		std::istream& in,
		const std::string& controllerType,
		std::unordered_map<std::string, std::string>& inOutMap)
	{
		std::unordered_map<std::string, std::unordered_map<std::string, std::string>> profiles;
		std::string rawLine;
		std::string section = "default";
		bool firstLine = true;
		while (std::getline(in, rawLine))
		{
			const std::string line = CleanConfigLine(std::move(rawLine), firstLine);
			if (line.empty())
				continue;
			if (line.front() == '[' && line.back() == ']')
			{
				section = NormalizeControllerType(line.substr(1, line.size() - 2));
				continue;
			}
			const size_t eq = line.find('=');
			if (eq == std::string::npos)
				continue;
			const std::string k = Trim(line.substr(0, eq));
			const std::string v = Trim(line.substr(eq + 1));
			if (!k.empty())
				profiles[section][k] = v;
		}

		auto applySection = [&](const std::string& name) {
			const auto it = profiles.find(NormalizeControllerType(name));
			if (it == profiles.end())
				return;
			for (const auto& kv : it->second)
				inOutMap.emplace(kv.first, kv.second);
		};

		const std::string normType = NormalizeControllerType(controllerType);
		if (normType != "default")
			applySection(normType);
		applySection("default");
	}

	bool HasControllerProfileSection(
		std::istream& in,
		const std::string& controllerType)
	{
		const std::string wanted = NormalizeControllerType(controllerType);
		if (wanted == "default")
			return false;

		std::string rawLine;
		std::string section = "default";
		bool firstLine = true;
		while (std::getline(in, rawLine))
		{
			const std::string line = CleanConfigLine(std::move(rawLine), firstLine);
			if (line.empty())
				continue;
			if (line.front() == '[' && line.back() == ']')
			{
				section = NormalizeControllerType(line.substr(1, line.size() - 2));
				continue;
			}
			if (section == wanted && line.find('=') != std::string::npos)
				return true;
		}
		return false;
	}

	void ApplyConfigMap(const std::unordered_map<std::string, std::string>& kv, VRConfig& cfg)
	{
		cfg.snapTurning   = ParseBoolKey(kv, "SnapTurning", cfg.snapTurning);
		cfg.snapTurnAngle = ParseClampedFloat(kv, "SnapTurnAngle", cfg.snapTurnAngle, VRConfigBounds::kSnapTurnAngleMinDeg, VRConfigBounds::kSnapTurnAngleMaxDeg);
		cfg.turnSpeed     = ParseClampedFloat(kv, "TurnSpeed", cfg.turnSpeed, VRConfigBounds::kTurnSpeedMin, VRConfigBounds::kTurnSpeedMax);
		cfg.leftHanded    = ParseBoolKey(kv, "LeftHanded", cfg.leftHanded);
		cfg.vrScale       = ParseClampedFloat(kv, "VRScale", cfg.vrScale, VRConfigBounds::kVRScaleMin, VRConfigBounds::kVRScaleMax);
		cfg.ipdScale      = ParseClampedFloat(kv, "IPDScale", cfg.ipdScale, VRConfigBounds::kIPDScaleMin, VRConfigBounds::kIPDScaleMax);

		if (const auto itAA = kv.find("AntiAliasing"); itAA != kv.end())
		{
			long parsedAA = -1;
			if (ParseIntStrict(itAA->second, parsedAA) &&
				(parsedAA == 0 || parsedAA == 2 || parsedAA == 4 || parsedAA == 8))
			{
				cfg.explicitAntiAliasing = true;
				cfg.antiAliasing = static_cast<uint32_t>(parsedAA);
			}
			else
			{
				cfg.explicitAntiAliasing = false;
				cfg.antiAliasing = 8u;
			}
		}
		cfg.effectiveAntiAliasing = cfg.antiAliasing;

		cfg.renderScale         = ParseClampedFloat(kv, "RenderScale", cfg.renderScale, VRConfigBounds::kRenderScaleMin, VRConfigBounds::kRenderScaleMax);
		cfg.maxEyeResolution    = ParseClampedInt(kv, "MaxEyeResolution", cfg.maxEyeResolution, VRConfigBounds::kMaxEyeResolutionMin, VRConfigBounds::kMaxEyeResolutionMax);
		cfg.renderWindow        = static_cast<uint32_t>(ParseClampedInt(kv, "RenderWindow", static_cast<int>(cfg.renderWindow), VRConfigBounds::kRenderWindowMin, VRConfigBounds::kRenderWindowMax));
		cfg.mirrorFill          = ParseBoolKey(kv, "MirrorFill", cfg.mirrorFill);
		cfg.desktopWindowWidth  = ParseClampedInt(kv, "DesktopWindowWidth", cfg.desktopWindowWidth, VRConfigBounds::kDesktopWidthMin, VRConfigBounds::kDesktopWidthMax);
		cfg.desktopWindowHeight = ParseClampedInt(kv, "DesktopWindowHeight", cfg.desktopWindowHeight, VRConfigBounds::kDesktopHeightMin, VRConfigBounds::kDesktopHeightMax);

		cfg.useTipDistanceCm  = ParseClampedFloat(kv, "UseTipDistance", cfg.useTipDistanceCm, VRConfigBounds::kUseTipDistanceMinCm, VRConfigBounds::kUseTipDistanceMaxCm);
		cfg.useTouchRadiusCm  = ParseClampedFloat(kv, "UseTouchRadius", cfg.useTouchRadiusCm, VRConfigBounds::kUseTouchRadiusMinCm, VRConfigBounds::kUseTouchRadiusMaxCm);
		cfg.touchToOpenDoors  = ParseBoolKey(kv, "TouchToOpenDoors", cfg.touchToOpenDoors);
		cfg.menuSeatHeightCm  = ParseClampedFloat(kv, "MenuSeatHeight", cfg.menuSeatHeightCm, VRConfigBounds::kMenuSeatHeightMinCm, VRConfigBounds::kMenuSeatHeightMaxCm);
		cfg.menuSeatForwardCm = ParseClampedFloat(kv, "MenuSeatForward", cfg.menuSeatForwardCm, VRConfigBounds::kMenuSeatForwardMinCm, VRConfigBounds::kMenuSeatForwardMaxCm);
		cfg.introSeatHeightCm = ParseClampedFloat(kv, "IntroSeatHeight", cfg.introSeatHeightCm, VRConfigBounds::kIntroSeatHeightMinCm, VRConfigBounds::kIntroSeatHeightMaxCm);
		cfg.carSeatHeightCm   = ParseClampedFloat(kv, "CarSeatHeight", cfg.carSeatHeightCm, VRConfigBounds::kCarSeatHeightMinCm, VRConfigBounds::kCarSeatHeightMaxCm);

		cfg.multiThreadedRendering = ParseBoolKey(kv, "MultiThreadedRendering", cfg.multiThreadedRendering);
		if (const auto itW = kv.find("WaterReflections"); itW != kv.end())
			cfg.waterReflections = ParseWaterReflectionMode(itW->second);
		if (const auto itWR = kv.find("WaterResolution"); itWR != kv.end())
		{
			long parsedWR = cfg.waterResolution;
			if (ParseIntStrict(itWR->second, parsedWR))
				cfg.waterResolution = VRMath::SanitizeWaterResolution(static_cast<int>(parsedWR));
		}
		cfg.keepActiveInBackground = ParseBoolKey(kv, "KeepActiveInBackground", cfg.keepActiveInBackground);
		cfg.vramOffload            = ParseBoolKey(kv, "VRAMOffload", cfg.vramOffload);
		cfg.dxvkTextureMemoryMB    = ParseClampedInt(kv, "DXVKTextureMemoryMB", cfg.dxvkTextureMemoryMB, VRConfigBounds::kDxvkTextureMemoryMinMB, VRConfigBounds::kDxvkTextureMemoryMaxMB);
		cfg.enableDebugLog         = ParseBoolKey(kv, "EnableDebugLog", cfg.enableDebugLog);
		cfg.debugFingerLog         = ParseBoolKey(kv, "DebugFingerLog", cfg.debugFingerLog);
		cfg.bareHandPitchOffsetDeg = ParseClampedFloat(kv, "BareHandPitchOffsetDeg", cfg.bareHandPitchOffsetDeg, VRConfigBounds::kBareHandAngleMinDeg, VRConfigBounds::kBareHandAngleMaxDeg);
		cfg.bareHandYawOffsetDeg   = ParseClampedFloat(kv, "BareHandYawOffsetDeg", cfg.bareHandYawOffsetDeg, VRConfigBounds::kBareHandAngleMinDeg, VRConfigBounds::kBareHandAngleMaxDeg);

		if (const auto it = kv.find("SpatialAudioMode"); it != kv.end())
			cfg.spatialAudioMode = ParseSpatialAudioMode(it->second);
		cfg.spatialAudioOcclusion = ParseBoolKey(kv, "SpatialAudioOcclusion", cfg.spatialAudioOcclusion);
		cfg.spatialAudioRoomSend  = ParseClampedFloat(kv, "SpatialAudioRoomSend", cfg.spatialAudioRoomSend, VRConfigBounds::kSpatialAudioRoomSendMin, VRConfigBounds::kSpatialAudioRoomSendMax);

		if (const auto itInv = kv.find("InventoryMode"); itInv != kv.end())
			cfg.inventoryMode = ParseInventoryMode(itInv->second);

		if (const auto it = kv.find("PlayerHeight"); it != kv.end())
		{
			const float cm = ParseLengthToCm(it->second, 0.0f, true);
			cfg.playerHeightCm = (cm > 0.0f) ? std::clamp(cm, VRConfigBounds::kPlayerHeightMinCm, VRConfigBounds::kPlayerHeightMaxCm) : 0.0f;
		}
		if (const auto it = kv.find("PlayerInseam"); it != kv.end())
		{
			const float cm = ParseLengthToCm(it->second, 0.0f, false);
			cfg.playerInseamCm = (cm > 0.0f) ? std::clamp(cm, VRConfigBounds::kPlayerInseamMinCm, VRConfigBounds::kPlayerInseamMaxCm) : 0.0f;
		}
		if (kv.find("MeasuredEyeHeightCm") != kv.end())
		{
			const float cm = ParseClampedFloat(kv, "MeasuredEyeHeightCm", 0.0f, 0.0f, VRConfigBounds::kMeasuredEyeMaxCm);
			cfg.measuredEyeHeightCm = (cm >= VRConfigBounds::kMeasuredEyeValidMinCm) ? cm : 0.0f;
		}
		cfg.measurePlayerHeightRequested = ParseBoolKey(kv, "MeasurePlayerHeight", cfg.measurePlayerHeightRequested);
		if (const auto it = kv.find("BeltHeightOffsetCm"); it != kv.end())
		{
			const float cm = ParseLengthToCm(it->second, 0.0f, false);
			if (cm <= 0.0f)
			{
				cfg.beltHeightOffsetAuto = true;
				cfg.beltHeightOffsetCm = 82.0f;
			}
			else
			{
				cfg.beltHeightOffsetAuto = false;
				cfg.beltHeightOffsetCm = std::clamp(cm, VRConfigBounds::kBeltHeightOffsetMinCm, VRConfigBounds::kBeltHeightOffsetMaxCm);
			}
		}
		cfg.showBatteryCounts         = ParseBoolKey(kv, "ShowBatteryCounts", cfg.showBatteryCounts);
		cfg.showFlashlightBatteryRing = ParseBoolKey(kv, "ShowFlashlightBatteryRing", cfg.showFlashlightBatteryRing);

		if (const auto it = kv.find("CameraFlashMode"); it != kv.end())
			cfg.cameraFlashMode = ParseCameraFlashMode(it->second);
		cfg.cameraFlashBlindingStrength = ParseClampedFloat(kv, "CameraFlashBlindingStrength", cfg.cameraFlashBlindingStrength, VRConfigBounds::kCameraFlashStrengthMin, VRConfigBounds::kCameraFlashStrengthMax);

		cfg.realCrouch             = ParseBoolKey(kv, "RealCrouch", cfg.realCrouch);
		cfg.realCrouchDropCm       = ParseClampedFloat(kv, "RealCrouchDropCm", cfg.realCrouchDropCm, VRConfigBounds::kRealCrouchDropMinCm, VRConfigBounds::kRealCrouchDropMaxCm);
		cfg.realCrouchHysteresisCm = ParseClampedFloat(kv, "RealCrouchHysteresisCm", cfg.realCrouchHysteresisCm, VRConfigBounds::kRealCrouchHystMinCm, VRConfigBounds::kRealCrouchHystMaxCm);

		if (const auto it = kv.find("MoveRelativeTo"); it != kv.end())
			cfg.moveRelativeTo = ParseMoveRelativeToMode(it->second);

		cfg.subtitlesDistance    = ParseClampedFloat(kv, "SubtitlesDistance", cfg.subtitlesDistance, VRConfigBounds::kSubtitlesDistMin, VRConfigBounds::kSubtitlesDistMax);
		cfg.subtitlesHeight      = ParseClampedFloat(kv, "SubtitlesHeight", cfg.subtitlesHeight, VRConfigBounds::kSubtitlesHeightMin, VRConfigBounds::kSubtitlesHeightMax);
		cfg.subtitlesWidth       = ParseClampedFloat(kv, "SubtitlesWidth", cfg.subtitlesWidth, VRConfigBounds::kSubtitlesWidthMin, VRConfigBounds::kSubtitlesWidthMax);
		cfg.subtitlesMinDuration = ParseClampedFloat(kv, "SubtitlesMinDuration", cfg.subtitlesMinDuration, VRConfigBounds::kSubtitlesMinDurationMin, VRConfigBounds::kSubtitlesMinDurationMax);
		cfg.vrPostProcessing     = ParseBoolKey(kv, "VRPostProcessing", cfg.vrPostProcessing);
		cfg.skipIntro            = ParseBoolKey(kv, "SkipIntro", cfg.skipIntro);

		cfg.hasRightHandPosCalibration = ParseXYZKeys(kv, "RightHandPosOffset", cfg.rightHandPosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cfg.hasRightHandPosCalibration;
		cfg.hasRightHandAngCalibration = ParseXYZKeys(kv, "RightHandAngOffset", cfg.rightHandAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cfg.hasRightHandAngCalibration;
		cfg.hasLeftHandPosCalibration  = ParseXYZKeys(kv, "LeftHandPosOffset", cfg.leftHandPosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cfg.hasLeftHandPosCalibration;
		cfg.hasLeftHandAngCalibration  = ParseXYZKeys(kv, "LeftHandAngOffset", cfg.leftHandAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cfg.hasLeftHandAngCalibration;
		cfg.hasCameraPosCalibration     = ParseXYZKeys(kv, "CameraPosOffset", cfg.cameraPosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cfg.hasCameraPosCalibration;
		cfg.hasCameraAngCalibration     = ParseXYZKeys(kv, "CameraAngOffset", cfg.cameraAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cfg.hasCameraAngCalibration;
		cfg.hasFlashlightPosCalibration         = ParseXYZKeys(kv, "FlashlightPosOffset", cfg.flashlightPosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cfg.hasFlashlightPosCalibration;
		cfg.hasFlashlightAngCalibration         = ParseXYZKeys(kv, "FlashlightAngOffset", cfg.flashlightAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cfg.hasFlashlightAngCalibration;
		cfg.hasFlashlightOverhandPosCalibration = ParseXYZKeys(kv, "FlashlightOverhandPosOffset", cfg.flashlightOverhandPosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cfg.hasFlashlightOverhandPosCalibration;
		cfg.hasFlashlightOverhandAngCalibration = ParseXYZKeys(kv, "FlashlightOverhandAngOffset", cfg.flashlightOverhandAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cfg.hasFlashlightOverhandAngCalibration;
		cfg.hasPhonePosCalibration              = ParseXYZKeys(kv, "PhonePosOffset", cfg.phonePosOffset, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax) || cfg.hasPhonePosCalibration;
		cfg.hasPhoneAngCalibration              = ParseXYZKeys(kv, "PhoneAngOffset", cfg.phoneAngOffset, VRConfigBounds::kCalibrationAngMin, VRConfigBounds::kCalibrationAngMax) || cfg.hasPhoneAngCalibration;
	}

	void ParseConfigStream(std::istream& in, VRConfig& cfg)
	{
		std::unordered_map<std::string, std::string> kv;
		ParseKeyValueStream(in, kv);
		ApplyConfigMap(kv, cfg);
	}

	VRConfig LoadFromGameDirectory(
		const std::string& controllerType,
		const std::filesystem::path& gameRootOverride)
	{
		const std::filesystem::path root = gameRootOverride.empty()
			? VRLog::GetGameRootDirectory()
			: gameRootOverride;

		const VRConfig cfg = LoadFromRootInternal(controllerType, root);
		if (gameRootOverride.empty())
			SetGlobalConfigSnapshot(cfg);
		return cfg;
	}

	bool SaveConfigToFile(const std::filesystem::path& configPath, const VRConfig& cfg)
	{
		auto sanitizeFloat = [](float v, float fallback, float lo, float hi) -> float {
			return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
		};

		const uint32_t safeAA = (cfg.antiAliasing == 0u || cfg.antiAliasing == 2u || cfg.antiAliasing == 4u || cfg.antiAliasing == 8u)
			? cfg.antiAliasing
			: 8u;

		std::ostringstream out;
		out.imbue(std::locale::classic());

		out << "# INFRA VR Configuration\n";
		out << "# Note: Some settings (marked [Requires restart]) only take effect on next game start.\n";
		out << "# When AntiAliasing > 0 (or omitted), the higher of AntiAliasing and infra/cfg/video.txt setting.mat_antialias applies; explicit AntiAliasing=0 disables MSAA.\n\n";

		out << "# === Comfort & Photosensitivity ===\n";
		out << "CameraFlashMode=" << CameraFlashModeToString(cfg.cameraFlashMode) << " # auto | on | off\n";
		out << "CameraFlashBlindingStrength=" << sanitizeFloat(cfg.cameraFlashBlindingStrength, 1.0f, VRConfigBounds::kCameraFlashStrengthMin, VRConfigBounds::kCameraFlashStrengthMax) << " # 0.0..2.0 (0.0 disables glare/whiteout)\n";
		out << "SnapTurning=" << (cfg.snapTurning ? "true" : "false") << "\n";
		out << "SnapTurnAngle=" << sanitizeFloat(cfg.snapTurnAngle, 45.0f, VRConfigBounds::kSnapTurnAngleMinDeg, VRConfigBounds::kSnapTurnAngleMaxDeg) << "\n";
		out << "TurnSpeed=" << sanitizeFloat(cfg.turnSpeed, 0.15f, VRConfigBounds::kTurnSpeedMin, VRConfigBounds::kTurnSpeedMax) << "\n";
		out << "RealCrouch=" << (cfg.realCrouch ? "true" : "false") << " # Physical room-scale crouching (set false if playing seated)\n";
		out << "RealCrouchDropCm=" << sanitizeFloat(cfg.realCrouchDropCm, 35.0f, VRConfigBounds::kRealCrouchDropMinCm, VRConfigBounds::kRealCrouchDropMaxCm) << " # Head height drop below standing height to crouch (cm)\n";
		out << "RealCrouchHysteresisCm=" << sanitizeFloat(cfg.realCrouchHysteresisCm, 5.0f, VRConfigBounds::kRealCrouchHystMinCm, VRConfigBounds::kRealCrouchHystMaxCm) << " # Hysteresis band to avoid jitter (cm)\n";
		out << "SubtitlesDistance=" << sanitizeFloat(cfg.subtitlesDistance, 1.25f, VRConfigBounds::kSubtitlesDistMin, VRConfigBounds::kSubtitlesDistMax) << " # VR subtitles placement (toggle subtitles in INFRA's Audio menu)\n";
		out << "SubtitlesHeight=" << sanitizeFloat(cfg.subtitlesHeight, -0.24f, VRConfigBounds::kSubtitlesHeightMin, VRConfigBounds::kSubtitlesHeightMax) << "\n";
		out << "SubtitlesWidth=" << sanitizeFloat(cfg.subtitlesWidth, 0.95f, VRConfigBounds::kSubtitlesWidthMin, VRConfigBounds::kSubtitlesWidthMax) << "\n";
		out << "SubtitlesMinDuration=" << sanitizeFloat(cfg.subtitlesMinDuration, 3.0f, VRConfigBounds::kSubtitlesMinDurationMin, VRConfigBounds::kSubtitlesMinDurationMax) << " # Minimum display duration for short subtitles in seconds (0.0..10.0; 0.0 = game default)\n\n";

		out << "# === Controls & Handedness ===\n";
		out << "LeftHanded=" << (cfg.leftHanded ? "true" : "false") << " # true | false\n";
		out << "MoveRelativeTo=" << MoveRelativeToModeToString(cfg.moveRelativeTo) << " # head | hand\n";
		out << "UseTipDistance=" << sanitizeFloat(cfg.useTipDistanceCm, 9.0f, VRConfigBounds::kUseTipDistanceMinCm, VRConfigBounds::kUseTipDistanceMaxCm) << " # Virtual fingertip distance in front of controller (cm)\n";
		out << "UseTouchRadius=" << sanitizeFloat(cfg.useTouchRadiusCm, 15.0f, VRConfigBounds::kUseTouchRadiusMinCm, VRConfigBounds::kUseTouchRadiusMaxCm) << " # Max distance fingertip -> object for close-range selection (cm)\n";
		out << "TouchToOpenDoors=" << (cfg.touchToOpenDoors ? "true" : "false") << " # Opt-in open/close doors by touching them (false = use Grip)\n\n";

		out << "# === Display, Eye Resolution & Desktop Mirror ===\n";
		out << "AntiAliasing=" << safeAA << " # [Requires restart] 0, 2, 4, 8\n";
		out << "RenderScale=" << sanitizeFloat(cfg.renderScale, 1.0f, VRConfigBounds::kRenderScaleMin, VRConfigBounds::kRenderScaleMax) << " # [Requires restart] VR eye resolution multiplier (0.5..2.0)\n";
		out << "MaxEyeResolution=" << std::clamp(cfg.maxEyeResolution, VRConfigBounds::kMaxEyeResolutionMin, VRConfigBounds::kMaxEyeResolutionMax) << " # [Requires restart] Per-eye max pixel dimension (1280..4096)\n";
		out << "RenderWindow=" << (cfg.renderWindow ? 1u : 0u) << " # 0 = no desktop mirror (faster), 1 = mirror left eye to desktop window\n";
		out << "MirrorFill=" << (cfg.mirrorFill ? "true" : "false") << " # false = pillarboxed, true = aspect-preserving center crop\n";
		out << "DesktopWindowWidth=" << std::clamp(cfg.desktopWindowWidth, VRConfigBounds::kDesktopWidthMin, VRConfigBounds::kDesktopWidthMax) << " # [Requires restart] Desktop mirror width (640..3840)\n";
		out << "DesktopWindowHeight=" << std::clamp(cfg.desktopWindowHeight, VRConfigBounds::kDesktopHeightMin, VRConfigBounds::kDesktopHeightMax) << " # [Requires restart] Desktop mirror height (480..2160)\n";
		out << "VRPostProcessing=" << (cfg.vrPostProcessing ? "true" : "false") << " # Opt-in bloom/tonemap post-processing\n\n";

		out << "# === Scale, IPD & Seating Offsets ===\n";
		out << "VRScale=" << sanitizeFloat(cfg.vrScale, 43.2f, VRConfigBounds::kVRScaleMin, VRConfigBounds::kVRScaleMax) << " # Real world units to source units scale\n";
		out << "IPDScale=" << sanitizeFloat(cfg.ipdScale, 1.0f, VRConfigBounds::kIPDScaleMin, VRConfigBounds::kIPDScaleMax) << " # Scale of interpupillary distance\n";
		out << "MenuSeatHeight=" << sanitizeFloat(cfg.menuSeatHeightCm, 23.5f, VRConfigBounds::kMenuSeatHeightMinCm, VRConfigBounds::kMenuSeatHeightMaxCm) << " # Main menu eye height above laptop camera (cm)\n";
		out << "MenuSeatForward=" << sanitizeFloat(cfg.menuSeatForwardCm, 0.0f, VRConfigBounds::kMenuSeatForwardMinCm, VRConfigBounds::kMenuSeatForwardMaxCm) << " # Main menu seat distance moved towards laptop (cm)\n";
		out << "IntroSeatHeight=" << sanitizeFloat(cfg.introSeatHeightCm, 5.0f, VRConfigBounds::kIntroSeatHeightMinCm, VRConfigBounds::kIntroSeatHeightMaxCm) << " # Chapter 1 intro chair eye height offset (cm)\n";
		out << "CarSeatHeight=" << sanitizeFloat(cfg.carSeatHeightCm, 15.0f, VRConfigBounds::kCarSeatHeightMinCm, VRConfigBounds::kCarSeatHeightMaxCm) << " # Chapter 2 intro car eye height offset (cm)\n\n";

		out << "# === Inventory & Tool HUD ===\n";
		out << "InventoryMode=" << InventoryModeToString(cfg.inventoryMode) << " # holster | classic (holster = physical waist belt + batteries; classic = controller buttons + quick reload)\n";
		out << "ShowBatteryCounts=" << (cfg.showBatteryCounts ? "true" : "false") << "\n";
		out << "ShowFlashlightBatteryRing=" << (cfg.showFlashlightBatteryRing ? "true" : "false") << "\n\n";

		out << "# === Spatial Audio ===\n";
		out << "SpatialAudioMode=" << SpatialAudioModeToString(cfg.spatialAudioMode) << " # steam_audio | native (switches live)\n";
		out << "SpatialAudioOcclusion=" << (cfg.spatialAudioOcclusion ? "true" : "false") << "\n";
		out << "SpatialAudioRoomSend=" << sanitizeFloat(cfg.spatialAudioRoomSend, 1.0f, VRConfigBounds::kSpatialAudioRoomSendMin, VRConfigBounds::kSpatialAudioRoomSendMax) << "\n\n";

		out << "# === Performance & Engine ===\n";
		out << "MultiThreadedRendering=" << (cfg.multiThreadedRendering ? "true" : "false") << " # Use mat_queue_mode 2\n";
		out << "WaterReflections=" << WaterReflectionModeToString(cfg.waterReflections) << " # world | full | cheap (world reflects scenery without expensive per-entity passes)\n";
		out << "WaterResolution=" << VRMath::SanitizeWaterResolution(cfg.waterResolution) << " # [Requires restart] Water reflection/refraction texture size (512, 1024, 2048)\n";
		out << "KeepActiveInBackground=" << (cfg.keepActiveInBackground ? "true" : "false") << " # No throttle when unfocused\n";
		out << "VRAMOffload=" << (cfg.vramOffload ? "true" : "false") << " # [Requires restart] Keep 32-bit texture memory bounded via Stock-DXVK\n";
		out << "DXVKTextureMemoryMB=" << std::clamp(cfg.dxvkTextureMemoryMB, VRConfigBounds::kDxvkTextureMemoryMinMB, VRConfigBounds::kDxvkTextureMemoryMaxMB) << " # [Requires restart] DXVK d3d9.textureMemory limit (32..512 MB)\n";
		out << "SkipIntro=" << (cfg.skipIntro ? "true" : "false") << " # [Requires restart] Skip the 3D VR startup splash intro (also via -skipvrintro)\n\n";

		out << "# === Player Body & Hand Calibration (Managed Automatically) ===\n";
		if (std::isfinite(cfg.playerHeightCm) && cfg.playerHeightCm > 0.0f)
		{
			const float safeH = std::clamp(cfg.playerHeightCm, VRConfigBounds::kPlayerHeightMinCm, VRConfigBounds::kPlayerHeightMaxCm);
			out << "PlayerHeight=" << FormatCmCompact(safeH) << "cm # ("
				<< FormatInchesCompact(safeH) << "in)\n";
		}
		else
		{
			out << "PlayerHeight=0\n";
		}

		if (std::isfinite(cfg.playerInseamCm) && cfg.playerInseamCm > 0.0f)
		{
			out << "PlayerInseam=" << FormatCmCompact(std::clamp(cfg.playerInseamCm, VRConfigBounds::kPlayerInseamMinCm, VRConfigBounds::kPlayerInseamMaxCm)) << "cm\n";
		}
		else
		{
			out << "PlayerInseam=0\n";
		}
		if (std::isfinite(cfg.measuredEyeHeightCm) &&
			cfg.measuredEyeHeightCm >= VRConfigBounds::kMeasuredEyeValidMinCm &&
			cfg.measuredEyeHeightCm <= VRConfigBounds::kMeasuredEyeMaxCm)
			out << "MeasuredEyeHeightCm=" << cfg.measuredEyeHeightCm << "\n";
		else
			out << "MeasuredEyeHeightCm=0\n";
		out << "MeasurePlayerHeight=false\n";
		if (cfg.beltHeightOffsetAuto || !std::isfinite(cfg.beltHeightOffsetCm))
			out << "BeltHeightOffsetCm=auto\n\n";
		else
			out << "BeltHeightOffsetCm=" << FormatCmCompact(std::clamp(cfg.beltHeightOffsetCm, VRConfigBounds::kBeltHeightOffsetMinCm, VRConfigBounds::kBeltHeightOffsetMaxCm)) << "\n\n";

		out << "# === Diagnostics ===\n";
		out << "EnableDebugLog=" << (cfg.enableDebugLog ? "true" : "false") << " # Opt-in VR\\infra_vr.log diagnostic file\n";
		out << "DebugFingerLog=" << (cfg.debugFingerLog ? "true" : "false") << "\n";

		if (std::isfinite(cfg.bareHandPitchOffsetDeg) && std::fabs(cfg.bareHandPitchOffsetDeg) > 0.01f)
		{
			out << "BareHandPitchOffsetDeg=" << sanitizeFloat(cfg.bareHandPitchOffsetDeg, 0.0f, VRConfigBounds::kBareHandAngleMinDeg, VRConfigBounds::kBareHandAngleMaxDeg) << "\n";
		}
		if (std::isfinite(cfg.bareHandYawOffsetDeg) && std::fabs(cfg.bareHandYawOffsetDeg) > 0.01f)
		{
			out << "BareHandYawOffsetDeg=" << sanitizeFloat(cfg.bareHandYawOffsetDeg, 0.0f, VRConfigBounds::kBareHandAngleMinDeg, VRConfigBounds::kBareHandAngleMaxDeg) << "\n";
		}

		auto writeCalibrationBlock = [&](const VRControllerCalibration& cal) {
			auto writeXYZ = [&](bool enabled, const char* prefix, float x, float y, float z, float lo, float hi) {
				if (!enabled)
					return;
				out << prefix << "X=" << sanitizeFloat(x, 0.0f, lo, hi) << "\n"
				    << prefix << "Y=" << sanitizeFloat(y, 0.0f, lo, hi) << "\n"
				    << prefix << "Z=" << sanitizeFloat(z, 0.0f, lo, hi) << "\n";
			};
			constexpr float kPosLo = VRConfigBounds::kCalibrationPosMin, kPosHi = VRConfigBounds::kCalibrationPosMax;
			constexpr float kAngLo = VRConfigBounds::kCalibrationAngMin, kAngHi = VRConfigBounds::kCalibrationAngMax;
			writeXYZ(cal.hasRightHandPosCalibration,          "RightHandPosOffset",          cal.rightHandPosOffset.x,          cal.rightHandPosOffset.y,          cal.rightHandPosOffset.z,          kPosLo, kPosHi);
			writeXYZ(cal.hasRightHandAngCalibration,          "RightHandAngOffset",          cal.rightHandAngOffset.x,          cal.rightHandAngOffset.y,          cal.rightHandAngOffset.z,          kAngLo, kAngHi);
			writeXYZ(cal.hasLeftHandPosCalibration,           "LeftHandPosOffset",           cal.leftHandPosOffset.x,           cal.leftHandPosOffset.y,           cal.leftHandPosOffset.z,           kPosLo, kPosHi);
			writeXYZ(cal.hasLeftHandAngCalibration,           "LeftHandAngOffset",           cal.leftHandAngOffset.x,           cal.leftHandAngOffset.y,           cal.leftHandAngOffset.z,           kAngLo, kAngHi);
			writeXYZ(cal.hasCameraPosCalibration,             "CameraPosOffset",             cal.cameraPosOffset.x,             cal.cameraPosOffset.y,             cal.cameraPosOffset.z,             kPosLo, kPosHi);
			writeXYZ(cal.hasCameraAngCalibration,             "CameraAngOffset",             cal.cameraAngOffset.x,             cal.cameraAngOffset.y,             cal.cameraAngOffset.z,             kAngLo, kAngHi);
			writeXYZ(cal.hasFlashlightPosCalibration,         "FlashlightPosOffset",         cal.flashlightPosOffset.x,         cal.flashlightPosOffset.y,         cal.flashlightPosOffset.z,         kPosLo, kPosHi);
			writeXYZ(cal.hasFlashlightAngCalibration,         "FlashlightAngOffset",         cal.flashlightAngOffset.x,         cal.flashlightAngOffset.y,         cal.flashlightAngOffset.z,         kAngLo, kAngHi);
			writeXYZ(cal.hasFlashlightOverhandPosCalibration, "FlashlightOverhandPosOffset", cal.flashlightOverhandPosOffset.x, cal.flashlightOverhandPosOffset.y, cal.flashlightOverhandPosOffset.z, kPosLo, kPosHi);
			writeXYZ(cal.hasFlashlightOverhandAngCalibration, "FlashlightOverhandAngOffset", cal.flashlightOverhandAngOffset.x, cal.flashlightOverhandAngOffset.y, cal.flashlightOverhandAngOffset.z, kAngLo, kAngHi);
			writeXYZ(cal.hasPhonePosCalibration,              "PhonePosOffset",              cal.phonePosOffset.x,              cal.phonePosOffset.y,              cal.phonePosOffset.z,              kPosLo, kPosHi);
			writeXYZ(cal.hasPhoneAngCalibration,              "PhoneAngOffset",              cal.phoneAngOffset.x,              cal.phoneAngOffset.y,              cal.phoneAngOffset.z,              kAngLo, kAngHi);
		};

		const std::string activeType = NormalizeControllerType(cfg.activeControllerType);
		VRControllerCalibration activeCal{};
		ExtractActiveControllerCalibration(cfg, activeCal);

		std::map<std::string, VRControllerCalibration> sectionsToWrite = cfg.controllerCalibrations;
		if (activeType != "default")
		{
			if (activeCal.HasAnyCalibration())
				sectionsToWrite[activeType] = activeCal;
			else
				sectionsToWrite.erase(activeType);
		}
		else if (activeCal.HasAnyCalibration())
		{
			// Legacy flat write when no specific controller type is active (e.g. unit tests / pre-OpenVR).
			writeCalibrationBlock(activeCal);
		}

		for (const auto& kv : sectionsToWrite)
		{
			if (!kv.second.HasAnyCalibration())
				continue;
			out << "\n[controller:" << kv.first << "]\n";
			writeCalibrationBlock(kv.second);
		}

		return VRFile::AtomicWriteFileW(configPath, out.str());
	}

	bool EnsureVRWindowedVideoConfig(const VRConfig& cfg, const std::filesystem::path& gameRootOverride)
	{
		const int winW = std::clamp(cfg.desktopWindowWidth, VRConfigBounds::kDesktopWidthMin, VRConfigBounds::kDesktopWidthMax);
		const int winH = std::clamp(cfg.desktopWindowHeight, VRConfigBounds::kDesktopHeightMin, VRConfigBounds::kDesktopHeightMax);

		const std::filesystem::path root = gameRootOverride.empty()
			? VRLog::GetGameRootDirectory()
			: gameRootOverride;
		const std::filesystem::path path = root / L"infra" / L"cfg" / L"video.txt";

		std::error_code ec;
		if (!std::filesystem::exists(path, ec))
			return false;

		std::filesystem::path bakPath = path;
		bakPath += L".vr_bak";
		if (!std::filesystem::exists(bakPath, ec))
			CopyFileW(path.c_str(), bakPath.c_str(), TRUE);

		std::ifstream in(path);
		if (!in.is_open())
			return false;

		struct VideoOverride { const char* key; std::string val; bool seen; };
		VideoOverride overrides[] = {
			{ "setting.fullscreen",       "0",                  false },
			{ "setting.nowindowborder",   "0",                  false },
			{ "setting.mat_vsync",        "0",                  false },
			{ "setting.mat_queue_mode",   "0",                  false },
			{ "setting.defaultres",       std::to_string(winW), false },
			{ "setting.defaultresheight", std::to_string(winH), false },
		};

		std::vector<std::string> lines;
		std::string line;
		bool firstLine = true;
		while (std::getline(in, line))
		{
			if (firstLine) { StripUtf8Bom(line); firstLine = false; }
			if (!line.empty() && line.back() == '\r')
				line.pop_back();

			std::string key, val;
			size_t qs = 0, qe = 0;
			if (TryExtractQuotedPair(line, key, val, qs, qe))
			{
				if (qs == std::string::npos && key == "config")
				{
					const size_t kq0 = line.find("\"config\"");
					if (kq0 != std::string::npos)
						line.replace(kq0, 8, "\"VideoConfig\"");
				}
				else if (qs != std::string::npos)
				{
					for (auto& ov : overrides)
					{
						if (key == ov.key)
						{
							ov.seen = true;
							line.replace(qs + 1, qe - qs - 1, ov.val);
							break;
						}
					}
				}
			}
			lines.push_back(std::move(line));
		}
		in.close();
		if (lines.empty())
			return false;

		std::vector<std::string> missingLines;
		for (const auto& ov : overrides)
		{
			if (!ov.seen)
				missingLines.push_back(std::string("\t\"") + ov.key + "\"\t\t\"" + ov.val + "\"");
		}
		if (!missingLines.empty())
		{
			size_t insertIdx = lines.size();
			for (size_t i = lines.size(); i > 0; --i)
			{
				std::string cleaned = lines[i - 1];
				const size_t cpos = cleaned.find("//");
				if (cpos != std::string::npos)
					cleaned.erase(cpos);
				if (Trim(cleaned) == "}")
				{
					insertIdx = i - 1;
					break;
				}
			}
			lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertIdx), missingLines.begin(), missingLines.end());
		}

		std::ostringstream out;
		out.imbue(std::locale::classic());
		for (const auto& ln : lines)
			out << ln << "\n";
		return VRFile::AtomicWriteFileW(path, out.str());
	}

	VRConfig GetEarlyOrGlobalConfig()
	{
		{
			std::lock_guard<std::mutex> lock(g_GlobalConfigMutex);
			if (g_GlobalConfigLoaded)
				return g_GlobalConfig;
		}

		std::lock_guard<std::mutex> loadLock(g_EarlyLoadMutex);
		{
			std::lock_guard<std::mutex> lock(g_GlobalConfigMutex);
			if (g_GlobalConfigLoaded)
				return g_GlobalConfig;
		}

		const VRConfig loaded = LoadFromRootInternal("default", VRLog::GetGameRootDirectory());
		std::lock_guard<std::mutex> lock(g_GlobalConfigMutex);
		if (!g_GlobalConfigLoaded)
		{
			g_GlobalConfig = loaded;
			g_GlobalConfigLoaded = true;
		}
		return g_GlobalConfig;
	}

	void SetGlobalConfigSnapshot(const VRConfig& cfg)
	{
		std::lock_guard<std::mutex> lock(g_GlobalConfigMutex);
		g_GlobalConfig = cfg;
		g_GlobalConfigLoaded = true;
	}

	const std::vector<const char*>& GetKnownConfigKeys()
	{
		static const std::vector<const char*> kKeys = {
			"TurnSpeed", "SnapTurning", "SnapTurnAngle", "LeftHanded", "VRScale", "IPDScale",
			"AntiAliasing", "RenderScale", "MaxEyeResolution", "RenderWindow", "MirrorFill",
			"DesktopWindowWidth", "DesktopWindowHeight", "UseTipDistance", "UseTouchRadius", "TouchToOpenDoors",
			"MenuSeatHeight", "MenuSeatForward", "IntroSeatHeight", "CarSeatHeight",
			"RealCrouch", "RealCrouchDropCm", "RealCrouchHysteresisCm", "MoveRelativeTo",
			"MultiThreadedRendering", "WaterReflections", "WaterResolution", "KeepActiveInBackground", "VRAMOffload", "DXVKTextureMemoryMB", "SkipIntro",
			"SubtitlesDistance",
			"SubtitlesHeight", "SubtitlesWidth", "SubtitlesMinDuration", "VRPostProcessing", "EnableDebugLog", "DebugFingerLog",
			"BareHandPitchOffsetDeg", "BareHandYawOffsetDeg",
			"SpatialAudioMode", "SpatialAudioOcclusion", "SpatialAudioRoomSend",
			"InventoryMode", "PlayerHeight", "PlayerInseam",
			"MeasuredEyeHeightCm", "MeasurePlayerHeight", "BeltHeightOffsetCm", "ShowBatteryCounts",
			"ShowFlashlightBatteryRing", "CameraFlashMode", "CameraFlashBlindingStrength",
			"RightHandPosOffsetX", "RightHandPosOffsetY", "RightHandPosOffsetZ",
			"RightHandAngOffsetX", "RightHandAngOffsetY", "RightHandAngOffsetZ",
			"LeftHandPosOffsetX", "LeftHandPosOffsetY", "LeftHandPosOffsetZ",
			"LeftHandAngOffsetX", "LeftHandAngOffsetY", "LeftHandAngOffsetZ",
			"CameraPosOffsetX", "CameraPosOffsetY", "CameraPosOffsetZ",
			"CameraAngOffsetX", "CameraAngOffsetY", "CameraAngOffsetZ",
			"FlashlightPosOffsetX", "FlashlightPosOffsetY", "FlashlightPosOffsetZ",
			"FlashlightAngOffsetX", "FlashlightAngOffsetY", "FlashlightAngOffsetZ",
			"FlashlightOverhandPosOffsetX", "FlashlightOverhandPosOffsetY", "FlashlightOverhandPosOffsetZ",
			"FlashlightOverhandAngOffsetX", "FlashlightOverhandAngOffsetY", "FlashlightOverhandAngOffsetZ",
			"PhonePosOffsetX", "PhonePosOffsetY", "PhonePosOffsetZ",
			"PhoneAngOffsetX", "PhoneAngOffsetY", "PhoneAngOffsetZ"
		};
		return kKeys;
	}
}
