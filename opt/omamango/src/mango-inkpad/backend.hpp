#pragma once
#include "ink_math.hpp"
#include <cjson/cJSON.h>
#include <gio/gio.h>
#include <glib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace ink {

namespace fs = std::filesystem;

inline std::string home_dir() {
    const char* h = std::getenv("HOME");
    return h ? std::string(h) : "/root";
}

inline std::string ink_script() { return home_dir() + "/.config/omalauncher/inkpad/ink.py"; }
inline std::string ask_script() { return home_dir() + "/.config/omalauncher/inkpad/ask.py"; }
inline std::string owlfs_script() { return home_dir() + "/.config/omalauncher/kit/file-explorer/owl-fs.py"; }
inline std::string state_file() { return home_dir() + "/.local/state/inkpad/mango-state.json"; }
inline std::string exports_file() { return home_dir() + "/.local/state/inkpad/exports.json"; }
inline std::string result_file() { return home_dir() + "/.cache/inkpad/result.json"; }
inline std::string ask_file() { return home_dir() + "/.cache/inkpad/ask.json"; }
inline std::string picked_file() { return home_dir() + "/.cache/owl-fs/picked.json"; }

inline bool ends_with_ci(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower((unsigned char)s[off + i]) != std::tolower((unsigned char)suffix[i])) return false;
    }
    return true;
}

inline std::string base_name_clean(const std::string& path) {
    std::string n = fs::path(path).filename().string();
    if (ends_with_ci(n, ".ink.json")) n.resize(n.size() - 9);
    else if (ends_with_ci(n, ".pdf")) n.resize(n.size() - 4);
    return n;
}

inline std::string short_dir_label(const std::string& path) {
    std::string s = path;
    const std::string sd = "/sdcard/Documents/";
    if (s.rfind(sd, 0) == 0) s = s.substr(sd.size());
    std::string h = home_dir() + "/";
    if (s.rfind(h, 0) == 0) s = "~/" + s.substr(h.size());
    return s;
}

inline std::string read_file_str(const std::string& path) {
    std::ifstream f(path);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

inline bool write_file_atomic(const std::string& path, const std::string& content) {
    try {
        fs::create_directories(fs::path(path).parent_path());
        std::string tmp = path + ".tmp";
        std::ofstream f(tmp);
        if (!f) return false;
        f << content;
        f.close();
        fs::rename(tmp, path);
        return true;
    } catch (...) {
        return false;
    }
}

inline std::string json_str(cJSON* obj, const char* key, const std::string& def = "") {
    if (!obj) return def;
    cJSON* it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (cJSON_IsString(it) && it->valuestring) ? std::string(it->valuestring) : def;
}

inline double json_num(cJSON* obj, const char* key, double def = 0.0) {
    if (!obj) return def;
    cJSON* it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(it) ? it->valuedouble : def;
}

inline bool json_bool(cJSON* obj, const char* key, bool def = false) {
    if (!obj) return def;
    cJSON* it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsBool(it) ? cJSON_IsTrue(it) : def;
}

struct Tab {
    std::string kind;  // "pad" | "pdf"
    std::string path;
    std::string name;
};

struct ExportItem {
    std::string path;
    std::string name;
    std::string src;
    int64_t at = 0;
};

struct RecentItem {
    std::string path;
    std::string name;
    std::string dir;
    bool is_pdf = false;
};

struct FsRoot {
    std::string name;
    std::string path;
};

struct FsEntry {
    std::string name;
    std::string path;
    bool is_dir = false;
    int64_t size = 0;
    int64_t mtime = 0;
};

struct FsListing {
    std::string dir;
    std::string parent;
    std::string label;
    std::vector<FsEntry> entries;
};

struct AskFile {
    std::string path;
    std::string name;
    std::string why;
    std::string dir;
    std::string url;
    bool phone = false;
};

struct AskResult {
    std::string state;
    std::string answer;
    double secs = 0.0;
    double cost = 0.0;
    double t = 0.0;
    std::vector<AskFile> files;
    std::vector<std::pair<std::string, std::string>> renamed;
};

struct AppState {
    std::string view = "home";       // "home" | "work"
    std::vector<Tab> tabs;
    std::string pad_path;
    std::string pdf_path;
    std::string mode = "split";      // "split" | "pad" | "pdf"
    double ratio = 0.55;             // pad's share of room (PDF is left/top, Pad is right/bottom)
    bool zen = false;
    std::string pen_color = "foreground";
    double pen_width = 3.0;
    std::string grid = "lines";      // "lines" | "dots" | "none"
    int smooth_level = 1;            // 0 = off, 1 = crisp, 2 = silky
    std::string x_fmt = "png";
    std::string x_bg = "paper";
    int x_scale = 2;
    bool voice_on = false;
    bool ask_phone = true;
    std::string fx_dir = "/sdcard/Documents";
    std::map<std::string, double> pdf_pos;  // path -> page scroll pos
};

inline void load_app_state(AppState& st) {
    std::string raw = read_file_str(state_file());
    if (raw.empty()) return;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return;
    st.view = json_str(root, "view", st.view);
    st.pad_path = json_str(root, "pad_path", "");
    st.pdf_path = json_str(root, "pdf_path", "");
    st.mode = json_str(root, "mode", "split");
    st.ratio = std::clamp(json_num(root, "ratio", 0.55), 0.1, 0.9);
    st.zen = json_bool(root, "zen", false);
    st.pen_color = json_str(root, "pen_color", "foreground");
    st.pen_width = json_num(root, "pen_width", 3.0);
    st.grid = json_str(root, "grid", "lines");
    st.smooth_level = std::clamp((int)json_num(root, "smooth_level", 1), 0, 2);
    st.x_fmt = json_str(root, "x_fmt", "png");
    st.x_bg = json_str(root, "x_bg", "paper");
    st.x_scale = std::clamp((int)json_num(root, "x_scale", 2), 1, 3);
    st.voice_on = json_bool(root, "voice_on", false);
    st.ask_phone = json_bool(root, "ask_phone", true);
    st.fx_dir = json_str(root, "fx_dir", "/sdcard/Documents");

    st.tabs.clear();
    cJSON* tabs = cJSON_GetObjectItemCaseSensitive(root, "tabs");
    if (cJSON_IsArray(tabs)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, tabs) {
            Tab t;
            t.kind = json_str(item, "k");
            t.path = json_str(item, "p");
            t.name = json_str(item, "n");
            if (!t.path.empty()) st.tabs.push_back(t);
        }
    }
    st.pdf_pos.clear();
    cJSON* pos = cJSON_GetObjectItemCaseSensitive(root, "pdf_pos");
    if (cJSON_IsObject(pos)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, pos) {
            if (item->string && cJSON_IsNumber(item)) {
                st.pdf_pos[item->string] = item->valuedouble;
            }
        }
    }
    cJSON_Delete(root);
}

