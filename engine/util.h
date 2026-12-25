#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <sys/types.h>

using ms_t = int64_t;

void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
double now_s();
std::string env(const char *name, const std::string &fallback = "");
std::string trim(const std::string &s);
std::vector<std::string> split(const std::string &s, char sep);
bool exists(const std::string &path);
bool make_dirs(const std::string &path);
bool read_file(const std::string &path, std::string &out, size_t limit = size_t(-1));
bool write_file_atomic(const std::string &path, const std::string &data);

// UTF-8
std::vector<uint32_t> decode_utf8(const std::string &s);
std::string encode_utf8(const std::vector<uint32_t> &cps, size_t a = 0, size_t b = size_t(-1));
bool valid_utf8(const std::string &s);
bool is_wide(uint32_t cp);                 // CJK and other full-width text
double text_width(const std::string &s);   // in Latin-character widths

// Settings: ~/.config/translate-vlc/config, "key = value" lines
// Threads for model code. Its threads wait for each other in busy loops, so on a
// loaded computer more of them is much slower, not faster.
int calm_threads(int most);

struct Config {
    std::string models_dir, runtime_dir, cache_dir;
    std::string pregenerate = "auto";   // auto | always | never
    std::string quality = "auto";       // auto | best | light
    std::string device = "auto";        // auto | cpu
    int idle_exit_s = 180;
    int threads = 0;
    static Config load();
};

// A child process whose stdout we read. It dies with us.
class Child {
public:
    ~Child() { stop(); }
    bool start(const std::vector<std::string> &argv, bool background, bool want_stdout,
               const std::string &stderr_path = "");
    ssize_t read(void *buf, size_t n);  // blocking, 0 at the end
    int wait();                         // exit code, -1 when killed
    bool running();
    void stop();
    int fd() const { return fd_; }
private:
    pid_t pid_ = -1;
    int fd_ = -1;
};
bool run_capture(const std::vector<std::string> &argv, std::string &out);
