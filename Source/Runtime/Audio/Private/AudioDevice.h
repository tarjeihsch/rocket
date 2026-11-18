#pragma once

#include <atomic>

#include <CoreTypes.h>

// The voices that play at once.
inline constexpr u32 MaxVoices = 64;

// How far a stream is filled and played, in frames from the start of its voice. The main
// thread fills the ring of the stream up to written, and the mixer has played up to played.
struct StreamCursor
{
    std::atomic<u64> written = 0;
    std::atomic<u64> played = 0;
};

// Where a voice reads its interleaved samples. The buffer wraps after buffer_frames, which
// for a clip read whole is the clip itself, so its loop is the wrap. A streamed voice plays
// no further than its cursor is written. A voice ends at end_frame, which a looping one never
// reaches. A downmixed voice plays the average of its channels on both sides.
struct VoiceSource
{
    const i16* samples = nullptr;
    u64 buffer_frames = 0;
    u64 end_frame = 0;
    u32 channel_count = 0;
    StreamCursor* cursor = nullptr;
    bool downmix = false;
};

enum class VoiceCommandType : u8
{
    // Starts the voice from its source at the gains.
    Start,

    // Moves the voice to the gains.
    Update,

    // Moves the voice to silence, and ends it there.
    Stop,

    // Ends the voice at once, as its samples are about to go.
    Kill
};

// What the main thread tells the mixer about the voice in a slot. A command for a voice that
// has ended is ignored. A change of gain is spread over a few milliseconds, so it never clicks.
struct VoiceCommand
{
    VoiceCommandType type = VoiceCommandType::Update;
    u16 slot = 0;
    u16 generation = 0;
    VoiceSource source;

    // How far the voice moves through its clip for each frame of the output, in 32.32 fixed point.
    u64 step = 0;

    // Left and right.
    float gains[2] = {};
};

// The thread that mixes the voices into the output. It alone touches the output and the
// voices as they play, and the main thread drives it through commands.
namespace AudioDevice
{
    // Opens the default output and mixes into it, or into nothing at the same pace when there
    // is none. Returns the frames a second it plays.
    u32 Start();
    void Stop();

    // Queues the command for the next block the mixer plays. False when the queue is full, to
    // try again the next frame.
    bool Submit(const VoiceCommand& command);

    // Returns once the mixer has applied every command submitted before, so it no longer reads
    // what those commands let go of.
    void Fence();

    // The generation of the last voice that ended in the slot.
    u16 GetEnded(u32 slot);
}
