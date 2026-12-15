#include "Audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <unordered_map>
#include <vector>

#include <Asset.h>
#include <CVar.h>
#include <Jobs/JobSystem.h>
#include <Log.h>
#include <Math/MathTypes.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>

#include "AudioDevice.h"

DECLARE_STAT_GROUP(Audio, "Audio");
DECLARE_COUNTER_STAT(Voices, "Voices", Audio);
DECLARE_COUNTER_STAT(AudibleVoices, "Audible Voices", Audio);
DECLARE_COUNTER_STAT(Streams, "Streams", Audio);
DECLARE_MEMORY_STAT(AudioMemory, "Memory", Audio);

// A clip whose samples take more than this streams while it plays instead of being read
// whole, which is about 5 seconds of stereo.
static constexpr u64 StreamThreshold = 1 << 20;

// The clips that stream at once: music and ambience, each fading into the next.
static constexpr u32 MaxStreams = 4;

// A stream is read a chunk at a time into a ring of four, so it has a second of sound in hand
// when a read is late. A chunk is three QOA frames, so a chunk read in order decodes no frame
// it does not keep.
static constexpr u64 ChunkFrames = 3 * QoaFrameLength;
static constexpr u64 StreamFrames = 4 * ChunkFrames;

static constexpr u32 NoVoice = ~0u;
static constexpr u32 NoStream = ~0u;

// The volume of each bus, from silent to full, which the console and the config file set by
// name and SetBusVolume sets from code. A change is heard from the next frame.
static CVar<float> CVarMasterVolume("audio_master_volume", 1.0f, { 0.0f, 1.0f });
static CVar<float> CVarMusicVolume("audio_music_volume", 1.0f, { 0.0f, 1.0f });
static CVar<float> CVarAmbienceVolume("audio_ambience_volume", 1.0f, { 0.0f, 1.0f });
static CVar<float> CVarEffectsVolume("audio_effects_volume", 1.0f, { 0.0f, 1.0f });

// By AudioBus.
static CVar<float>* const s_bus_volumes[] = { &CVarMasterVolume, &CVarMusicVolume, &CVarAmbienceVolume, &CVarEffectsVolume };
static_assert(std::size(s_bus_volumes) == static_cast<size_t>(AudioBus::Count));

namespace
{
    // A loaded clip, with its samples when it is read whole, and without them when it streams
    // through the reader its load was given.
    struct Clip
    {
        AudioClip info;
        BulkReader bulk;
        std::vector<i16> samples;

        bool IsStreamed() const
        {
            return samples.empty();
        }
    };

    struct Stream
    {
        i16 ring[StreamFrames * MaxAudioChannels];

        // The QOA frames of a chunk, and of the frame a chunk after a loop starts partway into.
        u8 staging[GetQoaSize(ChunkFrames + QoaFrameLength, MaxAudioChannels)];

        StreamCursor cursor;
        u32 voice = NoVoice;
        bool reading = false;
    };

    enum class VoiceState : u8
    {
        Free,

        // Waiting for its stream to read the first chunk.
        Starting,

        Playing,

        // Fading to silence in the mixer, which says when it has ended.
        Stopped
    };

    // A voice as the main thread drives it. The fade is how far it has faded in, from 0 to 1,
    // moving at its speed a second, and the gains are those the mixer was last given.
    struct Voice
    {
        u64 clip = 0;
        PlayParams params;
        u32 stream = NoStream;
        u16 generation = 0;
        VoiceState state = VoiceState::Free;
        bool stopping = false;
        float fade = 1.0f;
        float fade_speed = 0.0f;
        float gains[2] = {};
    };
}

static std::unordered_map<u64, Clip> s_clips;
static std::array<Voice, MaxVoices> s_voices;
static std::array<Stream, MaxStreams> s_streams;
static Vector3 s_listener_position;
static Vector3 s_listener_right = Vector3::Right();

// The frames a second the output plays, and 0 while the module is down.
static u32 s_rate = 0;

