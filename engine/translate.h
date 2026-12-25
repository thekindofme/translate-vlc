#pragma once
#include "util.h"
#include <atomic>
#include <mutex>

// Text translation to English. The language model runs in its own process
// (llama-server) that is started when first needed, watched, and restarted.
class Translator {
public:
    static constexpr int SLOTS = 6;
    explicit Translator(const Config &c) : cfg_(c) {}
    ~Translator() { stop(); }
    bool available() const;
    // Blocks until the model answers. Safe from several threads.
    bool translate(const std::string &text, const std::string &from, const std::vector<std::string> &before,
                   std::string &out, const std::atomic<bool> &quit);
    void prepare(const std::atomic<bool> &quit) { ensure(quit); }
    // Breaks off the requests made with this flag. Call after setting it.
    void cancel(const std::atomic<bool> &quit);
    void stop();
    std::atomic<uint64_t> reserve_mb{0};    // GPU memory to leave for a speech model still to load
    void stop_if_idle(double seconds);
    bool ready() const { return ready_; }
private:
    bool ensure(const std::atomic<bool> &quit);
    bool ask(const std::string &prompt, size_t max_tokens, double temperature, std::string &out, const std::atomic<bool> &quit);
    Config cfg_;
    std::mutex m_;
    Child child_;
    std::string sock_;
    std::atomic<bool> ready_{false}, loading_{false};
    double started_ = 0;
    std::atomic<double> used_{0};
    std::atomic<int> busy_{0};
    std::mutex calls_m_;
    std::vector<std::pair<const std::atomic<bool> *, void *>> calls_;    // running requests
    int failures_ = 0;
    double next_try_ = 0;
};
