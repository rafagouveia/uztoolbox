#include "sound.hpp"
#include "library.hpp"

#ifdef _WIN32
#include <windows.h>
#include <xaudio2.h>
#else
#include <SDL3/SDL.h>
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace catalog {
namespace {

std::filesystem::file_time_type stamp(const std::filesystem::path& file) {
    std::error_code none;
    const auto time = std::filesystem::last_write_time(file, none);
    return none ? std::filesystem::file_time_type{} : time;
}

}  // namespace

Cues read_cues(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("sounds.json could not be read");
    try {
        Cues all;
        const auto doc = nlohmann::json::parse(in);
        if (!doc.contains("clips")) return all;   // sounds that have no place in a clip yet
        for (const auto& [clip, list] : doc.at("clips").items())
            for (const auto& c : list) {
                Cue cue{c.at("sound").get<std::string>(), c.value("loop", false), {}};
                for (const auto& t : c.at("takes")) cue.takes.push_back({t.at("file").get<std::string>(), std::max(0.f, t.at("start").get<float>())});
                if (!cue.takes.empty()) all[clip].push_back(std::move(cue));
            }
        return all;
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error(std::string("sounds.json: ") + e.what());
    }
}

Wave read_wave(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(in)), {});
    const auto number = [&](std::size_t at, int bytes) {
        std::uint32_t n = 0;
        std::memcpy(&n, all.data() + at, bytes);
        return n;
    };
    if (all.size() < 12 || all.compare(0, 4, "RIFF") || all.compare(8, 4, "WAVE")) throw std::runtime_error(file.filename().string() + " is not a wav file");
    Wave out;
    for (std::size_t at = 12; at + 8 <= all.size();) {
        const std::size_t body = at + 8, size = std::min<std::size_t>(number(at + 4, 4), all.size() - body);
        if (!all.compare(at, 4, "fmt ") && size >= 16) {
            const auto kind = number(body, 2);   // 0xfffe: the long form of the header, which the bits say enough about
            if ((kind != 1 && kind != 0xfffe) || number(body + 14, 2) != 16) throw std::runtime_error(file.filename().string() + " is not 16-bit PCM");
            out.channels = static_cast<int>(number(body + 2, 2));
            out.rate = static_cast<int>(number(body + 4, 4));
        } else if (!all.compare(at, 4, "data")) {
            out.samples.resize(size / 2);
            std::memcpy(out.samples.data(), all.data() + body, out.samples.size() * 2);
        }
        at = body + size + size % 2;
    }
    if (out.channels < 1 || out.channels > 2 || out.rate < 8000 || out.rate > 192000 || out.samples.size() < static_cast<std::size_t>(out.channels)) throw std::runtime_error(file.filename().string() + " holds no sound");
    out.samples.resize(out.samples.size() / out.channels * out.channels);
    return out;
}

