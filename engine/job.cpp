#include "job.h"
#include "json.hpp"
#include "lang.h"
#include <algorithm>
#include <cmath>
#include <climits>
#include <cstring>
#include <unistd.h>
using nlohmann::json;

static const int64_t SR = 16000;
static const int CACHE_VERSION = 1;
static ms_t to_ms(int64_t s) { return s / (SR / 1000); }

Job::Job(const Config &c, Speech &s, Translator &t, std::string p, int a)
    : path(std::move(p)), audio(a), cfg_(c), speech_(s), mt_(t) {
    main_ = std::thread(&Job::decode_loop, this);
}

Job::~Job() {
    quit_ = true;
    cv_.notify_all();
    mt_.cancel(quit_);
    main_.join();
    save_cache();
}

void Job::set_playhead(ms_t t) {
    head_ = std::max<ms_t>(0, t) * (SR / 1000);
    cv_.notify_all();
}
void Job::want(bool en, bool spoken) {
    want_[ENGLISH] = en;
    want_[SPOKEN] = spoken;
    cv_.notify_all();
}
void Job::add_subtitle(const std::string &p) {
    std::lock_guard<std::mutex> l(m_);
    if (std::find(sub_files_.begin(), sub_files_.end(), p) == sub_files_.end()) {
        sub_files_.push_back(p);
        has_subs_ = true;
    }
    cv_.notify_all();
}

/*** Decoded ranges ***/
void Job::cover(int64_t a, int64_t b) {
    if (b <= a) return;
    auto it = cover_.upper_bound(a);
    if (it != cover_.begin() && std::prev(it)->second >= a) { --it; a = it->first; b = std::max(b, it->second); it = cover_.erase(it); }
    while (it != cover_.end() && it->first <= b) { b = std::max(b, it->second); it = cover_.erase(it); }
    cover_[a] = b;
}
bool Job::covered(int64_t s, int64_t *end) {
    auto it = cover_.upper_bound(s);
    if (it == cover_.begin()) return false;
    --it;
    if (end) *end = it->second;
    return s < it->second;
}
// The next range to decode: from the playhead on, then what was skipped.
std::pair<int64_t, int64_t> Job::next_gap() {
    int64_t p = std::min<int64_t>(head_, std::max<int64_t>(0, total_ - SR)), end;
    p = std::max<int64_t>(0, p - 2 * SR);
    if (covered(p, &end)) p = end;
    auto stop = [&](int64_t from) {
        auto it = cover_.lower_bound(from);
        return it == cover_.end() ? INT64_MAX : it->first;
    };
    if (p < total_ - SR / 4 || (!eof_known_ && p >= total_)) return {p, stop(p)};
    p = covered(0, &end) ? end : 0;
    if (p < total_ - SR / 4) return {p, stop(p)};
    return {-1, -1};
}

/*** Language ***/
// Listens to a few places at once. Runs beside the decoder, which does not
// depend on it.
void Job::detect_language() {
    std::string hint = media_.audio[audio].lang;
    static const double AT[] = {0.12, 0.3, 0.5, 0.7, 0.85, 0.04, 0.4, 0.6};
    const size_t N = sizeof AT / sizeof *AT, STEP = 4;
    const bool brief = media_.duration <= 60000;
    std::vector<std::vector<float>> clips;      // speech only: early credits often have none
    double t = now_s();
    for (size_t at = 0; at < (brief ? 1 : N) && clips.size() < 2 && !quit_; at += STEP) {
        std::vector<std::vector<float>> found(STEP);
        std::vector<std::thread> readers;
        for (size_t i = 0; i < (brief ? 1 : STEP); i++)
            readers.emplace_back([&, i] {
                Child c;
                if (!open_audio(c, path, media_, audio, brief ? 0 : ms_t(media_.duration * AT[at + i]), 20000)) return;
                std::vector<float> pcm, probs;
                int16_t buf[8192];
                ssize_t n;
                while (!quit_ && (n = c.read(buf, sizeof buf)) > 0) for (int k = 0; k < n / 2; k++) pcm.push_back(buf[k] / 32768.f);
                Vad vad(cfg_);
                vad.feed(pcm.data(), pcm.size(), probs);
                vad.finish(probs);
                auto &out = found[i];
                for (size_t k = 0; k < probs.size() && out.size() < size_t(6 * SR); k++)
                    if (probs[k] > 0.6)
                        out.insert(out.end(), pcm.begin() + std::min(pcm.size(), k * Vad::FRAME), pcm.begin() + std::min(pcm.size(), (k + 1) * Vad::FRAME));
            });
        for (auto &r : readers) r.join();
        for (auto &f : found) if (f.size() > size_t(3 * SR)) clips.push_back(std::move(f));
    }
    if (quit_) return;
    double heard = now_s();
    std::string lang = speech_.detect(clips, hint);
    logf("language check: %zu clips, %.1f s to read, %.1f s to judge", clips.size(), heard - t, now_s() - heard);
    std::lock_guard<std::mutex> l(m_);
    lang_ = lang;
    bump();
}

