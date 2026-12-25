#pragma once
#include "cues.h"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

struct transcribe_model;
struct transcribe_session;
struct transcribe_vad_session;
struct transcribe_langid_session;

// Streaming voice activity detector: one probability per 32 ms of audio.
class Vad {
public:
    static constexpr int FRAME = 512;
    explicit Vad(const Config &c);
    ~Vad();
    bool ok() const { return session_; }
    void feed(const float *pcm, int n, std::vector<float> &probs);   // appends
    void finish(std::vector<float> &probs);
private:
    transcribe_model *model_ = nullptr;
    transcribe_vad_session *session_ = nullptr;
};

struct AsrResult { bool ok = false; std::vector<Word> words; };

// All speech models. Transcription is serialized: one GPU, one job at a time.
class Speech {
public:
    explicit Speech(const Config &c);
    ~Speech();
    // Spoken language of a few clips; `hint` is what the file claims, may be "".
    std::string detect(const std::vector<std::vector<float>> &clips, const std::string &hint);
    bool available(const std::string &lang);
    // Transcribes a batch. `cancel` is polled while the model runs.
    std::vector<AsrResult> run(const std::vector<std::vector<float>> &clips, const std::string &lang,
                               const std::function<bool()> &cancel, std::string &error);
    void unload();
    void unload_if_idle(double seconds);
    bool ready() const { return loaded_; }
    // GPU memory the model for this language will still take, 0 once it is loaded.
    uint64_t pending_mb(const std::string &lang);
    static uint64_t gpu_free(uint64_t *total = nullptr, std::string *name = nullptr);
private:
    struct Choice { std::string file; uint64_t need; bool gpu; };
    std::vector<Choice> choices(const std::string &lang);
    const Choice *plan(const std::vector<Choice> &list, const std::string &lang, uint64_t free);
    bool load(const std::string &lang, std::string &error);
    Config cfg_;
    std::mutex m_, lid_m_;
    transcribe_session *asr_ = nullptr;
    std::string file_;
    bool on_gpu_ = false;
    std::atomic<bool> loaded_{false};
    bool gpu_banned_ = false;
    double used_ = 0;
    transcribe_model *lid_model_ = nullptr;
    transcribe_langid_session *lid_ = nullptr;
};
