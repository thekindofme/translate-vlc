#pragma once
#include "cues.h"
struct AudioStream { std::string lang, layout; int channels = 0; };
struct SubStream { std::string codec, lang, title; bool text = false; };
struct MediaInfo {
    bool ok = false, video = false;
    ms_t duration = 0;
    std::vector<AudioStream> audio;
    std::vector<SubStream> subs;
};
MediaInfo probe(const std::string &path);
// Starts ffmpeg: 16 kHz mono s16le on stdout, where sample 0 is exactly `from`.
bool open_audio(Child &c, const std::string &path, const MediaInfo &m, int index, ms_t from, ms_t length = 0);
std::vector<std::vector<Cue>> read_embedded(const std::string &movie, const std::vector<int> &streams);
std::vector<Cue> read_subtitles(const std::string &file, const std::string &lang_hint);
std::string fingerprint(const std::string &path);