// Language first, then transcription and translation.
void Job::text_loop() {
    std::thread warm;
    while (cfg_.pregenerate == "never" && !want_[ENGLISH] && !want_[SPOKEN] && !quit_) usleep(100000);
    if (lang_.empty() && !quit_) {
        // Movies that need this are seldom English. Loading the translator while
        // the language is checked saves seconds; it goes away again if unused.
        std::string hint = media_.audio[audio].lang;
        if (hint != "en" && mt_.available() && (want_[ENGLISH] || pregenerate()))
            warm = std::thread([this, hint] {
                mt_.reserve_mb = speech_.pending_mb(hint.empty() ? "ja" : hint);
                mt_.prepare(quit_);
            });
        // A label other than English was put there on purpose. "English" often was not.
        if (!hint.empty() && hint != "en" && speech_.available(hint)) {
            std::lock_guard<std::mutex> l(m_);
            lang_ = hint;
            logf("spoken language: %s, says the file", hint.c_str());
            bump();
        } else
            detect_language();
    }
    std::vector<std::thread> more;
    if (!quit_) {
        if (!speech_.available(lang_)) {
            std::lock_guard<std::mutex> l(m_);
            error_ = "speech model not installed";
            bump();
        }
        if (lang_ != "en" && mt_.available()) for (int i = 0; i < Translator::SLOTS; i++) more.emplace_back(&Job::mt_loop, this);
        asr_loop();
    }
    for (auto &x : more) x.join();
    if (warm.joinable()) warm.join();
}

/*** Decoding and speech detection ***/
void Job::decode_loop() {
    media_ = probe(path);
    if (!media_.ok || audio >= int(media_.audio.size())) {
        std::lock_guard<std::mutex> l(m_);
        error_ = !media_.ok ? "cannot read this file" : "no sound to listen to";
        bump();
        return;
    }
    load_cache();
    {
        std::lock_guard<std::mutex> l(m_);
        if (!total_) total_ = media_.duration * (SR / 1000);
        for (auto &s : media_.subs) if (s.text || !s.codec.empty()) has_subs_ = true;
        probed_ = true;
        bump();
    }
    std::vector<std::thread> more;
    more.emplace_back(&Job::text_loop, this);
    more.emplace_back(&Job::sync_loop, this);

    double t = now_s();
    int failures = 0;
    while (!quit_) {
        std::pair<int64_t, int64_t> gap;
        {
            std::unique_lock<std::mutex> l(m_);
            // Not needed yet when nobody wants text and there is nothing to re-time.
            gap = next_gap();
            if (gap.first < 0) {
                if (!decoded_all_) {
                    decoded_all_ = true;
                    logf("listened to %.0f min of audio in %.1f s", to_ms(total_) / 60000.0, now_s() - t);
                    bump();
                }
                cv_.wait_for(l, std::chrono::milliseconds(500));
                continue;
            }
            if (!(want_[0] || want_[1] || pregenerate() || has_subs_)) {
                cv_.wait_for(l, std::chrono::milliseconds(300));
                continue;
            }
        }
        if (!decode_run(gap.first, gap.second)) {
            if (++failures >= 3) {
                std::unique_lock<std::mutex> l(m_);
                error_ = "cannot decode the sound of this file";
                bump();
                cv_.wait(l, [&] { return quit_.load(); });
            } else
                usleep(300000);
        }
    }
    for (auto &x : more) x.join();
}

