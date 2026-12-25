#include "cues.h"
#include "lang.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iconv.h>

static const double LINE = 42;              // characters per line
static const double CUE = 2 * LINE;
static const ms_t LEAD = 80, GAP = 40, MIN_SHOW = 1000, LINGER = 700, MAX_SHOW = 6500;

static bool ends_with_any(const std::string &s, std::initializer_list<const char *> l) {
    for (auto e : l) {
        size_t n = strlen(e);
        if (s.size() >= n && !s.compare(s.size() - n, n, e)) return true;
    }
    return false;
}
static bool sentence_end(const std::string &s) {
    return ends_with_any(s, {".", "?", "!", "…", "。", "？", "！", "।", "॥", "۔", "؟", ".\"", "?\"", "!\"", "。」", "！」", "？」"});
}
static bool clause_end(const std::string &s) { return sentence_end(s) || ends_with_any(s, {",", ";", ":", "、", "，", "；", "،", "—"}); }

static std::string join(const std::vector<Word> &w, size_t a, size_t b, bool spaced) {
    std::string s;
    for (size_t i = a; i < b; i++) {
        if (spaced && !s.empty()) s += ' ';
        s += w[i].text;
    }
    return s;
}

// How natural a break is between two characters of Japanese: before a new
// content word, not before a particle or inside a word.
static bool hiragana(uint32_t c) { return c >= 0x3041 && c <= 0x309F; }
static bool katakana(uint32_t c) { return c >= 0x30A1 && c <= 0x30FC; }
static bool kanji(uint32_t c) { return c >= 0x3400 && c <= 0x9FFF; }
static double joint(const std::string &a, const std::string &b) {
    auto x = decode_utf8(a), y = decode_utf8(b);
    if (x.empty() || y.empty()) return 0;
    if (y[0] < 128 && isdigit(int(y[0])) && (x.back() == '.' || x.back() == ',' || (x.back() < 128 && isdigit(int(x.back()))))) return -1;    // 5.|0
    if (!is_wide(x.back()) || !is_wide(y[0])) return 0;
    uint32_t p = x.back(), q = y[0];
    if (hiragana(p) && (kanji(q) || katakana(q))) return 0.12;
    if (hiragana(q)) return -0.25;
    if (katakana(p) && katakana(q)) return -0.4;
    if (kanji(p) && kanji(q)) return -0.3;
    return 0;
}

std::vector<Utterance> build_utterances(std::vector<Word> words, const std::string &lang) {
    const bool spaced = !lang_no_spaces(lang);
    std::vector<Word> w;
    for (auto &x : words) {
        x.text = trim(x.text);
        if (x.text.empty()) continue;
        if (!w.empty()) x.t0 = std::max(x.t0, w.back().t0);
        x.t1 = std::max(x.t1, x.t0 + 20);
        // A lone punctuation mark belongs to the word before it.
        if (!w.empty() && clause_end(x.text) && text_width(x.text) <= 2.2 && decode_utf8(x.text).size() == 1) {
            w.back().text += x.text;
            continue;
        }
        w.push_back(x);
    }
    // "され、貿": the start of the next word hangs on to a mark before a pause.
    if (!spaced)
        for (size_t i = 0; i + 1 < w.size(); i++) {
            auto t = decode_utf8(w[i].text);
            size_t cut = 0;
            for (size_t k = 0; k + 1 < t.size(); k++) if (t[k] >= 0x80 && clause_end(encode_utf8({t[k]})) && !clause_end(encode_utf8({t[k + 1]}))) cut = k + 1;
            ms_t gap = w[i + 1].t0 - w[i].t1;
            if (!cut || t.size() - cut > 3 || gap < 200) continue;
            Word tail{std::max(w[i].t1, w[i + 1].t0 - 150), w[i + 1].t0, encode_utf8({t.begin() + cut, t.end()})};
            w[i].text = encode_utf8({t.begin(), t.begin() + cut});
            w.insert(w.begin() + ++i, tail);
        }
    std::vector<Utterance> out;
    size_t a = 0;
    auto flush = [&](size_t b) {
        if (b <= a) return;
        Utterance u;
        u.words.assign(w.begin() + a, w.begin() + b);
        u.t0 = u.words.front().t0;
        u.t1 = u.words.back().t1;
        u.text = join(w, a, b, spaced);
        out.push_back(std::move(u));
        a = b;
    };
    double width = 0;
    size_t marks = 0;
    for (auto &x : w) marks += clause_end(x.text);
    const bool punctuated = marks * 25 >= w.size() && marks > 0;    // then trust it over short pauses
    for (size_t i = 0; i < w.size(); i++) {
        width += text_width(w[i].text) + spaced;
        ms_t len = w[i].t1 - w[a].t0;
        ms_t gap = i + 1 < w.size() ? w[i + 1].t0 - w[i].t1 : 1 << 30;
        bool number = i + 1 < w.size() && isdigit((unsigned char)w[i + 1].text[0]) && w[i].text.back() == '.' && gap < 250;   // "2." "5"
        bool cut = gap > (punctuated ? 1700 : 900) || (sentence_end(w[i].text) && !number && (len > 900 || gap > 300)) ||
                   (!punctuated && gap > 650 && width > 35);
        if (!cut && (len > 11000 || width > 2.4 * CUE)) {
            // Too long without a natural end: cut at the longest pause so far.
            size_t best = i + 1;
            double score = -1;
            for (size_t k = a + (i - a) / 3; k < i; k++) {
                double s = double(w[k + 1].t0 - w[k].t1) + (clause_end(w[k].text) ? 400 : 0) + 500 * joint(w[k].text, w[k + 1].text);
                if (s >= score) { score = s; best = k + 1; }
            }
            size_t resume = best;
            flush(best);
            width = 0;
            for (size_t k = resume; k <= i; k++) width += text_width(w[k].text) + spaced;
            continue;
        }
        if (cut) { flush(i + 1); width = 0; }
    }
    flush(w.size());
    return out;
}

