#include "job.h"
#include "lang.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <list>
#include <poll.h>
#include <set>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static std::atomic<bool> g_stop{false};

static std::string escape(const std::string &s) {
    std::string o;
    for (char c : s) {
        if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (c == '\\') o += "\\\\";
        else if (c != '\r') o += c;
    }
    return o;
}
static std::string unescape(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) { i++; o += s[i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i]; }
        else o += s[i];
    }
    return o;
}

/*** One VLC window ***/
struct Client {
    int fd;
    std::string in, out;
    std::string path;
    std::vector<std::string> subs;
    int audio = -1;
    ms_t pos = 0;
    int selected = -1;
    std::set<std::string> repaired;
    std::shared_ptr<Job> job;
    std::set<int> tracks;                       // announced
    std::map<int, uint64_t> sent;               // track -> revision
    std::map<int, std::string> status;
    size_t fixes = 0;
    double opened = 0;
    bool dead = false;

    void line(const std::string &s) { out += s + "\n"; }
};
// Track ids: 0 English, then spoken languages by audio track, then repaired ones.
static const int SPOKEN_BASE = 10, FIX_BASE = 1000;

class Server {
public:
    explicit Server(const Config &c) : cfg_(c), speech_(c), mt_(c) {}
    int run(std::vector<int> listeners);
private:
    std::shared_ptr<Job> job_for(const std::string &path, int audio);
    void release(std::shared_ptr<Job> &j);
    void handle(Client &c, const std::string &line);
    void update(Client &c);
    Config cfg_;
    Speech speech_;
    Translator mt_;
    std::map<std::string, std::weak_ptr<Job>> jobs_;
    std::list<Client> clients_;
    std::vector<std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>> closing_;
};

std::shared_ptr<Job> Server::job_for(const std::string &path, int audio) {
    std::string key = std::to_string(audio) + ":" + path;
    auto j = jobs_[key].lock();
    if (!j) jobs_[key] = j = std::make_shared<Job>(cfg_, speech_, mt_, path, audio);
    return j;
}

// Ending a job waits for its threads. Never do that on the thread that serves VLC.
void Server::release(std::shared_ptr<Job> &j) {
    if (!j) return;
    if (j.use_count() == 1) {
        auto done = std::make_shared<std::atomic<bool>>(false);
        closing_.emplace_back(std::thread([job = std::move(j), done]() mutable { job.reset(); *done = true; }), done);
    }
    j.reset();
}

void Server::handle(Client &c, const std::string &line) {
    auto f = split(line, '\t');
    std::string v = f.size() > 1 ? unescape(f[1]) : "";
    if (f[0] == "OPEN") {
        if (v.empty() || v[0] != '/') return;
        c.path = v;
        c.opened = now_s();
        logf("opened %s", v.substr(v.rfind('/') + 1).c_str());
    } else if (f[0] == "AUDIO") {
        int a = atoi(v.c_str());
        if (a == c.audio || a < 0 || c.path.empty()) return;
        release(c.job);
        c.audio = a;
        if (c.tracks.count(0)) c.line("CLEAR\t0");
        c.sent[0] = c.sent[SPOKEN_BASE + a] = 0;
        if (c.tracks.count(SPOKEN_BASE + a)) c.line("CLEAR\t" + std::to_string(SPOKEN_BASE + a));
        c.fixes = 0;
        c.job = job_for(c.path, a);
        c.job->set_playhead(c.pos);
        for (auto &s : c.subs) c.job->add_subtitle(s);
    } else if (f[0] == "SUB") {
        c.subs.push_back(v);
        if (c.job) c.job->add_subtitle(v);
    } else if (f[0] == "POS") {
        c.pos = atoll(v.c_str());
        if (c.job) c.job->set_playhead(c.pos);
    } else if (f[0] == "SELECT")
        c.selected = atoi(v.c_str());
}