bool Job::decode_run(int64_t from, int64_t until) {
    Child ff;
    if (!open_audio(ff, path, media_, audio, to_ms(from))) return false;
    from = to_ms(from) * (SR / 1000);
    Vad vad(cfg_);
    if (!vad.ok()) return false;

    std::vector<int16_t> pcm;       // audio from `base` on
    int64_t base = from, frame = from, got = from;
    std::vector<float> probs, held; // held: frame probabilities of the open chunk
    int64_t open = -1, last_voice = -1, voice_from = -1;
    bool voice = false, first = true;
    int quiet = 0;
    const int64_t PAD = SR * 3 / 10, F = Vad::FRAME;

    auto close = [&](int64_t end) {
        end = std::min(end, base + int64_t(pcm.size()));
        if (open >= 0 && end - open > SR / 5) {
            auto c = std::make_shared<Chunk>();
            c->a = open;
            c->b = end;
            c->pcm.assign(pcm.begin() + (open - base), pcm.begin() + (end - base));
            std::lock_guard<std::mutex> l(m_);
            chunks_[open] = c;
            first = false;
            bump();
        }
        open = -1;
        held.clear();
    };
    auto end_voice = [&](int64_t end) {
        if (voice_from >= 0 && end - voice_from >= SR / 5) {
            std::lock_guard<std::mutex> l(m_);
            speech_spans_[voice_from] = end;
        }
        voice_from = -1;
        voice = false;
    };
    auto step = [&] {
        for (float p : probs) {
            int64_t a = frame, b = frame + F;
            frame = b;
            if (!voice && p >= 0.45f) { voice = true; quiet = 0; voice_from = a; }
            if (voice && p < 0.25f) { if (++quiet >= 8) end_voice(b - 8 * F); } else quiet = 0;
            bool speaks = voice && quiet == 0;
            if (open < 0) {
                if (!speaks) continue;
                open = std::max(base, a - PAD);
                held.clear();
            }
            held.push_back(p);
            if (speaks) last_voice = b;
            int64_t len = b - open, gap = b - last_voice;
            int64_t enough = first ? SR * 5 / 2 : 8 * SR;
            if (gap >= 2 * SR || (gap >= SR / 2 && len >= enough))
                close(last_voice + PAD);
            else if (len >= 25 * SR) {      // no pause: cut where it is least like speech
                size_t n = held.size(), best = n - 1;
                for (size_t i = n - std::min<size_t>(n - 1, 10 * SR / F); i < n; i++) if (held[i] <= held[best]) best = i;
                int64_t cut = b - int64_t(n - 1 - best) * F - F / 2;
                std::vector<float> rest(held.begin() + best + 1, held.end());
                close(cut);
                open = cut;
                held = rest;
                last_voice = std::max(last_voice, cut);
            }
        }
        probs.clear();
        // Forget what no chunk can need any more.
        int64_t keep = open >= 0 ? open : std::max(base, frame - SR / 2);
        if (keep - base > 4 * SR) { pcm.erase(pcm.begin(), pcm.begin() + (keep - base)); base = keep; }
    };

    std::vector<char> buf(1 << 17);
    std::vector<float> f;
    size_t odd = 0;
    bool eof = false, stopped = false;
    while (!quit_ && !stopped) {
        ssize_t n = ff.read(buf.data() + odd, buf.size() - odd);
        if (n <= 0) { eof = true; break; }
        n += odd;
        odd = n & 1;
        size_t k = n / 2;
        const int16_t *s = reinterpret_cast<const int16_t *>(buf.data());
        if (got + int64_t(k) >= until) { k = std::max<int64_t>(0, until - got); stopped = true; }
        pcm.insert(pcm.end(), s, s + k);
        f.resize(k);
        for (size_t i = 0; i < k; i++) f[i] = s[i] / 32768.f;
        if (odd) buf[0] = buf[n - 1];
        got += k;
        vad.feed(f.data(), int(k), probs);
        step();
        std::lock_guard<std::mutex> l(m_);
        cover(from, got);
        open_from_ = open;
        total_ = std::max(total_, got);
        cv_.notify_all();
        // The viewer jumped somewhere else: go there first.
        int64_t h = head_;
        if (!covered(h) && (h < from || h > got + 120 * SR) && h < total_ - SR) break;
    }
    int code = 0;
    if (eof) code = ff.wait(); else ff.stop();
    if (!quit_) {
        vad.finish(probs);
        step();
        end_voice(std::min(frame, got));
        close(got);
    }
    std::lock_guard<std::mutex> l(m_);
    open_from_ = -1;
    if (eof) {
        if (got - from < SR / 10 && code != 0) return false;
        // The real end, or damage: either way there is nothing more after this.
        if (until == INT64_MAX) { eof_known_ = true; total_ = got; } else cover(got, until);
    }
    bump();
    return true;
}

