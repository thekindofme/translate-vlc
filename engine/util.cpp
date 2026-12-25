#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include "util.h"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

void logf(const char *fmt, ...) {
    static std::mutex m;
    std::lock_guard<std::mutex> l(m);
    static const double t0 = now_s();
    fprintf(stderr, "[%8.2f] ", now_s() - t0);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

double now_s() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

std::string env(const char *name, const std::string &fallback) {
    const char *v = getenv(name);
    return v && *v ? v : fallback;
}

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t a = 0, b;
    while ((b = s.find(sep, a)) != std::string::npos) {
        out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    out.push_back(s.substr(a));
    return out;
}

bool exists(const std::string &p) { return access(p.c_str(), R_OK) == 0; }

bool make_dirs(const std::string &path) {
    for (size_t i = 1; i <= path.size(); i++)
        if (i == path.size() || path[i] == '/')
            if (mkdir(path.substr(0, i).c_str(), 0700) && errno != EEXIST) return false;
    return true;
}

bool read_file(const std::string &path, std::string &out, size_t limit) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.clear();
    char buf[65536];
    while (out.size() < limit && (f.read(buf, sizeof buf), f.gcount() > 0)) out.append(buf, f.gcount());
    return true;
}

bool write_file_atomic(const std::string &path, const std::string &data) {
    std::string tmp = path + ".tmp" + std::to_string(getpid());
    {
        std::ofstream f(tmp, std::ios::binary);
        f.write(data.data(), data.size());
        f.close();
        if (!f) { unlink(tmp.c_str()); return false; }
    }
    if (rename(tmp.c_str(), path.c_str())) { unlink(tmp.c_str()); return false; }
    return true;
}

static int seq_len(unsigned char c) {
    return c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
}

bool valid_utf8(const std::string &s) {
    for (size_t i = 0; i < s.size();) {
        int n = seq_len(s[i]);
        if (!n || i + n > s.size()) return false;
        for (int k = 1; k < n; k++)
            if ((s[i + k] & 0xC0) != 0x80) return false;
        i += n;
    }
    return true;
}

std::vector<uint32_t> decode_utf8(const std::string &s) {
    std::vector<uint32_t> out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int n = seq_len(c);
        if (!n || i + n > s.size()) { i++; continue; }
        uint32_t cp = n == 1 ? c : c & (0xFF >> (n + 1));
        for (int k = 1; k < n; k++) cp = cp << 6 | (s[i + k] & 0x3F);
        out.push_back(cp);
        i += n;
    }
    return out;
}

std::string encode_utf8(const std::vector<uint32_t> &v, size_t a, size_t b) {
    std::string s;
    for (size_t i = a; i < std::min(b, v.size()); i++) {
        uint32_t c = v[i];
        if (c < 0x80) s += char(c);
        else if (c < 0x800) { s += char(0xC0 | c >> 6); s += char(0x80 | (c & 63)); }
        else if (c < 0x10000) { s += char(0xE0 | c >> 12); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); }
        else { s += char(0xF0 | c >> 18); s += char(0x80 | (c >> 12 & 63)); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); }
    }
    return s;
}

bool is_wide(uint32_t c) {
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFF60) || (c >= 0x20000 && c <= 0x3FFFF);
}

static bool is_mark(uint32_t c) {   // zero-width signs of the Indic and Arabic scripts
    if (c >= 0x0300 && c <= 0x036F) return true;
    if (c >= 0x064B && c <= 0x065F) return true;
    if (c >= 0x0900 && c <= 0x0DFF) {
        uint32_t k = c & 0x7F;
        return k <= 0x02 || (k >= 0x3E && k <= 0x4D) || k == 0x3C;
    }
    return c == 0x200B || c == 0x200C || c == 0x200D;
}

double text_width(const std::string &s) {
    double w = 0;
    for (uint32_t c : decode_utf8(s)) w += is_wide(c) ? 2.1 : is_mark(c) ? 0.25 : 1;
    return w;
}

