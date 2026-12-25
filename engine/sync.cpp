// Subtitle re-timing from voice activity alone, so it works in any language.
//
// 1. Correlate "a subtitle is on screen" with "somebody speaks" by FFT for
//    every usual frame-rate mix-up: gives the speed and the main offset.
// 2. Correlate again in windows along the movie: gives the other offsets that
//    occur, for example after an ad break or in a different cut.
// 3. Viterbi: each line picks one of those offsets, and changing costs.
// 4. Fine-tune every stretch on the exact speech edges.
#include "sync.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>

typedef std::complex<float> cf;
static const int BIN = 20;      // ms

static void fft(std::vector<cf> &a, bool inv) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    std::vector<cf> w(n / 2);
    for (size_t i = 0; i < n / 2; i++) {
        double t = 2 * M_PI * i / n * (inv ? 1 : -1);
        w[i] = cf(std::cos(t), std::sin(t));
    }
    for (size_t len = 2; len <= n; len <<= 1)
        for (size_t i = 0, step = n / len; i < n; i += len)
            for (size_t k = 0; k < len / 2; k++) {
                cf u = a[i + k], v = a[i + k + len / 2] * w[k * step];
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
            }
    if (inv) for (auto &x : a) x /= float(n);
}

// Fraction of time covered, minus the mean, per bin.
static std::vector<float> activity(const std::vector<Span> &s, size_t n) {
    std::vector<float> v(n, 0);
    for (auto &x : s)
        for (ms_t t = std::max<ms_t>(0, x.a / BIN); t <= x.b / BIN && t < ms_t(n); t++) v[t] = 1;
    return v;
}

struct Peak { ms_t shift; double score, prominence; };

// Best shifts of `sub` onto `ref` (both 0/1 per bin) within +-range.
static std::vector<Peak> correlate(const std::vector<float> &ref, const std::vector<float> &sub, ms_t range, int want) {
    size_t n = 1;
    while (n < ref.size() + sub.size()) n <<= 1;
    auto load = [&](const std::vector<float> &x) {
        double mean = std::accumulate(x.begin(), x.end(), 0.0) / std::max<size_t>(1, x.size());
        std::vector<cf> v(n);
        for (size_t i = 0; i < x.size(); i++) v[i] = cf(x[i] - mean, 0);
        fft(v, false);
        return v;
    };
    auto a = load(ref), b = load(sub);
    for (size_t i = 0; i < n; i++) a[i] *= std::conj(b[i]);
    fft(a, true);
    auto energy = [](const std::vector<float> &x) {
        double m = std::accumulate(x.begin(), x.end(), 0.0) / std::max<size_t>(1, x.size()), e = 0;
        for (float v : x) e += (v - m) * (v - m);
        return e;
    };
    double norm = std::sqrt(energy(ref) * energy(sub)) + 1e-9;
    ms_t r = std::min<ms_t>(range / BIN, n / 2 - 1);
    std::vector<float> c(2 * r + 1);
    double mean = 0, var = 0;
    for (ms_t i = -r; i <= r; i++) { c[i + r] = a[(i + ms_t(n)) % n].real() / norm; mean += c[i + r]; }
    mean /= c.size();
    for (float x : c) var += (x - mean) * (x - mean);
    double sd = std::sqrt(var / c.size()) + 1e-9;
    std::vector<Peak> out;
    for (int k = 0; k < want; k++) {
        size_t best = std::max_element(c.begin(), c.end()) - c.begin();
        if (c[best] <= 0) break;
        out.push_back({(ms_t(best) - r) * BIN, c[best], (c[best] - mean) / sd});
        for (ms_t i = std::max<ms_t>(0, ms_t(best) - 1500 / BIN); i <= ms_t(best) + 1500 / BIN && i < ms_t(c.size()); i++) c[i] = -1;
    }
    return out;
}

