#include "AudioDevice.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <span>
#include <thread>
#include <vector>

#include <Log.h>
#include <Math/MathTypes.h>
#include <Stats.h>
#include <Utils/Thread.h>
#include <Utils/Time.h>

#if defined(_WIN32)
#include <Windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#elif defined(__linux__)
#include <alsa/asoundlib.h>
#endif

#if defined(_M_X64) || defined(__x86_64__)
#include <pmmintrin.h>
#endif

DECLARE_STAT_GROUP_EXTERN(Audio);
DECLARE_CYCLE_STAT(Mix, "Mix", Audio);
DECLARE_COUNTER_STAT(Underruns, "Underruns", Audio);
DECLARE_COUNTER_STAT(StreamStarved, "Stream Starved", Audio);
DECLARE_FLOAT_STAT(Latency, "Device Latency (ms)", Audio);

// A change of gain is spread over this many frames, about 3 ms, so it does not click.
static constexpr u32 DeclickFrames = 128;

// Without an output, the mixer plays a block every 10 ms at this rate.
static constexpr u32 SilentRate = 48000;
static constexpr std::chrono::milliseconds SilentBlock(10);

// The main thread submits a command a voice at most once a frame, and the mixer drains the
// queue every block, so it holds the commands of two frames.
static constexpr u32 CommandCapacity = 2 * MaxVoices;

static constexpr float SampleScale = 1.0f / 32768.0f;
static constexpr float Silence[2] = {};

namespace
{
    // A voice as it plays. Its position is in its buffer, in 32.32 fixed point, and the frames
    // of the wraps before it are counted apart, so a stream knows how far it has played.
    struct Voice
    {
        VoiceSource source;
        u64 position = 0;
        u64 wrapped = 0;
        u64 step = 0;
        float gains[2] = {};
        float targets[2] = {};
        float deltas[2] = {};
        u32 ramp = 0;
        u16 generation = 0;
        bool active = false;
        bool stopping = false;
    };
}

static std::array<Voice, MaxVoices> s_voices;
static std::array<std::atomic<u16>, MaxVoices> s_ended;

// The queue from the main thread, which writes at the write index while the mixer reads at the read one.
static std::array<VoiceCommand, CommandCapacity> s_commands;
static std::atomic<u32> s_command_write = 0;
static std::atomic<u32> s_command_read = 0;

// The block being mixed, as interleaved left and right.
static std::vector<float> s_mix;
static u32 s_rate = 0;
static float s_latency = 0.0f;
static std::atomic<bool> s_ready = false;

static void End(u32 slot)
{
    s_voices[slot].active = false;
    s_ended[slot].store(s_voices[slot].generation, std::memory_order_release);
}

static void RampTo(Voice& voice, const float (&gains)[2])
{
    for (u32 side = 0; side < 2; ++side)
    {
        voice.targets[side] = gains[side];
        voice.deltas[side] = (gains[side] - voice.gains[side]) / DeclickFrames;
    }

    voice.ramp = DeclickFrames;
}

static void ApplyCommands()
{
    const u32 write = s_command_write.load(std::memory_order_acquire);

    for (u32 read = s_command_read.load(std::memory_order_relaxed); read != write; ++read)
    {
        const VoiceCommand& command = s_commands[read % CommandCapacity];
        Voice& voice = s_voices[command.slot];

        // A voice starts at its gains, so the first sound of a clip is heard as it was made.
        if (command.type == VoiceCommandType::Start)
        {
            voice = {
                .source = command.source,
                .step = command.step,
                .gains = { command.gains[0], command.gains[1] },
                .targets = { command.gains[0], command.gains[1] },
                .generation = command.generation,
                .active = true
            };
        }
        else if (voice.active && voice.generation == command.generation)
        {
            if (command.type == VoiceCommandType::Kill)
            {
                End(command.slot);
            }
            else
            {
                voice.step = command.step;
                voice.stopping = command.type == VoiceCommandType::Stop;
                RampTo(voice, voice.stopping ? Silence : command.gains);
            }
        }

        // Released once the command is applied, which is what a fence waits for.
        s_command_read.store(read + 1, std::memory_order_release);
    }
}