static Voice* FindVoice(VoiceHandle handle)
{
    const u32 slot = handle.id & 0xFFFFu;
    Voice* voice = slot < MaxVoices ? &s_voices[slot] : nullptr;

    return voice != nullptr && voice->state != VoiceState::Free && voice->generation == handle.id >> 16 ? voice : nullptr;
}

static void FreeVoice(Voice& voice)
{
    if (voice.stream != NoStream)
    {
        s_streams[voice.stream].voice = NoVoice;
    }

    voice.state = VoiceState::Free;
    voice.stream = NoStream;
}

// Reads frames [first, first + count) of the clip into interleaved 16-bit samples, off the main
// thread, and resumes on it. The staging holds the QOA frames the frames are in.
static Task<void> ReadFrames(AudioClip clip, BulkReader bulk, u64 first, u64 count, i16* destination, u8* staging)
{
    if (clip.compression == AudioCompression::None)
    {
        const u64 frame_size = clip.channel_count * sizeof(i16);

        co_await bulk.Read({ clip.samples.offset + first * frame_size, count * frame_size }, destination);
        co_return;
    }

    // From the start of the frame the first frame is in, up to the slice of the last.
    const u64 start = GetQoaSize(first - first % QoaFrameLength, clip.channel_count);
    const u64 size = GetQoaSize(first + count, clip.channel_count) - start;

    co_await bulk.Read({ clip.samples.offset + start, size }, staging);

    // The decode takes longer than the read, so it stays off the main thread too.
    co_await JobHop(JobLane::Worker);
    DecodeQoa({ staging, size }, clip.channel_count, static_cast<u32>(first % QoaFrameLength), { destination, count * clip.channel_count });
    co_await JobHop(JobLane::Main);
}

// Reads the frames from first on into the stream's ring, where the voice plays them. A looping
// clip that ends among them goes on from its start.
static Task<void> FillStream(u32 index, AudioClip clip, BulkReader bulk, u64 first, u64 count)
{
    Stream& stream = s_streams[index];
    i16* destination = stream.ring + first % StreamFrames * clip.channel_count;

    for (u64 done = 0, frame = first % clip.frame_count; done < count; frame = 0)
    {
        const u64 part = Math::Min(count - done, clip.frame_count - frame);

        co_await ReadFrames(clip, bulk, frame, part, destination + done * clip.channel_count, stream.staging);
        done += part;
    }

    stream.reading = false;

    // A stream let go of while it read was read for no one.
    if (stream.voice != NoVoice)
    {
        stream.cursor.written.store(first + count, std::memory_order_release);
    }
}

// Starts a read for each stream with a chunk of its ring played. A clip that does not loop is
// read up to its end.
static void FillStreams()
{
    for (u32 index = 0; index < MaxStreams; ++index)
    {
        Stream& stream = s_streams[index];

        if (stream.voice == NoVoice || stream.reading)
        {
            continue;
        }

        const Voice& voice = s_voices[stream.voice];
        const Clip& clip = s_clips.at(voice.clip);
        const u64 written = stream.cursor.written.load(std::memory_order_relaxed);
        const u64 count = voice.params.loop ? ChunkFrames : Math::Min(ChunkFrames, clip.info.frame_count - written);

        if (count > 0 && written + ChunkFrames <= stream.cursor.played.load(std::memory_order_acquire) + StreamFrames)
        {
            stream.reading = true;
            Spawn(FillStream(index, clip.info, clip.bulk, written, count));
        }
    }
}

static void WaitForReads()
{
    JobSystem::Get().HelpUntil([](const void*)
    {
        return std::ranges::none_of(s_streams, &Stream::reading);
    }, nullptr);
}