// Cumulative speech time, to score any interval in O(1).
struct Speech1 {
    std::vector<float> cum;
    ms_t step = 10;
    explicit Speech1(const std::vector<Span> &s, ms_t duration) {
        size_t n = duration / step + 2;
        std::vector<float> d(n + 1, 0);
        for (auto &x : s)
            for (ms_t t = std::max<ms_t>(0, x.a / step); t < x.b / step && t < ms_t(n); t++) d[t] = 1;
        cum.assign(n + 1, 0);
        for (size_t i = 0; i < n; i++) cum[i + 1] = cum[i] + d[i];
    }
    double in(ms_t a, ms_t b) const {   // ms of speech in [a, b)
        auto at = [&](ms_t t) { return double(cum[std::clamp<ms_t>(t / step, 0, cum.size() - 1)]); };
        return (at(b) - at(a)) * step;
    }
    // Speech while the line shows, silence just before it: rewards exact starts.
    double line(ms_t a, ms_t b) const {
        ms_t len = std::max<ms_t>(200, b - a), head = std::min<ms_t>(600, len);
        return 0.55 * in(a, b) / len + 0.45 * (in(a, a + head) / head - in(a - 500, a) / 500.0);
    }
};

static Cue moved(const Cue &c, double ratio, ms_t shift) {
    return {ms_t(std::llround(c.t0 * ratio)) + shift, ms_t(std::llround(c.t1 * ratio)) + shift, c.text};
}