// The sound card. Its engine runs only while a clip with sounds does.
#ifdef _WIN32
struct Sounds::Card {
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    std::vector<IXAudio2SourceVoice*> voices;
    ~Card() {
        silence();
        if (master) master->DestroyVoice();
        if (engine) engine->Release();
    }
    void silence() {
        for (auto* v : voices) v->DestroyVoice();   // waits until the card has let go of its samples
        voices.clear();
        if (engine) engine->StopEngine();
    }
    bool open() {
        if (master) return true;
        return !engine && SUCCEEDED(XAudio2Create(&engine)) && SUCCEEDED(engine->CreateMasteringVoice(&master));   // tried once: a computer may have no sound
    }
    void sweep() {
        std::erase_if(voices, [](IXAudio2SourceVoice* v) {
            XAUDIO2_VOICE_STATE state;
            v->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (!state.BuffersQueued) v->DestroyVoice();
            return !state.BuffersQueued;
        });
    }
    void loud(float volume) { if (master) master->SetVolume(volume); }
    std::uint64_t heard() const {
        std::uint64_t all = 0;
        for (auto* v : voices) {
            XAUDIO2_VOICE_STATE state;
            v->GetState(&state);
            all += state.SamplesPlayed;
        }
        return all;
    }
    void play(const Wave& sound, bool loop, float speed) {
        WAVEFORMATEX form{WAVE_FORMAT_PCM, static_cast<WORD>(sound.channels), static_cast<DWORD>(sound.rate), static_cast<DWORD>(sound.rate * sound.channels * 2), static_cast<WORD>(sound.channels * 2), 16, 0};
        IXAudio2SourceVoice* voice = nullptr;
        if (FAILED(engine->CreateSourceVoice(&voice, &form))) return;
        voices.push_back(voice);
        XAUDIO2_BUFFER buffer{};
        buffer.Flags = XAUDIO2_END_OF_STREAM;
        buffer.AudioBytes = static_cast<UINT32>(sound.samples.size() * 2);
        buffer.pAudioData = reinterpret_cast<const BYTE*>(sound.samples.data());
        buffer.LoopCount = loop ? XAUDIO2_LOOP_INFINITE : 0;
        voice->SetFrequencyRatio(speed);
        voice->SubmitSourceBuffer(&buffer);
        voice->Start();
        engine->StartEngine();
    }
};
#else
struct Sounds::Card {   // through SDL: PipeWire, PulseAudio or ALSA
    struct Voice {
        const Wave* sound;
        bool loop;
        SDL_AudioStream* stream = nullptr;
        std::size_t at = 0;                    // samples of this round that the stream has
        std::atomic<std::uint64_t> given = 0;  // and of all rounds
        bool ended = false;

        static void SDLCALL more(void* self, SDL_AudioStream* stream, int bytes, int) {   // from the thread of the sound card
            auto& v = *static_cast<Voice*>(self);
            const auto& all = v.sound->samples;
            for (std::size_t wanted = (static_cast<std::size_t>(std::max(0, bytes)) + 1) / 2; wanted && !v.ended;) {
                const auto n = std::min(wanted, all.size() - v.at);
                if (!SDL_PutAudioStreamData(stream, all.data() + v.at, static_cast<int>(n * 2))) return;
                wanted -= n;
                v.given += n;
                if ((v.at += n) < all.size()) continue;
                v.at = 0;
                if (!v.loop) { v.ended = true; SDL_FlushAudioStream(stream); }
            }
        }
        ~Voice() { SDL_DestroyAudioStream(stream); }   // waits until the card has let go of its samples
    };
    SDL_AudioDeviceID device = 0;   // open while something sounds: one that only pauses keeps the sound card of the computer awake
    bool tried = false, none = false;
    std::vector<std::unique_ptr<Voice>> voices;

