#pragma once

#include <span>

#include <CoreTypes.h>

// The device the mixer plays to, one per platform: WASAPI on Windows, ALSA on Linux. All of it
// runs on the audio thread.
namespace AudioOutput
{
    // Mixes the next block of the frames, as interleaved left and right.
    using MixFunction = std::span<const float> (*)(u32 frame_count);

    struct Format
    {
        // Frames a second, or 0 without a device.
        u32 rate = 0;

        // The most frames Play mixes at once.
        u32 block_frames = 0;

        float latency_ms = 0.0f;
    };

    enum class PlayResult : u8
    {
        Played,

        // Played, after the device ran dry.
        Underrun,

        // The device is gone.
        Lost
    };

    // Readies the audio thread for the device before Open, and undoes it after Close.
    void BeginThread();
    void EndThread();

    // Opens the default device.
    Format Open();

    // Waits until the device wants a block, then mixes it and plays it.
    PlayResult Play(MixFunction mix);

    void Close();
}
