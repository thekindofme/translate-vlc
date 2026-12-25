#pragma once
#include "cues.h"
struct Span { ms_t a, b; };
struct SyncResult {
    bool confident = false;      // the match with the speech is clear
    bool needed = false;         // and the subtitles are noticeably off
    double ratio = 1;            // speed correction
    ms_t shift = 0;              // typical correction
    int parts = 1;               // stretches with their own offset
    double before = 0, after = 0;
    std::vector<Cue> cues;
    std::string describe() const;
};
SyncResult sync_subtitles(const std::vector<Cue> &cues, const std::vector<Span> &speech, ms_t duration);
