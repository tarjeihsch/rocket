// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <assert.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numbers>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <Asset.h>
#include <AssetTypes.h>
#include <Audio.h>
#include <CommandLine.h>
#include <CVar.h>
#include <Log.h>
#include <Module.h>
#include <TickScheduler.h>
#include <Utils/File.h>
#include <VM.h>

// Everything that was logged, to see that nothing failed an ensure. A failed ensure only logs
// in a release build.
static std::string g_log;

static void CaptureLog(Log::Level level, const char* message)
{
    g_log += message;
    std::fputs(message, level == Log::Level::Info ? stdout : stderr);
}

static std::filesystem::path s_asset_dir;

// A tone of the frames, the right channel a fifth above the left.
static std::vector<int16_t> MakeTone(u32 frame_count, u32 channel_count)
{
    std::vector<int16_t> samples(frame_count * channel_count);

    for (u32 frame = 0; frame < frame_count; ++frame)
    {
        for (u32 channel = 0; channel < channel_count; ++channel)
        {
            const double phase = 2.0 * std::numbers::pi * 440.0 * (1.0 + 0.5 * channel) * frame / 48000.0;
            samples[frame * channel_count + channel] = static_cast<int16_t>(12000.0 * std::sin(phase));
        }
    }

    return samples;
}

// Cooks the clips the test plays, and the manifest the asset manager mounts. A clip of 300000
// stereo frames takes more than a megabyte, so it streams.
static void WriteClips()
{
    struct ClipSource
    {
        const char* path;
        u32 frame_count;
        u32 channel_count;
        AudioCompression compression;
    };

    const ClipSource clips[] =
    {
        { "Beep.audio", 4800, 1, AudioCompression::None },
        { "BeepQoa.audio", 4800, 1, AudioCompression::Qoa },
        { "Music.audio", 300000, 2, AudioCompression::Qoa },
        { "MusicPcm.audio", 300000, 2, AudioCompression::None },
    };

    std::vector<std::string> paths;

    // Each clip with its samples as they are or encoded as QOA.
    for (const ClipSource& source : clips)
    {
        const std::vector<int16_t> samples = MakeTone(source.frame_count, source.channel_count);
        const bool qoa = source.compression == AudioCompression::Qoa;
        std::vector<u8> bulk(qoa ? GetQoaSize(source.frame_count, source.channel_count) : samples.size() * sizeof(int16_t));

        if (qoa)
        {
            EncodeQoa(samples, source.channel_count, bulk);
        }
        else
        {
            std::memcpy(bulk.data(), samples.data(), bulk.size());
        }

        AudioClip clip;
        clip.sample_rate = 48000;
        clip.channel_count = source.channel_count;
        clip.frame_count = source.frame_count;
        clip.compression = source.compression;
        clip.samples = { 0, bulk.size() };

        assert(SaveAsset(s_asset_dir / source.path, clip, {}, bulk) != SaveResult::Failed);
        paths.push_back(source.path);
    }

    std::string error;
    assert(SaveRegistry(s_asset_dir, paths, error) != SaveResult::Failed);
}

