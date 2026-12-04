#pragma once

#include <span>
#include <string_view>

#include <BulkData.h>
#include <CoreTypes.h>
#include <Jobs/Task.h>
#include <Math/Vector.h>

// Marks a function of the audio module as exported from the program or library that holds
// it: a function of the C bridge, so that the FFI of a script finds it by name in ffi.C.
#ifndef AUDIO_API
#if defined(_WIN32)
#define AUDIO_API __declspec(dllexport)
#else
#define AUDIO_API __attribute__((visibility("default")))
#endif
#endif

// A clip has one channel, or two as left and right.
inline constexpr u32 MaxAudioChannels = 2;

// How the samples of a clip are stored in its file. Either way a clip plays as 16-bit samples.
enum class AudioCompression : u32
{
    // The 16-bit samples as they play.
    None,

    // QOA, the Quite OK Audio format: 3.2 bits a sample, in frames of QoaFrameLength frames.
    Qoa
};

// A cooked clip, whose samples follow in the bulk section, interleaved by channel.
// AssetCompiler::WriteAudioClip writes the same fields.
struct AudioClip
{
    // 'AUDC' read as a little-endian u32: the header of a cooked clip.
    static constexpr u32 AssetMagic = 0x43445541u;
    static constexpr u32 AssetVersion = 2;
    static constexpr std::string_view AssetName = "AudioClip";

    u32 sample_rate = 0;
    u32 channel_count = 0;
    u64 frame_count = 0;
    AudioCompression compression = AudioCompression::None;
    BulkData samples;

    // The samples of a loaded clip live in the audio module under the ID of the asset. A
    // short clip is read whole as it loads, and a long one is streamed while it plays.
    static Task<bool> OnLoaded(u64 id, AudioClip& clip, const BulkReader& bulk);
    static void OnUnloaded(u64 id);
};

// Names a voice that plays a clip. It is a plain ID, so it can live in a component. The slot
// of the voice is in the low 16 bits and its generation in the high ones, so the handle of a
// voice that ended never names the voice that reuses its slot. 0 is no voice.
struct VoiceHandle
{
    u32 id = 0;

    bool IsValid() const
    {
        return id != 0;
    }

    bool operator==(const VoiceHandle&) const = default;
};

// The volumes a voice is heard at. Every voice plays through Master, and through the bus
// it names besides.
enum class AudioBus : u8
{
    Master,
    Music,
    Ambience,
    Effects,

    Count
};

// How a voice plays. The scripts lay it out the same way, which Audio.cpp checks.
struct PlayParams
{
    float volume = 1.0f;

    // How fast the clip plays, which raises its pitch along with it.
    float pitch = 1.0f;

    // How many seconds the voice fades in over.
    float fade = 0.0f;

    AudioBus bus = AudioBus::Effects;
    bool loop = false;

    // A spatial voice is heard from its position, relative to the listener. It is heard
    // fully up to min_distance and falls off to nothing at max_distance.
    bool spatial = false;
    Vector3 position;
    float min_distance = 1.0f;
    float max_distance = 50.0f;
};

// The frames of the QOA format (qoaformat.org) without their headers, which the clip holds in
// their place. A frame starts with the 16-byte state of the predictor of each channel, so it
// decodes on its own and a clip is read from any frame. Its slices follow, 64 bits each, a
// slice of each channel in turn: a scale factor and a 3-bit code for each of its samples.
// Only the last frame and its last slice are cut short.
inline constexpr u32 QoaSliceLength = 20;
inline constexpr u32 QoaFrameLength = 256 * QoaSliceLength;

// The bytes of the frames the first frame_count frames are in, up to the slice of the last.
// It is where the frame starts when frame_count starts one.
constexpr u64 GetQoaSize(u64 frame_count, u32 channel_count)
{
    const u64 frames = (frame_count + QoaFrameLength - 1) / QoaFrameLength;
    const u64 slices = (frame_count + QoaSliceLength - 1) / QoaSliceLength;

    return (frames * 16 + slices * 8) * channel_count;
}

// Encodes the interleaved samples into the frames, which GetQoaSize sizes.
void EncodeQoa(std::span<const i16> samples, u32 channel_count, std::span<u8> frames);

// Decodes interleaved samples from the frames until the samples are full, starting from the
// frame of the first one.
void DecodeQoa(std::span<const u8> frames, u32 channel_count, u32 first_frame, std::span<i16> samples);
