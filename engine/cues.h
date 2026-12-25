#pragma once
#include "util.h"

struct Word { ms_t t0, t1; std::string text; };
struct Cue { ms_t t0, t1; std::string text; };

// One sentence-like stretch of speech. The unit of translation.
struct Utterance {
    ms_t t0 = 0, t1 = 0;
    std::string text, english;
    std::vector<Word> words;
    enum { None, Busy, Done } mt = None;
};

std::vector<Utterance> build_utterances(std::vector<Word> words, const std::string &lang);
// Readable cues for a stretch of speech. `limit` is when the next one starts.
std::vector<Cue> cues_from_words(const Utterance &u, const std::string &lang, ms_t limit);
std::vector<Cue> cues_from_text(const std::string &text, ms_t t0, ms_t t1, ms_t limit);
std::string wrap_lines(const std::string &text);

std::vector<Cue> parse_srt(const std::string &data);
std::string to_srt(const std::vector<Cue> &cues);
std::string to_utf8(const std::string &raw, const std::string &lang_hint);