// Adds the voice to the output, resampled by its step: each frame is read between two frames
// of the clip. A mono clip plays its one channel on both sides.
static void MixVoice(u32 slot, std::span<float> output)
{
    Voice& voice = s_voices[slot];
    const VoiceSource& source = voice.source;
    const u64 written = source.cursor != nullptr ? source.cursor->written.load(std::memory_order_acquire) : UINT64_MAX;
    const u32 last_channel = source.channel_count - 1;

    for (size_t frame = 0; frame < output.size(); frame += 2)
    {
        const u64 index = voice.position >> 32;
        const u64 played = voice.wrapped + index;
        const bool has_next = played + 1 < source.end_frame;

        if (played >= source.end_frame || (voice.stopping && voice.ramp == 0))
        {
            End(slot);
            return;
        }

        // A stream whose read is late waits where it is, silent.
        if (played + has_next >= written)
        {
            ADD_COUNTER_STAT(StreamStarved, 1);
            break;
        }

        // A voice too far away to hear moves on without being mixed, so it stays in time.
        if (voice.gains[0] != 0.0f || voice.gains[1] != 0.0f || voice.ramp > 0)
        {
            const u64 next = !has_next ? index : index + 1 == source.buffer_frames ? 0 : index + 1;
            const float fraction = static_cast<float>(static_cast<u32>(voice.position)) * (1.0f / 4294967296.0f);
            const i16* current_frame = source.samples + index * source.channel_count;
            const i16* next_frame = source.samples + next * source.channel_count;
            float left = current_frame[0] + (next_frame[0] - current_frame[0]) * fraction;
            float right = current_frame[last_channel] + (next_frame[last_channel] - current_frame[last_channel]) * fraction;

            if (source.downmix)
            {
                left = right = (left + right) * 0.5f;
            }

            output[frame] += left * voice.gains[0] * SampleScale;
            output[frame + 1] += right * voice.gains[1] * SampleScale;
        }

        if (voice.ramp > 0)
        {
            const bool done = --voice.ramp == 0;

            for (u32 side = 0; side < 2; ++side)
            {
                voice.gains[side] = done ? voice.targets[side] : voice.gains[side] + voice.deltas[side];
            }
        }

        voice.position += voice.step;

        while ((voice.position >> 32) >= source.buffer_frames)
        {
            voice.position -= source.buffer_frames << 32;
            voice.wrapped += source.buffer_frames;
        }
    }

    if (source.cursor != nullptr)
    {
        source.cursor->played.store(voice.wrapped + (voice.position >> 32), std::memory_order_release);
    }
}

// Mixes the next block of the frames into s_mix.
static std::span<const float> Mix(u32 frame_count)
{
    SCOPE_CYCLE_COUNTER(Mix);
    SET_FLOAT_STAT(Latency, s_latency);

    ApplyCommands();

    const std::span<float> output(s_mix.data(), frame_count * 2);
    std::ranges::fill(output, 0.0f);

    for (u32 slot = 0; slot < MaxVoices; ++slot)
    {
        if (s_voices[slot].active)
        {
            MixVoice(slot, output);
        }
    }

    for (float& sample : output)
    {
        sample = Math::Clamp(sample, -1.0f, 1.0f);
    }

    return output;
}

// The output, one per platform. OpenOutput opens the default device on the audio thread,
// sizes s_mix for its blocks and returns its frames a second, or 0 without one. PlayOutput
// waits until the device wants a block, then mixes it, and returns false once the device is
// gone.
#if defined(_WIN32)

static IAudioClient3* s_client = nullptr;
static IAudioRenderClient* s_render = nullptr;
static HANDLE s_event = nullptr;
static u32 s_channel_count = 0;
static u32 s_buffer_frames = 0;
static u64 s_last_block = 0;

template<typename T>
static void Release(T*& object)
{
    if (object != nullptr)
    {
        object->Release();
        object = nullptr;
    }
}

// The audio engine mixes in 32-bit float, which the shared output takes as it is.
static bool IsFloat(const WAVEFORMATEX* format)
{
    const bool extensible = format->wFormatTag == WAVE_FORMAT_EXTENSIBLE;

    return format->wBitsPerSample == 32
        && (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || (extensible && reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT));
}

