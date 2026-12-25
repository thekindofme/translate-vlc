#include "speech.h"
#include "lang.h"
#include "transcribe.h"
#include "transcribe/langid.h"
#include "transcribe/vad.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <unistd.h>

static void init_backends(const Config &c) {
    static std::once_flag once;
    std::call_once(once, [&] {
        transcribe_log_set([](transcribe_log_level l, const char *msg, void *) {
            if (l == TRANSCRIBE_LOG_LEVEL_ERROR) logf("speech engine: %s", trim(msg).c_str());
        }, nullptr);
        std::string dir = c.runtime_dir + "/speech";
        if (c.device == "cpu") setenv("TRANSCRIBE_BACKENDS", "cpu", 1);
        if (transcribe_init_backends(dir.c_str())) transcribe_init_backends_default();
    });
}

/*** Voice activity ***/
Vad::Vad(const Config &c) {
    init_backends(c);
    transcribe_model_load_params lp;
    transcribe_model_load_params_init(&lp);
    lp.backend = TRANSCRIBE_BACKEND_CPU;
    if (transcribe_model_load_file((c.models_dir + "/silero-vad-v6.2-F32.gguf").c_str(), &lp, &model_)) {
        logf("voice detector missing in %s", c.models_dir.c_str());
        return;
    }
    transcribe_vad_session_params sp;
    transcribe_vad_session_params_init(&sp);
    sp.n_threads = 1;       // 700x real time on one core; more threads only spin
    if (transcribe_vad_session_init(model_, &sp, &session_)) session_ = nullptr;
}
Vad::~Vad() {
    if (session_) transcribe_vad_session_free(session_);
    if (model_) transcribe_model_free(model_);
}
static void take_probs(transcribe_vad_session *s, std::vector<float> &out) {
    transcribe_vad_result r;
    transcribe_vad_result_init(&r);
    if (transcribe_vad_get_result(s, &r)) return;
    const float *p = transcribe_vad_probs(s);
    if (p) out.insert(out.end(), p, p + r.n_probs);
}
void Vad::feed(const float *pcm, int n, std::vector<float> &out) {
    if (session_ && !transcribe_vad_stream_feed(session_, pcm, n)) take_probs(session_, out);
}
void Vad::finish(std::vector<float> &out) {
    if (session_ && !transcribe_vad_stream_flush(session_)) take_probs(session_, out);
}

/*** Models ***/
Speech::Speech(const Config &c) : cfg_(c) { init_backends(c); }
Speech::~Speech() {
    unload();
    if (lid_) transcribe_langid_session_free(lid_);
    if (lid_model_) transcribe_model_free(lid_model_);
}

uint64_t Speech::gpu_free(uint64_t *total, std::string *name) {
    uint64_t best = 0;
    for (int i = 0; i < transcribe_device_count(); i++) {
        transcribe_device_info d;
        transcribe_device_info_init(&d);
        if (transcribe_device_get_info(transcribe_device_get(i), &d) || d.device_type != TRANSCRIBE_DEVICE_TYPE_GPU) continue;
        if (d.memory_free >= best) {
            best = d.memory_free;
            if (total) *total = d.memory_total;
            if (name) *name = d.description ? d.description : "";
        }
    }
    return best;
}

std::vector<Speech::Choice> Speech::choices(const std::string &lang) {
    const uint64_t MB = 1 << 20;
    std::vector<Choice> v;
    auto add = [&](const char *f, uint64_t mb) {
        if (exists(cfg_.models_dir + "/" + f)) v.push_back({f, mb * MB, true});
    };
    if (lang_indic(lang)) add("sravaani-1.5-Q8_0.gguf", 1100);
    if (lang_core(lang)) {
        if (cfg_.quality != "light") add("cohere-transcribe-2.0-Q8_0.gguf", 3600);
        add("cohere-transcribe-2.0-nano-Q8_0.gguf", 1100);
    }
    add("whisper-large-v3-turbo-Q8_0.gguf", 1700);
    // Then the same without a GPU, smallest first.
    std::vector<Choice> cpu(v.rbegin(), v.rend());
    std::stable_sort(cpu.begin(), cpu.end(), [&](const Choice &a, const Choice &b) {
        auto cost = [&](const Choice &c) { return c.file[0] == 'w' ? 9000 * MB : c.need; };
        return cost(a) < cost(b);
    });
    for (auto &c : cpu) c.gpu = false;
    if (cfg_.device == "cpu" || gpu_banned_) return cpu;
    v.insert(v.end(), cpu.begin(), cpu.end());
    return v;
}