// Ends the voices of the clip before its samples go: the mixer drops them before this returns,
// and the reads of their streams have finished.
static void StopClip(u64 id)
{
    for (u32 slot = 0; slot < MaxVoices; ++slot)
    {
        Voice& voice = s_voices[slot];

        if (voice.state == VoiceState::Free || voice.clip != id)
        {
            continue;
        }

        const VoiceCommand command{ .type = VoiceCommandType::Kill, .slot = static_cast<u16>(slot), .generation = voice.generation };

        // A full queue empties as the mixer plays its next block.
        while (voice.state != VoiceState::Starting && !AudioDevice::Submit(command))
        {
            AudioDevice::Fence();
        }

        FreeVoice(voice);
    }

    AudioDevice::Fence();
    WaitForReads();
}

// The gains of the voice, left and right. A spatial voice falls off with distance as sound
// does, to nothing at its max_distance, and is heard from its side at equal power. Inside its
// min_distance it surrounds the listener instead, as the ambience of an area does.
static void GetGains(const Voice& voice, float (&gains)[2])
{
    const PlayParams& params = voice.params;
    const float bus = params.bus == AudioBus::Master ? 1.0f : s_bus_volumes[static_cast<size_t>(params.bus)]->Get();
    const float volume = params.volume * bus * CVarMasterVolume.Get() * voice.fade;

    if (!params.spatial)
    {
        gains[0] = volume;
        gains[1] = volume;
        return;
    }

    const Vector3 offset = params.position - s_listener_position;
    const float distance = offset.Length();
    const float min_distance = Math::Max(params.min_distance, 1.0e-3f);
    const float range = Math::Max(params.max_distance - min_distance, 1.0e-3f);
    const float falloff = min_distance / Math::Max(distance, min_distance) * (1.0f - Math::Clamp((distance - min_distance) / range, 0.0f, 1.0f));
    const float pan = distance > 0.0f ? Math::DotProduct(offset, s_listener_right) / distance * Math::Min(distance / min_distance, 1.0f) : 0.0f;
    const float angle = (pan + 1.0f) * std::numbers::pi_v<float> / 4.0f;

    gains[0] = volume * falloff * std::cos(angle);
    gains[1] = volume * falloff * std::sin(angle);
}

static VoiceSource GetSource(const Voice& voice)
{
    const Clip& clip = s_clips.at(voice.clip);
    const u64 end_frame = voice.params.loop ? UINT64_MAX : clip.info.frame_count;

    if (voice.stream != NoStream)
    {
        Stream& stream = s_streams[voice.stream];

        return { stream.ring, StreamFrames, end_frame, clip.info.channel_count, &stream.cursor, voice.params.spatial };
    }

    return { clip.samples.data(), clip.info.frame_count, end_frame, clip.info.channel_count, nullptr, voice.params.spatial };
}

// Tells the mixer what changed of the voice since the last frame. A full queue leaves the
// change for the next.
static void SubmitVoice(u32 slot, Voice& voice)
{
    const AudioClip& clip = s_clips.at(voice.clip).info;
    VoiceCommand command{ .slot = static_cast<u16>(slot), .generation = voice.generation };

    command.step = static_cast<u64>(static_cast<double>(clip.sample_rate) * voice.params.pitch / s_rate * 4294967296.0);
    GetGains(voice, command.gains);

    if (voice.state == VoiceState::Starting)
    {
        // A stream starts once its first chunk is read, so it does not start out starved.
        if (voice.stream != NoStream && s_streams[voice.stream].cursor.written.load(std::memory_order_relaxed) == 0)
        {
            return;
        }

        command.type = VoiceCommandType::Start;
        command.source = GetSource(voice);
    }
    else if (voice.stopping && voice.fade == 0.0f)
    {
        command.type = VoiceCommandType::Stop;
    }
    else if (std::ranges::equal(command.gains, voice.gains))
    {
        return;
    }

    if (AudioDevice::Submit(command))
    {
        std::ranges::copy(command.gains, voice.gains);
        voice.state = command.type == VoiceCommandType::Stop ? VoiceState::Stopped : VoiceState::Playing;
    }
}