static void CloseOutput()
{
    if (s_client != nullptr)
    {
        s_client->Stop();
    }

    Release(s_render);
    Release(s_client);

    if (s_event != nullptr)
    {
        CloseHandle(s_event);
        s_event = nullptr;
    }
}

// Shared mode at the shortest period the audio engine allows, woken by the device for each block.
static u32 OpenOutput()
{
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    WAVEFORMATEX* format = nullptr;
    UINT32 default_period = 0;
    UINT32 fundamental_period = 0;
    UINT32 min_period = 0;
    UINT32 max_period = 0;

    s_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    const bool opened = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))
        && SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))
        && SUCCEEDED(device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&s_client)))
        && SUCCEEDED(s_client->GetMixFormat(&format))
        && IsFloat(format)
        && SUCCEEDED(s_client->GetSharedModeEnginePeriod(format, &default_period, &fundamental_period, &min_period, &max_period))
        && SUCCEEDED(s_client->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, min_period, format, nullptr))
        && SUCCEEDED(s_client->SetEventHandle(s_event))
        && SUCCEEDED(s_client->GetBufferSize(&s_buffer_frames))
        && SUCCEEDED(s_client->GetService(IID_PPV_ARGS(&s_render)))
        && SUCCEEDED(s_client->Start());

    const u32 rate = opened ? format->nSamplesPerSec : 0;
    s_channel_count = opened ? format->nChannels : 0;

    CoTaskMemFree(format);
    Release(device);
    Release(enumerator);

    if (!opened)
    {
        CloseOutput();
        return 0;
    }

    s_mix.resize(s_buffer_frames * 2);
    s_latency = 1000.0f * s_buffer_frames / rate;
    s_last_block = 0;

    return rate;
}

static bool PlayOutput()
{
    // Bounded, so a thread asked to stop is not left waiting on a device that went quiet.
    WaitForSingleObject(s_event, 100);

    UINT32 padding = 0;
    BYTE* data = nullptr;

    if (FAILED(s_client->GetCurrentPadding(&padding)))
    {
        return false;
    }

    // The buffer was full after the last block, so a wait longer than it lasts ran it dry.
    const u64 now = Clock::GetTicks();

    if (s_last_block != 0 && Clock::GetDelta(s_last_block, now) > Timespan(TICK_S * s_buffer_frames / s_rate))
    {
        ADD_COUNTER_STAT(Underruns, 1);
    }

    s_last_block = now;

    const u32 frame_count = s_buffer_frames - padding;

    if (frame_count == 0)
    {
        return true;
    }

    if (FAILED(s_render->GetBuffer(frame_count, &data)))
    {
        return false;
    }

    // The device takes a channel a speaker. The mix is the front left and right, a mono device
    // hears both, and any other speaker is silent.
    const std::span<const float> mix = Mix(frame_count);
    float* output = reinterpret_cast<float*>(data);

    for (u32 frame = 0; frame < frame_count; ++frame)
    {
        for (u32 channel = 0; channel < s_channel_count; ++channel)
        {
            output[frame * s_channel_count + channel] = s_channel_count == 1 ? (mix[frame * 2] + mix[frame * 2 + 1]) * 0.5f : channel < 2 ? mix[frame * 2 + channel] : 0.0f;
        }
    }

    return SUCCEEDED(s_render->ReleaseBuffer(frame_count, 0));
}

#elif defined(__linux__)

// The rate and latency asked of the default device, which resamples when it plays another rate.
static constexpr u32 OutputRate = 48000;
static constexpr u32 OutputLatency = 10000;

static snd_pcm_t* s_pcm = nullptr;
static u32 s_period_frames = 0;

static void CloseOutput()
{
    if (s_pcm != nullptr)
    {
        snd_pcm_close(s_pcm);
        s_pcm = nullptr;
    }
}