// The best choice that fits. When memory is tight, a smaller speech model on the
// GPU next to a translator beats a big one that pushes the translator off it.
const Speech::Choice *Speech::plan(const std::vector<Choice> &list, const std::string &lang, uint64_t free) {
    const uint64_t translator = lang == "en" ? 0 : uint64_t(2700) << 20;
    const Choice *first = nullptr;
    for (auto &c : list) {
        if (c.gpu && free < c.need) continue;
        if (!first) first = &c;
        if (c.gpu && c.file[0] != 'w' && free >= c.need + translator) return &c;
    }
    return first;
}
uint64_t Speech::pending_mb(const std::string &lang) {
    if (loaded_) return 0;
    auto list = choices(lang);
    const Choice *c = plan(list, lang, gpu_free());
    return c && c->gpu ? c->need >> 20 : 0;
}

bool Speech::available(const std::string &lang) { return !choices(lang).empty(); }

void Speech::unload() {
    std::lock_guard<std::mutex> l(m_);
    if (asr_) { logf("unloading %s", file_.c_str()); transcribe_close(asr_); }
    asr_ = nullptr;
    file_.clear();
    loaded_ = false;
}
void Speech::unload_if_idle(double s) {
    {
        std::unique_lock<std::mutex> l(m_, std::try_to_lock);
        if (!l || !asr_ || now_s() - used_ < s) return;
    }
    unload();
}

bool Speech::load(const std::string &lang, std::string &error) {
    auto list = choices(lang);
    if (list.empty()) { error = "no speech model installed"; return false; }
    if (asr_)       // keep a loaded model that serves this language
        for (auto &c : list) if (c.file == file_ && c.gpu == on_gpu_) return true;
    if (asr_) { transcribe_close(asr_); asr_ = nullptr; file_.clear(); loaded_ = false; }
    uint64_t free = gpu_free();
    if (const Choice *best = plan(list, lang, free)) {
        if (best != &list[0]) logf("%lu MB of GPU memory free: using %s", free >> 20, best->file.c_str());
        std::rotate(list.begin(), list.begin() + (best - &list[0]), list.begin() + (best - &list[0]) + 1);
    }
    for (auto &c : list) {
        if (c.gpu && free < c.need) continue;
        double t = now_s();
        transcribe_model_load_params lp;
        transcribe_model_load_params_init(&lp);
        if (c.gpu) {
            for (int i = 0; i < transcribe_device_count(); i++) {
                transcribe_device_info d;
                transcribe_device_info_init(&d);
                if (!transcribe_device_get_info(transcribe_device_get(i), &d) &&
                    d.device_type == TRANSCRIBE_DEVICE_TYPE_GPU && d.memory_free >= c.need) lp.device = transcribe_device_get(i);
            }
            if (!lp.device) continue;
        } else
            lp.backend = TRANSCRIBE_BACKEND_CPU;
        transcribe_session_params sp;
        transcribe_session_params_init(&sp);
        sp.n_threads = calm_threads(c.gpu ? 2 : cfg_.threads);
        transcribe_status st = transcribe_open((cfg_.models_dir + "/" + c.file).c_str(), &lp, &sp, &asr_);
        if (st) {
            logf("could not load %s: %s", c.file.c_str(), transcribe_status_string(st));
            asr_ = nullptr;
            continue;
        }
        file_ = c.file;
        on_gpu_ = c.gpu;
        loaded_ = true;
        logf("loaded %s on %s in %.1f s", file_.c_str(), transcribe_model_backend(transcribe_get_model(asr_)), now_s() - t);
        return true;
    }
    error = "could not load a speech model";
    return false;
}

// Whisper writes these over music and silence. Nobody says them in a movie scene alone.
static bool phantom(const std::string &t) {
    static const char *const bad[] = {"Thank you for watching", "Thanks for watching", "Subtitles by", "Subscribe",
        "ご視聴ありがとうございました", "字幕by", "请不吝点赞", "시청해주셔서 감사합니다", "Amara.org", "सब्सक्राइब", "ترجمة نانسي"};
    for (auto b : bad) if (t.find(b) != std::string::npos && text_width(t) < 60) return true;
    return false;
}