bool Job::pregenerate() const {
    return cfg_.pregenerate == "always" || (cfg_.pregenerate == "auto" && !has_subs_);
}

/*** Transcription ***/
void Job::asr_loop() {
    int errors = 0;
    while (!quit_) {
        std::vector<std::shared_ptr<Chunk>> batch;
        int64_t head;
        {
            std::unique_lock<std::mutex> l(m_);
            head = head_;
            if (want_[0] || want_[1] || pregenerate()) {
                auto it = chunks_.lower_bound(head - 25 * SR);
                while (it != chunks_.end() && (it->second->b <= head || it->second->state != Chunk::Waiting)) ++it;
                if (it == chunks_.end() && covered(head))       // all done ahead: fill in what was skipped
                    for (it = chunks_.begin(); it != chunks_.end() && it->second->state != Chunk::Waiting;) ++it;
                if (it != chunks_.end()) {
                    // Small steps while the viewer is close behind, big ones after.
                    int64_t room = it->first - head;
                    size_t most = room < 0 && it->second->b > head ? 1 : room < 20 * SR ? 2 : 8;
                    if (it->second->b <= head) most = 8;
                    for (; it != chunks_.end() && batch.size() < most; ++it)
                        if (it->second->state == Chunk::Waiting) { it->second->state = Chunk::Busy; batch.push_back(it->second); }
                }
            }
            if (batch.empty()) { cv_.wait_for(l, std::chrono::milliseconds(500)); }
        }
        if (batch.empty()) {
            if (now_s() - saved_ > 5) save_cache();
            continue;
        }

        std::vector<std::vector<float>> clips;
        for (auto &c : batch) {
            std::vector<float> f(c->pcm.size());
            for (size_t i = 0; i < f.size(); i++) f[i] = c->pcm[i] / 32768.f;
            clips.push_back(std::move(f));
        }
        std::string err;
        const int64_t last = batch.back()->b;
        // Give up the batch when the viewer jumps away from it.
        auto cancel = [&] { return quit_ || (batch.size() > 2 && (head_ < head - 5 * SR || head_ > last)); };
        auto res = speech_.run(clips, lang_, cancel, err);

        {
        std::lock_guard<std::mutex> l(m_);
        for (size_t i = 0; i < batch.size(); i++) {
            Chunk &c = *batch[i];
            if (!res[i].ok) { c.state = Chunk::Waiting; continue; }
            for (auto &w : res[i].words) { w.t0 += to_ms(c.a); w.t1 += to_ms(c.a); }
            c.utts = build_utterances(res[i].words, lang_);
            c.state = Chunk::Done;
            c.pcm.clear();
            c.pcm.shrink_to_fit();
            c.rev[SPOKEN] = ++rev_;
            if (english_done(c)) c.rev[ENGLISH] = ++rev_;
            dirty_ = true;
        }
        if (!err.empty() && err != "cancelled") {
            if (++errors >= 4) { error_ = "speech recognition failed: " + err; }
        } else if (err.empty()) { errors = 0; if (error_.rfind("speech recognition", 0) == 0) error_.clear(); }
        bump();
        }
        if (errors) for (int i = 0; i < 10 * errors && !quit_; i++) usleep(100000);
    }
}

/*** Translation ***/
bool Job::english_done(const Chunk &c) const {
    for (auto &u : c.utts) if (u.mt != Utterance::Done) return false;
    return true;
}

