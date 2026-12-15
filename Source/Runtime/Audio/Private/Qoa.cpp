#include "AudioTypes.h"

#include <algorithm>
#include <array>

#include <Math/MathTypes.h>

// The 16 scale factors of a slice, pow(s + 1, 2.75) rounded, which the format names.
static constexpr i32 ScaleFactors[16] = { 1, 7, 21, 45, 84, 138, 211, 304, 421, 562, 731, 928, 1157, 1419, 1715, 2048 };

// The residual each of the 8 codes stands for, by scale factor: 0.75, 2.5, 4.5 and 7 times
// the scale factor, positive and then negative, rounded away from 0.
static constexpr std::array<std::array<i32, 8>, 16> Dequantized = []
{
    std::array<std::array<i32, 8>, 16> table{};

    for (u32 scale = 0; scale < 16; ++scale)
    {
        const i32 factor = ScaleFactors[scale];
        const i32 magnitudes[4] = { (factor * 3 + 2) / 4, (factor * 5 + 1) / 2, (factor * 9 + 1) / 2, factor * 7 };

        for (u32 code = 0; code < 8; ++code)
        {
            table[scale][code] = code & 1 ? -magnitudes[code / 2] : magnitudes[code / 2];
        }
    }

    return table;
}();

// The code nearest a residual of -8 to 8 scale factors.
static constexpr i32 Codes[17] = { 7, 7, 7, 5, 5, 3, 3, 1, 0, 0, 2, 2, 4, 4, 6, 6, 6 };

// The predictor of a channel: a sample is predicted from the four before it, by weights that
// it learns as it goes.
struct Lms
{
    i32 history[4] = {};
    i32 weights[4] = { 0, 0, -(1 << 13), 1 << 14 };
};

static i32 Predict(const Lms& lms)
{
    i64 prediction = 0;

    for (u32 index = 0; index < 4; ++index)
    {
        prediction += static_cast<i64>(lms.weights[index]) * lms.history[index];
    }

    return static_cast<i32>(prediction >> 13);
}

static void Update(Lms& lms, i32 sample, i32 residual)
{
    const i32 delta = residual >> 4;

    for (u32 index = 0; index < 4; ++index)
    {
        lms.weights[index] += lms.history[index] < 0 ? -delta : delta;
    }

    lms.history[0] = lms.history[1];
    lms.history[1] = lms.history[2];
    lms.history[2] = lms.history[3];
    lms.history[3] = sample;
}

// Moves the predictor by one coded sample and returns the sample it decodes to.
static i32 Decode(Lms& lms, i32 scale, i32 code)
{
    const i32 residual = Dequantized[scale][code];
    const i32 sample = Math::Clamp(Predict(lms) + residual, -32768, 32767);

    Update(lms, sample, residual);

    return sample;
}

// The format stores its 64-bit words most significant byte first.
static u64 ReadWord(const u8* source)
{
    u64 word = 0;

    for (u32 index = 0; index < 8; ++index)
    {
        word = word << 8 | source[index];
    }

    return word;
}

static void WriteWord(u8* destination, u64 word)
{
    for (u32 index = 0; index < 8; ++index)
    {
        destination[index] = static_cast<u8>(word >> (56 - 8 * index));
    }
}

// The state of a predictor at the start of a frame: its history, then its weights, four
// 16-bit values each. The encoder goes on from the state as written, so a decoder that
// starts at the frame predicts as the encoder did.
static void WriteState(u8* destination, Lms& lms)
{
    u64 history = 0;
    u64 weights = 0;

    for (u32 index = 0; index < 4; ++index)
    {
        lms.history[index] = static_cast<i16>(lms.history[index]);
        lms.weights[index] = static_cast<i16>(lms.weights[index]);
        history = history << 16 | static_cast<u16>(lms.history[index]);
        weights = weights << 16 | static_cast<u16>(lms.weights[index]);
    }

    WriteWord(destination, history);
    WriteWord(destination + 8, weights);
}

static Lms ReadState(const u8* source)
{
    const u64 history = ReadWord(source);
    const u64 weights = ReadWord(source + 8);
    Lms lms;

    for (u32 index = 0; index < 4; ++index)
    {
        lms.history[index] = static_cast<i16>(history >> (48 - 16 * index));
        lms.weights[index] = static_cast<i16>(weights >> (48 - 16 * index));
    }

    return lms;
}

