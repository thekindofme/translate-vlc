#include "translate.h"
#include "lang.h"
#include "speech.h"
#include "httplib.h"
#include "json.hpp"
#include <unistd.h>
using nlohmann::json;

static const struct { const char *file; uint64_t mb; bool best; } MODELS[] = {
    {"Hy-MT3-7B-Q4_K_M.gguf", 6300, true},
    {"Hy-MT3-1.8B-Q8_0.gguf", 2700, false},
};

bool Translator::available() const {
    if (!exists(cfg_.runtime_dir + "/llama/llama-server")) return false;
    for (auto &m : MODELS) if (exists(cfg_.models_dir + "/" + m.file)) return true;
    return false;
}

void Translator::stop() {
    std::lock_guard<std::mutex> l(m_);
    ready_ = loading_ = false;
    child_.stop();
    if (!sock_.empty()) unlink(sock_.c_str());
}

void Translator::stop_if_idle(double s) {
    if ((ready_ || loading_) && !busy_ && now_s() - used_ > s) {
        logf("unloading the translator");
        stop();
    }
}

bool Translator::ensure(const std::atomic<bool> &quit) {
    std::lock_guard<std::mutex> l(m_);
    if (quit) return false;
    if (ready_ && child_.running()) return true;
    ready_ = false;
    if (!loading_ || !child_.running()) {       // else a movie closed while it was starting: go on
    loading_ = false;
    if (now_s() < next_try_) return false;
    uint64_t free = Speech::gpu_free() >> 20, keep = reserve_mb;
    free = free > keep ? free - keep : 0;
    std::string model;
    bool gpu = cfg_.device != "cpu" && failures_ < 3;
    if (gpu) {
        for (auto &m : MODELS)
            if (exists(cfg_.models_dir + "/" + m.file) && free > m.mb && !(m.best && cfg_.quality == "light")) { model = m.file; break; }
    }
    if (model.empty()) {        // no room on the GPU: the smallest one on the CPU
        gpu = false;
        for (auto &m : MODELS) if (exists(cfg_.models_dir + "/" + m.file)) model = m.file;
    }
    if (model.empty()) return false;
    sock_ = cfg_.cache_dir + "/mt-" + std::to_string(getpid()) + ".sock";
    unlink(sock_.c_str());
    std::string dir = cfg_.runtime_dir + "/llama";
    started_ = used_ = now_s();
    logf("starting the translator: %s on the %s (%lu MB of GPU memory free)", model.c_str(), gpu ? "GPU" : "CPU", (unsigned long)free);
    std::string own = env("TRANSLATE_VLC_GPU_CACHE", cfg_.cache_dir + "/gpu") + "/translator";
    std::vector<std::string> argv = {"/usr/bin/env", "__GL_SHADER_DISK_CACHE_PATH=" + own, "MESA_SHADER_CACHE_DIR=" + own, dir + "/llama-server", "-m", cfg_.models_dir + "/" + model, "--host", sock_,
        "-ngl", gpu ? "99" : "0", "-c", std::to_string(1024 * SLOTS), "-np", std::to_string(SLOTS), "--no-webui", "-fit", "off",
        "--cache-ram", "0", "-t", std::to_string(calm_threads(gpu ? 2 : cfg_.threads))};
    if (!gpu) argv.insert(argv.end(), {"--device", "none"});
    if (!child_.start(argv, !gpu, false, cfg_.cache_dir + "/translator.log")) return false;
    loading_ = true;
    }
    const double t = started_;
    httplib::Client c(sock_);
    c.set_address_family(AF_UNIX);
    c.set_default_headers({{"Host", "localhost"}});    // else it sends the socket path
    c.set_read_timeout(5);
    while (now_s() - t < 180 && !quit) {
        if (!child_.running()) break;
        auto r = c.Get("/health");
        if (r && r->status == 200) {
            loading_ = false;
            ready_ = true;
            used_ = now_s();
            logf("translator ready in %.1f s", now_s() - t);
            return true;
        }
        usleep(100000);
    }
    if (!quit) {
        loading_ = false;
        child_.stop();
        failures_++;
        next_try_ = now_s() + std::min(60, 2 << failures_);
        logf("the translator did not start (attempt %d), see %s/translator.log", failures_, cfg_.cache_dir.c_str());
    }
    return false;
}

