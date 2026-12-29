#include "recorder.hpp"
#include "system.hpp"

#ifdef _WIN32
#include <windows.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlobj.h>
#include <wrl/client.h>
#else
#include <SDL3/SDL.h>

#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <stdexcept>

namespace catalog {
namespace {

constexpr int kPlaces = 6;              // a picture is there after two or three; the others are for a thread that is late

#ifdef _WIN32
using Microsoft::WRL::ComPtr;

void check(HRESULT hr, const char* doing) {
    if (SUCCEEDED(hr)) return;
    char text[160];
    std::snprintf(text, sizeof text, "%s (0x%08lx)", doing, static_cast<unsigned long>(hr));
    throw std::runtime_error(text);
}

struct Media {   // of the thread that encodes
    Media() {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "the film could not be begun");
        if (const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE); FAILED(hr)) {
            CoUninitialize();
            check(hr, "Windows has no Media Foundation");
        }
    }
    ~Media() { MFShutdown(); CoUninitialize(); }
};

ComPtr<IMFMediaType> video(const GUID& kind, int width, int height) {
    ComPtr<IMFMediaType> t;
    check(MFCreateMediaType(&t), "the film could not be begun");
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, kind);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, Recorder::kRate, 1);
    MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    // said in the file, so that no player has to guess what film_colours() did
    t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    return t;
}

struct Film {
    ComPtr<IMFSinkWriter> writer;
    ComPtr<IMFMediaBuffer> picture;
    DWORD stream = 0, bytes;

    Film(const std::filesystem::path& file, int width, int height, bool by_card) : bytes(static_cast<DWORD>(width * height * 3 / 2)) {
        ComPtr<IMFAttributes> how, encoding;
        check(MFCreateAttributes(&how, 4), "the film could not be begun");
        how->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        how->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, by_card);
        check(MFCreateSinkWriterFromURL(file.c_str(), nullptr, how.Get(), &writer), "the file of the film could not be made");
        const auto out = video(MFVideoFormat_H264, width, height);
        out->SetUINT32(MF_MT_AVG_BITRATE, Recorder::kBits);
        out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        check(writer->AddStream(out.Get(), &stream), "no encoder for H.264");
        check(MFCreateAttributes(&encoding, 4), "the film could not be begun");
        encoding->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_UnconstrainedVBR);
        encoding->SetUINT32(CODECAPI_AVEncCommonMeanBitRate, Recorder::kBits);
        encoding->SetUINT32(CODECAPI_AVEncMPVGOPSize, Recorder::kRate * 2);
        encoding->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        const auto in = video(MFVideoFormat_NV12, width, height);
        in->SetUINT32(MF_MT_DEFAULT_STRIDE, width);
        if (FAILED(writer->SetInputMediaType(stream, in.Get(), encoding.Get()))) check(writer->SetInputMediaType(stream, in.Get(), nullptr), "no encoder for this size");   // not every encoder knows every wish
        check(writer->BeginWriting(), "the film could not be begun");
    }
    std::uint8_t* next() {   // room for a new picture, until filled()
        BYTE* to = nullptr;
        check(MFCreateMemoryBuffer(bytes, picture.ReleaseAndGetAddressOf()), "no memory for the film");
        check(picture->Lock(&to, nullptr, nullptr), "no memory for the film");
        return to;
    }
    void filled() {
        picture->Unlock();
        picture->SetCurrentLength(bytes);
    }
    void add(long long number) {   // the last one
        ComPtr<IMFSample> one;
        check(MFCreateSample(&one), "no memory for the film");
        check(one->AddBuffer(picture.Get()), "no memory for the film");
        const auto when = [](long long n) { return n * 10'000'000 / Recorder::kRate; };
        one->SetSampleTime(when(number));
        one->SetSampleDuration(when(number + 1) - when(number));
        check(writer->WriteSample(stream, one.Get()), "the film could not be encoded");
    }
    void close() { check(writer->Finalize(), "the film could not be closed"); }
};