static std::vector<Word> words_of(transcribe_session *s, int i, const std::string &lang, ms_t length) {
    std::vector<Word> out;
    // Word rows carry the times, the full text carries punctuation, and rare
    // characters that a row cuts in half. Take each word's text from there.
    const char *raw = transcribe_batch_full_text(s, i);
    const std::string full = raw ? encode_utf8(decode_utf8(raw)) : "";
    std::vector<size_t> at;
    size_t cursor = 0;
    int n = transcribe_batch_n_words(s, i);
    for (int k = 0; k < n; k++) {
        transcribe_word w;
        transcribe_word_init(&w);
        if (transcribe_batch_get_word(s, i, k, &w) || !w.text) continue;
        ms_t a = std::clamp<ms_t>(w.t0_ms, 0, length), b = std::clamp<ms_t>(w.t1_ms, 0, length);
        std::string t = trim(encode_utf8(decode_utf8(w.text)));
        size_t pos = t.empty() ? std::string::npos : full.find(t, cursor);
        if (pos == std::string::npos || pos > cursor + 40) {
            if (!out.empty()) out.back().t1 = std::max(out.back().t1, b);
            continue;
        }
        out.push_back({a, b, t});
        at.push_back(out.size() == 1 ? 0 : pos);
        cursor = pos + t.size();
    }
    for (size_t k = 0; k < out.size(); k++)
        out[k].text = trim(full.substr(at[k], (k + 1 < out.size() ? at[k + 1] : full.size()) - at[k]));
    if (!out.empty()) return out;
    // Only segment times: spread the words over each segment by their length.
    for (int k = 0; k < transcribe_batch_n_segments(s, i); k++) {
        transcribe_segment g;
        transcribe_segment_init(&g);
        if (transcribe_batch_get_segment(s, i, k, &g) || !g.text) continue;
        std::string text = trim(encode_utf8(decode_utf8(g.text)));   // models can cut a character in half
        if (text.empty() || phantom(text)) continue;
        std::vector<std::string> parts;
        if (lang_no_spaces(lang)) {
            for (uint32_t c : decode_utf8(text)) parts.push_back(encode_utf8({c}));
        } else
            for (auto &p : split(text, ' ')) if (!p.empty()) parts.push_back(p);
        double total = 0, at = 0;
        for (auto &p : parts) total += text_width(p) + 1;
        ms_t a = std::clamp<ms_t>(g.t0_ms, 0, length), b = std::clamp<ms_t>(g.t1_ms, a + 100, std::max(length, a + 100));
        for (auto &p : parts) {
            double w = text_width(p) + 1;
            out.push_back({a + ms_t((b - a) * at / total), a + ms_t((b - a) * (at + w) / total), p});
            at += w;
        }
    }
    return out;
}

std::vector<AsrResult> Speech::run(const std::vector<std::vector<float>> &clips, const std::string &lang,
                                   const std::function<bool()> &cancel, std::string &error) {
    std::lock_guard<std::mutex> l(m_);
    std::vector<AsrResult> out(clips.size());
    if (cancel()) { error = "cancelled"; return out; }     // closed while waiting for its turn
    // A crash inside a GPU driver kills the process. The marker tells the next
    // start, and after two in a row the GPU is left alone for a day.
    std::string marker = cfg_.cache_dir + "/gpu-busy";
    static bool checked = false;
    if (!checked) {
        checked = true;
        std::string n;
        if (read_file(marker, n)) {
            int crashes = atoi(n.c_str());
            if (crashes >= 2) {
                gpu_banned_ = true;
                logf("the GPU crashed %d times in a row, using the CPU", crashes);
            }
        }
    }
    if (!load(lang, error)) return out;
    used_ = now_s();
    static bool gpu_proved = false;
    if (on_gpu_ && !gpu_proved) {
        std::string n;
        read_file(marker, n);
        write_file_atomic(marker, std::to_string(atoi(n.c_str()) + 1));
    }

    transcribe_run_params rp;
    transcribe_run_params_init(&rp);
    rp.timestamps = TRANSCRIBE_TIMESTAMPS_AUTO;
    transcribe_capabilities caps;
    transcribe_capabilities_init(&caps);
    transcribe_model_get_capabilities(transcribe_get_model(asr_), &caps);
    std::string code = lang == "yue" ? "zh" : lang;
    for (int i = 0; i < caps.n_languages; i++) if (code == caps.languages[i]) rp.language = caps.languages[i];
    if (file_.rfind("sravaani", 0) == 0) rp.language = nullptr;   // picks the script itself
    if (transcribe_model_supports(transcribe_get_model(asr_), TRANSCRIBE_FEATURE_TRANSCRIPT_STYLE))
        rp.transcript_style = TRANSCRIBE_TRANSCRIPT_STYLE_CLEAN;

    std::vector<const float *> pcm;
    std::vector<int> n;
    for (auto &c : clips) { pcm.push_back(c.data()); n.push_back(int(c.size())); }
    std::function<bool()> stop = cancel;
    transcribe_set_abort_callback(asr_, [](void *p) { return (*static_cast<std::function<bool()> *>(p))(); }, &stop);
    double t = now_s();
    transcribe_status st = transcribe_run_batch(asr_, pcm.data(), n.data(), int(clips.size()), &rp);
    transcribe_set_abort_callback(asr_, nullptr, nullptr);
    used_ = now_s();
    if (on_gpu_ && !gpu_proved) { gpu_proved = true; unlink(marker.c_str()); }
    if (st == TRANSCRIBE_ERR_ABORTED || cancel()) { error = "cancelled"; return out; }
    if (st == TRANSCRIBE_ERR_OOM || st == TRANSCRIBE_ERR_BACKEND) {
        // Another program took the memory. Reload with what fits now.
        logf("speech model failed: %s", transcribe_status_string(st));
        transcribe_close(asr_);
        asr_ = nullptr;
        file_.clear();
        loaded_ = false;
        error = "retry";
        return out;
    }
    double audio = 0;
    for (size_t i = 0; i < clips.size(); i++) {
        audio += clips[i].size() / 16000.0;
        transcribe_status b = transcribe_batch_status(asr_, int(i));
        out[i].ok = true;
        if (b && b != TRANSCRIBE_ERR_OUTPUT_TRUNCATED && b != TRANSCRIBE_ERR_OUTPUT_REPETITION) {
            logf("clip skipped: %s", transcribe_status_string(b));
            continue;
        }
        out[i].words = words_of(asr_, int(i), lang, clips[i].size() / 16);
    }
    logf("transcribed %.0f s of speech in %.2f s (%zu clips)", audio, now_s() - t, clips.size());
    return out;
}

