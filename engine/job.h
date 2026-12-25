#pragma once
#include "media.h"
#include "speech.h"
#include "sync.h"
#include "translate.h"
#include <condition_variable>
#include <map>
#include <thread>

enum Kind { ENGLISH = 0, SPOKEN = 1 };

struct FixTrack { int index; std::string name, lang, note; std::vector<Cue> cues; };

// Everything about one audio track of one movie: decoding, speech detection,
// transcription, translation, repair of its subtitles, and the disk cache.
class Job {
public:
    Job(const Config &c, Speech &s, Translator &t, std::string path, int audio);
    ~Job();

    void set_playhead(ms_t t);
    void want(bool english, bool spoken);
    void add_subtitle(const std::string &path);

    // Snapshot for clients; `rev` grows with every change.
    struct View {
        uint64_t rev = 0;
        bool probed = false;            // the file can be read
        bool known = false;             // and its spoken language is known
        std::string lang;
        bool complete[2] = {false, false};
        double progress = 0;
        bool subs_checked = false;
        std::string error;
    };
    View view();
    // Cues of all utterances finished after `since` for this kind.
    std::vector<Cue> cues(Kind k, uint64_t since, uint64_t &upto);
    std::vector<Cue> all_cues(Kind k);
    std::vector<FixTrack> fixes();
    std::string status(Kind k, ms_t at);        // "" when there is nothing to wait for
    const MediaInfo &media() const { return media_; }
    const std::string path;
    const int audio;

private:
    struct Chunk {
        int64_t a, b;                           // samples
        std::vector<int16_t> pcm;
        enum { Waiting, Busy, Done } state = Waiting;
        std::vector<Utterance> utts;
        uint64_t rev[2] = {0, 0};               // when each kind was finished
    };
    typedef std::map<int64_t, std::shared_ptr<Chunk>> Chunks;

    void decode_loop();
    bool decode_run(int64_t from, int64_t until);
    void text_loop();
    void asr_loop();
    void mt_loop();
    void sync_loop();
    void detect_language();
    void bump() { rev_++; cv_.notify_all(); }
    void cover(int64_t a, int64_t b);
    bool covered(int64_t s, int64_t *gap_end = nullptr);
    std::pair<int64_t, int64_t> next_gap();
    bool english_done(const Chunk &c) const;
    std::vector<Cue> chunk_cues(const Chunk &c, Kind k, int64_t next_start);
    bool pregenerate() const;
    void load_cache();
    void save_cache();

    const Config cfg_;
    Speech &speech_;
    Translator &mt_;
    MediaInfo media_;
    std::string lang_, error_, cache_file_;
    std::mutex m_;
    std::condition_variable cv_;
    std::atomic<bool> quit_{false};
    std::atomic<int64_t> head_{0};              // playhead in samples
    std::atomic<bool> want_[2] = {{false}, {false}};
    int64_t total_ = 0;                         // samples; grows if the header lied
    bool probed_ = false, eof_known_ = false, decoded_all_ = false;
    std::map<int64_t, int64_t> cover_;          // decoded: start -> end
    std::map<int64_t, int64_t> speech_spans_;   // samples, from the detector
    Chunks chunks_;
    int64_t open_from_ = -1;                    // speech heard but not yet cut
    std::vector<std::string> sub_files_;
    size_t subs_done_ = 0;
    bool embedded_done_ = false;
    std::atomic<bool> has_subs_{false};
    std::vector<FixTrack> fixes_;
    uint64_t rev_ = 1;
    bool dirty_ = false;
    double saved_ = 0;
    std::atomic<bool> mt_down_{false};
    int checked_ = -1;                          // subtitle files compared so far
    std::thread main_;
};
