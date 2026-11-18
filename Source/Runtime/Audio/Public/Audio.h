#pragma once

#include <cstdint>

#include <AudioTypes.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

// Plays the clips the asset manager loads, on voices the main thread drives. A voice is mixed
// on a thread of its own, which takes what the main thread asks of it at the end of each
// frame. A short clip is read whole as it loads, and a long one, such as music or ambience,
// streams while it plays.
namespace Audio
{
    // Plays the clip loaded under the asset ID. Returns an invalid handle when the clip is not
    // loaded, when every voice plays, or when a streamed clip finds every stream playing.
    VoiceHandle Play(u64 clip, const PlayParams& params = {});

    // Fades the voice out over the seconds and ends it, or ends it at once for 0. A voice that
    // ended is ignored.
    void Stop(VoiceHandle voice, float fade = 0.0f);

    // True until the voice ends, after the fade it was stopped with.
    bool IsPlaying(VoiceHandle voice);

    void SetVolume(VoiceHandle voice, float volume);

    // Where a spatial voice is heard from, in the world.
    void SetPosition(VoiceHandle voice, const Vector3& position);

    // The ears the spatial voices are heard with: at the position, with the rotation turning
    // the listener's right from +X.
    void SetListener(const Vector3& position, const Quaternion& rotation);

    // Sets the volume of the bus, from 0 to 1, which its variable holds: audio_master_volume,
    // audio_music_volume, audio_ambience_volume or audio_effects_volume, as the console and
    // the config file name it.
    void SetBusVolume(AudioBus bus, float volume);
}

// The C bridge of the audio module, the functions of the namespace that the scripts call
// through ffi.C. They are defined in Audio.cpp. A voice is the id of its handle, 0 for none,
// a position three floats, and a rotation four floats as w, x, y, z. A bus that is not one
// of the enum is ignored.
extern "C"
{
    AUDIO_API uint32_t Audio_Play(uint64_t clip, const PlayParams* params);
    AUDIO_API void Audio_Stop(uint32_t voice, float fade);
    AUDIO_API bool Audio_IsPlaying(uint32_t voice);
    AUDIO_API void Audio_SetVolume(uint32_t voice, float volume);
    AUDIO_API void Audio_SetPosition(uint32_t voice, const float* position);
    AUDIO_API void Audio_SetListener(const float* position, const float* rotation);
    AUDIO_API void Audio_SetBusVolume(uint32_t bus, float volume);
    AUDIO_API void Audio_GetDefaultParams(PlayParams* params);
}