static void TickAudio(float delta_time)
{
    u32 voices = 0;
    u32 audible = 0;

    for (u32 slot = 0; slot < MaxVoices; ++slot)
    {
        Voice& voice = s_voices[slot];

        if (voice.state == VoiceState::Free)
        {
            continue;
        }

        if (voice.state != VoiceState::Starting && AudioDevice::GetEnded(slot) == voice.generation)
        {
            FreeVoice(voice);
            continue;
        }

        voice.fade = Math::Clamp(voice.fade + voice.fade_speed * delta_time, 0.0f, 1.0f);

        if (voice.state != VoiceState::Stopped)
        {
            SubmitVoice(slot, voice);
        }

        ++voices;
        audible += voice.gains[0] != 0.0f || voice.gains[1] != 0.0f;
    }

    FillStreams();

    ADD_COUNTER_STAT(Voices, static_cast<i32>(voices));
    ADD_COUNTER_STAT(AudibleVoices, static_cast<i32>(audible));
    ADD_COUNTER_STAT(Streams, static_cast<i32>(MaxStreams - std::ranges::count(s_streams, NoVoice, &Stream::voice)));
    SET_MEMORY_STAT(AudioMemory, sizeof(s_streams) + std::ranges::fold_left(s_clips, u64(0), [](u64 sum, const auto& clip) { return sum + clip.second.samples.size() * sizeof(i16); }));
}

namespace Audio
{
    VoiceHandle Play(u64 clip, const PlayParams& params)
    {
        const auto loaded = s_clips.find(clip);
        const auto voice = std::ranges::find(s_voices, VoiceState::Free, &Voice::state);

        if (s_rate == 0 || loaded == s_clips.end() || voice == s_voices.end())
        {
            return {};
        }

        const u32 slot = static_cast<u32>(voice - s_voices.begin());
        u32 stream_index = NoStream;

        if (loaded->second.IsStreamed())
        {
            // A stream still reading for a voice that ended is not free until the read is done.
            const auto stream = std::ranges::find_if(s_streams, [](const Stream& stream) { return stream.voice == NoVoice && !stream.reading; });

            if (stream == s_streams.end())
            {
                return {};
            }

            stream_index = static_cast<u32>(stream - s_streams.begin());
            stream->voice = slot;
            stream->cursor.written.store(0, std::memory_order_relaxed);
            stream->cursor.played.store(0, std::memory_order_relaxed);
        }

        // The generation skips 0, so no handle of a voice is 0.
        const u16 generation = static_cast<u16>(voice->generation + 1 == 0x10000 ? 1 : voice->generation + 1);

        *voice = {
            .clip = clip,
            .params = params,
            .stream = stream_index,
            .generation = generation,
            .state = VoiceState::Starting,
            .fade = params.fade > 0.0f ? 0.0f : 1.0f,
            .fade_speed = params.fade > 0.0f ? 1.0f / params.fade : 0.0f
        };

        return { slot | static_cast<u32>(generation) << 16 };
    }

    void Stop(VoiceHandle handle, float fade)
    {
        // The fade out starts from where the voice is, so one still fading in turns back.
        if (Voice* voice = FindVoice(handle))
        {
            voice->stopping = true;
            voice->fade_speed = fade > 0.0f ? -1.0f / fade : 0.0f;
            voice->fade = fade > 0.0f ? voice->fade : 0.0f;
        }
    }

    bool IsPlaying(VoiceHandle handle)
    {
        return FindVoice(handle) != nullptr;
    }

    void SetVolume(VoiceHandle handle, float volume)
    {
        if (Voice* voice = FindVoice(handle))
        {
            voice->params.volume = volume;
        }
    }

    void SetPosition(VoiceHandle handle, const Vector3& position)
    {
        if (Voice* voice = FindVoice(handle))
        {
            voice->params.position = position;
        }
    }

    void SetListener(const Vector3& position, const Quaternion& rotation)
    {
        s_listener_position = position;
        s_listener_right = rotation.Rotate(Vector3::Right());
    }

