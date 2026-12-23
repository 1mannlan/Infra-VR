#pragma once

#include "../core/config.h"

class Game;
class Vector;
class QAngle;

namespace VRAudio
{
	// Initializes Steam Audio (phonon.dll) and installs Source Engine audio hooks.
	// Safe to call even if SpatialAudioMode != SpatialAudioMode::SteamAudio; hooks stay passive unless active.
	bool Init(Game* game);
	bool Shutdown(bool allowResourceRelease = true);

	// Updates live configuration from VR\config.txt.
	void SetConfig(SpatialAudioMode mode, bool occlusion, float roomSend);

	// Called every frame from Hooks::dRenderView with the live HMD world pose.
	// Publishes the lock-free listener seqlock snapshot and updates budgeted occlusion raycasts.
	void UpdateListenerPose(const Vector& origin, const QAngle& angles, bool vrEnabled, Game* game);

	// Resets per-map occlusion cursors and bumps the audio epoch so fifos reset cleanly on map load.
	void OnLevelTransition();

	// True when SpatialAudioMode == "steam_audio" and Steam Audio is initialized.
	bool IsSteamAudioActive();
}