void Server::update(Client &c) {
    if (!c.job) return;
    // Track 0 is English for whatever audio plays. Each audio track also gets
    // one in its own language.
    const int spoken = SPOKEN_BASE + c.audio;
    c.job->want(c.selected == 0, c.selected == spoken);
    auto v = c.job->view();
    if (v.probed && c.job->media().video) {
        std::vector<std::pair<Kind, int>> tracks;
        if (mt_.available()) tracks.push_back({ENGLISH, 0});
        if (v.known && (v.lang != "en" || !mt_.available())) tracks.push_back({SPOKEN, spoken});
        for (auto &t : tracks) {
            const std::string id = std::to_string(t.second);
            if (c.tracks.insert(t.second).second)
                c.line("TRACK\t" + id + "\t" + (t.first == ENGLISH ? "en" : v.lang) + "\t" + escape("AI " + (t.first == ENGLISH ? "English" : lang_name(v.lang))));
            uint64_t upto;
            for (auto &q : c.job->cues(t.first, c.sent[t.second], upto))
                c.line("CUE\t" + id + "\t0\t" + std::to_string(q.t0) + "\t" + std::to_string(q.t1) + "\t" + escape(q.text));
            c.sent[t.second] = upto;
            std::string st = c.selected == t.second ? c.job->status(t.first, c.pos) : "";
            if (st != c.status[t.second]) {
                c.status[t.second] = st;
                c.line("STATUS\t" + id + "\t" + escape(st));
            }
        }
    }
    auto fixes = c.job->fixes();
    for (; c.fixes < fixes.size(); c.fixes++) {
        auto &x = fixes[c.fixes];
        if (!c.repaired.insert(x.name).second) continue;     // done with another audio track
        std::string id = std::to_string(FIX_BASE + c.audio * 100 + c.fixes);
        c.line("TRACK\t" + id + "\t" + x.lang + "\t" + escape(x.name));
        for (auto &q : x.cues)
            c.line("CUE\t" + id + "\t0\t" + std::to_string(q.t0) + "\t" + std::to_string(q.t1) + "\t" + escape(q.text));
        c.line("FIX\t" + id + "\t" + std::to_string(x.index) + "\t" + escape(x.note));
    }
}

int Server::run(std::vector<int> listeners) {
    double last_client = now_s(), last_update = 0;
    logf("ready, models in %s", cfg_.models_dir.c_str());
    while (!g_stop) {
        std::vector<pollfd> p;
        for (int l : listeners) p.push_back({l, POLLIN, 0});
        for (auto &c : clients_) p.push_back({c.fd, short(POLLIN | (c.out.empty() ? 0 : POLLOUT)), 0});
        poll(p.data(), p.size(), clients_.empty() ? 1000 : 100);
        size_t i = listeners.size();
        for (auto &c : clients_) {
            short r = p[i++].revents;
            if (r & (POLLIN | POLLHUP | POLLERR)) {
                char buf[16384];
                ssize_t n = recv(c.fd, buf, sizeof buf, MSG_DONTWAIT);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) c.dead = true;
                if (n > 0) c.in.append(buf, n);
                size_t nl;
                while ((nl = c.in.find('\n')) != std::string::npos) {
                    handle(c, c.in.substr(0, nl));
                    c.in.erase(0, nl + 1);
                }
                if (c.in.size() > 1 << 20) c.dead = true;
            }
        }
        if (now_s() - last_update > 0.09) {
            last_update = now_s();
            for (auto &c : clients_) if (!c.dead) update(c);
        }
        for (auto &c : clients_)
            if (!c.dead && !c.out.empty()) {
                ssize_t n = send(c.fd, c.out.data(), c.out.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
                if (n > 0) c.out.erase(0, n);
                else if (n < 0 && errno != EAGAIN && errno != EINTR) c.dead = true;
            }
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (!it->dead) { ++it; continue; }
            logf("VLC closed the movie");
            close(it->fd);
            release(it->job);
            it = clients_.erase(it);
        }
        for (size_t k = 0; k < listeners.size(); k++)
            if (p[k].revents & POLLIN) {
                int fd = accept4(listeners[k], nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (fd >= 0 && clients_.size() < 16) { clients_.emplace_back(); clients_.back().fd = fd; }
                else if (fd >= 0) close(fd);
            }
        for (auto it = closing_.begin(); it != closing_.end();) {
            if (*it->second) { it->first.join(); it = closing_.erase(it); } else ++it;
        }
        if (!clients_.empty()) last_client = now_s();
        speech_.unload_if_idle(clients_.empty() ? 20 : 60);     // give the GPU back
        mt_.stop_if_idle(clients_.empty() ? 20 : 60);
        if (clients_.empty() && closing_.empty() && now_s() - last_client > cfg_.idle_exit_s) { logf("idle, exiting"); break; }
    }
    for (auto &c : clients_) { close(c.fd); release(c.job); }
    for (auto &c : closing_) c.first.join();
    return 0;
}

static int listen_on(const std::string &path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return -1;
    strcpy(a.sun_path, path.c_str());
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(path.c_str());
    mode_t old = umask(0177);
    int r = bind(fd, (sockaddr *)&a, sizeof a) || listen(fd, 8);
    umask(old);
    if (r) { logf("cannot listen on %s: %s", path.c_str(), strerror(errno)); close(fd); return -1; }
    return fd;
}

// Oldest results go first once the cache holds more than 300 movies.
static void prune_cache(const std::string &dir) {
    std::vector<std::pair<time_t, std::string>> f;
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d)) {
            std::string n = e->d_name, p = dir + "/" + n;
            struct stat st;
            if (n.size() > 5 && n.substr(n.size() - 5) == ".json" && !stat(p.c_str(), &st)) f.push_back({st.st_mtime, p});
            if (n.rfind("mt-", 0) == 0) unlink(p.c_str());
        }
        closedir(d);
    }
    std::sort(f.begin(), f.end());
    for (size_t i = 0; i + 300 < f.size(); i++) unlink(f[i].second.c_str());
}