    void SetBusVolume(AudioBus bus, float volume)
    {
        s_bus_volumes[static_cast<size_t>(bus)]->Set(volume);
    }
}

Task<bool> AudioClip::OnLoaded(u64 id, AudioClip& clip, const BulkReader& bulk)
{
    const u64 sample_size = clip.frame_count * clip.channel_count * sizeof(i16);
    const u64 size = clip.compression == AudioCompression::Qoa ? GetQoaSize(clip.frame_count, clip.channel_count) : sample_size;

    if (clip.channel_count == 0 || clip.channel_count > MaxAudioChannels || clip.sample_rate == 0 || clip.frame_count == 0
        || clip.compression > AudioCompression::Qoa || clip.samples.size != size)
    {
        Log::Error("[Audio] %s is not a clip that plays\n", bulk.path.c_str());
        co_return false;
    }

    std::vector<i16> samples;

    if (sample_size <= StreamThreshold)
    {
        std::vector<u8> staging(clip.compression == AudioCompression::Qoa ? size : 0);
        samples.resize(clip.frame_count * clip.channel_count);

        co_await ReadFrames(clip, bulk, 0, clip.frame_count, samples.data(), staging.data());
    }

    // The voices of the clip this one replaces end before its samples go.
    StopClip(id);
    s_clips.erase(id);
    s_clips.emplace(id, Clip{ clip, bulk, std::move(samples) });

    co_return true;
}

void AudioClip::OnUnloaded(u64 id)
{
    StopClip(id);
    s_clips.erase(id);
}

class AudioModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        AssetManager::Get().RegisterAsset<AudioClip>();
        s_rate = AudioDevice::Start();

        // After the frame's simulation, so the voices it started and moved are heard this frame.
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "AudioUpdate", TickAudio);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("AudioUpdate");

        AudioDevice::Stop();
        s_rate = 0;

        for (Voice& voice : s_voices)
        {
            FreeVoice(voice);
        }

        WaitForReads();
    }
};

DECLARE_MODULE(AudioModule);

// The params as the declarations in VM.cpp lay them out.
static_assert(sizeof(PlayParams) == 36 && offsetof(PlayParams, bus) == 12 && offsetof(PlayParams, loop) == 13 && offsetof(PlayParams, spatial) == 14
    && offsetof(PlayParams, position) == 16 && offsetof(PlayParams, min_distance) == 28 && offsetof(PlayParams, max_distance) == 32);
static_assert(sizeof(AudioBus) == 1 && u8(AudioBus::Music) == 1 && u8(AudioBus::Ambience) == 2 && u8(AudioBus::Effects) == 3);

AUDIO_API uint32_t Audio_Play(uint64_t clip, const PlayParams* params)
{
    return Audio::Play(clip, *params).id;
}

AUDIO_API void Audio_Stop(uint32_t voice, float fade)
{
    Audio::Stop({ voice }, fade);
}

AUDIO_API bool Audio_IsPlaying(uint32_t voice)
{
    return Audio::IsPlaying({ voice });
}

AUDIO_API void Audio_SetVolume(uint32_t voice, float volume)
{
    Audio::SetVolume({ voice }, volume);
}

AUDIO_API void Audio_SetPosition(uint32_t voice, const float* position)
{
    Audio::SetPosition({ voice }, Vector3(position[0], position[1], position[2]));
}

AUDIO_API void Audio_SetListener(const float* position, const float* rotation)
{
    Audio::SetListener(Vector3(position[0], position[1], position[2]), Quaternion(rotation[0], rotation[1], rotation[2], rotation[3]));
}

AUDIO_API void Audio_SetBusVolume(uint32_t bus, float volume)
{
    if (bus < static_cast<uint32_t>(AudioBus::Count))
    {
        Audio::SetBusVolume(static_cast<AudioBus>(bus), volume);
    }
}

// The params C++ starts a voice from, so the Lua source does not repeat their defaults.
AUDIO_API void Audio_GetDefaultParams(PlayParams* params)
{
    *params = PlayParams();
}