void Translator::cancel(const std::atomic<bool> &quit) {
    std::lock_guard<std::mutex> l(calls_m_);
    for (auto &c : calls_) if (c.first == &quit) static_cast<httplib::Client *>(c.second)->stop();
}

bool Translator::ask(const std::string &prompt, size_t max_tokens, double temperature, std::string &out, const std::atomic<bool> &quit) {
    httplib::Client c(sock_);
    c.set_address_family(AF_UNIX);
    c.set_default_headers({{"Host", "localhost"}});    // else it sends the socket path
    c.set_connection_timeout(5);
    c.set_read_timeout(90);
    json message = json::object(), q = json::object();
    message["role"] = "user";
    message["content"] = prompt;
    q["messages"] = json::array();
    q["messages"].push_back(message);
    q["temperature"] = temperature;
    q["max_tokens"] = max_tokens;
    q["repeat_penalty"] = 1.05;
    q["cache_prompt"] = false;
    {
        std::lock_guard<std::mutex> l(calls_m_);
        if (quit) return false;
        calls_.push_back({&quit, &c});
    }
    auto r = c.Post("/v1/chat/completions", q.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
    {
        std::lock_guard<std::mutex> l(calls_m_);
        for (size_t i = 0; i < calls_.size(); i++) if (calls_[i].second == &c) { calls_.erase(calls_.begin() + i); break; }
    }
    if (quit) return false;
    if (!r || r->status != 200) {
        logf("translator: %s", r ? ("status " + std::to_string(r->status)).c_str() : httplib::to_string(r.error()).c_str());
        return false;
    }
    json j = json::parse(r->body, nullptr, false);
    if (j.is_discarded() || !j.contains("choices") || j["choices"].empty()) return false;
    auto &m = j["choices"][0]["message"]["content"];
    out = m.is_string() ? trim(m.get<std::string>()) : "";
    return true;
}

static bool plausible(const std::string &src, const std::string &en) {
    if (en.empty() || en.size() > 60 + 4 * text_width(src) * 1.3) return false;
    size_t foreign = 0, n = 0;
    for (uint32_t c : decode_utf8(en)) { n++; foreign += c >= 0x0370 && !(c >= 0x2000 && c <= 0x206F); }
    return foreign * 5 < n;
}

bool Translator::translate(const std::string &text, const std::string &from, const std::vector<std::string> &before,
                           std::string &out, const std::atomic<bool> &quit) {
    busy_++;
    struct Leave { std::atomic<int> &b; ~Leave() { b--; } } leave{busy_};
    if (!ensure(quit)) return false;
    const std::string rule = "Translate the following " + lang_name(from) +
        " movie dialogue into natural, concise English. Note that you should only output the translated result without any additional explanation:\n\n" + text;
    size_t budget = 48 + size_t(text_width(text) * 1.2);
    std::string got;
    bool ok = false, reached = false;
    if (!before.empty()) {
        std::string p = "[Background Information]\nMovie dialogue in " + lang_name(from) + ". The lines spoken just before:\n";
        for (auto &b : before) p += b + "\n";
        p += "\nPlease translate the following text into English, taking the provided background information into consideration. "
             "Only output the translation of the source text.\n\n[Source Text]\n" + text;
        reached = ask(p, budget, 0, got, quit);
        ok = reached && plausible(text, got);
    }
    if (!ok) {
        reached = ask(rule, budget, 0, got, quit);
        ok = reached && plausible(text, got);
    }
    if (reached && !ok) {
        logf("odd translation, trying again: %s", got.substr(0, 200).c_str());
        reached = ask("Translate the following segment into English, without additional explanation.\n\n" + text, budget, 0, got, quit);
        ok = reached && plausible(text, got);
    }
    used_ = now_s();
    if (!reached) {
        std::lock_guard<std::mutex> l(m_);
        if (!child_.running()) { ready_ = false; failures_++; next_try_ = now_s() + 1; }
        return false;
    }
    failures_ = 0;
    out = ok ? got : "";        // an implausible answer is dropped, not shown
    return true;
}