Config Config::load() {
    Config c;
    std::string home = env("HOME", "/tmp");
    std::string data = env("XDG_DATA_HOME", home + "/.local/share") + "/translate-vlc";
    c.models_dir = data + "/models";
    c.runtime_dir = data + "/runtime";
    c.cache_dir = env("XDG_CACHE_HOME", home + "/.cache") + "/translate-vlc";
    std::string text;
    if (read_file(env("XDG_CONFIG_HOME", home + "/.config") + "/translate-vlc/config", text))
        for (auto &line : split(text, '\n')) {
            std::string l = trim(line.substr(0, line.find('#')));
            size_t eq = l.find('=');
            if (eq == std::string::npos) continue;
            std::string k = trim(l.substr(0, eq)), v = trim(l.substr(eq + 1));
            if (k == "models_dir") c.models_dir = v;
            else if (k == "pregenerate") c.pregenerate = v;
            else if (k == "quality") c.quality = v;
            else if (k == "device") c.device = v;
            else if (k == "idle_exit_seconds") c.idle_exit_s = std::max(10, atoi(v.c_str()));
            else if (k == "threads") c.threads = atoi(v.c_str());
        }
    c.models_dir = env("TRANSLATE_VLC_MODELS", c.models_dir);
    c.runtime_dir = env("TRANSLATE_VLC_RUNTIME", c.runtime_dir);
    c.cache_dir = env("TRANSLATE_VLC_CACHE", c.cache_dir);
    c.quality = env("TRANSLATE_VLC_QUALITY", c.quality);
    c.device = env("TRANSLATE_VLC_DEVICE", c.device);
    c.pregenerate = env("TRANSLATE_VLC_PREGENERATE", c.pregenerate);
    if (c.threads <= 0) c.threads = std::min(6L, std::max(1L, sysconf(_SC_NPROCESSORS_ONLN) / 2));
    return c;
}

// Runs f on the one thread that forks, and waits for it.
static void forker(const std::function<void()> &f) {
    // Never destroyed: the thread still waits on them while the program exits.
    static std::mutex &m = *new std::mutex, &turn = *new std::mutex;
    static std::condition_variable &cv = *new std::condition_variable;
    static const std::function<void()> *job = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            std::unique_lock<std::mutex> l(m);
            for (;;) {
                cv.wait(l, [] { return job != nullptr; });
                (*job)();
                job = nullptr;
                cv.notify_all();
            }
        }).detach();
    });
    std::lock_guard<std::mutex> one(turn);
    std::unique_lock<std::mutex> l(m);
    job = &f;
    cv.notify_all();
    cv.wait(l, [] { return job == nullptr; });
}

bool Child::start(const std::vector<std::string> &argv, bool background, bool want_stdout,
                  const std::string &stderr_path) {
    stop();
    int p[2] = {-1, -1};
    if (want_stdout && pipe2(p, O_CLOEXEC)) return false;
    std::vector<char *> av;
    for (auto &a : argv) av.push_back(const_cast<char *>(a.c_str()));
    av.push_back(nullptr);
    pid_t parent = getpid(), pid = -1;
    // Linux kills the child when the *thread* that forked it ends, so all forks
    // happen on one thread that lives as long as the program.
    forker([&] {
    pid = fork();
    if (pid != 0) return;
    {     // the child: only async-signal-safe calls from here on
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        signal(SIGPIPE, SIG_DFL);
        if (background) {
            setpriority(PRIO_PROCESS, 0, 5);
            syscall(SYS_ioprio_set, 1, 0, 2 << 13 | 7);  // last in line for the disk
        }
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0);
        dup2(want_stdout ? p[1] : nul, 1);
        int err = stderr_path.empty() ? nul : open(stderr_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        dup2(err < 0 ? nul : err, 2);
        execvp(av[0], av.data());
        _exit(127);
    }
    });
    if (pid < 0) {
        if (want_stdout) { close(p[0]); close(p[1]); }
        return false;
    }
    if (want_stdout) {
        close(p[1]);
        fcntl(p[0], F_SETPIPE_SZ, 1 << 20);
    }
    pid_ = pid;
    fd_ = p[0];
    return true;
}

ssize_t Child::read(void *buf, size_t n) {
    ssize_t r;
    do r = ::read(fd_, buf, n); while (r < 0 && errno == EINTR);
    return r;
}

int Child::wait() {
    if (pid_ < 0) return -1;
    int st = 0;
    while (waitpid(pid_, &st, 0) < 0 && errno == EINTR) {}
    pid_ = -1;
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

bool Child::running() {
    if (pid_ < 0) return false;
    int st;
    if (waitpid(pid_, &st, WNOHANG) == pid_) { pid_ = -1; return false; }
    return true;
}

void Child::stop() {
    if (pid_ >= 0) {
        kill(pid_, SIGKILL);
        wait();
    }
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
}

bool run_capture(const std::vector<std::string> &argv, std::string &out) {
    Child c;
    if (!c.start(argv, false, true)) return false;
    char buf[65536];
    ssize_t n;
    out.clear();
    while ((n = c.read(buf, sizeof buf)) > 0) out.append(buf, n);
    return c.wait() == 0;
}

int calm_threads(int most) {
    double load[1] = {0};
    if (getloadavg(load, 1) != 1) return 1;
    int spare = int(sysconf(_SC_NPROCESSORS_ONLN) - load[0]);
    return std::max(1, std::min(most, spare));
}