    ~Card() {
        silence();
        if (tried && !none) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    void silence() {
        voices.clear();
        if (device) SDL_CloseAudioDevice(device);
        device = 0;
    }
    bool open() {
        if (!tried) none = !SDL_InitSubSystem(SDL_INIT_AUDIO);
        tried = true;
        if (!device && !none) {
            device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
            if (!device) { none = true; SDL_QuitSubSystem(SDL_INIT_AUDIO); }   // tried once: a computer may have no sound
        }
        return device;
    }
    void sweep() {
        std::erase_if(voices, [](const auto& v) {
            SDL_LockAudioStream(v->stream);
            const bool over = v->ended && !SDL_GetAudioStreamAvailable(v->stream);
            SDL_UnlockAudioStream(v->stream);
            return over;
        });
    }
    void loud(float volume) { if (device) SDL_SetAudioDeviceGain(device, volume); }
    std::uint64_t heard() const {
        std::uint64_t all = 0;
        for (const auto& v : voices) all += (v->given - std::min<std::uint64_t>(v->given, static_cast<std::uint64_t>(std::max(0, SDL_GetAudioStreamQueued(v->stream))) / 2)) / v->sound->channels;
        return all;
    }
    void play(const Wave& sound, bool loop, float speed) {
        const SDL_AudioSpec form{SDL_AUDIO_S16, sound.channels, sound.rate};
        auto voice = std::make_unique<Voice>(&sound, loop);
        voice->stream = SDL_CreateAudioStream(&form, &form);
        if (!voice->stream) return;
        SDL_SetAudioStreamFrequencyRatio(voice->stream, speed);
        SDL_SetAudioStreamGetCallback(voice->stream, Voice::more, voice.get());
        if (!SDL_BindAudioStream(device, voice->stream)) return;
        voices.push_back(std::move(voice));
    }
};
#endif

Sounds::Sounds() = default;
Sounds::~Sounds() { hush(); }

void Sounds::open(const std::filesystem::path& folder) {
    if (folder == folder_) return refresh();
    hush();
    folder_ = folder;
    read_ = {};
    cues_.clear();
    waves_.clear();
    problem_.clear();
    refresh();
}

void Sounds::refresh() {
    const auto file = folder_ / "Audios/sounds.json";
    const auto now = stamp(file);
    if (now == read_) return;
    hush();
    read_ = now;
    cues_.clear();
    waves_.clear();
    problem_.clear();
    if (now == std::filesystem::file_time_type{}) return;
    try {
        cues_ = read_cues(file);
    } catch (const std::runtime_error& e) {
        problem_ = e.what();
    }
}

const std::vector<Cue>& Sounds::of(const std::string& clip) const {
    static const std::vector<Cue> none;
    const auto at = cues_.find(clip);
    return at == cues_.end() ? none : at->second;
}

void Sounds::hush() {
    if (clip_.empty()) return;
    if (card_) card_->silence();
    clip_.clear();
    started_.clear();
}

void Sounds::set_volume(float volume) {
    volume_ = std::clamp(volume, 0.f, 1.f);
    if (card_) card_->loud(volume_ * volume_);   // the ear hears in ratios: the slider feels even
}

std::uint64_t Sounds::heard() const { return card_ ? card_->heard() : 0; }

const Wave* Sounds::wave(const std::string& file) {
    auto& kept = waves_[file];
    if (!kept) {
        kept = std::make_unique<Wave>();
        try {
            *kept = read_wave(folder_ / "Audios" / wide(file));
        } catch (const std::runtime_error& e) {
            problem_ = e.what();   // said once: the empty one stays
        }
    }
    return kept->samples.empty() ? nullptr : kept.get();
}

void Sounds::play(const std::string& clip, float from, float to, bool past_the_end, float speed) {
    if (cues_.empty()) return;
    const bool first = clip != clip_;
    if (first) {
        hush();
        refresh();
        clip_ = clip;
        ++round_;
        for (const auto& cue : of(clip)) for (const auto& t : cue.takes) wave(t.file);   // now, and not in the middle of the blow
    }
    if (card_) card_->sweep();
    const auto& cues = of(clip);
    const auto between = [&](float begin, float end) {   // the files take turns from round to round; within one, neighbours have different ones
        for (std::size_t i = 0; i < cues.size(); ++i) {
            const auto at = (i + round_) % cues[i].takes.size();
            const float moment = cues[i].takes[at].start;
            if (cues[i].loop ? first && begin == from : moment >= begin && moment < end) start(cues[i], at, speed);
        }
    };
    between(from, past_the_end ? std::numeric_limits<float>::max() : to);
    if (!past_the_end) return;
    ++round_;
    between(0, to);
}

void Sounds::start(const Cue& cue, std::size_t at, float speed) {
    const auto& file = cue.takes[at].file;
    const auto* sound = wave(file);
    if (!sound) return;
    started_.push_back(file);
    if (started_.size() > 200) started_.erase(started_.begin(), started_.begin() + 100);
    if (!device_) return;
    if (!card_) card_ = std::make_unique<Card>();
    if (!card_->open()) { problem_ = "This computer has no sound device."; return; }
    if (card_->voices.size() >= 24) return;   // a very short clip under a very long sound
    card_->loud(volume_ * volume_);
    card_->play(*sound, cue.loop, std::clamp(speed, .05f, 2.f));   // a slower clip has slower, deeper sounds: they stay with the movement
}

}  // namespace catalog