std::string Speech::detect(const std::vector<std::vector<float>> &clips, const std::string &hint) {
    std::lock_guard<std::mutex> l(lid_m_);
    if (!lid_) {
        transcribe_model_load_params lp;
        transcribe_model_load_params_init(&lp);
        lp.backend = TRANSCRIBE_BACKEND_CPU;
        if (cfg_.device != "cpu" && !gpu_banned_ && gpu_free() > (uint64_t(600) << 20)) lp.backend = TRANSCRIBE_BACKEND_VULKAN;
        transcribe_langid_session_params sp;
        transcribe_langid_session_params_init(&sp);
        sp.n_threads = calm_threads(4);
        if (transcribe_model_load_file((cfg_.models_dir + "/lang-id-voxlingua107-ecapa-Q8_0.gguf").c_str(), &lp, &lid_model_) ||
            transcribe_langid_session_init(lid_model_, &sp, &lid_)) {
            logf("language detector not available");
            lid_ = nullptr;
            return hint.empty() ? "en" : hint;
        }
    }
    std::map<std::string, double> score;
    int used = 0;
    for (auto &c : clips) {
        if (c.size() < 16000 || transcribe_langid_run(lid_, c.data(), int(c.size()), nullptr)) continue;
        transcribe_langid_result r;
        transcribe_langid_result_init(&r);
        transcribe_langid_get_result(lid_, &r);
        used++;
        std::string first;
        double sure = 0;
        for (int i = 0; i < std::min(8, r.n_candidates); i++) {
            transcribe_langid_candidate k;
            transcribe_langid_candidate_init(&k);
            if (transcribe_langid_get_candidate(lid_, i, &k)) continue;
            std::string code = lang_code(k.code);
            if (code == "ur" && hint != "ur") code = "hi";      // the same spoken language to a listener
            if (code.empty()) continue;
            score[code] += k.p;
            if (i == 0) { first = code; sure = k.p; }
        }
        // Two places that clearly agree are enough.
        if (used >= 2 && sure > 0.8 && score[first] > 0.8 * used) break;
    }
    if (!used) return hint.empty() ? "en" : hint;
    std::string best;
    for (auto &s : score) if (best.empty() || s.second > score[best]) best = s.first;
    // Files are often labelled wrong, so the label only settles close calls.
    if (!hint.empty() && (hint == best || score[hint] > 0.25 * score[best] || score[best] / used < 0.45)) best = hint;
    logf("spoken language: %s (%.0f%%, file says \"%s\")", best.c_str(), 100 * score[best] / used, hint.c_str());
    return best;
}