// Cut points that split n pieces into k groups, balanced by width, preferring
// to end groups at pauses and punctuation.
static std::vector<size_t> partition(const std::vector<double> &width, const std::vector<double> &bonus, int k) {
    size_t n = width.size();
    std::vector<double> sum(n + 1, 0);
    for (size_t i = 0; i < n; i++) sum[i + 1] = sum[i] + width[i];
    double ideal = sum[n] / k;
    std::vector<std::vector<double>> best(k + 1, std::vector<double>(n + 1, 1e18));
    std::vector<std::vector<size_t>> from(k + 1, std::vector<size_t>(n + 1, 0));
    best[0][0] = 0;
    for (int g = 1; g <= k; g++)
        for (size_t j = g; j <= n; j++)
            for (size_t i = g - 1; i < j; i++) {
                if (best[g - 1][i] >= 1e18) continue;
                double len = sum[j] - sum[i], c = (len - ideal) / ideal;
                double cost = best[g - 1][i] + c * c + (len > CUE ? 4 * (len - CUE) / CUE + 1 : 0) - (j < n ? bonus[j - 1] : 0);
                if (cost < best[g][j]) { best[g][j] = cost; from[g][j] = i; }
            }
    std::vector<size_t> cuts(k + 1);
    size_t j = n;
    for (int g = k; g > 0; g--) { cuts[g] = j; j = from[g][j]; }
    cuts[0] = 0;
    return cuts;
}

// Pieces that a line may break between: words, or single CJK characters.
static std::vector<std::string> pieces(const std::string &text, std::vector<bool> &space_before) {
    std::vector<std::string> out;
    bool sp = false, prev_wide = false;
    for (uint32_t c : decode_utf8(text)) {
        if (c == ' ' || c == '\n' || c == 0x3000) { sp = !out.empty(); continue; }
        bool wide = is_wide(c) && !(c >= 0xAC00 && c <= 0xD7A3);    // Korean breaks at spaces
        bool closing = (c >= 0x3001 && c <= 0x3002) || c == 0xFF0C || c == 0xFF01 || c == 0xFF1F || c == 0x300D ||
                       c == 0x300F || c == 0x30FC || (c >= 0x3041 && c <= 0x3049 && c % 2) || c == 0x3063 || c == 0x30C3;
        std::string ch = encode_utf8({c});
        if (out.empty() || sp || ((wide || prev_wide) && !closing)) {
            out.push_back(ch);
            space_before.push_back(sp);
        } else
            out.back() += ch;
        sp = false;
        prev_wide = wide;
    }
    return out;
}

