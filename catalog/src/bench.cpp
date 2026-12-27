#include "bench.hpp"

#include "system.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <thread>
#include <vector>

namespace catalog {
namespace {

double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

double cycles() {   // of all threads of this program: the driver works in threads of its own
#ifdef _WIN32
    ULONG64 c = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &c);
    return static_cast<double>(c);
#else   // it is only compared with itself
    return process_seconds();
#endif
}

nlohmann::json told(std::vector<double> v) {
    if (v.empty()) return nullptr;
    std::sort(v.begin(), v.end());
    const auto round = [](double x) { return std::round(x * 1000) / 1000; };
    return {{"middle", round(v[v.size() / 2])}, {"low", round(v[v.size() / 10])}, {"high", round(v[v.size() * 9 / 10])}};
}

}  // namespace

nlohmann::json bench(Renderer& r, int pictures, bool clocked, const std::function<void(int)>& draw) {
    const auto wait = [&] { while (r.timing()) { r.frame_ms(); std::this_thread::yield(); } };
    for (int i = -4; i < 0; ++i) { draw(i); r.flush(); wait(); }   // what is made with the first pictures is not counted
    const double cycles_from = cycles(), from = now();
    double c = 0;
    while (now() - from < 20) c += 1;
    const double per_ms = (cycles() - cycles_from) / (now() - from);   // this thread alone was at work
    std::vector<double> thread, program, card;
    std::map<std::string, std::vector<double>> laps;
    std::vector<std::string> order;
    for (int i = 0; i < pictures; ++i) {
        const bool own = !clocked && r.begin_clock();
        const double t = now(), all = cycles();
        draw(i);
        if (own) r.end_clock();
        r.flush();
        thread.push_back(now() - t);
        Sleep(1);   // the threads of the driver come to their end
        program.push_back((cycles() - all) / per_ms);
        wait();
        card.push_back(r.frame_ms());
        std::map<std::string, double> sum;
        for (const auto& l : r.laps()) {
            if (std::find(order.begin(), order.end(), l.name) == order.end()) order.push_back(l.name);
            sum[l.name] += l.ms;
        }
        for (const auto& [name, ms] : sum) laps[name].push_back(ms);
    }
    nlohmann::json parts = nlohmann::json::array();
    for (const auto& name : order) parts.push_back({{"part", name}, {"card_ms", told(laps[name])}});
    return {{"api", r.device()->rhi().GetFeatureLevel()}, {"card", r.device()->rhi().GetAdapterName()}, {"pictures", pictures}, {"drawing_thread_ms", told(thread)}, {"program_cpu_ms", told(program)}, {"card_ms", told(card)}, {"parts", parts}, {"video_memory_mb", r.video_memory() / 1048576.}};
}

}  // namespace catalog
