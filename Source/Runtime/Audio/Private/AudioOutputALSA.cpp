#if RK_PLATFORM_LINUX

#include "AudioOutput.h"

#include <cerrno>

#include <alsa/asoundlib.h>

// The rate and latency asked of the default device, which resamples when it plays another rate.
static constexpr u32 OutputRate = 48000;
static constexpr u32 OutputLatency = 10000;

static snd_pcm_t* s_pcm = nullptr;
static u32 s_period_frames = 0;

// ALSA asks nothing of the thread that plays.
void AudioOutput::BeginThread()
{
}

void AudioOutput::EndThread()
{
}

void AudioOutput::Close()
{
    if (s_pcm != nullptr)
    {
        snd_pcm_close(s_pcm);
        s_pcm = nullptr;
    }
}

AudioOutput::Format AudioOutput::Open()
{
    snd_pcm_uframes_t buffer_frames = 0;
    snd_pcm_uframes_t period_frames = 0;

    if (snd_pcm_open(&s_pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0
        || snd_pcm_set_params(s_pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, OutputRate, 1, OutputLatency) < 0
        || snd_pcm_get_params(s_pcm, &buffer_frames, &period_frames) < 0)
    {
        Close();
        return {};
    }

    s_period_frames = static_cast<u32>(period_frames);

    return { OutputRate, s_period_frames, 1000.0f * buffer_frames / OutputRate };
}

// Bounded, so a thread asked to stop is not left waiting on a stalled device. Writes the
// whole mixed period, handling short writes and recovering from underruns.
AudioOutput::PlayResult AudioOutput::Play(MixFunction mix)
{
    const int ready = snd_pcm_wait(s_pcm, 100);

    if (ready == 0)
    {
        return PlayResult::Played;
    }

    if (ready < 0)
    {
        if (snd_pcm_recover(s_pcm, ready, 1) < 0)
        {
            return PlayResult::Lost;
        }

        return ready == -EPIPE ? PlayResult::Underrun : PlayResult::Played;
    }

    const std::span<const float> samples = mix(s_period_frames);
    u32 remaining = s_period_frames;
    const float* cursor = samples.data();
    bool underrun = false;

    while (remaining > 0)
    {
        const snd_pcm_sframes_t written = snd_pcm_writei(s_pcm, cursor, remaining);

        if (written > 0)
        {
            cursor += static_cast<size_t>(written) * 2;
            remaining -= static_cast<u32>(written);
            continue;
        }

        if (written == 0 || snd_pcm_recover(s_pcm, static_cast<int>(written), 1) < 0)
        {
            return PlayResult::Lost;
        }

        if (written == -EPIPE)
        {
            underrun = true;
        }
    }

    return underrun ? PlayResult::Underrun : PlayResult::Played;
}

#endif