// The residual in scale factors, rounded away from 0, by the reciprocal of the factor in
// 16.16 fixed point.
static i32 Divide(i32 residual, i32 scale)
{
    const i64 reciprocal = ((1 << 16) + ScaleFactors[scale] - 1) / ScaleFactors[scale];
    const i32 steps = static_cast<i32>((residual * reciprocal + (1 << 15)) >> 16);

    return steps + ((residual > 0) - (residual < 0)) - ((steps > 0) - (steps < 0));
}

// Codes the samples of a slice of one channel with the scale factor that rebuilds them most
// closely, and moves the predictor as the decoder will. A short slice keeps its codes at the
// top of the word.
static u64 EncodeSlice(std::span<const i16> samples, u32 channel_count, u32 channel, u64 first, u64 length, Lms& lms)
{
    u64 best_error = UINT64_MAX;
    u64 best_slice = 0;
    Lms best_lms;

    for (i32 scale = 0; scale < 16; ++scale)
    {
        Lms trial = lms;
        u64 slice = static_cast<u64>(scale);
        u64 error = 0;

        for (u64 index = 0; index < length && error < best_error; ++index)
        {
            const i32 sample = samples[(first + index) * channel_count + channel];
            const i32 code = Codes[Math::Clamp(Divide(sample - Predict(trial), scale), -8, 8) + 8];

            // Weights that grow large make the prediction swing, which is heard as clicks, so
            // they count against the scale factor as well.
            i64 weights = 0;

            for (const i32 weight : trial.weights)
            {
                weights += static_cast<i64>(weight) * weight;
            }

            const i64 penalty = Math::Max((weights >> 18) - 0x8ff, i64(0));
            const i64 difference = sample - Decode(trial, scale, code);

            error += static_cast<u64>(difference * difference + penalty * penalty);
            slice = slice << 3 | static_cast<u64>(code);
        }

        if (error < best_error)
        {
            best_error = error;
            best_slice = slice;
            best_lms = trial;
        }
    }

    lms = best_lms;

    return best_slice << (3 * (QoaSliceLength - length));
}

void EncodeQoa(std::span<const i16> samples, u32 channel_count, std::span<u8> frames)
{
    const u64 frame_count = samples.size() / channel_count;
    Lms lms[MaxAudioChannels];
    u8* destination = frames.data();

    for (u64 frame = 0; frame < frame_count; frame += QoaFrameLength)
    {
        const u64 frame_end = Math::Min(frame + QoaFrameLength, frame_count);

        for (u32 channel = 0; channel < channel_count; ++channel, destination += 16)
        {
            WriteState(destination, lms[channel]);
        }

        for (u64 slice = frame; slice < frame_end; slice += QoaSliceLength)
        {
            for (u32 channel = 0; channel < channel_count; ++channel, destination += 8)
            {
                WriteWord(destination, EncodeSlice(samples, channel_count, channel, slice, Math::Min(static_cast<u64>(QoaSliceLength), frame_end - slice), lms[channel]));
            }
        }
    }
}

void DecodeQoa(std::span<const u8> frames, u32 channel_count, u32 first_frame, std::span<i16> samples)
{
    const u64 end = first_frame + samples.size() / channel_count;
    const u8* source = frames.data();
    Lms lms[MaxAudioChannels];

    for (u64 position = 0; position < end;)
    {
        for (u32 channel = 0; channel < channel_count; ++channel, source += 16)
        {
            lms[channel] = ReadState(source);
        }

        const u64 frame_end = Math::Min(position + QoaFrameLength, end);

        for (; position < frame_end; position += QoaSliceLength)
        {
            for (u32 channel = 0; channel < channel_count; ++channel, source += 8)
            {
                u64 slice = ReadWord(source);
                const i32 scale = static_cast<i32>(slice >> 60);

                for (u64 frame = position; frame < Math::Min(position + QoaSliceLength, frame_end); ++frame, slice <<= 3)
                {
                    const i32 sample = Decode(lms[channel], scale, static_cast<i32>((slice >> 57) & 7));

                    if (frame >= first_frame)
                    {
                        samples[(frame - first_frame) * channel_count + channel] = static_cast<i16>(sample);
                    }
                }
            }
        }
    }
}