void Job::mt_loop() {
    // Load the translator alongside the speech model, not after it.
    bool prepared = false;
    while (!quit_) {
        std::shared_ptr<Chunk> c;
        size_t at = 0;
        std::string text;
        std::vector<std::string> before;
        {
            std::unique_lock<std::mutex> l(m_);
            if (want_[ENGLISH] || pregenerate()) {
                int64_t head = head_;
                auto scan = [&](Chunks::iterator a, Chunks::iterator b, bool ahead) {
                    for (auto it = a; it != b; ++it) {
                        if (it->second->state != Chunk::Done || (ahead && it->second->b <= head)) continue;
                        for (size_t i = 0; i < it->second->utts.size(); i++)
                            if (it->second->utts[i].mt == Utterance::None) { c = it->second; at = i; return true; }
                    }
                    return false;
                };
                if (!scan(chunks_.lower_bound(head - 25 * SR), chunks_.end(), true)) scan(chunks_.begin(), chunks_.end(), false);
            }
            if (!c) {
                bool all = decoded_all_;
                for (auto &x : chunks_) all = all && x.second->rev[ENGLISH];
                if (!prepared && !all && (want_[ENGLISH] || pregenerate())) {
                    prepared = true;
                    l.unlock();
                    mt_.reserve_mb = speech_.pending_mb(lang_);
                    mt_.prepare(quit_);
                    continue;
                }
                cv_.wait_for(l, std::chrono::milliseconds(500));
                continue;
            }
            Utterance &u = c->utts[at];
            u.mt = Utterance::Busy;
            text = digits_for_translation(u.text, lang_);
            // The two lines before, when they are recent, tell who and what it is about.
            auto recent = [&](const Utterance &p) { if (u.t0 - p.t1 < 12000 && before.size() < 2) before.insert(before.begin(), p.text); };
            for (size_t i = at; i-- > 0 && before.size() < 2;) recent(c->utts[i]);
            auto it = chunks_.find(c->a);
            if (before.size() < 2 && it != chunks_.begin() && it != chunks_.end()) {
                auto &p = std::prev(it)->second->utts;
                for (size_t i = p.size(); i-- > 0 && before.size() < 2;) recent(p[i]);
            }
        }
        std::string en;
        bool ok = mt_.translate(text, lang_, before, en, quit_);
        {
            std::lock_guard<std::mutex> l(m_);
            Utterance &u = c->utts[at];
            u.mt = ok ? Utterance::Done : Utterance::None;
            mt_down_ = !ok;
            if (ok) {
                u.english = en;
                dirty_ = true;
                if (english_done(*c)) c->rev[ENGLISH] = ++rev_;
            }
            bump();
        }
        if (!ok) for (int i = 0; i < 20 && !quit_; i++) usleep(100000);
    }
}

/*** Repair of subtitles that came with the movie ***/
void Job::sync_loop() {
    while (!quit_) {
        std::vector<std::string> files;
        std::vector<Span> spans;
        bool embedded;
        ms_t length;
        {
            std::unique_lock<std::mutex> l(m_);
            if (!decoded_all_ || (embedded_done_ && subs_done_ >= sub_files_.size())) {
                cv_.wait_for(l, std::chrono::milliseconds(500));
                continue;
            }
            files.assign(sub_files_.begin() + subs_done_, sub_files_.end());
            embedded = !embedded_done_;
            embedded_done_ = true;
            for (auto &s : speech_spans_) spans.push_back({to_ms(s.first), to_ms(s.second)});
            if (const char *f = getenv("TRANSLATE_VLC_DUMP_SPEECH")) { std::string o; for (auto &s : spans) o += std::to_string(s.a) + "\t" + std::to_string(s.b) + "\n"; write_file_atomic(f, o); }
            length = to_ms(total_);
        }
        auto check = [&](const std::vector<Cue> &cues, int index, const std::string &label, const std::string &code) {
            if (cues.empty() || quit_) return false;
            double t = now_s();
            SyncResult r = sync_subtitles(cues, spans, length);
            logf("subtitle %d \"%s\": %zu lines, match %.2f -> %.2f, shift %+.2f s, speed %.4f, %d part(s): %s (%.1f s)", index,
                 label.c_str(), cues.size(), r.before, r.after, r.shift / 1000.0, r.ratio, r.parts,
                 !r.confident ? "no clear match, left alone" : r.needed ? "repaired" : "already in time", now_s() - t);
            if (!r.needed) return false;
            std::lock_guard<std::mutex> l(m_);
            fixes_.push_back({index, label + " (timing fixed)", code, "Subtitle timing fixed: " + r.describe(), r.cues});
            bump();
            return true;
        };
        int n = media_.subs.size();
        if (embedded) {
            // Subtitles inside a movie were nearly always made together. A few tell
            // whether the rest, often forty languages, need a look at all.
            std::vector<int> text;
            for (int i = 0; i < n; i++) if (media_.subs[i].text) text.push_back(i);
            bool off = false;
            for (size_t at = 0, step = 3; at < std::min<size_t>(text.size(), 24) && !quit_ && (at == 0 || off); at += step, step = 21) {
                std::vector<int> some(text.begin() + at, text.begin() + std::min(text.size(), at + step));
                auto cues = read_embedded(path, some);
                for (size_t k = 0; k < some.size(); k++) {
                    auto &s = media_.subs[some[k]];
                    off |= check(cues[k], some[k], !s.title.empty() ? s.title : s.lang.empty() ? "Subtitles" : lang_name(s.lang), s.lang);
                }
            }
        }
        for (size_t i = 0; i < files.size() && !quit_; i++) {
            std::string name = files[i].substr(files[i].rfind('/') + 1);
            // Movie.en.srt -> en
            auto dots = split(name, '.');
            std::string code = dots.size() > 2 ? lang_code(dots[dots.size() - 2]) : "";
            check(read_subtitles(files[i], code), n + int(subs_done_ + i), name, code);
        }
        std::lock_guard<std::mutex> l(m_);
        subs_done_ += files.size();
        checked_ = subs_done_;
    }
}