std::string wrap_lines(const std::string &text) {
    if (text_width(text) <= LINE) return text;
    std::vector<bool> sp;
    auto p = pieces(text, sp);
    if (p.size() < 2) return text;
    std::vector<double> w, b;
    for (size_t i = 0; i < p.size(); i++) {
        w.push_back(text_width(p[i]) + (sp[i] ? 1 : 0));
        b.push_back((sentence_end(p[i]) ? 0.12 : clause_end(p[i]) ? 0.08 : 0) + (i + 1 < p.size() ? joint(p[i], p[i + 1]) : 0));
    }
    size_t cut = partition(w, b, 2)[1];
    std::string s;
    for (size_t i = 0; i < p.size(); i++) s += (i == cut ? "\n" : sp[i] ? " " : "") + p[i];
    return s;
}

static void polish(std::vector<Cue> &c, ms_t limit) {
    for (size_t i = 0; i < c.size(); i++) {
        ms_t next = i + 1 < c.size() ? c[i + 1].t0 - LEAD : limit;
        c[i].t0 = std::max<ms_t>(0, c[i].t0 - LEAD);
        // long enough to read: about 17 characters a second
        ms_t want = std::max<ms_t>(c[i].t1 + 250, c[i].t0 + std::max<ms_t>(MIN_SHOW, ms_t(text_width(c[i].text) * 1000 / 17)));
        ms_t linger = c[i].t1 + LINGER + 800;
        c[i].t1 = std::min({want, std::max(linger, c[i].t0 + MIN_SHOW), next - GAP});
        if (c[i].t1 < c[i].t0 + 200) c[i].t1 = c[i].t0 + 200;
        c[i].text = wrap_lines(c[i].text);
    }
}

std::vector<Cue> cues_from_words(const Utterance &u, const std::string &lang, ms_t limit) {
    const auto &w = u.words;
    if (w.empty()) return cues_from_text(u.text, u.t0, u.t1, limit);
    const bool spaced = !lang_no_spaces(lang);
    std::vector<double> width, bonus;
    double total = 0;
    for (size_t i = 0; i < w.size(); i++) {
        width.push_back(text_width(w[i].text) + spaced);
        total += width.back();
        ms_t gap = i + 1 < w.size() ? w[i + 1].t0 - w[i].t1 : 0;
        bonus.push_back(std::min(0.3, gap / 1500.0) + (sentence_end(w[i].text) ? 0.3 : clause_end(w[i].text) ? 0.15 : 0) +
                        (i + 1 < w.size() ? joint(w[i].text, w[i + 1].text) : 0));
    }
    int k = std::max<int>(std::ceil(total / CUE), std::ceil(double(u.t1 - u.t0) / MAX_SHOW));
    k = std::clamp<int>(k, 1, w.size());
    auto cuts = partition(width, bonus, k);
    std::vector<Cue> out;
    for (int g = 0; g < k; g++)
        out.push_back({w[cuts[g]].t0, w[cuts[g + 1] - 1].t1, join(w, cuts[g], cuts[g + 1], spaced)});
    polish(out, limit);
    return out;
}

std::vector<Cue> cues_from_text(const std::string &raw, ms_t t0, ms_t t1, ms_t limit) {
    std::string text = trim(raw);
    if (text.empty()) return {};
    std::vector<bool> sp;
    auto p = pieces(text, sp);
    std::vector<double> width, bonus;
    double total = 0;
    for (size_t i = 0; i < p.size(); i++) {
        width.push_back(text_width(p[i]) + (sp[i] ? 1 : 0));
        total += width.back();
        bonus.push_back(sentence_end(p[i]) ? 0.4 : clause_end(p[i]) ? 0.2 : 0);
    }
    int k = std::clamp<int>(std::max(std::ceil(total / CUE), std::ceil(double(t1 - t0) / MAX_SHOW)), 1, p.size());
    // Never flash cues faster than they can be read.
    ms_t room = std::max(t1, std::min(limit, t1 + 1500)) - t0;
    while (k > 1 && room / k < MIN_SHOW) k--;
    auto cuts = partition(width, bonus, k);
    std::vector<Cue> out;
    double done = 0;
    ms_t span = std::max<ms_t>(t1 - t0, std::min<ms_t>(room, k * MIN_SHOW));
    for (int g = 0; g < k; g++) {
        std::string s;
        double w = 0;
        for (size_t i = cuts[g]; i < cuts[g + 1]; i++) {
            if (sp[i] && !s.empty()) s += ' ';
            s += p[i];
            w += width[i];
        }
        out.push_back({t0 + ms_t(span * done / total), t0 + ms_t(span * (done + w) / total), s});
        done += w;
    }
    polish(out, limit);
    return out;
}

