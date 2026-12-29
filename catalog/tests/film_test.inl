// Part of catalog_tests.cpp: a film is what was drawn, in its colours, at its time, and in the form a phone plays.
#include "recorder.hpp"

#ifdef _WIN32
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlobj.h>
#include <wrl/client.h>
#endif

namespace {

struct Told { std::vector<std::string> boxes; unsigned width = 0, height = 0; std::vector<LONGLONG> times; std::vector<std::array<int, 3>> middles; };   // of each picture: brightness and colours in its middle

Told film_of(const fs::path& file) {
    Told out;
    const auto bytes = text_of(file);
    for (std::size_t at = 0; at + 8 <= bytes.size();) {   // what lies in the file, one after the other
        const auto big = [&](std::size_t from, int count) { std::uint64_t n = 0; for (int i = 0; i < count; ++i) n = n << 8 | static_cast<unsigned char>(bytes[from + i]); return n; };
        out.boxes.push_back(bytes.substr(at + 4, 4));
        const auto size = big(at, 4) == 1 ? big(at + 8, 8) : big(at, 4);
        if (size < 8) break;
        at += static_cast<std::size_t>(size);
    }
#ifdef _WIN32
    using Microsoft::WRL::ComPtr;
    constexpr auto kPictures = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    const auto ok = [](HRESULT hr) { if (FAILED(hr)) throw std::runtime_error("the film cannot be read"); };
    ok(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    {
        ComPtr<IMFSourceReader> reader;
        ComPtr<IMFMediaType> type, now;
        ok(MFCreateSourceReaderFromURL(file.c_str(), nullptr, &reader));
        ok(MFCreateMediaType(&type));
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        ok(reader->SetCurrentMediaType(kPictures, nullptr, type.Get()));
        ComPtr<IMFMediaType> kept;
        ok(reader->GetNativeMediaType(kPictures, 0, &kept));
        MFGetAttributeSize(kept.Get(), MF_MT_FRAME_SIZE, &out.width, &out.height);
        ok(reader->GetCurrentMediaType(kPictures, &now));
        UINT32 wide = 0, high = 0;
        MFGetAttributeSize(now.Get(), MF_MT_FRAME_SIZE, &wide, &high);   // with what the encoder has filled up
        for (;;) {
            DWORD flags = 0;
            LONGLONG time = 0;
            ComPtr<IMFSample> sample;
            ok(reader->ReadSample(kPictures, 0, nullptr, &flags, &time, &sample));
            if (sample) {
                ComPtr<IMFMediaBuffer> buffer;
                BYTE* at = nullptr;
                DWORD length = 0;
                ok(sample->ConvertToContiguousBuffer(&buffer));
                ok(buffer->Lock(&at, nullptr, &length));
                const std::size_t rows = length * 2 / 3 / wide, colour = wide * rows + out.height / 4 * std::size_t{wide} + out.width / 4 * 2;
                out.times.push_back(time);
                out.middles.push_back({at[out.height / 2 * std::size_t{wide} + out.width / 2], at[colour], at[colour + 1]});
                buffer->Unlock();
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        }
    }
    MFShutdown();
#else
    const auto said = [&](const std::string& command) {
        std::string all;
        FILE* tool = popen((command + " '" + file.string() + "'" + (command.starts_with("ffmpeg") ? " -f rawvideo -pix_fmt nv12 -" : "")).c_str(), "r");
        char part[65536];
        for (std::size_t n; tool && (n = std::fread(part, 1, sizeof part, tool)) > 0;) all.append(part, n);
        if (!tool || pclose(tool)) throw std::runtime_error("the film cannot be read");
        return all;
    };
    const std::string ask = "ffprobe -v error -select_streams v:0 -of csv=p=0 -show_entries ";
    if (std::sscanf(said(ask + "stream=width,height").c_str(), "%u,%u", &out.width, &out.height) != 2) throw std::runtime_error("the film cannot be read");
    std::istringstream times(said(ask + "frame=pts_time"));
    for (std::string line; std::getline(times, line);) out.times.push_back(std::llround(std::strtod(line.c_str(), nullptr) * 1e7));
    const auto pictures = said("ffmpeg -v error -nostdin -i");
    const std::size_t wide = out.width, size = wide * out.height * 3 / 2, colour = wide * out.height + out.height / 4 * wide + wide / 4 * 2;
    for (std::size_t at = 0; at + size <= pictures.size(); at += size) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(pictures.data()) + at;
        out.middles.push_back({p[out.height / 2 * wide + wide / 2], p[colour], p[colour + 1]});
    }
    if (out.middles.size() != out.times.size()) throw std::runtime_error("the film cannot be read");
#endif
    return out;
}

void test_film(const fs::path& work) {
    // the colours, against what BT.709 says of them
    const std::tuple<std::array<std::uint8_t, 3>, std::array<int, 3>> known[] = {{{255, 255, 255}, {235, 128, 128}}, {{0, 0, 0}, {16, 128, 128}}, {{255, 0, 0}, {63, 102, 240}}, {{0, 255, 0}, {173, 42, 26}}, {{0, 0, 255}, {32, 240, 118}}};
    for (const auto& [from, to] : known) {
        std::uint8_t rgba[16], light[4], colour[2];
        for (int i = 0; i < 4; ++i) { std::copy(from.begin(), from.end(), rgba + i * 4); rgba[i * 4 + 3] = 255; }
        film_colours(rgba, 8, 2, 2, light, colour, 2);
        CHECK(std::abs(light[0] - to[0]) <= 1 && light[3] == light[0] && std::abs(colour[0] - to[1]) <= 1 && std::abs(colour[1] - to[2]) <= 1);
    }

    // its name, and how the clipboard holds it: without touching the clipboard
    CHECK(film_name("Destrier", "walk", 16, 35) == "Destrier-walk-1635" && film_name("Abyssal Succubus", "", 9, 5) == "Abyssal-Succubus-0905" && film_name("A/b: \"c\"", "turn left", 0, 0) == "A-b-c-turn-left-0000");
    const auto dropped = dropped_file(work / "a film.mp4");
#ifdef _WIN32
    DROPFILES head{};
    std::memcpy(&head, dropped.data(), sizeof head);
    const std::wstring files(reinterpret_cast<const wchar_t*>(dropped.data() + head.pFiles), (dropped.size() - head.pFiles) / sizeof(wchar_t));
    CHECK(head.fWide && head.pFiles == sizeof head && files == (work / "a film.mp4").wstring() + std::wstring(2, L'\0'));
#else
    CHECK(std::string(dropped.begin(), dropped.end()) == "file://" + work.string() + "/a%20film.mp4\r\n");
#endif

    // sixty pictures a second, one that is a little early, some that are missing; by the processor, and by the card where it can
    Renderer r;
    constexpr int wide = 320, high = 180;
    const auto shown = r.device()->texture({.width = wide, .height = high, .format = gpu::Format::RGBA8Unorm, .usage = gpu::Usage::RenderTarget | gpu::Usage::ShaderResource});
    const auto paint = r.device()->view(shown, gpu::Usage::RenderTarget);
    const auto grey_at = [](double t) { return static_cast<float>(.1 + .3 * t); };
    for (const bool processor : {true, false}) {
        const auto file = work / (processor ? "film-processor.mp4" : "film-card.mp4");
        Recorder film(*r.device(), file, wide, high, processor);
        r.context()->clear(paint, {grey_at(0), grey_at(0) * .5f, .1f, 1});
        for (int i = 0; i < 4000 && !film.begun(); ++i) { film.picture(shown, 100); r.context()->flush(); Sleep(1); }   // its first picture, when the encoder is there
        for (int i = 1; i < 120; ++i) {
            if (i > 60 && i < 72) continue;   // a fifth of a second is lost
            const double t = i / 60. + (i % 7 == 3 ? -.003 : 0);
            const float grey = grey_at(t);
            for (int k = 0; k < 4000 && !film.room(); ++k) Sleep(1);   // on a busy computer the thread is late, and then the program leaves pictures out: that is not what is looked at here
            r.context()->clear(paint, {grey, grey * .5f, .1f, 1});
            film.picture(shown, 100 + t);
            r.context()->flush();
            Sleep(4);   // the thread gets on: it is not hurried in the program either
        }
        film.stop(102);
        for (int i = 0; i < 4000 && !film.ended(); ++i) { film.poll(); Sleep(1); }
        CHECK(film.error().empty() && film.written() == 60 && film.repeated() >= 5 && film.repeated() <= 8 && about(static_cast<float>(film.seconds()), 2));
        if (!film.error().empty() || film.written() != 60) { std::printf("%s: %s, %d pictures, %d repeated\n", processor ? "processor" : "card", film.error().c_str(), film.written(), film.repeated()); continue; }
        const auto told = film_of(file);
        const auto place = [&](const char* name) { return std::find(told.boxes.begin(), told.boxes.end(), name) - told.boxes.begin(); };
        CHECK(place("moov") < place("mdat") && place("mdat") < static_cast<std::ptrdiff_t>(told.boxes.size()));
        CHECK(told.width == wide && told.height == high && told.times.size() == 60);
        int off = 0;
        for (std::size_t i = 0; i < told.times.size(); ++i) {
            if (std::abs(told.times[i] - static_cast<LONGLONG>(i) * 10'000'000 / 30) > 20'000) ++off;   // evenly, 30 a second
            const double lost = i > 30 && i < 36 ? 30 : static_cast<double>(i);   // there the last one stays
            const float grey = grey_at(lost / 30) * 255;
            const std::uint8_t rgb[4] = {static_cast<std::uint8_t>(grey + .5f), static_cast<std::uint8_t>(grey / 2 + .5f), 26, 255};
            std::uint8_t four[16], light[4], colour[2];
            for (int k = 0; k < 4; ++k) std::memcpy(four + k * 4, rgb, 4);
            film_colours(four, 8, 2, 2, light, colour, 2);
            if (std::abs(told.middles[i][0] - light[0]) > 4 || std::abs(told.middles[i][1] - colour[0]) > 4 || std::abs(told.middles[i][2] - colour[1]) > 4) {
                ++off;
                std::printf("picture %d: %d %d %d in place of %d %d %d\n", static_cast<int>(i), told.middles[i][0], told.middles[i][1], told.middles[i][2], light[0], colour[0], colour[1]);
            }
        }
        CHECK(off == 0);
        if (off) std::printf("%s: %d pictures are off\n", processor ? "processor" : "card", off);
    }

    // in the program: only in the cinematic light; the picture has the size of the film whatever the view has; another light ends it
    const auto root = work / "film";
    fs::create_directories(root / "Pipeline/panel/cache/glb");
    fs::copy_file(work / "red.glb", root / "Pipeline/panel/cache/glb/red.glb");
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/Red", "Red", 50, {listed("00-Body", "Pipeline/panel/cache/glb/red.glb", 12, 2)})}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Creatures/Demons/Red");
    Hand hand(app);
    hand.settle();
    app.show_mode(Mode::Textured);
    app.start_film(root / "none.mp4");
    CHECK(!app.can_record() && !app.film_busy());
    app.show_mode(Mode::Cinematic);
    hand.frame();
    CHECK(app.can_record());
    const auto end = [&] { for (int i = 0; i < 2000 && app.film_busy(); ++i) { hand.frame(); Sleep(2); } CHECK(!app.film_busy() && app.film_told().error.empty()); };
    app.start_film(root / "red.mp4", .5);   // it ends by itself
    for (int i = 0; i < 400 && app.filming(); ++i) {
        app.view().camera.yaw += .02f;
        hand.frame();
        const auto& d = app.renderer().drawn()->desc();
        CHECK(!app.filming() || (d.width == Recorder::kWidth && d.height == Recorder::kHeight));
        Sleep(4);
    }
    end();
    CHECK(app.film_told().seconds >= .5 && app.film_told().seconds < 1.5 && fs::file_size(root / "red.mp4") > 1000);
    CHECK(app.renderer().drawn()->desc().width != Recorder::kWidth);
    app.start_film(root / "short.mp4");
    for (int i = 0; i < 2000 && app.film_seconds() < .1; ++i) { hand.frame(); Sleep(5); }
    CHECK(app.filming());
    write_png(work / "film-view.png", picture_of(app, 1200, 700, 1));   // here, since the processor needs a second for it and the first film has a length to keep
    app.show_mode(Mode::Clay);
    hand.frame();
    CHECK(!app.filming());
    end();
    CHECK(film_of(root / "short.mp4").width == Recorder::kWidth);

    // as the owner does it: the key begins it and ends it, and the file has its name in Videos, which git never sees. Without a window nothing reaches the clipboard
    app.show_mode(Mode::Cinematic);
    hand.frame();
    hand.key(ImGuiKey_F9);
    for (int i = 0; i < 2000 && app.film_seconds() < .2; ++i) { hand.frame(); Sleep(5); }
    hand.key(ImGuiKey_F9);
    end();
    const auto kept = app.film_told().file;
    CHECK(kept.parent_path() == root / "Videos" && kept.filename().string().starts_with("Red-") && fs::exists(kept) && text_of(root / "Videos/.gitignore") == "*\n");
    write_png(work / "film-kept.png", picture_of(app, 1200, 700, 1));
}

}  // namespace
