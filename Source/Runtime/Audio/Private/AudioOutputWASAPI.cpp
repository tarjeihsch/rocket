#if RK_PLATFORM_WINDOWS

#include "AudioOutput.h"

#include <Utils/Time.h>

#include <Windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

static IAudioClient3* s_client = nullptr;
static IAudioRenderClient* s_render = nullptr;
static HANDLE s_event = nullptr;
static HANDLE s_task = nullptr;
static bool s_com_initialized = false;
static u32 s_rate = 0;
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

// WASAPI is used from the thread that opened it, which the scheduler gives priority as one that plays audio.
void AudioOutput::BeginThread()
{
    s_com_initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    DWORD task_index = 0;
    s_task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
}

void AudioOutput::EndThread()
{
    if (s_task != nullptr)
    {
        AvRevertMmThreadCharacteristics(s_task);
        s_task = nullptr;
    }

    if (s_com_initialized)
    {
        CoUninitialize();
        s_com_initialized = false;
    }
}

void AudioOutput::Close()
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
AudioOutput::Format AudioOutput::Open()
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
        Close();
        return {};
    }

    s_rate = rate;
    s_last_block = 0;

    return { rate, s_buffer_frames, 1000.0f * s_buffer_frames / rate };
}

AudioOutput::PlayResult AudioOutput::Play(MixFunction mix)
{
    // Bounded, so a thread asked to stop is not left waiting on a device that went quiet.
    WaitForSingleObject(s_event, 100);

    UINT32 padding = 0;
    BYTE* data = nullptr;

    if (FAILED(s_client->GetCurrentPadding(&padding)))
    {
        return PlayResult::Lost;
    }

    // The buffer was full after the last block, so a wait longer than it lasts ran it dry.
    const u64 now = Clock::GetTicks();
    const bool underrun = s_last_block != 0 && Clock::GetDelta(s_last_block, now) > Timespan(TICK_S * s_buffer_frames / s_rate);
    const PlayResult played = underrun ? PlayResult::Underrun : PlayResult::Played;

    s_last_block = now;

    const u32 frame_count = s_buffer_frames - padding;

    if (frame_count == 0)
    {
        return played;
    }

    if (FAILED(s_render->GetBuffer(frame_count, &data)))
    {
        return PlayResult::Lost;
    }

    // The device takes a channel a speaker. The mix is the front left and right, a mono device
    // hears both, and any other speaker is silent.
    const std::span<const float> samples = mix(frame_count);
    float* output = reinterpret_cast<float*>(data);

    for (u32 frame = 0; frame < frame_count; ++frame)
    {
        for (u32 channel = 0; channel < s_channel_count; ++channel)
        {
            output[frame * s_channel_count + channel] = s_channel_count == 1 ? (samples[frame * 2] + samples[frame * 2 + 1]) * 0.5f : channel < 2 ? samples[frame * 2 + channel] : 0.0f;
        }
    }

    return SUCCEEDED(s_render->ReleaseBuffer(frame_count, 0)) ? played : PlayResult::Lost;
}

#endif