/*** SubRip ***/
static bool parse_time(const char *&p, ms_t &t) {
    int h, m, s, ms = 0, n = 0;
    if (sscanf(p, " %d:%d:%d%n", &h, &m, &s, &n) < 3 || n == 0) return false;
    p += n;
    if (*p == ',' || *p == '.') {
        int digits = 0;
        for (p++; isdigit((unsigned char)*p); p++)
            if (digits++ < 3) ms = ms * 10 + (*p - '0');
        for (; digits < 3; digits++) ms *= 10;
    }
    t = ((h * 60LL + m) * 60 + s) * 1000 + ms;
    return true;
}

std::vector<Cue> parse_srt(const std::string &data) {
    std::vector<Cue> out;
    auto lines = split(data, '\n');
    for (auto &l : lines)
        if (!l.empty() && l.back() == '\r') l.pop_back();
    for (size_t i = 0; i < lines.size(); i++) {
        size_t arrow = lines[i].find("-->");
        if (arrow == std::string::npos) continue;
        Cue c;
        const char *p = lines[i].c_str(), *q = lines[i].c_str() + arrow + 3;
        if (!parse_time(p, c.t0) || !parse_time(q, c.t1)) continue;
        size_t k = i + 1;
        for (; k < lines.size() && !trim(lines[k]).empty() && lines[k].find("-->") == std::string::npos; k++)
            c.text += (c.text.empty() ? "" : "\n") + lines[k];
        i = k - 1;
        if (c.t1 > c.t0 && !c.text.empty()) out.push_back(c);
    }
    std::stable_sort(out.begin(), out.end(), [](const Cue &a, const Cue &b) { return a.t0 < b.t0; });
    return out;
}

std::string to_srt(const std::vector<Cue> &cues) {
    std::string s;
    char b[96];
    auto f = [](ms_t t, char *o, size_t n) {
        snprintf(o, n, "%02d:%02d:%02d,%03d", int(t / 3600000), int(t / 60000 % 60), int(t / 1000 % 60), int(t % 1000));
    };
    for (size_t i = 0; i < cues.size(); i++) {
        char a[24], z[24];
        f(std::max<ms_t>(0, cues[i].t0), a, sizeof a);
        f(std::max<ms_t>(0, cues[i].t1), z, sizeof z);
        snprintf(b, sizeof b, "%zu\n%s --> %s\n", i + 1, a, z);
        s += b + cues[i].text + "\n\n";
    }
    return s;
}

static bool convert(const std::string &in, const char *from, std::string &out) {
    iconv_t cd = iconv_open("UTF-8", from);
    if (cd == iconv_t(-1)) return false;
    out.assign(in.size() * 4 + 16, '\0');
    char *a = const_cast<char *>(in.data()), *b = out.data();
    size_t na = in.size(), nb = out.size();
    size_t r = iconv(cd, &a, &na, &b, &nb);
    iconv_close(cd);
    if (r == size_t(-1)) return false;
    out.resize(out.size() - nb);
    return true;
}

std::string to_utf8(const std::string &raw, const std::string &lang) {
    std::string out;
    if (raw.size() >= 3 && !raw.compare(0, 3, "\xEF\xBB\xBF")) return raw.substr(3);
    if (raw.size() >= 2 && ((raw[0] == '\xFF' && raw[1] == '\xFE') || (raw[0] == '\xFE' && raw[1] == '\xFF')))
        return convert(raw, "UTF-16", out) ? out : "";
    if (valid_utf8(raw)) return raw;
    std::vector<const char *> tries;
    size_t high = 0, letters = 0;
    for (unsigned char c : raw) { high += c >= 0x80; letters += c >= 0x80 || isalpha(c); }
    if (lang == "ja") tries = {"CP932", "EUC-JP"};
    else if (lang == "ko") tries = {"CP949"};
    else if (lang == "zh") tries = {"GB18030", "BIG5"};
    else if (lang == "ru" || lang == "uk" || lang == "bg") tries = {"CP1251"};
    else if (lang == "ar" || lang == "fa") tries = {"CP1256"};
    else if (lang == "el") tries = {"CP1253"};
    else if (lang == "tr") tries = {"CP1254"};
    else if (high * 2 > letters) tries = {"GB18030", "CP949", "CP932"};     // dense high bytes: a CJK encoding
    tries.push_back("CP1252");
    tries.push_back("ISO-8859-1");
    for (auto t : tries)
        if (convert(raw, t, out)) return out;
    return "";
}