// Runs frames until the condition holds, or until a few seconds have gone by, and returns
// whether it held.
template<typename Condition>
static bool RunUntil(Condition condition)
{
    const auto start = std::chrono::steady_clock::now();

    while (!condition())
    {
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(5))
        {
            return false;
        }

        TickScheduler::Run(1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return true;
}

static void RunFor(std::chrono::milliseconds duration)
{
    const auto end = std::chrono::steady_clock::now() + duration;

    RunUntil([&] { return std::chrono::steady_clock::now() >= end; });
}

static u64 LoadClip(const char* path)
{
    const AudioHandle clip = AssetManager::Get().Load<AudioClip>(path);
    assert(clip.IsValid());

    return clip.id;
}

// A tone decodes to within a small error of itself, and any range of its frames decodes to the
// same samples as the whole. The tone is two QOA frames and part of a third, which ends partway
// into a slice.
static void CheckQoa()
{
    const std::vector<int16_t> samples = MakeTone(12345, 2);
    std::vector<u8> frames(GetQoaSize(12345, 2));
    EncodeQoa(samples, 2, frames);

    std::vector<i16> decoded(samples.size());
    DecodeQoa(frames, 2, 0, decoded);

    double signal = 0.0;
    double noise = 0.0;

    for (size_t index = 0; index < samples.size(); ++index)
    {
        signal += static_cast<double>(samples[index]) * samples[index];
        noise += static_cast<double>(samples[index] - decoded[index]) * (samples[index] - decoded[index]);
    }

    assert(10.0 * std::log10(signal / noise) > 40.0);

    // Frames 6000 to 11000 start 880 frames into the second frame and end in the third, and the
    // third frame decodes to the end of the tone on its own.
    std::vector<i16> range(5000 * 2);
    DecodeQoa(std::span(frames).subspan(GetQoaSize(QoaFrameLength, 2)), 2, 880, range);
    assert(std::equal(range.begin(), range.end(), decoded.begin() + 6000 * 2));

    std::vector<i16> last((12345 - 2 * QoaFrameLength) * 2);
    DecodeQoa(std::span(frames).subspan(GetQoaSize(2 * QoaFrameLength, 2)), 2, 0, last);
    assert(std::equal(last.begin(), last.end(), decoded.end() - last.size()));
}

// A clip read whole plays to its end, stored as samples or as QOA. A stopped voice fades out
// and ends, and its handle stays ended once its slot plays again.
static void CheckVoices()
{
    for (const char* path : { "Beep.audio", "BeepQoa.audio" })
    {
        const VoiceHandle voice = Audio::Play(LoadClip(path));
        assert(Audio::IsPlaying(voice));
        assert(RunUntil([&] { return !Audio::IsPlaying(voice); }));
    }

    const u64 beep = LoadClip("Beep.audio");
    const VoiceHandle looping = Audio::Play(beep, { .loop = true });
    RunFor(std::chrono::milliseconds(200));
    assert(Audio::IsPlaying(looping));

    Audio::Stop(looping, 0.05f);
    assert(Audio::IsPlaying(looping));
    assert(RunUntil([&] { return !Audio::IsPlaying(looping); }));

    const VoiceHandle next = Audio::Play(beep);
    assert(next.IsValid() && next != looping && !Audio::IsPlaying(looping));
    Audio::Stop(next);
    assert(RunUntil([&] { return !Audio::IsPlaying(next); }));

    // An unloaded clip ends its voices at once and plays no more.
    const VoiceHandle unloaded = Audio::Play(beep, { .loop = true, .spatial = true, .position = Vector3(3.0f, 0.0f, 0.0f) });
    RunFor(std::chrono::milliseconds(50));
    AssetManager::Get().UnloadUnused();
    assert(!Audio::IsPlaying(unloaded) && !Audio::Play(beep).IsValid());
}

// A streamed clip loops past its end, here at 16 times the speed so it does in a moment. Four
// stream at once and a fifth does not, while a clip read whole still plays.
static void CheckStreams()
{
    const u64 music = LoadClip("Music.audio");
    const u64 music_pcm = LoadClip("MusicPcm.audio");
    const PlayParams fast = { .pitch = 16.0f, .bus = AudioBus::Music, .loop = true };

    std::vector<VoiceHandle> voices = { Audio::Play(music, fast), Audio::Play(music_pcm, fast), Audio::Play(music, { .fade = 0.5f }), Audio::Play(music_pcm) };
    assert(std::ranges::all_of(voices, &VoiceHandle::IsValid));
    assert(!Audio::Play(music).IsValid() && Audio::Play(LoadClip("Beep.audio")).IsValid());

    RunFor(std::chrono::milliseconds(600));
    assert(std::ranges::all_of(voices, Audio::IsPlaying));

    for (const VoiceHandle voice : voices)
    {
        Audio::Stop(voice, 0.1f);
    }

    assert(RunUntil([&] { return std::ranges::none_of(voices, Audio::IsPlaying); }));

    // The streams are free again, and a streamed clip that does not loop ends.
    const VoiceHandle once = Audio::Play(music, { .pitch = 16.0f });
    assert(Audio::IsPlaying(once));
    assert(RunUntil([&] { return !Audio::IsPlaying(once); }));
}

// The scripts play through the bridge, with the members of the params a table names.
static void CheckScripts()
{
    LoadClip("Beep.audio");

    assert(VM::RunString(R"(
        local voice = PlaySound(FindAsset("Beep.audio"), { bus = AudioBus.Effects, loop = true, spatial = true, position = { x = 2, y = 0, z = 0 } })
        assert(voice and IsSoundPlaying(voice))

        SetSoundVolume(voice, 0.5)
        SetSoundPosition(voice, { x = 0, y = 0, z = 3 })
        SetListener({ x = 0, y = 0, z = 0 }, { w = 1, wi = 0, wj = 0, wk = 0 })
        SetBusVolume(AudioBus.Effects, 0.5)
        StopSound(voice, 0.1)

        assert(PlaySound(0) == nil)
    )", "=audio"));

    RunFor(std::chrono::milliseconds(300));
}

// The volume of a bus is its variable, which code and the console set alike, held from 0 to 1.
static void CheckVolumes()
{
    char value[32];

    Audio::SetBusVolume(AudioBus::Music, 2.0f);
    CVarBase::Find("audio_music_volume")->GetString(value, sizeof(value));
    assert(std::stof(value) == 1.0f);

    assert(CVarBase::SetFromLine("audio_music_volume 0.25"));
    CVarBase::Find("audio_music_volume")->GetString(value, sizeof(value));
    assert(std::stof(value) == 0.25f);

    assert(CVarBase::Find("audio_ambience_volume") != nullptr && CVarBase::Find("audio_effects_volume") != nullptr);
    assert(CVarBase::Find("audio_master_volume") != nullptr);
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";
    std::filesystem::create_directories(s_asset_dir);
    WriteClips();

    Log::SetSink(CaptureLog);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);
    Module::Register(Module::GetModule("AudioModule"));
    Module::Register(Module::GetModule("VMModule"));

    // Quiet enough that the test is not heard, while the voices are still mixed.
    Audio::SetBusVolume(AudioBus::Master, 1.0e-4f);

    CheckQoa();
    CheckVoices();
    CheckStreams();
    CheckScripts();
    CheckVolumes();

    // The module shuts down while a stream reads, which it waits for.
    assert(Audio::Play(LoadClip("Music.audio")).IsValid());
    TickScheduler::Run(1.0f / 60.0f);

    Module::Unregister(Module::GetModule("VMModule"));
    Module::Unregister(Module::GetModule("AudioModule"));
    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
