// Wi-Fy Launcher - core (no Windows dependencies, unit-tested)
#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cctype>

typedef std::string str;

static inline std::vector<str> split(const str& s, char d) {
    std::vector<str> r; str cur;
    for (char c : s) { if (c == d) { r.push_back(cur); cur.clear(); } else cur += c; }
    r.push_back(cur); return r;
}
static inline bool ends(const str& s, const str& e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
static inline void repl(str& s, const str& a, const str& b) {
    if (a.empty()) return; size_t p = 0;
    while ((p = s.find(a, p)) != str::npos) { s.replace(p, a.size(), b); p += b.size(); }
}

// ---------- minimal JSON ----------
struct J {
    char t = 'n';          // n null, o object, a array, s string, d number, b bool
    double n = 0; bool b = false; str s;
    std::vector<J> a;
    std::vector<std::pair<str, J>> o;
    static const J& nul() { static const J x; return x; }
    const J& operator[](const char* k) const { for (auto& p : o) if (p.first == k) return p.second; return nul(); }
    const J& at(size_t i) const { return i < a.size() ? a[i] : nul(); }
    bool has(const char* k) const { for (auto& p : o) if (p.first == k) return true; return false; }
};
struct JP {
    const char* p; const char* e;
    void ws() { while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
    static void utf8(str& o, unsigned cp) {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 63)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
    }
    bool pstr(str& out) {
        p++;
        while (p < e && *p != '"') {
            if (*p == '\\') {
                p++; if (p >= e) return false; char c = *p++;
                switch (c) {
                    case 'n': out += '\n'; break; case 't': out += '\t'; break; case 'r': out += '\r'; break;
                    case 'b': out += '\b'; break; case 'f': out += '\f'; break;
                    case 'u': {
                        if (p + 4 > e) return false;
                        unsigned cp = (unsigned)strtoul(str(p, 4).c_str(), nullptr, 16); p += 4;
                        if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= e && p[0] == '\\' && p[1] == 'u') {
                            unsigned lo = (unsigned)strtoul(str(p + 2, 4).c_str(), nullptr, 16); p += 6;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        utf8(out, cp); break;
                    }
                    default: out += c;
                }
            } else out += *p++;
        }
        if (p >= e) return false; p++; return true;
    }
    bool val(J& j) {
        ws(); if (p >= e) return false; char c = *p;
        if (c == '{') {
            p++; j.t = 'o'; ws(); if (p < e && *p == '}') { p++; return true; }
            for (;;) {
                ws(); if (p >= e || *p != '"') return false;
                str key; if (!pstr(key)) return false;
                ws(); if (p >= e || *p != ':') return false; p++;
                J v; if (!val(v)) return false;
                j.o.emplace_back(key, std::move(v));
                ws(); if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == '}') { p++; return true; }
                return false;
            }
        }
        if (c == '[') {
            p++; j.t = 'a'; ws(); if (p < e && *p == ']') { p++; return true; }
            for (;;) {
                J v; if (!val(v)) return false; j.a.push_back(std::move(v));
                ws(); if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == ']') { p++; return true; }
                return false;
            }
        }
        if (c == '"') { j.t = 's'; return pstr(j.s); }
        if (!strncmp(p, "true", 4)) { j.t = 'b'; j.b = true; p += 4; return true; }
        if (!strncmp(p, "false", 5)) { j.t = 'b'; j.b = false; p += 5; return true; }
        if (!strncmp(p, "null", 4)) { j.t = 'n'; p += 4; return true; }
        char* end = nullptr; j.n = strtod(p, &end); if (end == p) return false;
        p = end; j.t = 'd'; return true;
    }
};
static inline bool jparse(const str& s, J& j) { JP p{ s.c_str(), s.c_str() + s.size() }; return p.val(j); }

// ---------- Mojang rules ----------
static inline bool rules_ok(const J& rules) {
    if (rules.t != 'a' || rules.a.empty()) return true;
    bool res = false;
    for (auto& r : rules.a) {
        bool app = true; const J& os = r["os"];
        if (os.t == 'o') {
            if (os.has("name") && os["name"].s != "windows") app = false;
            if (os.has("arch")) app = false;      // only 32-bit rules carry arch; we are x64
        }
        if (r.has("features")) app = false;       // demo / custom resolution etc. -> off
        if (app) res = (r["action"].s == "allow");
    }
    return res;
}