inline void save_app_state(const AppState& st) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "view", st.view.c_str());
    cJSON_AddStringToObject(root, "pad_path", st.pad_path.c_str());
    cJSON_AddStringToObject(root, "pdf_path", st.pdf_path.c_str());
    cJSON_AddStringToObject(root, "mode", st.mode.c_str());
    cJSON_AddNumberToObject(root, "ratio", st.ratio);
    cJSON_AddBoolToObject(root, "zen", st.zen);
    cJSON_AddStringToObject(root, "pen_color", st.pen_color.c_str());
    cJSON_AddNumberToObject(root, "pen_width", st.pen_width);
    cJSON_AddStringToObject(root, "grid", st.grid.c_str());
    cJSON_AddNumberToObject(root, "smooth_level", st.smooth_level);
    cJSON_AddStringToObject(root, "x_fmt", st.x_fmt.c_str());
    cJSON_AddStringToObject(root, "x_bg", st.x_bg.c_str());
    cJSON_AddNumberToObject(root, "x_scale", st.x_scale);
    cJSON_AddBoolToObject(root, "voice_on", st.voice_on);
    cJSON_AddBoolToObject(root, "ask_phone", st.ask_phone);
    cJSON_AddStringToObject(root, "fx_dir", st.fx_dir.c_str());

    cJSON* tabs = cJSON_AddArrayToObject(root, "tabs");
    for (const auto& t : st.tabs) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "k", t.kind.c_str());
        cJSON_AddStringToObject(o, "p", t.path.c_str());
        cJSON_AddStringToObject(o, "n", t.name.c_str());
        cJSON_AddItemToArray(tabs, o);
    }
    cJSON* pos = cJSON_AddObjectToObject(root, "pdf_pos");
    for (const auto& kv : st.pdf_pos) {
        cJSON_AddNumberToObject(pos, kv.first.c_str(), kv.second);
    }

    char* dumped = cJSON_PrintUnformatted(root);
    if (dumped) {
        write_file_atomic(state_file(), dumped);
        std::free(dumped);
    }
    cJSON_Delete(root);
}

