// A film of what is drawn, as a phone plays it: H.264 in an MP4 whose index comes first, 30 pictures a second, no sound. The picture is copied on the card and fetched some pictures later, without waiting;
// its colours are turned into those of a film and encoded in a thread of its own, by Media Foundation, on Linux by ffmpeg: by the encoder of the card, or without one by the processor.
#pragma once
#include "gpu.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace catalog {

class Recorder {   // by the drawing thread
public:
    static constexpr int kWidth = 1920, kHeight = 1080, kRate = 30;
    static constexpr unsigned kBits = 10'000'000;   // a second, about: 10 s are some 12 MB at most

    explicit Recorder(gpu::Device& device, std::filesystem::path file, int width = kWidth, int height = kHeight, bool by_processor = false);
    ~Recorder();   // ends it where it is, and waits until it is kept
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    void picture(gpu::Texture* shown, double at);   // RGBA8, as large as the film; at: seconds, of any clock. More than a film needs are left out; where one is missing the one before it stays
    bool room();                                    // a picture that comes now is not left out because the thread is late
    void stop(double at);                           // the film ends there: what is on its way is still taken
    void poll();                                    // after stop(), until ended()
    bool ended();                                   // and the file is there, or error() says why not

    const std::filesystem::path& file() const { return file_; }
    double seconds() const { return seconds_; }     // so far
    double last() const { return last_; }           // when the last picture was taken
    bool begun() const { return from_ >= 0; }       // the first picture is taken when the encoder is there, a moment after the start
    bool broken() { const std::lock_guard hold(lock_); return over_ && !stopped_; }   // it cannot go on
    const std::string& error() const { return error_; }
    int written() const { return written_; }        // pictures in the file; how many of them only repeat the one before
    int repeated() const { return repeated_; }
    bool by_card() const { return by_card_; }       // it was encoded there

private:
    struct Place { std::unique_ptr<uz::IRHIReading> reading; long long slot = 0; std::uint64_t order = 0; enum { Free, Card, Thread, Read } state = Free; };
    struct Work { Place* place; const std::uint8_t* data; std::uint32_t pitch; long long slot; };   // no place: the end, with so many pictures
    void take(bool wait);
    void encode();
    void write();

    gpu::Device& device_;
    std::filesystem::path file_;
    int width_, height_;
    bool processor_;
    std::vector<Place> places_;                     // pictures on their way
    std::uint64_t order_ = 0;
    double from_ = -1, last_ = 0, seconds_ = 0;
    long long slot_ = -1;
    bool stopped_ = false, ended_ = false;

    std::mutex lock_;                               // of what follows, and of the states of the places
    std::condition_variable more_;
    std::deque<Work> work_;
    std::string failed_;
    bool over_ = false, ready_ = false;
    std::thread thread_;
    std::string error_;
    int written_ = 0, repeated_ = 0;                // read when it has ended
    bool by_card_ = false;
};

// The colours of a screen (sRGB, 0 to 255) as those of a film in HD (BT.709, 16 to 235): the brightness of each pixel, then one colour for every four.
void film_colours(const std::uint8_t* rgba, std::size_t pitch, int width, int height, std::uint8_t* brightness, std::uint8_t* colour, std::size_t to_pitch);

std::vector<std::uint8_t> dropped_file(const std::filesystem::path& file);   // as the clipboard holds a file that was copied (CF_HDROP; on Linux a list of addresses)
bool copy_file_to_clipboard(void* window, const std::filesystem::path& file);

}  // namespace catalog
