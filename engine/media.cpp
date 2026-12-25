#include "media.h"
#include "lang.h"
#include "json.hpp"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
using nlohmann::json;

// "file:" keeps ffmpeg from reading a file name as a protocol or an option.
static std::string url(const std::string &p) { return "file:" + p; }

MediaInfo probe(const std::string &path) {
    MediaInfo m;
    std::string out;
    if (!run_capture({"ffprobe", "-v", "error", "-protocol_whitelist", "file", "-show_streams", "-show_format", "-of", "json", url(path)}, out))
        return m;
    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) return m;
    auto str = [](const json &o, const char *k) { return o.is_object() && o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string(); };
    m.duration = ms_t(atof(str(j.value("format", json::object()), "duration").c_str()) * 1000);
    for (auto &s : j.value("streams", json::array())) {
        std::string type = str(s, "codec_type");
        json tags = s.value("tags", json::object());
        if (type == "video") {
            if (!s.value("disposition", json::object()).value("attached_pic", 0)) m.video = true;
        } else if (type == "audio") {
            AudioStream a;
            a.lang = lang_code(str(tags, "language"));
            a.layout = str(s, "channel_layout");
            a.channels = s.value("channels", 0);
            m.audio.push_back(a);
        } else if (type == "subtitle") {
            SubStream b;
            b.codec = str(s, "codec_name");
            b.lang = lang_code(str(tags, "language"));
            b.title = str(tags, "title");
            for (auto t : {"subrip", "srt", "ass", "ssa", "webvtt", "mov_text", "text"}) b.text |= b.codec == t;
            m.subs.push_back(b);
        }
    }
    m.ok = true;
    return m;
}

bool open_audio(Child &c, const std::string &path, const MediaInfo &m, int index, ms_t from, ms_t length) {
    std::string layout = index < int(m.audio.size()) ? m.audio[index].layout : "", af;
    // In surround mixes speech sits in the centre: lean on it, away from music and effects.
    if (layout.rfind("5.1", 0) == 0 || layout.rfind("7.1", 0) == 0 || layout.rfind("5.0", 0) == 0)
        af = "pan=mono|c0=0.8*FC+0.1*FL+0.1*FR,";
    af += "aresample=16000:async=1:first_pts=0";
    char at[32];
    std::vector<std::string> a = {"ffmpeg", "-nostdin", "-v", "error", "-protocol_whitelist", "file,pipe"};
    if (from > 0) {
        snprintf(at, sizeof at, "%.3f", from / 1000.0);
        a.insert(a.end(), {"-ss", at});
    }
    a.insert(a.end(), {"-vn", "-sn", "-dn", "-i", url(path)});
    if (length > 0) {
        snprintf(at, sizeof at, "%.3f", length / 1000.0);
        a.insert(a.end(), {"-t", at});
    }
    a.insert(a.end(), {"-map", "0:a:" + std::to_string(index), "-af", af, "-ac", "1", "-ar", "16000", "-f", "s16le", "-"});
    return c.start(a, false, true);
}

static std::string clean(const std::string &s) {        // drop {\an8}-style codes ffmpeg leaves behind
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '{' && i + 1 < s.size() && s[i + 1] == '\\') {
            size_t e = s.find('}', i);
            if (e != std::string::npos) { i = e; continue; }
        }
        o += s[i];
    }
    return trim(o);
}

static std::vector<Cue> tidy(std::vector<Cue> v) {
    for (auto &c : v) c.text = clean(c.text);
    v.erase(std::remove_if(v.begin(), v.end(), [](const Cue &c) { return c.text.empty(); }), v.end());
    return v;
}

// All of them in one pass: each pass reads the whole movie from disk.
std::vector<std::vector<Cue>> read_embedded(const std::string &movie, const std::vector<int> &streams) {
    std::vector<std::vector<Cue>> all(streams.size());
    char dir[] = "/tmp/translate-vlc-XXXXXX";
    if (streams.empty() || !mkdtemp(dir)) return all;
    std::vector<std::string> cmd = {"ffmpeg", "-nostdin", "-v", "error", "-protocol_whitelist", "file,pipe", "-i", url(movie)};
    auto file = [&](size_t i) { return std::string(dir) + "/" + std::to_string(i) + ".srt"; };
    for (size_t i = 0; i < streams.size(); i++)
        cmd.insert(cmd.end(), {"-map", "0:s:" + std::to_string(streams[i]), "-f", "srt", file(i)});
    std::string out, text;
    run_capture(cmd, out);
    for (size_t i = 0; i < streams.size(); i++) {
        if (read_file(file(i), text)) all[i] = tidy(parse_srt(text));
        unlink(file(i).c_str());
    }
    rmdir(dir);
    return all;
}

std::vector<Cue> read_subtitles(const std::string &file, const std::string &lang) {
    struct stat st;
    std::string raw;
    if (stat(file.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_size > (20 << 20) || !read_file(file, raw)) return {};
    std::string text = to_utf8(raw, lang);
    size_t dot = file.rfind('.');
    std::string ext = dot == std::string::npos ? "" : file.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext == "srt" || ext == "txt") return tidy(parse_srt(text));
    if (ext != "ass" && ext != "ssa" && ext != "vtt") return {};
    // Other formats go through ffmpeg, as UTF-8 so that it need not guess.
    char tmp[] = "/tmp/translate-vlc-XXXXXX";
    int fd = mkstemp(tmp);
    if (fd < 0) return {};
    close(fd);
    std::string out;
    bool ok = write_file_atomic(tmp, text) &&
              run_capture({"ffmpeg", "-nostdin", "-v", "error", "-protocol_whitelist", "file,pipe", "-f",
                           ext == "vtt" ? "webvtt" : "ass", "-i", url(tmp), "-f", "srt", "-"}, out);
    unlink(tmp);
    return ok ? tidy(parse_srt(out)) : std::vector<Cue>();
}

std::string fingerprint(const std::string &path) {
    struct stat st;
    if (stat(path.c_str(), &st)) return "";
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const char *p, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)p[i]) * 1099511628211ull; };
    int64_t size = st.st_size;
    mix((const char *)&size, 8);
    std::ifstream f(path, std::ios::binary);
    std::vector<char> b(65536);
    for (int64_t at : {int64_t(0), size / 2, std::max<int64_t>(0, size - 65536)}) {
        f.clear();
        f.seekg(at);
        f.read(b.data(), b.size());
        mix(b.data(), f.gcount());
    }
    char out[32];
    snprintf(out, sizeof out, "%016llx", (unsigned long long)h);
    return out;
}
