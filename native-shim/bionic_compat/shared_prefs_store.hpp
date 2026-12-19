#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace unity_host {

struct PrefValue {
    enum class Kind { Int, Long, Float, Bool, String };
    Kind kind{Kind::Int};
    int64_t i{0};
    double f{0.0};
    std::string s;
};

struct SharedPrefsStore {
    std::mutex mu;
    std::string name;
    std::string file_path;
    bool loaded{false};
    std::unordered_map<std::string, PrefValue> entries;

    static std::string sanitize(const std::string& raw) {
        std::string out;
        out.reserve(raw.size());
        for (unsigned char c : raw) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_') {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('_');
            }
        }
        return out.empty() ? "default" : out;
    }

    static std::string escape_tsv(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        for (char c : in) {
            if (c == '\\') out += "\\\\";
            else if (c == '\t') out += "\\t";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else out.push_back(c);
        }
        return out;
    }

    static std::string unescape_tsv(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        for (size_t i = 0; i < in.size(); ++i) {
            if (in[i] == '\\' && i + 1 < in.size()) {
                char n = in[i + 1];
                if (n == '\\') { out.push_back('\\'); ++i; continue; }
                if (n == 't') { out.push_back('\t'); ++i; continue; }
                if (n == 'n') { out.push_back('\n'); ++i; continue; }
                if (n == 'r') { out.push_back('\r'); ++i; continue; }
            }
            out.push_back(in[i]);
        }
        return out;
    }

    void ensure_loaded(const std::string& files_dir) {
        if (loaded) return;
        if (!files_dir.empty() && file_path.empty()) {
            file_path = files_dir + "/shared_prefs_" + sanitize(name) + ".tsv";
        }
        if (file_path.empty()) return;
        loaded = true;

        FILE* fp = fopen(file_path.c_str(), "rb");
        if (!fp) return;

        std::string content;
        char buf[4096];
        size_t nr;
        while ((nr = fread(buf, 1, sizeof(buf), fp)) > 0) {
            content.append(buf, nr);
        }
        fclose(fp);

        size_t pos = 0;
        while (pos < content.size()) {
            size_t nl = content.find('\n', pos);
            if (nl == std::string::npos) nl = content.size();
            std::string line = content.substr(pos, nl - pos);
            pos = nl + 1;
            if (line.empty()) continue;

            size_t t1 = line.find('\t');
            size_t t2 = (t1 == std::string::npos) ? std::string::npos : line.find('\t', t1 + 1);
            if (t1 == std::string::npos || t2 == std::string::npos) continue;

            std::string ty = line.substr(0, t1);
            std::string key = unescape_tsv(line.substr(t1 + 1, t2 - t1 - 1));
            std::string val = unescape_tsv(line.substr(t2 + 1));
            PrefValue pv;
            if (ty == "i") {
                pv.kind = PrefValue::Kind::Int;
                pv.i = strtoll(val.c_str(), nullptr, 10);
            } else if (ty == "j") {
                pv.kind = PrefValue::Kind::Long;
                pv.i = strtoll(val.c_str(), nullptr, 10);
            } else if (ty == "f") {
                pv.kind = PrefValue::Kind::Float;
                pv.f = strtod(val.c_str(), nullptr);
            } else if (ty == "b") {
                pv.kind = PrefValue::Kind::Bool;
                pv.i = (val == "1" || val == "true") ? 1 : 0;
            } else {
                pv.kind = PrefValue::Kind::String;
                pv.s = val;
            }
            entries[key] = std::move(pv);
        }
    }

    bool flush_locked(const std::string& files_dir) {
        if (!files_dir.empty() && file_path.empty()) {
            file_path = files_dir + "/shared_prefs_" + sanitize(name) + ".tsv";
        }
        if (file_path.empty()) return true;
        std::string tmp = file_path + ".tmp";
        FILE* fp = fopen(tmp.c_str(), "wb");
        if (!fp) return false;

        for (const auto& kv : entries) {
            char line[64];
            std::string ek = escape_tsv(kv.first);
            const PrefValue& v = kv.second;
            switch (v.kind) {
                case PrefValue::Kind::Int:
                    snprintf(line, sizeof(line), "i\t");
                    fwrite(line, 1, 2, fp);
                    fwrite(ek.data(), 1, ek.size(), fp);
                    snprintf(line, sizeof(line), "\t%lld\n", static_cast<long long>(v.i));
                    fwrite(line, 1, strlen(line), fp);
                    break;
                case PrefValue::Kind::Long:
                    fwrite("j\t", 1, 2, fp);
                    fwrite(ek.data(), 1, ek.size(), fp);
                    snprintf(line, sizeof(line), "\t%lld\n", static_cast<long long>(v.i));
                    fwrite(line, 1, strlen(line), fp);
                    break;
                case PrefValue::Kind::Float:
                    fwrite("f\t", 1, 2, fp);
                    fwrite(ek.data(), 1, ek.size(), fp);
                    snprintf(line, sizeof(line), "\t%.9g\n", v.f);
                    fwrite(line, 1, strlen(line), fp);
                    break;
                case PrefValue::Kind::Bool:
                    fwrite("b\t", 1, 2, fp);
                    fwrite(ek.data(), 1, ek.size(), fp);
                    fwrite(v.i ? "\t1\n" : "\t0\n", 1, 3, fp);
                    break;
                case PrefValue::Kind::String: {
                    fwrite("s\t", 1, 2, fp);
                    fwrite(ek.data(), 1, ek.size(), fp);
                    fwrite("\t", 1, 1, fp);
                    std::string ev = escape_tsv(v.s);
                    fwrite(ev.data(), 1, ev.size(), fp);
                    fwrite("\n", 1, 1, fp);
                    break;
                }
            }
        }
        fflush(fp);
        fclose(fp);
        return rename(tmp.c_str(), file_path.c_str()) == 0;
    }
};

struct SharedPrefsEditor {
    SharedPrefsStore* store{nullptr};
    bool clear_all{false};
    std::vector<std::string> removes;
    std::unordered_map<std::string, PrefValue> puts;

    bool apply(const std::string& files_dir) {
        if (!store) return true;
        std::lock_guard<std::mutex> lk(store->mu);
        store->ensure_loaded(files_dir);
        if (clear_all) store->entries.clear();
        for (const auto& k : removes) store->entries.erase(k);
        for (auto& kv : puts) store->entries[kv.first] = kv.second;
        clear_all = false;
        removes.clear();
        puts.clear();
        return store->flush_locked(files_dir);
    }
};

}  // namespace unity_host