// Fast native load of .ink.json (zero Python startup latency!)
inline std::vector<Stroke> load_strokes_native(const std::string& path) {
    std::vector<Stroke> out;
    std::string raw = read_file_str(path);
    if (raw.empty()) return out;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return out;
    cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "strokes");
    if (cJSON_IsArray(arr)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            Stroke s;
            s.id = (int64_t)json_num(item, "id", 0);
            s.color = json_str(item, "c", "foreground");
            s.width = json_num(item, "w", 3.0);
            cJSON* pts = cJSON_GetObjectItemCaseSensitive(item, "p");
            if (cJSON_IsArray(pts)) {
                cJSON* pt = nullptr;
                cJSON_ArrayForEach(pt, pts) {
                    if (cJSON_IsArray(pt) && cJSON_GetArraySize(pt) >= 2) {
                        double x = cJSON_GetArrayItem(pt, 0)->valuedouble;
                        double y = cJSON_GetArrayItem(pt, 1)->valuedouble;
                        s.pts.push_back({x, y});
                    }
                }
            }
            if (!s.pts.empty()) {
                s.recompute_bbox();
                out.push_back(std::move(s));
            }
        }
    }
    cJSON_Delete(root);
    return out;
}

inline std::string serialize_stroke_json(const Stroke& s) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", (double)s.id);
    cJSON_AddStringToObject(o, "c", s.color.c_str());
    cJSON_AddNumberToObject(o, "w", s.width);
    cJSON* p = cJSON_AddArrayToObject(o, "p");
    for (const auto& q : s.pts) {
        cJSON* pair = cJSON_CreateArray();
        cJSON_AddItemToArray(pair, cJSON_CreateNumber(std::round(q.x * 10.0) / 10.0));
        cJSON_AddItemToArray(pair, cJSON_CreateNumber(std::round(q.y * 10.0) / 10.0));
        cJSON_AddItemToArray(p, pair);
    }
    cJSON* b = cJSON_AddArrayToObject(o, "b");
    cJSON_AddItemToArray(b, cJSON_CreateNumber(std::round(s.bbox.x0 * 10.0) / 10.0));
    cJSON_AddItemToArray(b, cJSON_CreateNumber(std::round(s.bbox.y0 * 10.0) / 10.0));
    cJSON_AddItemToArray(b, cJSON_CreateNumber(std::round(s.bbox.x1 * 10.0) / 10.0));
    cJSON_AddItemToArray(b, cJSON_CreateNumber(std::round(s.bbox.y1 * 10.0) / 10.0));
    char* dumped = cJSON_PrintUnformatted(o);
    std::string res = dumped ? std::string(dumped) : "{}";
    if (dumped) std::free(dumped);
    cJSON_Delete(o);
    return res;
}

// Run a command asynchronously and deliver stdout to GTK main thread
inline void run_async_cmd(std::vector<std::string> argv, std::function<void(std::string)> on_done = nullptr) {
    std::thread([argv = std::move(argv), on_done = std::move(on_done)]() mutable {
        std::vector<char*> cargv;
        for (auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);

        gchar* stdout_buf = nullptr;
        gchar* stderr_buf = nullptr;
        gint status = 0;
        GError* err = nullptr;
        g_spawn_sync(nullptr, cargv.data(), nullptr, G_SPAWN_SEARCH_PATH,
                     nullptr, nullptr, &stdout_buf, &stderr_buf, &status, &err);
        std::string out = stdout_buf ? std::string(stdout_buf) : "";
        if (stdout_buf) g_free(stdout_buf);
        if (stderr_buf) g_free(stderr_buf);
        if (err) g_error_free(err);

        if (on_done) {
            auto* cb = new std::function<void()>(
                [fn = std::move(on_done), out = std::move(out)]() mutable { fn(out); });
            g_idle_add([](gpointer data) -> gboolean {
                auto* f = static_cast<std::function<void()>*>(data);
                (*f)();
                delete f;
                return G_SOURCE_REMOVE;
            }, cb);
        }
    }).detach();
}