/*** What clients see ***/
Job::View Job::view() {
    std::lock_guard<std::mutex> l(m_);
    View v;
    v.rev = rev_;
    v.error = error_;
    v.probed = probed_ && total_ > 0;
    v.known = v.probed && !lang_.empty();
    v.lang = lang_;
    int64_t left = 0, all = 0;
    bool asr = decoded_all_, mt = decoded_all_;
    for (auto &c : chunks_) {
        all += c.second->b - c.second->a;
        if (c.second->state != Chunk::Done) { asr = mt = false; left += c.second->b - c.second->a; }
        else if (!c.second->rev[ENGLISH]) mt = false;
    }
    v.subs_checked = embedded_done_ && checked_ >= int(sub_files_.size());
    v.complete[SPOKEN] = asr;
    v.complete[ENGLISH] = lang_ == "en" ? asr : mt;
    v.progress = decoded_all_ && all ? double(all - left) / all : 0;
    return v;
}

std::vector<Cue> Job::chunk_cues(const Chunk &c, Kind k, int64_t next) {
    std::vector<Cue> out;
    for (size_t i = 0; i < c.utts.size(); i++) {
        const Utterance &u = c.utts[i];
        ms_t limit = i + 1 < c.utts.size() ? c.utts[i + 1].t0 - 80 : next;
        auto v = k == SPOKEN ? cues_from_words(u, lang_, limit) : cues_from_text(u.english, u.t0, u.t1, limit);
        out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}

std::vector<Cue> Job::cues(Kind k, uint64_t since, uint64_t &upto) {
    std::lock_guard<std::mutex> l(m_);
    if (lang_ == "en") k = SPOKEN;
    std::vector<Cue> out;
    upto = since;
    for (auto it = chunks_.begin(); it != chunks_.end(); ++it) {
        const Chunk &c = *it->second;
        if (c.state != Chunk::Done || !c.rev[k] || c.rev[k] <= since) continue;
        upto = std::max(upto, c.rev[k]);
        auto n = std::next(it);
        auto v = chunk_cues(c, k, n == chunks_.end() ? to_ms(c.b) + 5000 : to_ms(n->first) + 200);
        out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}
std::vector<Cue> Job::all_cues(Kind k) { uint64_t u; return cues(k, 0, u); }
std::vector<FixTrack> Job::fixes() { std::lock_guard<std::mutex> l(m_); return fixes_; }

std::string Job::status(Kind k, ms_t at) {
    std::lock_guard<std::mutex> l(m_);
    if (!error_.empty()) return "AI subtitles: " + error_;
    if (lang_.empty()) return "Checking the language…";
    if (lang_ == "en") k = SPOKEN;
    int64_t s = at * (SR / 1000);
    auto it = chunks_.upper_bound(s + SR / 2);
    if (it != chunks_.begin()) {
        const Chunk &c = *std::prev(it)->second;
        if (c.b > s) {
            if (c.state != Chunk::Done) return !speech_.ready() ? "Loading the speech model…" : "Listening…";
            if (k == ENGLISH && !c.rev[ENGLISH]) return mt_down_ ? "The translator is not running" : mt_.ready() ? "Translating…" : "Loading the translator…";
        }
    }
    if (!covered(s) && s < total_ - SR) return "Listening…";
    if (open_from_ >= 0 && s >= open_from_) return "Listening…";
    return "";
}

/*** Cache ***/
void Job::load_cache() {
    std::string print = fingerprint(path), text;
    if (print.empty()) return;
    cache_file_ = cfg_.cache_dir + "/" + print + "-" + std::to_string(audio) + ".json";
    if (!read_file(cache_file_, text)) return;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || j.value("version", 0) != CACHE_VERSION) return;
    try {
        std::lock_guard<std::mutex> l(m_);
        Chunks chunks;
        for (auto &x : j.at("chunks")) {
            auto c = std::make_shared<Chunk>();
            c->a = x.at("a");
            c->b = x.at("b");
            c->state = Chunk::Done;
            for (auto &y : x.at("utts")) {
                Utterance u;
                u.text = y.at("text");
                for (auto &w : y.at("words")) u.words.push_back({w.at(0), w.at(1), w.at(2)});
                u.t0 = y.at("t0");
                u.t1 = y.at("t1");
                if (y.contains("en")) { u.english = y["en"]; u.mt = Utterance::Done; }
                c->utts.push_back(u);
            }
            c->rev[SPOKEN] = ++rev_;
            if (english_done(*c)) c->rev[ENGLISH] = ++rev_;
            chunks[c->a] = c;
        }
        for (auto &x : j.at("cover")) cover(x.at(0), x.at(1));
        for (auto &x : j.at("speech")) speech_spans_[x.at(0)] = x.at(1);
        total_ = j.at("total");
        eof_known_ = j.at("eof");
        lang_ = j.at("lang");
        chunks_ = std::move(chunks);
        logf("found %zu finished pieces in the cache", chunks_.size());
    } catch (const std::exception &e) {
        logf("ignoring a damaged cache file: %s", e.what());
        std::lock_guard<std::mutex> l(m_);
        chunks_.clear(); cover_.clear(); speech_spans_.clear();
        lang_.clear(); total_ = 0; eof_known_ = false;
    }
}

void Job::save_cache() {
    json j;
    {
        std::lock_guard<std::mutex> l(m_);
        saved_ = now_s();
        if (!dirty_ || cache_file_.empty() || lang_.empty()) return;
        dirty_ = false;
        json chunks = json::array(), cov = json::array(), sp = json::array();
        // Decoded but not transcribed ranges count as not covered.
        std::map<int64_t, int64_t> done = cover_;
        for (auto &kv : chunks_) {
            const Chunk &c = *kv.second;
            if (c.state == Chunk::Done) {
                json us = json::array();
                for (auto &u : c.utts) {
                    json ws = json::array();
                    for (auto &w : u.words) ws.push_back({w.t0, w.t1, w.text});
                    json y = {{"t0", u.t0}, {"t1", u.t1}, {"text", u.text}, {"words", ws}};
                    if (u.mt == Utterance::Done) y["en"] = u.english;
                    us.push_back(y);
                }
                chunks.push_back({{"a", c.a}, {"b", c.b}, {"utts", us}});
                continue;
            }
            auto it = done.upper_bound(c.a);
            if (it == done.begin()) continue;
            --it;
            int64_t a = it->first, b = it->second;
            done.erase(it);
            if (c.a > a) done[a] = c.a;
            if (b > c.b) done[c.b] = b;
        }
        if (open_from_ >= 0) {
            auto it = done.upper_bound(open_from_);
            if (it != done.begin()) { --it; if (it->second > open_from_) it->second = open_from_; }
        }
        for (auto &x : done) if (x.second > x.first) cov.push_back({x.first, x.second});
        for (auto &x : speech_spans_) {
            auto it = done.upper_bound(x.first);
            if (it != done.begin() && std::prev(it)->second > x.first) sp.push_back({x.first, x.second});
        }
        j = {{"version", CACHE_VERSION}, {"lang", lang_}, {"total", total_}, {"eof", eof_known_},
             {"cover", cov}, {"speech", sp}, {"chunks", chunks}, {"file", path.substr(path.rfind('/') + 1)}};
    }
    if (!write_file_atomic(cache_file_, j.dump(-1, ' ', false, json::error_handler_t::replace))) logf("could not write %s", cache_file_.c_str());
}
