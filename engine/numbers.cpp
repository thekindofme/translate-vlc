#include "lang.h"
#include "util.h"
#include <cstring>
#include <map>
#include <sstream>

// The Indian speech model spells numbers out, and translators then mix up
// Hindi's hundred irregular number words ("1963" came back as "1936").
// Writing them as digits first avoids that.
static const char *const HINDI =
    "शून्य एक दो तीन चार पांच छह सात आठ नौ दस ग्यारह बारह तेरह चौदह पंद्रह सोलह सत्रह अठारह उन्नीस "
    "बीस इक्कीस बाईस तेईस चौबीस पच्चीस छब्बीस सत्ताईस अट्ठाईस उनतीस तीस इकतीस बत्तीस तैंतीस चौंतीस पैंतीस छत्तीस सैंतीस अड़तीस उनतालीस "
    "चालीस इकतालीस बयालीस तैंतालीस चौवालीस पैंतालीस छियालीस सैंतालीस अड़तालीस उनचास पचास इक्यावन बावन तिरपन चौवन पचपन छप्पन सत्तावन अट्ठावन उनसठ "
    "साठ इकसठ बासठ तिरसठ चौंसठ पैंसठ छियासठ सड़सठ अड़सठ उनहत्तर सत्तर इकहत्तर बहत्तर तिहत्तर चौहत्तर पचहत्तर छिहत्तर सतहत्तर अठहत्तर उन्यासी "
    "अस्सी इक्यासी बयासी तिरासी चौरासी पचासी छियासी सत्तासी अट्ठासी नवासी नब्बे इक्यानवे बानवे तिरानवे चौरानवे पचानवे छियानवे सत्तानवे अट्ठानवे निन्यानवे";
static const struct { const char *word; int n; } ALSO[] = {
    {"पाँच", 5}, {"छः", 6}, {"छे", 6}, {"पन्द्रह", 15}, {"सतरह", 17}, {"अट्ठारह", 18}, {"उन्तीस", 29}, {"इकत्तीस", 31}, {"चवालीस", 44},
    {"चौहत्तर", 74}, {"उनासी", 79}, {"सड़सठ", 67}, {"छाछठ", 66}, {"तिरेसठ", 63}, {"चौसठ", 64}, {"पैसठ", 65}, {"निन्यानबे", 99},
    {"इक्यानबे", 91}, {"बानबे", 92}, {"तिरानबे", 93}, {"चौरानबे", 94}, {"पचानबे", 95}, {"छियानबे", 96}, {"सत्तानबे", 97}, {"अट्ठानबे", 98}, {"अठानवे", 98}};

// One spelling for letters with a dot below, which come composed or not.
static std::string plain(const std::string &w) {
    std::vector<uint32_t> o;
    for (uint32_t c : decode_utf8(w)) {
        if (c == 0x93C) continue;
        if (c == 0x95C) c = 0x921;
        if (c == 0x95D) c = 0x922;
        if (c == 0x95B) c = 0x91C;
        o.push_back(c);
    }
    return encode_utf8(o);
}

std::string digits_for_translation(const std::string &text, const std::string &lang) {
    if (lang != "hi") return text;
    static const std::map<std::string, long> units = [] {
        std::map<std::string, long> m;
        std::istringstream in(HINDI);
        std::string w;
        for (long n = 0; in >> w; n++) m[plain(w)] = n;
        for (auto &a : ALSO) m[plain(a.word)] = a.n;
        return m;
    }();
    static const std::map<std::string, long> scales = {{plain("सौ"), 100}, {plain("हजार"), 1000}, {plain("लाख"), 100000}, {plain("करोड़"), 10000000}};
    std::vector<std::string> w;
    std::istringstream in(text);
    for (std::string s; in >> s;) w.push_back(s);
    std::string out;
    for (size_t i = 0; i < w.size();) {
        long long total = 0, cur = 0;
        size_t k = i;
        bool open = true, good = true;      // open: a unit may follow
        for (; k < w.size(); k++) {
            std::string p = plain(w[k]);
            auto u = units.find(p);
            auto s = scales.find(p);
            if (u != units.end()) {
                if (!open) good = false;    // read out digit by digit
                cur += u->second;
                open = false;
            } else if (s != scales.end()) {
                if (k == i) break;          // "सौ लोग" alone reads fine as it is
                if (s->second == 100) cur *= 100;
                else { total += cur * s->second; cur = 0; }
                open = true;
            } else
                break;
        }
        total += cur;
        // Small ones stay: "दो" is also "give", "एक" is also "a".
        if (k > i && good && total >= 11) {
            out += (out.empty() ? "" : " ") + std::to_string(total);
            i = k;
        } else
            for (size_t e = std::max(k, i + 1); i < e; i++) out += (out.empty() ? "" : " ") + w[i];
    }
    return out;
}