std::uint64_t big(const std::vector<std::uint8_t>& file, std::size_t from, int count) {
    std::uint64_t n = 0;
    for (int i = 0; i < count; ++i) n = n << 8 | file.at(from + i);
    return n;
}

// The boxes of an MP4 from one place to another: what(name, where it begins, where its content does, where it ends).
template <class What> void boxes(const std::vector<std::uint8_t>& file, std::size_t from, std::size_t to, const What& what) {
    while (from + 8 <= to) {
        std::uint64_t size = big(file, from, 4);
        std::size_t inside = from + 8;
        if (size == 1 && from + 16 <= to) { size = big(file, from + 8, 8); inside += 8; }
        else if (!size) size = to - from;
        if (size < inside - from || size > to - from) throw std::runtime_error("the file of the film is not an MP4");
        what(std::string(file.begin() + from + 4, file.begin() + from + 8), from, inside, from + static_cast<std::size_t>(size));
        from += static_cast<std::size_t>(size);
    }
}

// Windows writes the index of a film behind its pictures (its own way to have it before them, MF_MPEG4SINK_MOOV_BEFORE_MDAT, left files that nothing could read, Windows 11 26300). A phone, or a chat that
// shows a preview, wants it first: it is moved there, and the places it names are counted on by its length.
void index_first(const std::filesystem::path& name) {
    std::vector<std::uint8_t> file(static_cast<std::size_t>(std::filesystem::file_size(name)));
    std::ifstream(name, std::ios::binary).read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
    std::size_t pictures = file.size(), index = 0, end = 0;
    boxes(file, 0, file.size(), [&](const std::string& kind, std::size_t from, std::size_t, std::size_t to) {
        if (kind == "mdat") pictures = std::min(pictures, from);
        if (kind == "moov") { index = from; end = to; }
    });
    if (!end) throw std::runtime_error("the film has no index");
    if (index < pictures) return;
    const auto on = end - index;
    const std::function<void(const std::string&, std::size_t, std::size_t, std::size_t)> look = [&](const std::string& kind, std::size_t, std::size_t inside, std::size_t to) {
        if (kind == "moov" || kind == "trak" || kind == "mdia" || kind == "minf" || kind == "stbl") boxes(file, inside, to, look);
        const int wide = kind == "stco" ? 4 : kind == "co64" ? 8 : 0;
        if (!wide) return;
        const auto count = big(file, inside + 4, 4);
        if (inside + 8 + count * wide > to) throw std::runtime_error("the index of the film is cut off");
        for (std::size_t at = inside + 8, i = 0; i < count; ++i, at += wide) {
            const auto place = big(file, at, wide) + on;
            for (int k = 0; k < wide; ++k) file[at + k] = static_cast<std::uint8_t>(place >> 8 * (wide - 1 - k));
        }
    };
    boxes(file, index, end, look);
    std::rotate(file.begin() + pictures, file.begin() + index, file.begin() + end);
    std::ofstream out(name, std::ios::binary);
    if (!out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size())).flush()) throw std::runtime_error("the file of the film could not be written");
}
#else
struct Media {};