struct Task { str url, path; };
struct VData {
    str mainClass, assetsId, assetsUrl, clientUrl, component, legacyArgs;
    int javaMajor = 8;
    std::vector<J> jvm, game, libs;
};
static inline void absorb(VData& v, const J& j) {
    if (j.has("mainClass")) v.mainClass = j["mainClass"].s;
    if (j.has("assetIndex")) { v.assetsId = j["assetIndex"]["id"].s; v.assetsUrl = j["assetIndex"]["url"].s; }
    if (j["downloads"]["client"].has("url")) v.clientUrl = j["downloads"]["client"]["url"].s;
    if (j["javaVersion"].has("component")) { v.component = j["javaVersion"]["component"].s; v.javaMajor = (int)j["javaVersion"]["majorVersion"].n; }
    if (j.has("minecraftArguments")) v.legacyArgs = j["minecraftArguments"].s;
    for (auto& x : j["arguments"]["jvm"].a) v.jvm.push_back(x);
    for (auto& x : j["arguments"]["game"].a) v.game.push_back(x);
    for (auto& x : j["libraries"].a) v.libs.push_back(x);
}
static inline str maven_path(const std::vector<str>& p) {
    str g = p[0]; repl(g, ".", "/");
    str f = p[1] + "-" + p[2]; if (p.size() >= 4) f += "-" + p[3];
    return g + "/" + p[1] + "/" + p[2] + "/" + f + ".jar";
}
// tasks: files to download; cp: classpath jars; natives: legacy native jars to extract
static inline void plan_libs(const VData& vd, const str& ldir, std::vector<Task>& tasks, std::vector<str>& cp, std::vector<str>& natives) {
    std::map<str, size_t> seen;
    for (auto& lib : vd.libs) {
        if (!rules_ok(lib["rules"])) continue;
        auto parts = split(lib["name"].s, ':');
        if (parts.size() >= 4 && (ends(parts[3], "-arm64") || ends(parts[3], "-x86"))) continue;
        const J& art = lib["downloads"]["artifact"];
        str path, url;
        if (art.has("path")) { path = art["path"].s; url = art["url"].s; }
        else if (parts.size() >= 3) {
            path = maven_path(parts);
            str base = lib.has("url") ? lib["url"].s : "https://repo1.maven.org/maven2/";
            if (!base.empty() && base.back() != '/') base += '/';
            url = base + path;
        }
        if (!path.empty()) {
            if (!url.empty()) tasks.push_back({ url, ldir + "/" + path });
            str key = parts.size() >= 2 ? parts[0] + ":" + parts[1] + (parts.size() >= 4 ? ":" + parts[3] : "") : path;
            str full = ldir + "/" + path;
            auto it = seen.find(key);
            if (it != seen.end()) cp[it->second] = full; else { seen[key] = cp.size(); cp.push_back(full); }
        }
        const J& nat = lib["natives"];
        if (nat.has("windows")) {
            str cls = nat["windows"].s; repl(cls, "${arch}", "64");
            const J& c = lib["downloads"]["classifiers"][cls.c_str()];
            if (c.has("path")) { tasks.push_back({ c["url"].s, ldir + "/" + c["path"].s }); natives.push_back(ldir + "/" + c["path"].s); }
        }
    }
}
static inline void collect_args(const std::vector<J>& in, std::vector<str>& out) {
    for (auto& a : in) {
        if (a.t == 's') out.push_back(a.s);
        else if (a.t == 'o') {
            if (!rules_ok(a["rules"])) continue;
            const J& v = a["value"];
            if (v.t == 's') out.push_back(v.s);
            else if (v.t == 'a') for (auto& x : v.a) out.push_back(x.s);
        }
    }
}
static inline void expand(str& s, const std::map<str, str>& m) {
    size_t p = 0;
    while ((p = s.find("${", p)) != str::npos) {
        size_t e = s.find('}', p); if (e == str::npos) break;
        auto it = m.find(s.substr(p + 2, e - p - 2));
        str v = it == m.end() ? str() : it->second;
        s.replace(p, e - p + 1, v); p += v.size();
    }
}
// application/x-www-form-urlencoded-style escaping for query strings (Modrinth search, etc.)
static inline str urlenc(const str& s) {
    static const char* hex = "0123456789ABCDEF"; str o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
    }
    return o;
}
// JSON string body escaping (quotes, backslashes, control characters).
static inline str jsonEsc(const str& s) {
    str o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
                else o += (char)c;
        }
    }
    return o;
}
static inline str offline_uuid(const str& name) {
    uint64_t h1 = 1469598103934665603ULL, h2 = 1099511628211ULL ^ 0x9E3779B97F4A7C15ULL;
    str s = "OfflinePlayer:" + name;
    for (unsigned char c : s) { h1 = (h1 ^ c) * 1099511628211ULL; h2 = (h2 + c) * 6364136223846793005ULL + 1442695040888963407ULL; }
    char buf[64];
    snprintf(buf, sizeof buf, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(h1 >> 32), (unsigned)((h1 >> 16) & 0xffff),
             (unsigned)(0x3000 | (h1 & 0xfff)), (unsigned)(0x8000 | ((h2 >> 48) & 0x3fff)), (unsigned long long)(h2 & 0xffffffffffffULL));
    return buf;
}