static int serve(const Config &cfg, const std::vector<std::string> &args) {
    std::vector<int> fds;
    int n = atoi(env("LISTEN_FDS", "0").c_str());
    if (n > 0 && atoi(env("LISTEN_PID", "0").c_str()) == getpid())      // started by systemd
        for (int i = 0; i < n; i++) { fcntl(3 + i, F_SETFD, FD_CLOEXEC); fcntl(3 + i, F_SETFL, O_NONBLOCK); fds.push_back(3 + i); }
    unsetenv("LISTEN_FDS");
    unsetenv("LISTEN_PID");
    for (auto &a : args) { int fd = listen_on(a); if (fd >= 0) fds.push_back(fd); }
    if (fds.empty()) { fprintf(stderr, "usage: translate-vlc serve SOCKET...\n"); return 2; }
    prune_cache(cfg.cache_dir);
    return Server(cfg).run(fds);
}

/*** Command line ***/
static std::string absolute(const std::string &p) {
    char *r = realpath(p.c_str(), nullptr);
    std::string s = r ? r : "";
    free(r);
    return s;
}

static int generate(const Config &cfg, const std::string &movie, int audio, const std::string &out) {
    Speech speech(cfg);
    Translator mt(cfg);
    Job job(cfg, speech, mt, movie, audio);
    job.want(true, true);
    double t = now_s();
    Job::View v;
    for (;; usleep(200000)) {
        v = job.view();
        if (!v.error.empty()) { fprintf(stderr, "%s\n", v.error.c_str()); return 1; }
        if (g_stop) return 130;
        bool english = v.lang == "en" || !mt.available() || v.complete[ENGLISH];
        if (v.known && v.complete[SPOKEN] && english) break;
    }
    std::string base = out.empty() ? movie.substr(0, movie.rfind('.')) : out;
    for (Kind k : {SPOKEN, ENGLISH}) {
        if (k == ENGLISH && (v.lang == "en" || !mt.available())) continue;
        std::string f = base + (k == ENGLISH ? ".en" : "." + v.lang) + ".ai.srt";
        if (!write_file_atomic(f, to_srt(job.all_cues(k)))) { fprintf(stderr, "cannot write %s\n", f.c_str()); return 1; }
        printf("%s\n", f.c_str());
    }
    fprintf(stderr, "done in %.1f s\n", now_s() - t);
    return 0;
}

static int sync(const Config &cfg, const std::string &movie, const std::string &subs, int audio, const std::string &out) {
    Config c = cfg;
    c.pregenerate = "never";
    Speech speech(c);
    Translator mt(c);
    Job job(c, speech, mt, movie, audio);
    job.add_subtitle(subs);
    for (;; usleep(100000)) {
        auto v = job.view();
        if (!v.error.empty()) { fprintf(stderr, "%s\n", v.error.c_str()); return 1; }
        if (g_stop) return 130;
        if (v.subs_checked) break;
    }
    int index = job.media().subs.size();
    for (auto &f : job.fixes())
        if (f.index == index) {
            std::string o = out.empty() ? subs.substr(0, subs.rfind('.')) + ".synced.srt" : out;
            if (!write_file_atomic(o, to_srt(f.cues))) return 1;
            fprintf(stderr, "%s\n", f.note.c_str());
            printf("%s\n", o.c_str());
            return 0;
        }
    fprintf(stderr, "Nothing changed: already in time, or no clear match with the sound.\n");
    return 0;
}

static int doctor(const Config &cfg) {
    int bad = 0;
    auto row = [&](bool ok, const std::string &what, const std::string &hint) {
        printf("%s %s%s\n", ok ? "ok     " : "MISSING", what.c_str(), ok ? "" : ("  -> " + hint).c_str());
        bad += !ok;
    };
    std::string o;
    row(run_capture({"ffmpeg", "-version"}, o), "ffmpeg", "sudo apt install ffmpeg");
    row(run_capture({"ffprobe", "-version"}, o), "ffprobe", "sudo apt install ffmpeg");
    for (auto m : {"silero-vad-v6.2-F32.gguf", "lang-id-voxlingua107-ecapa-Q8_0.gguf", "sravaani-1.5-Q8_0.gguf",
                   "cohere-transcribe-2.0-Q8_0.gguf", "cohere-transcribe-2.0-nano-Q8_0.gguf", "whisper-large-v3-turbo-Q8_0.gguf",
                   "Hy-MT3-1.8B-Q8_0.gguf", "Hy-MT3-7B-Q4_K_M.gguf"})
        row(exists(cfg.models_dir + "/" + m), m, "run install.sh again");
    row(Translator(cfg).available(), "translator", "run install.sh again");
    Speech s(cfg);
    uint64_t total = 0;
    std::string name;
    uint64_t free = Speech::gpu_free(&total, &name);
    if (total) printf("ok      GPU: %s, %lu of %lu MB free\n", name.c_str(), free >> 20, total >> 20);
    else printf("note    no usable GPU: subtitles will be slower and simpler\n");
    return bad ? 1 : 0;
}