SyncResult sync_subtitles(const std::vector<Cue> &all, const std::vector<Span> &speech, ms_t duration) {
    SyncResult r;
    std::vector<Cue> cues;      // sound descriptions say nothing about speech
    for (auto &c : all) {
        std::string t = trim(c.text);
        bool effect = !t.empty() && (t[0] == '[' || t[0] == '(') && (t.back() == ']' || t.back() == ')');
        if (!effect && c.t1 - c.t0 < 15000) cues.push_back(c);
    }
    if (cues.size() < 12 || speech.size() < 12 || duration < 60000) return r;
    size_t bins = duration / BIN + 1;
    auto ref = activity(speech, bins);

    // 1. speed and main offset
    static const double F[] = {1, 25 / (24000 / 1001.0), (24000 / 1001.0) / 25, 25 / 24.0, 24 / 25.0, 1.001, 1 / 1.001,
                               (30000 / 1001.0) / 25, 25 / (30000 / 1001.0)};
    ms_t range = std::clamp<ms_t>(duration / 3, 30000, 600000);
    double best = 0;
    std::vector<Peak> main;
    for (double f : F) {
        std::vector<Span> s;
        for (auto &c : cues) s.push_back({ms_t(c.t0 * f), ms_t(c.t1 * f)});
        size_t n = std::max<ms_t>(1, std::min<ms_t>(s.back().b, duration * 3 / 2)) / BIN + 1;
        auto p = correlate(ref, activity(s, n), range, 6);
        // Another speed must be clearly better: it is the rarer fault.
        if (!p.empty() && p[0].score > best * (f == 1 ? 1 : 1.12) + (f == 1 ? 0 : 0.01)) {
            best = p[0].score;
            r.ratio = f;
            main = p;
        }
    }
    if (main.empty()) return r;

    // 2. offsets that occur in parts of the movie
    std::vector<ms_t> cand = {0};
    auto add = [&](ms_t s) {
        for (ms_t c : cand) if (std::llabs(c - s) < 60) return;
        cand.push_back(s);
    };
    add(main[0].shift);
    const size_t W = 45;
    for (size_t i = 0; i < cues.size(); i += W / 3) {
        size_t e = std::min(cues.size(), i + W);
        if (e - i < 15) break;
        std::vector<Span> s;
        ms_t base = ms_t(cues[i].t0 * r.ratio) - 1000;
        for (size_t k = i; k < e; k++) s.push_back({ms_t(cues[k].t0 * r.ratio) - base, ms_t(cues[k].t1 * r.ratio) - base});
        ms_t len = s.back().b + 1000, lo = std::max<ms_t>(0, base + main[0].shift - 90000), hi = std::min(duration, base + main[0].shift + len + 90000);
        if (hi - lo < 10000) continue;
        std::vector<float> part(ref.begin() + lo / BIN, ref.begin() + std::min<ms_t>(ref.size(), hi / BIN));
        for (auto &p : correlate(part, activity(s, len / BIN + 1), hi - lo, 1))
            if (p.score > 0.25) add(p.shift + lo - base);
    }

    // 3. one offset per line
    Speech1 sp(speech, duration);
    size_t n = cues.size(), K = cand.size();
    const double CHANGE = 6.0;
    std::vector<std::vector<int>> from(n, std::vector<int>(K));
    std::vector<double> v(K), nv(K);
    for (size_t i = 0; i < n; i++) {
        size_t top = std::max_element(v.begin(), v.end()) - v.begin();
        for (size_t k = 0; k < K; k++) {
            bool jump = i && v[top] - CHANGE > v[k];
            from[i][k] = jump ? top : k;
            Cue c = moved(cues[i], r.ratio, cand[k]);
            nv[k] = (i ? (jump ? v[top] - CHANGE : v[k]) : 0) + sp.line(c.t0, c.t1);
        }
        v = nv;
    }
    std::vector<int> pick(n);
    size_t k = std::max_element(v.begin(), v.end()) - v.begin();
    for (size_t i = n; i-- > 0;) { pick[i] = k; k = from[i][k]; }

    // 4. fine-tune each stretch
    struct Part { ms_t from; ms_t shift; size_t lines; };
    std::vector<Part> parts;
    for (size_t i = 0; i < n;) {
        size_t e = i;
        while (e < n && pick[e] == pick[i]) e++;
        ms_t base = cand[pick[i]], bs = base;
        double top = -1e18;
        for (ms_t d = -700; d <= 700; d += 10) {
            double s = 0;
            for (size_t q = i; q < e; q++) { Cue c = moved(cues[q], r.ratio, base + d); s += sp.line(c.t0, c.t1); }
            s -= std::llabs(d) * 1e-6;
            if (s > top) { top = s; bs = base + d; }
        }
        parts.push_back({cues[i].t0, bs, e - i});
        i = e;
    }

    // verdict
    std::vector<ms_t> moves;
    double before = 0, after = 0;
    size_t p = 0;
    for (auto &c : cues) {
        while (p + 1 < parts.size() && c.t0 >= parts[p + 1].from) p++;
        Cue m = moved(c, r.ratio, parts[p].shift);
        before += sp.line(c.t0, c.t1);
        after += sp.line(m.t0, m.t1);
        moves.push_back(m.t0 - c.t0);
    }
    r.before = before / n;
    r.after = after / n;
    r.parts = parts.size();
    std::vector<ms_t> mag;
    for (ms_t m : moves) mag.push_back(std::llabs(m));
    std::nth_element(mag.begin(), mag.begin() + mag.size() / 2, mag.end());
    ms_t typical = mag[mag.size() / 2];
    size_t off = 0;
    for (ms_t m : moves) off += std::llabs(m) > 350;
    std::nth_element(moves.begin(), moves.begin() + moves.size() / 2, moves.end());
    r.shift = moves[moves.size() / 2];
    r.confident = r.after > 0.38 && main[0].prominence > 5 && (parts.size() < 2 || n / parts.size() >= 12);
    r.needed = r.confident && r.after > r.before + 0.04 && (typical > 250 || off * 8 > n);

    p = 0;
    for (auto &c : all) {
        while (p + 1 < parts.size() && c.t0 >= parts[p + 1].from) p++;
        Cue m = moved(c, r.ratio, parts[p].shift);
        if (m.t1 <= 0 || m.t0 > duration + 5000) continue;
        m.t0 = std::max<ms_t>(0, m.t0);
        r.cues.push_back(m);
    }
    // Lines around a change of offset must not run backwards or overlap.
    std::stable_sort(r.cues.begin(), r.cues.end(), [](const Cue &a, const Cue &b) { return a.t0 < b.t0; });
    return r;
}

std::string SyncResult::describe() const {
    char b[128];
    if (ratio != 1) return "it ran at the wrong speed";
    if (parts > 1) { snprintf(b, sizeof b, "it was off by different amounts in %d places", parts); return b; }
    snprintf(b, sizeof b, "it was %.1f s %s", std::llabs(shift) / 1000.0, shift < 0 ? "late" : "early");
    return b;
}
