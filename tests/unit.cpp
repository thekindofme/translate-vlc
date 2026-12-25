// Unit tests for the parts with tricky rules. `make test`
#include "cues.h"
#include "lang.h"
#include "sync.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

static int failed = 0, passed = 0;
#define CHECK(x) do { if (x) passed++; else { failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static std::vector<Word> say(const std::vector<std::string> &w, ms_t t = 0, ms_t each = 300, ms_t gap = 40) {
    std::vector<Word> o;
    for (auto &x : w) { o.push_back({t, t + each, x}); t += each + gap; }
    return o;
}
static void sane(const std::vector<Cue> &c) {
    for (size_t i = 0; i < c.size(); i++) {
        CHECK(c[i].t1 > c[i].t0);
        CHECK(!c[i].text.empty());
        CHECK(std::count(c[i].text.begin(), c[i].text.end(), '\n') <= 1);
        if (i) CHECK(c[i].t0 >= c[i - 1].t0);
    }
}

static void cues() {
    // sentences end at a full stop, numbers do not
    auto u = build_utterances(say({"It", "was", "2.", "5", "metres.", "Then", "it", "was", "gone."}, 0, 400, 20), "en");
    CHECK(u.size() == 2);
    CHECK(u[0].text == "It was 2. 5 metres.");
    // a long pause always cuts
    auto w = say({"hello"}); auto b = say({"there"}, 5000); w.push_back(b[0]);
    CHECK(build_utterances(w, "en").size() == 2);
    // the start of a word does not stay behind a pause
    std::vector<Word> j = {{0, 800, "再建"}, {800, 1200, "され、貿"}, {4000, 4300, "易"}, {4300, 4700, "拠点"}};
    auto ju = build_utterances(j, "ja");
    CHECK(ju.size() == 2 && ju[1].text == "貿易拠点");
    // long talk without punctuation is cut into readable cues
    std::vector<std::string> many;
    for (int i = 0; i < 400; i++) many.push_back(i % 3 ? "word" : "another");
    size_t n = 0;
    for (auto &x : build_utterances(say(many), "hi")) { auto c = cues_from_words(x, "hi", x.t1 + 5000); sane(c); for (auto &q : c) { CHECK(q.t1 - q.t0 < 9000); CHECK(text_width(q.text) < 100); } n += c.size(); }
    CHECK(n > 20);
    sane(cues_from_text("One very long translated sentence that needs more than a single cue because nobody can read this much text in one go, really, nobody at all, ever.", 1000, 9000, 9500));
    CHECK(cues_from_text("  ", 0, 1000, 2000).empty());
    CHECK(build_utterances({}, "ja").empty());
    for (auto s : {"", " ", "\xff\xfe", "日", "a\nb"}) wrap_lines(s);
}

static void srt() {
    std::vector<Cue> c = {{1000, 2000, "a\nb"}, {3723004, 3724005, "<i>हिन्दी</i>"}};
    auto r = parse_srt(to_srt(c));
    CHECK(r.size() == 2 && r[1].t0 == 3723004 && r[1].t1 == 3724005 && r[0].text == "a\nb");
    CHECK(parse_srt("\xEF\xBB\xBF""1\r\n00:00:01,000 --> 00:00:02,000 X1:0\r\nhi\r\n\r\n2\r\n00:00:03.5 --> 00:00:04.000\r\nyo").size() == 2);
    // junk must not crash or hang
    std::mt19937 g(1);
    std::string good = to_srt(c);
    for (int i = 0; i < 20000; i++) {
        std::string s = good;
        for (int k = 0; k < 6; k++) { size_t p = g() % s.size(); if (g() % 3) s[p] = char(g()); else s.erase(p, g() % 9); if (s.empty()) s = "1"; }
        parse_srt(s);
        to_utf8(s, i % 2 ? "hi" : "ja");
        decode_utf8(s);
        wrap_lines(s);
    }
}

static void numbers() {
    auto d = [](const char *s) { return digits_for_translation(s, "hi"); };
    CHECK(d("उन्नीस सौ तिरसठ में") == "1963 में");
    CHECK(d("दो हजार पांच में") == "2005 में");
    CHECK(d("तीन लाख पच्चीस हज़ार लोग") == "325000 लोग");
    CHECK(d("एक आदमी को दो") == "एक आदमी को दो");
    CHECK(d("सौ लोग") == "सौ लोग");
    CHECK(d("नौ आठ सात") == "नौ आठ सात");
    CHECK(d("") == "");
    CHECK(digits_for_translation("दो हजार", "mr") == "दो हजार");
    CHECK(lang_code("hin") == "hi" && lang_code("hi-IN") == "hi" && lang_code("Hindi") == "hi" && lang_code("xx?").empty());
    CHECK(lang_code("jpn") == "ja" && lang_code("chi") == "zh" && lang_code("und").empty());
}

static void sync() {
    std::mt19937 g(4);
    auto r = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(g); };
    std::vector<Span> speech;
    std::vector<Cue> good;
    double t = 5000;
    while (t < 3000000) {
        double d = r(900, 4500);
        speech.push_back({ms_t(t), ms_t(t + d)});
        if (r(0, 1) > .08) good.push_back({ms_t(t + r(-150, 150)), ms_t(t + d + r(0, 500)), "x"});
        t += d + (r(0, 1) < .3 ? r(3000, 20000) : r(150, 1500));
    }
    auto worst = [&](const SyncResult &s) { std::vector<double> e; for (size_t i = 0; i < s.cues.size(); i++) e.push_back(std::abs(double(s.cues[i].t0 - good[i].t0))); std::sort(e.begin(), e.end()); return e[e.size() * 95 / 100]; };
    auto bend = [&](auto f) { auto c = good; for (auto &x : c) { x.t0 = f(x.t0); x.t1 = f(x.t1); } return sync_subtitles(c, speech, 3000000); };
    CHECK(!bend([](double x) { return x; }).needed);
    auto a = bend([](double x) { return x + 4200; });
    CHECK(a.needed && worst(a) < 350);
    a = bend([](double x) { return x * 25 / 23.976; });
    CHECK(a.needed && worst(a) < 350);
    a = bend([](double x) { return x < 1400000 ? x : x + 15000; });
    CHECK(a.needed && worst(a) < 500);
    CHECK(!sync_subtitles({}, speech, 3000000).needed);
    CHECK(!sync_subtitles(good, {}, 3000000).needed);
    CHECK(!sync_subtitles({{0, 1000, "x"}}, speech, 3000000).needed);
    CHECK(!sync_subtitles({{-5000, INT32_MAX, "x"}, {5, 4, "y"}, {5, 5, ""}}, speech, 0).needed);
}

int main() {
    cues(); srt(); numbers(); sync();
    printf("%d checks passed, %d failed\n", passed, failed);
    return failed > 0;
}