// Runs every model once so that the graphics driver compiles and stores its
// programs now, not when the first movie waits for them.
static int warmup(const Config &cfg) {
    std::vector<std::vector<float>> clips;
    for (double s : {3.0, 6.0, 9.0, 12.0, 15.0, 18.0, 22.0, 26.0}) {
        std::vector<float> f(size_t(s * 16000));
        for (size_t i = 0; i < f.size(); i++) f[i] = 0.05f * std::sin(i * 0.05f) * std::sin(i * 0.0011f);
        clips.push_back(f);
    }
    std::atomic<bool> no{false};
    Speech first(cfg);      // finds the GPU
    std::thread translators([&] {
        for (auto q : {"best", "light"}) {
            Config c = cfg;
            c.quality = q;
            Translator mt(c);
            if (!mt.available()) return;
            std::vector<std::thread> t;     // several at once: batches use programs of their own
            for (int i = 0; i < Translator::SLOTS; i++)
                t.emplace_back([&, i] {
                    std::string out, line = "नमस्ते, आप कैसे हैं?";
                    for (int k = 0; k < 3; k++) { for (int n = 0; n < i; n++) line += " मैं ठीक हूँ, धन्यवाद."; mt.translate(line, "hi", {}, out, no); }
                });
            for (auto &x : t) x.join();
        }
    });
    first.detect({clips[1], clips[1]}, "");
    static const struct { const char *lang, *quality; } RUNS[] = {{"hi", "best"}, {"ja", "best"}, {"ja", "light"}, {"ru", "best"}};
    for (auto &r : RUNS) {
        Config c = cfg;
        c.quality = r.quality;
        Speech s(c);
        std::string e;
        auto stop = [] { return g_stop.load(); };
        for (auto &c1 : clips) s.run({c1}, r.lang, stop, e);        // the driver compiles per size
        for (size_t n : {size_t(2), size_t(8)}) s.run({clips.begin(), clips.begin() + n}, r.lang, stop, e);
    }
    translators.join();
    logf("warm-up done");
    return 0;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = [](int) { g_stop = true; };
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    if (getenv("TRANSLATE_VLC_DEBUG")) prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);     // let gdb attach
    Config cfg = Config::load();
    make_dirs(cfg.cache_dir);
    // Graphics drivers keep compiled GPU programs in one shared cache that other
    // programs push ours out of. Compiling them again takes up to a minute. The
    // translator needs its own: a second process finds the files locked.
    std::string gpu = env("TRANSLATE_VLC_GPU_CACHE", cfg.cache_dir + "/gpu");
    setenv("TRANSLATE_VLC_GPU_CACHE", gpu.c_str(), 1);
    make_dirs(gpu + "/translator");
    gpu += "/speech";
    make_dirs(gpu);
    setenv("__GL_SHADER_DISK_CACHE_PATH", gpu.c_str(), 1);
    setenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "1", 0);
    setenv("MESA_SHADER_CACHE_DIR", gpu.c_str(), 1);

    std::vector<std::string> pos;
    std::string out;
    int audio = 0;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--audio" && i + 1 < argc) audio = atoi(argv[++i]) - 1;
        else pos.push_back(a);
    }
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "serve") return serve(cfg, pos);
    if (cmd == "doctor") return doctor(cfg);
    if (cmd == "warmup") return warmup(cfg);
    if ((cmd == "generate" && pos.size() == 1) || (cmd == "sync" && pos.size() == 2)) {
        for (auto &p : pos) {
            std::string a = absolute(p);
            if (a.empty()) { fprintf(stderr, "no such file: %s\n", p.c_str()); return 1; }
            p = a;
        }
        return cmd == "sync" ? sync(cfg, pos[0], pos[1], audio, out) : generate(cfg, pos[0], audio, out);
    }
    fprintf(stderr,
            "translate-vlc: AI subtitles for VLC\n\n"
            "  translate-vlc generate MOVIE [--audio N] [-o NAME]   write subtitle files\n"
            "  translate-vlc sync MOVIE SUBTITLES [-o FILE]         repair subtitle timing\n"
            "  translate-vlc doctor                                 check the installation\n"
            "  translate-vlc serve SOCKET...                        used by VLC\n");
    return 2;
}