static u32 OpenOutput()
{
    snd_pcm_uframes_t buffer_frames = 0;
    snd_pcm_uframes_t period_frames = 0;

    if (snd_pcm_open(&s_pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0
        || snd_pcm_set_params(s_pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, OutputRate, 1, OutputLatency) < 0
        || snd_pcm_get_params(s_pcm, &buffer_frames, &period_frames) < 0)
    {
        CloseOutput();
        return 0;
    }

    s_period_frames = static_cast<u32>(period_frames);
    s_mix.resize(s_period_frames * 2);
    s_latency = 1000.0f * buffer_frames / OutputRate;

    return OutputRate;
}

// Writing waits until the device has room for the block.
static bool PlayOutput()
{
    const snd_pcm_sframes_t written = snd_pcm_writei(s_pcm, Mix(s_period_frames).data(), s_period_frames);

    if (written == -EPIPE)
    {
        ADD_COUNTER_STAT(Underruns, 1);
    }

    return written >= 0 || snd_pcm_recover(s_pcm, static_cast<int>(written), 1) >= 0;
}

#else

static void CloseOutput()
{
}

static u32 OpenOutput()
{
    return 0;
}

static bool PlayOutput()
{
    return false;
}

#endif

// Mixes into the output while there is one, and into nothing at the same pace once there is
// not, so the voices still end when they should.
class AudioThread final : public Thread
{
public:
    using Thread::Thread;

protected:
    void OnStart() override
    {
#if defined(_M_X64) || defined(__x86_64__)
        // Sounds fading out reach numbers too small for the floating point unit to handle at speed.
        _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
        _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#endif

#if defined(_WIN32)
        // WASAPI is used from the thread that opened it, which the scheduler gives priority as one that plays audio.
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD task_index = 0;
        task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
#endif

        s_rate = OpenOutput();
        has_output = s_rate != 0;

        if (!has_output)
        {
            Log::Warning("[Audio] No output device, so the mix is not heard\n");
            OpenSilence(SilentRate);
        }

        s_ready.store(true, std::memory_order_release);
    }

    void Run() override
    {
        while (IsRunning())
        {
            if (has_output && !PlayOutput())
            {
                Log::Error("[Audio] Lost the output device, so the mix is no longer heard\n");
                CloseOutput();
                OpenSilence(s_rate);
                has_output = false;
            }

            if (!has_output)
            {
                std::this_thread::sleep_for(SilentBlock);
                Mix(s_rate / 100);
            }
        }
    }

    void OnStop() override
    {
        CloseOutput();

#if defined(_WIN32)
        AvRevertMmThreadCharacteristics(task);
        CoUninitialize();
#endif
    }

private:
    static void OpenSilence(u32 rate)
    {
        s_rate = rate;
        s_mix.resize(rate / 100 * 2);
        s_latency = 0.0f;
    }

    bool has_output = false;

#if defined(_WIN32)
    HANDLE task = nullptr;
#endif
};

static AudioThread s_thread(0, "Audio");

u32 AudioDevice::Start()
{
    // The output is opened on the thread that plays it, so the rate is known once that thread is up.
    s_ready.store(false, std::memory_order_relaxed);
    s_thread.Start();

    while (!s_ready.load(std::memory_order_acquire))
    {
        std::this_thread::yield();
    }

    return s_rate;
}

void AudioDevice::Stop()
{
    s_thread.Stop();

    // What the thread did not get to is dropped with its voices.
    for (u32 slot = 0; slot < MaxVoices; ++slot)
    {
        if (s_voices[slot].active)
        {
            End(slot);
        }
    }

    s_command_read.store(s_command_write.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

bool AudioDevice::Submit(const VoiceCommand& command)
{
    const u32 write = s_command_write.load(std::memory_order_relaxed);

    if (write - s_command_read.load(std::memory_order_acquire) == CommandCapacity)
    {
        return false;
    }

    s_commands[write % CommandCapacity] = command;
    s_command_write.store(write + 1, std::memory_order_release);

    return true;
}

void AudioDevice::Fence()
{
    const u32 write = s_command_write.load(std::memory_order_relaxed);

    while (s_thread.IsRunning() && s_command_read.load(std::memory_order_acquire) != write)
    {
        std::this_thread::yield();
    }
}

u16 AudioDevice::GetEnded(u32 slot)
{
    return s_ended[slot].load(std::memory_order_acquire);
}
