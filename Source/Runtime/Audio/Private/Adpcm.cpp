#include "AudioTypes.h"

#include <cstring>

#include <Math/MathTypes.h>

// The step of each step index, and how a sample moves the index. The standard IMA tables.
static constexpr i32 StepTable[89] =
{
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static constexpr i32 IndexTable[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

struct AdpcmState
{
    i32 predictor = 0;
    i32 step_index = 0;
};

// Moves the state by one coded sample and returns the sample it decodes to.
static i16 DecodeNibble(AdpcmState& state, u8 nibble)
{
    const i32 step = StepTable[state.step_index];
    const i32 difference = (step >> 3) + (nibble & 4 ? step : 0) + (nibble & 2 ? step >> 1 : 0) + (nibble & 1 ? step >> 2 : 0);

    state.predictor = Math::Clamp(state.predictor + (nibble & 8 ? -difference : difference), -32768, 32767);
    state.step_index = Math::Clamp(state.step_index + IndexTable[nibble], 0, 88);

    return static_cast<i16>(state.predictor);
}

// Codes the sample, and moves the state as the decoder will, so the error of one sample is
// made up for by the next instead of adding up.
static u8 EncodeNibble(AdpcmState& state, i16 sample)
{
    const i32 step = StepTable[state.step_index];
    i32 difference = sample - state.predictor;
    i32 nibble = difference < 0 ? 8 : 0;

    difference = Math::Abs(difference);

    // The three bits say whether the difference holds the step, then half of it, then a quarter.
    for (i32 bit = 4, part = step; bit != 0; bit >>= 1, part >>= 1)
    {
        if (difference >= part)
        {
            nibble |= bit;
            difference -= part;
        }
    }

    DecodeNibble(state, static_cast<u8>(nibble));

    return static_cast<u8>(nibble);
}

void EncodeAdpcm(std::span<const i16> samples, u32 channel_count, std::span<u8> blocks)
{
    const u64 frame_count = samples.size() / channel_count;
    AdpcmState states[MaxAudioChannels];

    for (u64 block = 0; block * AdpcmBlockFrames < frame_count; ++block)
    {
        for (u32 channel = 0; channel < channel_count; ++channel)
        {
            u8* destination = blocks.data() + (block * channel_count + channel) * AdpcmChannelSize;
            AdpcmState& state = states[channel];
            const i16 predictor = static_cast<i16>(state.predictor);

            std::memcpy(destination, &predictor, sizeof(predictor));
            destination[2] = static_cast<u8>(state.step_index);
            destination[3] = 0;

            for (u32 frame = 0; frame < AdpcmBlockFrames; ++frame)
            {
                const u64 source = block * AdpcmBlockFrames + frame;
                const u8 nibble = EncodeNibble(state, source < frame_count ? samples[source * channel_count + channel] : 0);
                u8& byte = destination[AdpcmHeaderSize + frame / 2];

                byte = frame & 1 ? static_cast<u8>(byte | nibble << 4) : nibble;
            }
        }
    }
}

void DecodeAdpcm(std::span<const u8> blocks, u32 channel_count, u32 first_frame, std::span<i16> samples)
{
    const u64 frame_count = samples.size() / channel_count;

    for (u32 channel = 0; channel < channel_count; ++channel)
    {
        u64 written = 0;

        for (u64 block = 0; written < frame_count; ++block)
        {
            const u8* source = blocks.data() + (block * channel_count + channel) * AdpcmChannelSize;
            i16 predictor;
            std::memcpy(&predictor, source, sizeof(predictor));

            // The step index is clamped, so a damaged file decodes to noise rather than reading past the table.
            AdpcmState state{ predictor, Math::Clamp<i32>(source[2], 0, 88) };

            for (u32 frame = 0; frame < AdpcmBlockFrames && written < frame_count; ++frame)
            {
                const u8 byte = source[AdpcmHeaderSize + frame / 2];
                const i16 sample = DecodeNibble(state, frame & 1 ? byte >> 4 : byte & 15);

                if (block > 0 || frame >= first_frame)
                {
                    samples[written++ * channel_count + channel] = sample;
                }
            }
        }
    }
}