// The encoder is ffmpeg, a program of its own: it gets the pictures one after the other and writes the file, with its index first.
class Film {
public:
    Film(const std::filesystem::path& file, int width, int height, bool by_card) : Film(static_cast<std::size_t>(width) * height * 3 / 2) {   // so what goes wrong here is cleared away
        const auto size = std::to_string(width) + "x" + std::to_string(height), rate = std::to_string(Recorder::kRate), bits = std::to_string(Recorder::kBits);
        const std::vector<std::string> colours{"-color_range", "tv", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709"};   // said in the file, so that no player has to guess what film_colours() did
        const auto words = [&](const std::vector<std::string>& before, const std::vector<std::string>& from, const std::vector<std::string>& encoder, const std::vector<std::string>& to) {
            std::vector<std::string> all{"ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-y"};
            for (const auto* part : {&before, &from, &encoder, &colours}) all.insert(all.end(), part->begin(), part->end());
            all.insert(all.end(), {"-profile:v", "high", "-b:v", bits, "-g", std::to_string(Recorder::kRate * 2), "-bf", "0"});
            all.insert(all.end(), to.begin(), to.end());
            return all;
        };
        std::vector<std::string> pictures{"-f", "rawvideo", "-pix_fmt", "nv12", "-video_size", size, "-framerate", rate};
        pictures.insert(pictures.end(), colours.begin(), colours.end());
        pictures.insert(pictures.end(), {"-i", "pipe:0"});
        const std::vector<std::string> kept{"-movflags", "+faststart", "-f", "mp4", file.string()};
        if (!by_card) { start(words({}, pictures, {"-c:v", "libx264", "-pix_fmt", "yuv420p"}, kept)); thread_ = std::thread([this] { send_all(); }); return; }
        const std::pair<std::vector<std::string>, std::vector<std::string>> cards[] = {
            {{}, {"-c:v", "h264_nvenc"}}, {{"-init_hw_device", "vaapi=card", "-filter_hw_device", "card"}, {"-vf", "format=nv12,hwupload", "-c:v", "h264_vaapi"}}};
        for (const auto& [before, encoder] : cards) {   // tried with one picture of this size: only then it is known
            start(words(before, {"-f", "lavfi", "-i", "color=black:size=" + size + ":rate=" + rate}, encoder, {"-frames:v", "1", "-f", "null", "-"}));
            if (end()) { start(words(before, pictures, encoder, kept)); thread_ = std::thread([this] { send_all(); }); return; }
        }
        throw std::runtime_error("no encoder for H.264 on the card");
    }
    ~Film() {
        if (process_ > 0) kill(process_, SIGKILL);
        finish();
        end();
        if (said_ >= 0) ::close(said_);
    }
    std::uint8_t* next() {
        picture_ = std::make_shared<Picture>(bytes_);
        return picture_->data();
    }
    void filled() {}
    void add(long long) {
        std::unique_lock hold(lock_);
        less_.wait(hold, [&] { return waiting_.size() < Recorder::kRate || broken_; });
        if (broken_) { hold.unlock(); fail("the film could not be encoded"); }
        waiting_.push_back(picture_);
        more_.notify_one();
    }
    void close() {
        finish();
        if (!end() || broken_) fail("the film could not be closed");
    }

private:
    using Picture = std::vector<std::uint8_t>;
    explicit Film(std::size_t bytes) : bytes_(bytes) {}
    void send_all() {   // in a thread of its own: ffmpeg makes its encoder ready when the first picture is there, and the next ones do not wait for that
        for (;;) {
            std::shared_ptr<Picture> one;
            {
                std::unique_lock hold(lock_);
                more_.wait(hold, [&] { return !waiting_.empty(); });
                one = waiting_.front();
                waiting_.pop_front();
            }
            less_.notify_one();
            if (!one) return;
            for (std::size_t at = 0; at < one->size();) {
                const auto n = send(to_, one->data() + at, one->size() - at, MSG_NOSIGNAL);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) {
                    { const std::lock_guard hold(lock_); broken_ = true; }
                    return less_.notify_one();
                }
                at += static_cast<std::size_t>(n);
            }
        }
    }
    void finish() {   // what waits is sent
        if (!thread_.joinable()) return;
        { const std::lock_guard hold(lock_); waiting_.push_back(nullptr); }
        more_.notify_one();
        thread_.join();
    }
    void start(std::vector<std::string> words) {
        int both[2];
        if (said_ < 0) said_ = memfd_create("ffmpeg", MFD_CLOEXEC);
        if (said_ < 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, both)) throw std::runtime_error("the film could not be begun");
        std::vector<char*> list;
        for (auto& w : words) list.push_back(w.data());
        list.push_back(nullptr);
        posix_spawn_file_actions_t streams;
        posix_spawn_file_actions_init(&streams);
        posix_spawn_file_actions_adddup2(&streams, both[1], 0);
        posix_spawn_file_actions_adddup2(&streams, said_, 2);
        const int why = posix_spawnp(&process_, list[0], &streams, nullptr, list.data(), environ);
        posix_spawn_file_actions_destroy(&streams);
        ::close(both[1]);
        to_ = both[0];
        if (why) { process_ = 0; throw std::runtime_error(why == ENOENT ? "ffmpeg is not installed: it makes the films" : "ffmpeg cannot be started"); }
    }
    bool end() {   // nothing more comes: true when all went well
        if (to_ >= 0) ::close(std::exchange(to_, -1));
        int state = 0;
        while (process_ > 0 && waitpid(process_, &state, 0) < 0 && errno == EINTR) {}
        process_ = 0;
        return WIFEXITED(state) && !WEXITSTATUS(state);
    }
    [[noreturn]] void fail(const std::string& what) {
        finish();
        end();
        char text[400];
        const auto size = pread(said_, text, sizeof text, std::max<off_t>(0, lseek(said_, 0, SEEK_END) - static_cast<off_t>(sizeof text)));   // its last words
        throw std::runtime_error(what + ": " + std::string(text, static_cast<std::size_t>(std::max<ssize_t>(size, 0))));
    }
    std::size_t bytes_;
    std::shared_ptr<Picture> picture_;
    std::mutex lock_;
    std::condition_variable more_, less_;
    std::deque<std::shared_ptr<Picture>> waiting_;   // a second at most; an empty one is the end
    bool broken_ = false;
    std::thread thread_;
    int to_ = -1, said_ = -1;
    pid_t process_ = 0;
};
#endif

}  // namespace

