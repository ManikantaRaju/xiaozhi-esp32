// Kira's voice level for the eyes (2026-12-25, open item "eyes react to the voice level"): MitraAudioCodec::Read
// stores the loudness of what the speaker is playing right now (the AEC reference = the speaker samples, aligned with
// the sound within ~15 ms), MitraEyesDisplay reads it for the talking bob. 0 = silent .. 1 = loud.
#pragma once
#include <atomic>
#include <cstdint>

inline std::atomic<float> g_mitra_voice_level{0.0f};
inline std::atomic<int64_t> g_mitra_voice_level_us{0};   // esp_timer time of the last update (0 = never)