inline void spawn_detached(const std::vector<std::string>& argv) {
    std::vector<char*> cargv;
    for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
    cargv.push_back(nullptr);
    GError* err = nullptr;
    g_spawn_async(nullptr, cargv.data(), nullptr,
                  (GSpawnFlags)(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                  nullptr, nullptr, nullptr, &err);
    if (err) g_error_free(err);
}

inline std::vector<ExportItem> read_exports(int64_t* last_at_out = nullptr, ExportItem* last_item_out = nullptr) {
    std::vector<ExportItem> out;
    std::string raw = read_file_str(exports_file());
    if (raw.empty()) return out;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return out;
    cJSON* last = cJSON_GetObjectItemCaseSensitive(root, "last");
    if (cJSON_IsObject(last)) {
        if (last_at_out) *last_at_out = (int64_t)json_num(last, "at", 0);
        if (last_item_out) {
            last_item_out->path = json_str(last, "p");
            last_item_out->name = json_str(last, "n");
            last_item_out->src = json_str(last, "src");
            last_item_out->at = (int64_t)json_num(last, "at", 0);
        }
    }
    cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (cJSON_IsArray(arr)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            ExportItem e;
            e.path = json_str(item, "p");
            e.name = json_str(item, "n");
            e.src = json_str(item, "src");
            e.at = (int64_t)json_num(item, "at", 0);
            if (!e.path.empty()) out.push_back(std::move(e));
        }
    }
    cJSON_Delete(root);
    return out;
}

inline std::vector<RecentItem> parse_recent_json(const std::string& raw) {
    std::vector<RecentItem> out;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return out;
    cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (cJSON_IsArray(arr)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            RecentItem r;
            r.path = json_str(item, "p");
            r.name = json_str(item, "n");
            r.dir = json_str(item, "dir");
            r.is_pdf = json_bool(item, "pdf", false);
            if (!r.path.empty()) out.push_back(std::move(r));
        }
    }
    cJSON_Delete(root);
    return out;
}

inline std::vector<FsRoot> parse_roots_json(const std::string& raw) {
    std::vector<FsRoot> out;
    out.push_back({"⇣ nvim", "/sdcard/Documents/md2pdf"});
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return out;
    cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "roots");
    if (cJSON_IsArray(arr)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            FsRoot r;
            r.name = json_str(item, "n");
            r.path = json_str(item, "p");
            if (!r.path.empty()) out.push_back(std::move(r));
        }
    }
    cJSON_Delete(root);
    return out;
}

inline FsListing parse_ls_json(const std::string& raw) {
    FsListing ls;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return ls;
    ls.dir = json_str(root, "dir");
    ls.parent = json_str(root, "parent");
    ls.label = json_str(root, "label", ls.dir);
    cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "entries");
    if (cJSON_IsArray(arr)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            FsEntry e;
            e.name = json_str(item, "n");
            e.path = json_str(item, "p");
            e.is_dir = json_bool(item, "d", false);
            e.size = (int64_t)json_num(item, "s", 0);
            e.mtime = (int64_t)json_num(item, "m", 0);
            if (!e.path.empty()) ls.entries.push_back(std::move(e));
        }
    }
    cJSON_Delete(root);
    return ls;
}

inline AskResult read_ask_result() {
    AskResult res;
    std::string raw = read_file_str(ask_file());
    if (raw.empty()) return res;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return res;
    res.state = json_str(root, "state");
    res.answer = json_str(root, "answer");
    res.secs = json_num(root, "secs", 0.0);
    res.cost = json_num(root, "cost", 0.0);
    res.t = json_num(root, "t", 0.0);
    cJSON* files = cJSON_GetObjectItemCaseSensitive(root, "files");
    if (cJSON_IsArray(files)) {
        cJSON* it = nullptr;
        cJSON_ArrayForEach(it, files) {
            AskFile f;
            f.path = json_str(it, "p");
            f.name = json_str(it, "n");
            f.why = json_str(it, "why");
            f.dir = json_str(it, "dir");
            f.url = json_str(it, "url");
            f.phone = json_bool(it, "phone", false);
            res.files.push_back(std::move(f));
        }
    }
    cJSON* rn = cJSON_GetObjectItemCaseSensitive(root, "renamed");
    if (cJSON_IsArray(rn)) {
        cJSON* it = nullptr;
        cJSON_ArrayForEach(it, rn) {
            std::string o = json_str(it, "old");
            std::string n = json_str(it, "new");
            if (!o.empty() && !n.empty()) res.renamed.push_back({o, n});
        }
    }
    cJSON_Delete(root);
    return res;
}

inline std::string fmt_bytes(int64_t b) {
    char buf[64];
    if (b < 1024) std::snprintf(buf, sizeof(buf), "%lld B", (long long)b);
    else if (b < 1024 * 1024) std::snprintf(buf, sizeof(buf), "%.1f KB", b / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%.1f MB", b / (1024.0 * 1024.0));
    return buf;
}

}  // namespace ink