void film_colours(const std::uint8_t* rgba, std::size_t pitch, int width, int height, std::uint8_t* brightness, std::uint8_t* colour, std::size_t to_pitch) {
    // 16 bits behind the point; .2126 .7152 .0722 are the parts of BT.709
    constexpr double kY = 219. / 255 * 65536, kC = 224. / 255 * 65536 / 4;   // the colour of four pixels at once
    constexpr int yr = static_cast<int>(.2126 * kY + .5), yg = static_cast<int>(.7152 * kY + .5), yb = static_cast<int>(.0722 * kY + .5);
    constexpr int ur = static_cast<int>(-.2126 / 1.8556 * kC - .5), ug = static_cast<int>(-.7152 / 1.8556 * kC - .5), ub = -ur - ug;
    constexpr int vg = static_cast<int>(-.7152 / 1.5748 * kC - .5), vb = static_cast<int>(-.0722 / 1.5748 * kC - .5), vr = -vg - vb;
    for (int y = 0; y < height; ++y) {
        const auto* from = rgba + y * pitch;
        auto* to = brightness + y * to_pitch;
        for (int x = 0; x < width; ++x, from += 4) to[x] = static_cast<std::uint8_t>((yr * from[0] + yg * from[1] + yb * from[2] + (16 << 16) + 32768) >> 16);
    }
    for (int y = 0; y + 1 < height; y += 2) {
        const auto *a = rgba + y * pitch, *b = a + pitch;
        auto* to = colour + y / 2 * to_pitch;
        for (int x = 0; x + 1 < width; x += 2, a += 8, b += 8) {
            const int red = a[0] + a[4] + b[0] + b[4], green = a[1] + a[5] + b[1] + b[5], blue = a[2] + a[6] + b[2] + b[6];
            to[x] = static_cast<std::uint8_t>((ur * red + ug * green + ub * blue + (128 << 16) + 32768) >> 16);
            to[x + 1] = static_cast<std::uint8_t>((vr * red + vg * green + vb * blue + (128 << 16) + 32768) >> 16);
        }
    }
}

Recorder::Recorder(gpu::Device& device, std::filesystem::path file, int width, int height, bool by_processor)
    : device_(device), file_(std::move(file)), width_(width), height_(height), processor_(by_processor), places_(kPlaces) {
    for (auto& p : places_) p.reading = device_.reading(gpu::Format::RGBA8Unorm, width_, height_);
    thread_ = std::thread([this] { encode(); });
}

Recorder::~Recorder() {
    try {
        stop(last_ + .5 / kRate);
        take(true);
    } catch (const std::exception&) {   // the card is gone: what has reached the thread is kept
        const std::lock_guard hold(lock_);
        work_.push_back({nullptr, nullptr, 0, slot_ + 1});
    }
    more_.notify_one();
    if (thread_.joinable()) thread_.join();
}

void Recorder::picture(gpu::Texture* shown, double at) {
    if (stopped_) return;
    take(false);
    if (from_ < 0) {
        const std::lock_guard hold(lock_);
        if (!ready_) return;
        from_ = at;
    }
    seconds_ = at - from_;
    last_ = at;
    const auto slot = static_cast<long long>(std::floor(seconds_ * kRate + .25));   // a quarter: of 60 pictures a second always the same half is taken, also when one of them comes a little early
    if (slot <= slot_ || static_cast<int>(shown->desc().width) != width_ || static_cast<int>(shown->desc().height) != height_ || shown->desc().format != gpu::Format::RGBA8Unorm) return;
    Place* free = nullptr;
    {
        const std::lock_guard hold(lock_);
        for (auto& p : places_) if (p.state == Place::Free) free = &p;
    }
    if (!free) return;   // the thread is late: the next one is tried again
    device_.context().copy(*free->reading, shown);
    free->slot = slot_ = slot;
    free->order = ++order_;
    free->state = Place::Card;
}

bool Recorder::room() {
    take(false);
    const std::lock_guard hold(lock_);
    return std::any_of(places_.begin(), places_.end(), [](const Place& p) { return p.state == Place::Free; });
}

void Recorder::take(bool wait) {   // what the card is done with goes to the thread, in its order; what the thread is done with is free again
    for (;;) {
        Place* next = nullptr;
        {
            const std::lock_guard hold(lock_);
            for (auto& p : places_) {
                if (p.state == Place::Read) { p.reading->Unmap(); p.state = Place::Free; }
                if (p.state == Place::Card && (!next || p.order < next->order)) next = &p;
            }
        }
        std::uint32_t pitch = 0;
        const auto* data = next ? next->reading->Map(pitch, wait) : nullptr;
        if (!data) break;
        {
            const std::lock_guard hold(lock_);
            next->state = Place::Thread;
            work_.push_back({next, data, pitch, next->slot});
        }
        more_.notify_one();
    }
    if (!wait || !stopped_ || ended_) return;
    ended_ = true;   // nothing more is on its way
    {
        const std::lock_guard hold(lock_);
        work_.push_back({nullptr, nullptr, 0, std::max(slot_ + 1, std::llround(seconds_ * kRate))});
    }
    more_.notify_one();
}

void Recorder::stop(double at) {
    if (stopped_) return;
    if (from_ >= 0) seconds_ = std::max(seconds_, at - from_);
    stopped_ = true;
    device_.context().flush();   // the last copies are on their way, whatever is drawn after them
}

void Recorder::poll() {
    if (stopped_) take(true);
}

bool Recorder::ended() {
    if (!stopped_ || !ended_) return false;
    {
        const std::lock_guard hold(lock_);
        if (!over_) return false;
    }
    if (thread_.joinable()) {
        thread_.join();
        error_ = failed_;
        take(false);   // the memory is not looked at any more
    }
    return true;
}

void Recorder::encode() {
#ifdef _WIN32
    SetThreadDescription(GetCurrentThread(), L"film");
#else
    pthread_setname_np(pthread_self(), "film");
#endif
    try {
        [[maybe_unused]] const Media media;
        write();
    } catch (const std::exception& e) {
        std::error_code none;
        std::filesystem::remove(file_, none);
        const std::lock_guard hold(lock_);
        failed_ = e.what();
        for (const auto& w : work_) if (w.place) w.place->state = Place::Read;
        work_.clear();
    }
    const std::lock_guard hold(lock_);
    over_ = true;
}

void Recorder::write() {
    std::unique_ptr<Film> film;
    if (!processor_)
        try {
            film = std::make_unique<Film>(file_, width_, height_, true);
            by_card_ = true;
        } catch (const std::exception&) {}
    if (!film) film = std::make_unique<Film>(file_, width_, height_, false);
    {
        const std::lock_guard hold(lock_);
        ready_ = true;
    }
    long long next = 0;   // the number of the picture that is written next
    for (;;) {
        Work w;
        {
            std::unique_lock hold(lock_);
            more_.wait(hold, [&] { return !work_.empty(); });
            w = work_.front();
            work_.pop_front();
        }
        for (; next && next < w.slot; ++next, ++repeated_) film->add(next);   // the eye would have seen the last one until then too
        if (!w.place) break;
        auto* to = film->next();
        film_colours(w.data, w.pitch, width_, height_, to, to + static_cast<std::size_t>(width_) * height_, width_);
        film->filled();
        {
            const std::lock_guard hold(lock_);
            w.place->state = Place::Read;
        }
        film->add(next++);
    }
    if (!next) throw std::runtime_error("no picture came");
    written_ = static_cast<int>(next);
    film->close();
    film.reset();
#ifdef _WIN32
    index_first(file_);
#endif
}

#ifdef _WIN32
std::vector<std::uint8_t> dropped_file(const std::filesystem::path& file) {
    auto path = std::filesystem::absolute(file).make_preferred().wstring();
    path.push_back(L'\0');   // the end of the list; the end of the name is behind it already
    const std::size_t names = (path.size() + 1) * sizeof(wchar_t);
    std::vector<std::uint8_t> out(sizeof(DROPFILES) + names);
    DROPFILES head{};
    head.pFiles = sizeof head;
    head.fWide = TRUE;
    std::memcpy(out.data(), &head, sizeof head);
    std::memcpy(out.data() + sizeof head, path.c_str(), names);
    return out;
}

bool copy_file_to_clipboard(void* window, const std::filesystem::path& file) {
    const auto put = [](UINT kind, const void* data, std::size_t bytes) {
        const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!memory) return false;
        std::memcpy(GlobalLock(memory), data, bytes);
        GlobalUnlock(memory);
        if (SetClipboardData(kind, memory)) return true;
        GlobalFree(memory);
        return false;
    };
    bool open = false;
    for (int i = 0; i < 10 && !open; ++i) if (!(open = OpenClipboard(static_cast<HWND>(window)))) Sleep(10);   // another program may hold it for a moment
    if (!open) return false;
    EmptyClipboard();
    const auto list = dropped_file(file);
    const bool there = put(CF_HDROP, list.data(), list.size());
    const DWORD copy = DROPEFFECT_COPY;   // who pastes it does not take the file away
    put(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), &copy, sizeof copy);
    CloseClipboard();
    return there;
}
#else
std::vector<std::uint8_t> dropped_file(const std::filesystem::path& file) {
    auto out = address_of(file);
    out += "\r\n";
    return {out.begin(), out.end()};
}

bool copy_file_to_clipboard(void*, const std::filesystem::path& file) {   // SDL knows the window
    static std::string list, copied;   // the other programs come and ask for them later; the second is what the file manager of GNOME reads
    static const char* kinds[] = {"text/uri-list", "x-special/gnome-copied-files"};
    const auto bytes = dropped_file(file);
    list.assign(bytes.begin(), bytes.end());
    copied = "copy\n" + list.substr(0, list.size() - 2);
    const auto give = [](void*, const char* kind, std::size_t* size) -> const void* {
        const auto& text = kind && !std::strcmp(kind, kinds[1]) ? copied : list;
        *size = text.size();
        return text.data();
    };
    return SDL_SetClipboardData(give, nullptr, nullptr, kinds, 2);
}
#endif

}  // namespace catalog
