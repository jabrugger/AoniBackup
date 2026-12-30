#include "core/importers.hpp"
#include "core/crypto.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace fs = std::filesystem;

namespace aoni {

namespace {

// ---- Small string utilities ----

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && static_cast<unsigned char>(s[a]) <= ' ') ++a;
    size_t b = s.size();
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
    return s.substr(a, b - a);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool starts_with_ci(const std::string& s, const std::string& prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool contains_ci(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return to_lower(haystack).find(to_lower(needle)) != std::string::npos;
}

std::string strip_quotes(std::string s) {
    s = trim(s);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

std::string strip_utf8_bom(const std::string& s) {
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        return s.substr(3);
    }
    return s;
}

std::vector<std::string> split_csv_quoted(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '"') {
            if (in_quotes && i + 1 < line.size() && line[i + 1] == '"') {
                cur.push_back('"');
                ++i;
            } else {
                in_quotes = !in_quotes;
            }
        } else if (c == ',' && !in_quotes) {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty() || !out.empty()) out.push_back(trim(cur));
    return out;
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
            out.push_back(std::move(cur));
            cur.clear();
        } else if (c == '\n') {
            out.push_back(std::move(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::vector<std::string> split_delimited_values(const std::string& s, const char* delims = ";,\r\n") {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    auto is_delim = [delims](char c) {
        for (const char* p = delims; *p; ++p) {
            if (*p == c) return true;
        }
        return false;
    };
    for (char c : s) {
        if (c == '"') {
            in_quotes = !in_quotes;
            cur.push_back(c);
        } else if (!in_quotes && is_delim(c)) {
            std::string t = strip_quotes(cur);
            if (!t.empty()) out.push_back(std::move(t));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    std::string t = strip_quotes(cur);
    if (!t.empty()) out.push_back(std::move(t));
    return out;
}

std::vector<std::string> split_cmdline_args(const std::string& args_str) {
    std::vector<std::string> out;
    std::string s = trim(args_str);
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && static_cast<unsigned char>(s[i]) <= ' ') ++i;
        if (i >= s.size()) break;
        std::string tok;
        bool in_q = false;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') {
                in_q = !in_q;
            } else if (!in_q && static_cast<unsigned char>(c) <= ' ') {
                break;
            } else {
                tok.push_back(c);
            }
        }
        if (!tok.empty()) out.push_back(std::move(tok));
    }
    return out;
}

bool parse_bool_str(const std::string& s, bool default_val = false) {
    std::string l = to_lower(trim(s));
    if (l.empty()) return default_val;
    if (l == "true" || l == "1" || l == "yes" || l == "si" || l == "on" || l == "enabled") return true;
    if (l == "false" || l == "0" || l == "no" || l == "off" || l == "disabled") return false;
    return default_val;
}

int parse_int_or(const std::string& s, int default_val) {
    std::string t = trim(s);
    if (t.empty()) return default_val;
    char* end = nullptr;
    long v = std::strtol(t.c_str(), &end, 10);
    if (end == t.c_str()) return default_val;
    return static_cast<int>(v);
}

void parse_hhmm(const std::string& s, int& hour, int& minute) {
    std::string t = trim(s);
    if (t.empty()) return;
    // Accept "18:30", "18:30:00", "2026-01-01 18:30:00", "2026-01-01T18:30:00"
    size_t sp = t.find_first_of(" T");
    if (sp != std::string::npos && t.find(':', sp) != std::string::npos) {
        t = t.substr(sp + 1);
    }
    size_t c1 = t.find(':');
    if (c1 == std::string::npos) return;
    int h = parse_int_or(t.substr(0, c1), hour);
    size_t c2 = t.find(':', c1 + 1);
    int m = parse_int_or(c2 == std::string::npos ? t.substr(c1 + 1) : t.substr(c1 + 1, c2 - c1 - 1), minute);
    if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
        hour = h;
        minute = m;
    }
}

bool is_remote_uri(const std::string& s) {
    std::string l = to_lower(trim(s));
    return l.rfind("ftp://", 0) == 0 ||
           l.rfind("ftps://", 0) == 0 ||
           l.rfind("sftp://", 0) == 0 ||
           l.rfind("http://", 0) == 0 ||
           l.rfind("https://", 0) == 0 ||
           l.rfind("s3://", 0) == 0 ||
           l.rfind("webdav://", 0) == 0;
}

void push_unique(std::vector<std::string>& vec, const std::string& val) {
    if (val.empty()) return;
    std::string vl = to_lower(val);
    for (const auto& existing : vec) {
        if (to_lower(existing) == vl) return;
    }
    vec.push_back(val);
}

std::string filename_stem(const std::string& filename) {
    if (filename.empty()) return {};
    try {
        return wide_to_utf8(fs::path(utf8_to_wide(filename)).stem().wstring());
    } catch (...) {
        return filename;
    }
}

std::optional<fs::path> get_env_path(const wchar_t* name) {
    if (!name || !*name) return std::nullopt;
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return std::nullopt;
    std::wstring buf(static_cast<size_t>(needed), L'\0');
    DWORD written = GetEnvironmentVariableW(name, buf.data(), needed);
    if (written == 0 || written >= needed) return std::nullopt;
    buf.resize(written);
    if (buf.empty()) return std::nullopt;
    return fs::path(buf);
}

std::string to_lower_path_ext(const fs::path& p) {
    std::string ext = wide_to_utf8(p.extension().wstring());
    if (!ext.empty() && ext.front() == '.') ext.erase(ext.begin());
    return to_lower(std::move(ext));
}

bool dir_has_any_extension(const fs::path& dir, const std::vector<std::string>& exts) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return false;
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    if (ec) return false;
    for (const auto& entry : it) {
        std::error_code eec;
        if (!entry.is_regular_file(eec) || eec) continue;
        std::string ext = to_lower_path_ext(entry.path());
        if (std::find(exts.begin(), exts.end(), ext) != exts.end()) return true;
    }
    return false;
}

void finalize_task(TaskConfig& t, const std::string& fallback_name) {
    std::string now = now_utc_iso();
    t.id = generate_uuid_v4();
    t.name = trim(t.name);
    if (t.name.empty()) t.name = fallback_name.empty() ? "Tarea importada" : fallback_name;
    t.repository_ids.clear();
    t.created_at = now;
    t.updated_at = now;
    if (t.schedule.days.empty() && t.schedule.kind == ScheduleKind::Weekly) {
        t.schedule.days = {1, 2, 3, 4, 5};
    }
    if (t.schedule.interval_minutes < 5) t.schedule.interval_minutes = 60;
}

// ---- Minimal self-contained XML DOM parser ----

struct XmlNode {
    std::string tag;
    std::string text;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<XmlNode> children;
};

void append_utf8_codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string decode_xml_entities(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            out.push_back(s[i]);
            continue;
        }
        size_t semi = s.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 12) {
            out.push_back('&');
            continue;
        }
        std::string ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp") out.push_back('&');
        else if (ent == "lt") out.push_back('<');
        else if (ent == "gt") out.push_back('>');
        else if (ent == "quot") out.push_back('"');
        else if (ent == "apos") out.push_back('\'');
        else if (ent.size() >= 2 && ent[0] == '#') {
            uint32_t cp = 0;
            if (ent[1] == 'x' || ent[1] == 'X') {
                cp = static_cast<uint32_t>(std::strtoul(ent.c_str() + 2, nullptr, 16));
            } else {
                cp = static_cast<uint32_t>(std::strtoul(ent.c_str() + 1, nullptr, 10));
            }
            if (cp > 0 && cp <= 0x10FFFF) append_utf8_codepoint(out, cp);
        } else {
            out.push_back('&');
            out += ent;
            out.push_back(';');
        }
        i = semi;
    }
    return out;
}

std::string local_tag_name(const std::string& tag) {
    size_t colon = tag.rfind(':');
    return colon == std::string::npos ? tag : tag.substr(colon + 1);
}

class XmlParser {
public:
    explicit XmlParser(const std::string& src) : s_(src) {}

    bool parse_root(XmlNode& root) {
        skip_ws();
        while (pos_ < s_.size()) {
            if (starts_with("<?")) {
                skip_until("?>");
            } else if (starts_with("<!--")) {
                skip_until("-->");
            } else if (starts_with("<!DOCTYPE") || starts_with("<!doctype")) {
                skip_doctype();
            } else if (s_[pos_] == '<' && pos_ + 1 < s_.size() && s_[pos_ + 1] != '/') {
                return parse_element(root, 0);
            } else {
                ++pos_;
            }
            skip_ws();
        }
        return false;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;

    static constexpr int MAX_DEPTH = 64;

    bool starts_with(const char* p) const {
        size_t len = std::char_traits<char>::length(p);
        return pos_ + len <= s_.size() && s_.compare(pos_, len, p) == 0;
    }

    void skip_ws() {
        while (pos_ < s_.size() && static_cast<unsigned char>(s_[pos_]) <= ' ') ++pos_;
    }

    void skip_until(const char* delim) {
        size_t len = std::char_traits<char>::length(delim);
        size_t found = s_.find(delim, pos_);
        pos_ = (found == std::string::npos) ? s_.size() : (found + len);
    }

    void skip_doctype() {
        int depth = 0;
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '[') ++depth;
            else if (c == ']' && depth > 0) --depth;
            else if (c == '>' && depth == 0) break;
        }
    }

    std::string parse_name() {
        size_t start = pos_;
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c <= ' ' || c == '=' || c == '/' || c == '>' || c == '<') break;
            ++pos_;
        }
        return s_.substr(start, pos_ - start);
    }

    bool parse_element(XmlNode& node, int depth) {
        if (depth > MAX_DEPTH || pos_ >= s_.size() || s_[pos_] != '<') return false;
        ++pos_; // skip '<'
        node.tag = parse_name();
        if (node.tag.empty()) return false;

        // Attributes
        for (;;) {
            skip_ws();
            if (pos_ >= s_.size()) return true;
            if (starts_with("/>")) {
                pos_ += 2;
                return true;
            }
            if (s_[pos_] == '>') {
                ++pos_;
                break;
            }
            std::string aname = parse_name();
            if (aname.empty()) {
                ++pos_;
                continue;
            }
            skip_ws();
            std::string aval;
            if (pos_ < s_.size() && s_[pos_] == '=') {
                ++pos_;
                skip_ws();
                if (pos_ < s_.size() && (s_[pos_] == '"' || s_[pos_] == '\'')) {
                    char q = s_[pos_++];
                    size_t start = pos_;
                    while (pos_ < s_.size() && s_[pos_] != q) ++pos_;
                    aval = decode_xml_entities(s_.substr(start, pos_ - start));
                    if (pos_ < s_.size()) ++pos_;
                } else {
                    size_t start = pos_;
                    while (pos_ < s_.size() && static_cast<unsigned char>(s_[pos_]) > ' ' && s_[pos_] != '>' && s_[pos_] != '/') ++pos_;
                    aval = decode_xml_entities(s_.substr(start, pos_ - start));
                }
            }
            node.attrs.emplace_back(std::move(aname), std::move(aval));
        }

        // Content
        while (pos_ < s_.size()) {
            if (starts_with("<!--")) {
                skip_until("-->");
            } else if (starts_with("<![CDATA[")) {
                pos_ += 9;
                size_t end = s_.find("]]>", pos_);
                if (end == std::string::npos) {
                    node.text += s_.substr(pos_);
                    pos_ = s_.size();
                } else {
                    node.text += s_.substr(pos_, end - pos_);
                    pos_ = end + 3;
                }
            } else if (starts_with("<?")) {
                skip_until("?>");
            } else if (starts_with("</")) {
                pos_ += 2;
                parse_name();
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == '>') ++pos_;
                return true;
            } else if (s_[pos_] == '<') {
                XmlNode child;
                if (parse_element(child, depth + 1)) {
                    node.children.push_back(std::move(child));
                } else {
                    ++pos_;
                }
            } else {
                size_t next_lt = s_.find('<', pos_);
                std::string chunk = (next_lt == std::string::npos) ? s_.substr(pos_) : s_.substr(pos_, next_lt - pos_);
                node.text += decode_xml_entities(chunk);
                pos_ = (next_lt == std::string::npos) ? s_.size() : next_lt;
            }
        }
        return true;
    }
};

const XmlNode* child_ci(const XmlNode& parent, const std::string& name) {
    std::string target = to_lower(name);
    for (const auto& c : parent.children) {
        if (to_lower(local_tag_name(c.tag)) == target) return &c;
    }
    return nullptr;
}

std::vector<const XmlNode*> children_ci(const XmlNode& parent, const std::string& name) {
    std::vector<const XmlNode*> out;
    std::string target = to_lower(name);
    for (const auto& c : parent.children) {
        if (to_lower(local_tag_name(c.tag)) == target) out.push_back(&c);
    }
    return out;
}

std::string child_text_ci(const XmlNode& parent, const std::string& name) {
    const XmlNode* c = child_ci(parent, name);
    return c ? trim(c->text) : std::string{};
}

std::string child_text_any(const XmlNode& parent, std::initializer_list<const char*> names) {
    for (const char* n : names) {
        std::string v = child_text_ci(parent, n);
        if (!v.empty()) return v;
    }
    return {};
}

std::string attr_ci(const XmlNode& node, const std::string& name) {
    std::string target = to_lower(name);
    for (const auto& [k, v] : node.attrs) {
        if (to_lower(local_tag_name(k)) == target) return trim(v);
    }
    return {};
}

void find_all_ci(const XmlNode& node, const std::string& name, std::vector<const XmlNode*>& out) {
    if (to_lower(local_tag_name(node.tag)) == to_lower(name)) {
        out.push_back(&node);
    }
    for (const auto& c : node.children) {
        find_all_ci(c, name, out);
    }
}

bool parse_xml(const std::string& utf8_content, XmlNode& root) {
    std::string clean = strip_utf8_bom(utf8_content);
    XmlParser p(clean);
    return p.parse_root(root);
}

// ---- Cobian helper functions ----

// Maps Cobian day-of-week value (string names or numeric bitmask/indices) to ISO 1=Mon..7=Sun
void parse_cobian_days(const std::string& raw, std::vector<int>& days) {
    days.clear();
    std::string l = to_lower(trim(raw));
    if (l.empty()) return;

    // Bitmask or CSV names/numbers
    auto check_name = [&](const std::string& token) -> int {
        std::string t = to_lower(trim(token));
        if (t == "mon" || t == "monday" || t == "lun" || t == "lunes") return 1;
        if (t == "tue" || t == "tuesday" || t == "mar" || t == "martes") return 2;
        if (t == "wed" || t == "wednesday" || t == "mie" || t == "miércoles" || t == "miercoles") return 3;
        if (t == "thu" || t == "thursday" || t == "jue" || t == "jueves") return 4;
        if (t == "fri" || t == "friday" || t == "vie" || t == "viernes") return 5;
        if (t == "sat" || t == "saturday" || t == "sab" || t == "sábado" || t == "sabado") return 6;
        if (t == "sun" || t == "sunday" || t == "dom" || t == "domingo") return 7;
        return 0;
    };

    bool has_letters = std::any_of(l.begin(), l.end(), [](unsigned char c) { return std::isalpha(c); });
    if (has_letters) {
        for (const auto& tok : split_delimited_values(l, ",; |")) {
            int d = check_name(tok);
            if (d > 0 && std::find(days.begin(), days.end(), d) == days.end()) days.push_back(d);
        }
    } else if (l.find(',') != std::string::npos || l.find(';') != std::string::npos) {
        // Cobian Gravity CSV list of weekday indices (1=Sun..7=Sat or 1=Mon..7=Sun)
        for (const auto& tok : split_delimited_values(l, ",; ")) {
            int n = parse_int_or(tok, 0);
            if (n >= 1 && n <= 7 && std::find(days.begin(), days.end(), n) == days.end()) days.push_back(n);
        }
    } else {
        // Could be a 7-char bit string like "0111110" or a bitmask
        if (l.size() == 7 && std::all_of(l.begin(), l.end(), [](char c) { return c == '0' || c == '1'; })) {
            // Sun..Sat -> ISO Mon..Sun
            constexpr int map_idx[7] = {7, 1, 2, 3, 4, 5, 6};
            for (int i = 0; i < 7; ++i) {
                if (l[static_cast<size_t>(i)] == '1') days.push_back(map_idx[i]);
            }
        } else {
            int mask = parse_int_or(l, 0);
            if (mask > 0 && mask < 128) {
                // Bit 0=Sun..6=Sat (Windows/Cobian convention)
                constexpr int map_idx[7] = {7, 1, 2, 3, 4, 5, 6};
                for (int i = 0; i < 7; ++i) {
                    if (mask & (1 << i)) days.push_back(map_idx[i]);
                }
            }
        }
    }
    std::sort(days.begin(), days.end());
}

void parse_cobian_source_entry(const std::string& raw, ImportedTask& it) {
    std::string t = trim(raw);
    if (t.empty()) return;

    // Cobian Gravity / Reflector format: `1,"C:\Path\To\Folder"` (0=File, 1=Directory, 2=FTP, 3=Manual/Mask)
    auto parts = split_csv_quoted(t);
    if (parts.size() >= 2 && parts[0].size() == 1 && std::isdigit(static_cast<unsigned char>(parts[0][0]))) {
        int type = parts[0][0] - '0';
        std::string path = strip_quotes(parts[1]);
        if (type == 2 || is_remote_uri(path)) {
            it.warnings.push_back("Origen remoto/FTP omitido: " + path);
            return;
        }
            if (!path.empty()) push_unique(it.task.sources, path);
        return;
    }

    std::string path = strip_quotes(t);
    if (is_remote_uri(path)) {
        it.warnings.push_back("Origen remoto/FTP omitido: " + path);
        return;
    }
    if (!path.empty()) push_unique(it.task.sources, path);
}

void parse_cobian_dest_entry(const std::string& raw, ImportedTask& it) {
    std::string t = trim(raw);
    if (t.empty()) return;
    auto parts = split_csv_quoted(t);
    if (parts.size() >= 2 && parts[0].size() == 1 && std::isdigit(static_cast<unsigned char>(parts[0][0]))) {
        int type = parts[0][0] - '0';
        std::string path = strip_quotes(parts[1]);
        if (!path.empty()) {
            push_unique(it.original_destinations, path);
            if (type == 2 || is_remote_uri(path)) {
                it.warnings.push_back("Destino FTP/remoto detectado (asigná un destino AoniBackup): " + path);
            }
        }
        return;
    }
    std::string path = strip_quotes(t);
    if (!path.empty()) {
        push_unique(it.original_destinations, path);
        if (is_remote_uri(path)) {
            it.warnings.push_back("Destino FTP/remoto detectado (asigná un destino AoniBackup): " + path);
        }
    }
}

void parse_cobian_exclude_entry(const std::string& raw, ImportedTask& it) {
    std::string t = trim(raw);
    if (t.empty()) return;
    auto parts = split_csv_quoted(t);
    if (parts.size() >= 2 && parts[0].size() == 1 && std::isdigit(static_cast<unsigned char>(parts[0][0]))) {
        std::string pat = strip_quotes(parts[1]);
        if (!pat.empty()) push_unique(it.task.excludes, pat);
        return;
    }
    std::string pat = strip_quotes(t);
    if (!pat.empty()) push_unique(it.task.excludes, pat);
}

void parse_cobian_event_string(const std::string& raw, bool is_pre, ImportedTask& it) {
    std::string t = trim(raw);
    if (t.empty()) return;
    auto parts = split_csv_quoted(t);
    if (parts.empty()) return;

    std::string kind = to_lower(parts[0]);
    if (kind == "execute" || kind == "executeandwait" || kind == "executewait" || kind == "run") {
        if (parts.size() >= 2) {
            HookConfig h;
            h.command = strip_quotes(parts[1]);
            if (parts.size() >= 3) h.args = split_cmdline_args(strip_quotes(parts[2]));
            if (!h.command.empty()) {
                if (is_pre) it.task.pre_hooks.push_back(std::move(h));
                else it.task.post_hooks.push_back(std::move(h));
            }
        }
    } else if (parts.size() >= 1 && !kind.empty()) {
        it.warnings.push_back(std::string(is_pre ? "Evento Pre no soportado: " : "Evento Post no soportado: ") + parts[0]);
    }
}

void parse_cobian_event_node(const XmlNode& ev, bool is_pre, ImportedTask& it) {
    std::string type = child_text_any(ev, {"Type", "EventType", "Kind", "Action"});
    if (type.empty()) type = attr_ci(ev, "type");
    std::string cmd = child_text_any(ev, {"Program", "Command", "Executable", "FileName", "Path", "Target"});
    std::string args = child_text_any(ev, {"Parameters", "Arguments", "Args"});

    std::string type_l = to_lower(type);
    if (!cmd.empty() && (type_l.empty() || type_l.find("exec") != std::string::npos || type_l.find("command") != std::string::npos || type_l == "0" || type_l == "1")) {
        HookConfig h;
        h.command = strip_quotes(cmd);
        h.args = split_cmdline_args(args);
        if (is_pre) it.task.pre_hooks.push_back(std::move(h));
        else it.task.post_hooks.push_back(std::move(h));
        return;
    }

    if (!type.empty()) {
        it.warnings.push_back(std::string(is_pre ? "Evento Pre no soportado: " : "Evento Post no soportado: ") + type);
    } else if (!trim(ev.text).empty()) {
        parse_cobian_event_string(ev.text, is_pre, it);
    }
}

void apply_cobian_schedule_type(const std::string& raw_type, const std::string& time_str, const std::string& days_raw, const std::string& interval_raw, ImportedTask& it) {
    std::string tl = to_lower(trim(raw_type));
    auto& sc = it.task.schedule;
    parse_hhmm(time_str, sc.hour, sc.minute);

    if (tl.empty() || tl == "0" || tl == "manually" || tl == "manual" || tl == "none") {
        sc.kind = ScheduleKind::Manual;
    } else if (tl == "1" || tl == "once") {
        sc.kind = ScheduleKind::Manual;
        it.warnings.push_back("Programación 'Una vez' convertida a Manual.");
    } else if (tl == "2" || tl == "daily" || tl == "day") {
        sc.kind = ScheduleKind::Daily;
    } else if (tl == "3" || tl == "weekly" || tl == "week") {
        sc.kind = ScheduleKind::Weekly;
        parse_cobian_days(days_raw, sc.days);
        if (sc.days.empty()) sc.days = {1, 2, 3, 4, 5};
    } else if (tl == "4" || tl == "monthly" || tl == "month") {
        sc.kind = ScheduleKind::Daily;
        it.warnings.push_back("Programación 'Mensual' convertida a Diaria (revisá el horario).");
    } else if (tl == "5" || tl == "timer" || tl == "interval" || tl == "periodic") {
        sc.kind = ScheduleKind::Interval;
        int mins = parse_int_or(interval_raw, 60);
        sc.interval_minutes = std::max(5, mins);
    } else if (tl == "6" || tl == "yearly") {
        sc.kind = ScheduleKind::Manual;
        it.warnings.push_back("Programación 'Anual' convertida a Manual.");
    } else {
        sc.kind = ScheduleKind::Manual;
        it.warnings.push_back("Tipo de programación no reconocido (" + raw_type + "), convertido a Manual.");
    }
}

// ---- Provider 1: AoniBackup JSON ----

class AoniJsonImporter final : public ImportProvider {
public:
    std::string id() const override { return "aoni"; }
    std::string display_name() const override { return "AoniBackup (JSON)"; }
    std::vector<std::string> file_extensions() const override { return {"json"}; }

    int detect_confidence(const std::string& utf8_content, const std::string& ext_lower) const override {
        std::string clean = trim(strip_utf8_bom(utf8_content));
        if (clean.empty() || clean.front() != '{') return 0;
        auto j = nlohmann::json::parse(clean, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return 0;
        if (j.contains("tasks") && j["tasks"].is_array()) {
            int score = 70;
            if (j.contains("schema_version")) score += 20;
            if (ext_lower == "json") score += 10;
            return std::min(score, 100);
        }
        return 0;
    }

    ImportResult parse(const std::string& utf8_content, const std::string& source_filename) const override {
        std::string clean = trim(strip_utf8_bom(utf8_content));
        nlohmann::json doc = nlohmann::json::parse(clean);
        if (!doc.is_object() || !doc.contains("tasks") || !doc["tasks"].is_array()) {
            throw std::runtime_error("El archivo JSON no contiene un array 'tasks' válido.");
        }

        std::unordered_map<std::string, std::string> repo_labels;
        if (doc.contains("repositories") && doc["repositories"].is_array()) {
            for (const auto& jr : doc["repositories"]) {
                if (!jr.is_object()) continue;
                std::string rid = jr.value("id", "");
                std::string rname = jr.value("name", "");
                std::string rpath = jr.value("path", "");
                if (!rid.empty()) {
                    repo_labels[rid] = !rpath.empty() ? rpath : rname;
                }
            }
        }

        ImportResult res;
        res.provider_id = id();
        res.provider_name = display_name();
        std::string stem = filename_stem(source_filename);

        for (const auto& jt : doc["tasks"]) {
            if (!jt.is_object()) continue;
            ImportedTask it;
            it.task = from_json_task(jt);
            for (const auto& rid : it.task.repository_ids) {
                auto f = repo_labels.find(rid);
                if (f != repo_labels.end()) push_unique(it.original_destinations, f->second);
                else push_unique(it.original_destinations, rid);
            }
            finalize_task(it.task, stem);
            res.tasks.push_back(std::move(it));
        }

        if (res.tasks.empty()) {
            res.warnings.push_back("El archivo JSON no contiene tareas para importar.");
        }
        return res;
    }
};

// ---- Provider 2: Cobian Reflector (XML .lst) & Cobian Backup 11/10 Gravity (text .lst) ----

class CobianImporter final : public ImportProvider {
public:
    std::string id() const override { return "cobian"; }
    std::string display_name() const override { return "Cobian Reflector / Backup 11"; }
    std::vector<std::string> file_extensions() const override { return {"lst"}; }

    std::vector<DefaultImportLocation> default_locations() const override {
        std::vector<DefaultImportLocation> out;
        auto add = [&](const char* label, const wchar_t* env_var, const wchar_t* rel) {
            if (auto base = get_env_path(env_var)) {
                out.push_back({label, *base / rel});
            }
        };

        // Cobian Reflector
        add("Cobian Reflector", L"ProgramFiles", L"Cobian Reflector\\Lists");
        add("Cobian Reflector", L"ProgramFiles(x86)", L"Cobian Reflector\\Lists");
        add("Cobian Reflector", L"ProgramData", L"CobianSoft\\Cobian Reflector\\Lists");
        add("Cobian Reflector", L"APPDATA", L"CobianSoft\\Cobian Reflector\\Lists");

        // Cobian Backup 11
        add("Cobian Backup 11", L"ProgramFiles(x86)", L"Cobian Backup 11\\DB");
        add("Cobian Backup 11", L"ProgramFiles", L"Cobian Backup 11\\DB");
        add("Cobian Backup 11", L"ProgramData", L"CobianSoft\\Cobian Backup 11\\DB");
        add("Cobian Backup 11", L"APPDATA", L"CobianSoft\\Cobian Backup 11\\DB");

        // Cobian Backup 10
        add("Cobian Backup 10", L"ProgramFiles(x86)", L"Cobian Backup 10\\DB");
        add("Cobian Backup 10", L"ProgramFiles", L"Cobian Backup 10\\DB");

        return out;
    }

    int detect_confidence(const std::string& utf8_content, const std::string& ext_lower) const override {
        std::string clean = trim(strip_utf8_bom(utf8_content));
        if (clean.empty()) return 0;

        // Gravity 10/11 text format: `{11// ... }` or `{10// ... }`
        if (clean.find("{11//") != std::string::npos || clean.find("{10//") != std::string::npos ||
            clean.find("{09//") != std::string::npos || clean.find("{12//") != std::string::npos) {
            return 95;
        }

        // Cobian Reflector 2.x UUID-linked section format (`<§- uuid -§> ... <§§- uuid -§§>`)
        if (clean.find("<\xC2\xA7-") != std::string::npos &&
            (contains_ci(clean, "BackupTask=") || contains_ci(clean, "TaskName="))) {
            return 98;
        }

        // Cobian Reflector XML format
        if (clean.front() == '<') {
            bool has_task_list = contains_ci(clean, "<Tasks") || contains_ci(clean, "<TaskList") || contains_ci(clean, "<Task");
            bool has_cobian_hint = contains_ci(clean, "UseVSC") || contains_ci(clean, "Cobian") ||
                                   contains_ci(clean, "ScheduleType") || contains_ci(clean, "PreBackupEvents") ||
                                   contains_ci(clean, "PostBackupEvents") || contains_ci(clean, "Exclusions") ||
                                   contains_ci(clean, "Source") && contains_ci(clean, "Destination");
            if (has_task_list && has_cobian_hint) {
                return ext_lower == "lst" ? 95 : 85;
            }
        }

        // Plain INI-like Cobian fallback
        if (ext_lower == "lst" && contains_ci(clean, "Name=") && contains_ci(clean, "Source=")) {
            return 75;
        }
        return 0;
    }

    ImportResult parse(const std::string& utf8_content, const std::string& source_filename) const override {
        std::string clean = trim(strip_utf8_bom(utf8_content));
        if (clean.empty()) throw std::runtime_error("El archivo de Cobian está vacío.");
        if (clean.find("<\xC2\xA7-") != std::string::npos) {
            return parse_reflector_sections(clean, source_filename);
        }
        if (clean.front() == '<') {
            return parse_reflector_xml(clean, source_filename);
        }
        return parse_gravity_text(clean, source_filename);
    }

private:
    ImportResult parse_reflector_xml(const std::string& clean, const std::string& source_filename) const {
        XmlNode root;
        if (!parse_xml(clean, root)) {
            throw std::runtime_error("No se pudo interpretar el XML de Cobian Reflector.");
        }

        std::vector<const XmlNode*> task_nodes;
        if (to_lower(local_tag_name(root.tag)) == "task") {
            task_nodes.push_back(&root);
        } else {
            find_all_ci(root, "Task", task_nodes);
        }

        ImportResult res;
        res.provider_id = id();
        res.provider_name = "Cobian Reflector";
        std::string stem = filename_stem(source_filename);

        for (const XmlNode* tn : task_nodes) {
            ImportedTask it;
            it.task.name = child_text_any(*tn, {"Name", "TaskName", "Title"});
            if (it.task.name.empty()) it.task.name = attr_ci(*tn, "name");

            std::string en = child_text_any(*tn, {"Enabled", "Active"});
            it.task.enabled = parse_bool_str(en, true);

            std::string vss = child_text_any(*tn, {"UseVSC", "UseVSS", "VolumeShadowCopy", "ShadowCopy"});
            it.task.use_vss = parse_bool_str(vss, false);

            // Sources: <Source>...</Source> or <Sources><Source>...</Source></Sources>
            auto collect_list = [&](std::initializer_list<const char*> container_names,
                                    std::initializer_list<const char*> item_names,
                                    auto&& on_item) {
                for (const char* cname : container_names) {
                    for (const XmlNode* cont : children_ci(*tn, cname)) {
                        bool had_children = false;
                        for (const char* iname : item_names) {
                            for (const XmlNode* item : children_ci(*cont, iname)) {
                                had_children = true;
                                std::string val = trim(item->text);
                                if (val.empty()) val = child_text_any(*item, {"Path", "Value", "Name", "Folder", "Mask", "Pattern"});
                                if (val.empty()) val = attr_ci(*item, "path");
                                if (!val.empty()) on_item(val);
                            }
                        }
                        if (!had_children) {
                            std::string direct = trim(cont->text);
                            if (direct.empty()) direct = child_text_any(*cont, {"Path", "Value", "Folder", "Mask"});
                            if (direct.empty()) direct = attr_ci(*cont, "path");
                            if (!direct.empty()) {
                                for (const auto& line : split_lines(direct)) {
                                    if (!trim(line).empty()) on_item(line);
                                }
                            }
                        }
                    }
                }
            };

            collect_list({"Sources", "Source"}, {"Source", "Item", "Entry", "string", "Path"}, [&](const std::string& v) {
                parse_cobian_source_entry(v, it);
            });
            collect_list({"Destinations", "Destination"}, {"Destination", "Item", "Entry", "string", "Path"}, [&](const std::string& v) {
                parse_cobian_dest_entry(v, it);
            });
            collect_list({"Exclusions", "Exclude", "ExcludeMasks", "FilterExclude"}, {"Exclusion", "Exclude", "Item", "Mask", "string", "Pattern"}, [&](const std::string& v) {
                parse_cobian_exclude_entry(v, it);
            });

            // Schedule (may live directly under <Task> or inside <Schedule>)
            const XmlNode* sched_node = child_ci(*tn, "Schedule");
            const XmlNode* sref = sched_node ? sched_node : tn;
            std::string stype = child_text_any(*sref, {"ScheduleType", "Type", "Frequency"});
            std::string stime = child_text_any(*sref, {"Time", "StartTime", "ScheduleTime", "Hour"});
            std::string sdays = child_text_any(*sref, {"DaysOfTheWeek", "DaysOfWeek", "WeekDays", "Days"});
            std::string sint = child_text_any(*sref, {"Timer", "Interval", "TimerInterval", "Minutes", "EveryMinutes"});
            apply_cobian_schedule_type(stype, stime, sdays, sint, it);

            // Pre / Post Events
            auto collect_events = [&](std::initializer_list<const char*> names, bool is_pre) {
                for (const char* cname : names) {
                    for (const XmlNode* cont : children_ci(*tn, cname)) {
                        if (cont->children.empty()) {
                            for (const auto& line : split_lines(cont->text)) {
                                if (!trim(line).empty()) parse_cobian_event_string(line, is_pre, it);
                            }
                        } else {
                            for (const XmlNode& ev : cont->children) {
                                parse_cobian_event_node(ev, is_pre, it);
                            }
                        }
                    }
                }
            };
            collect_events({"PreBackupEvents", "PreEvents", "BeforeBackup"}, true);
            collect_events({"PostBackupEvents", "PostEvents", "AfterBackup"}, false);

            finalize_task(it.task, stem);
            res.tasks.push_back(std::move(it));
        }

        if (res.tasks.empty()) {
            res.warnings.push_back("No se encontraron bloques <Task> en el archivo de Cobian Reflector.");
        }
        return res;
    }

    ImportResult parse_gravity_text(const std::string& clean, const std::string& source_filename) const {
        ImportResult res;
        res.provider_id = id();
        res.provider_name = "Cobian Backup 11";
        std::string stem = filename_stem(source_filename);

        // Extract blocks `{11// ... }` or split by blank lines if plain key=value
        std::vector<std::string> blocks;
        size_t pos = 0;
        while (pos < clean.size()) {
            size_t open = clean.find('{', pos);
            if (open == std::string::npos) break;
            size_t close = clean.find('}', open + 1);
            if (close == std::string::npos) {
                blocks.push_back(clean.substr(open + 1));
                break;
            }
            blocks.push_back(clean.substr(open + 1, close - open - 1));
            pos = close + 1;
        }
        if (blocks.empty()) {
            blocks.push_back(clean);
        }

        for (const auto& blk : blocks) {
            std::string body = blk;
            // Strip leading `11//` or `10//` header tag if present
            if (body.size() >= 4 && body[2] == '/' && body[3] == '/') {
                body = body.substr(4);
            }

            ImportedTask it;
            std::string stype, stime, sdays, sint;
            bool saw_key = false;

            for (const auto& raw_line : split_lines(body)) {
                std::string line = trim(raw_line);
                if (line.empty()) continue;
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                saw_key = true;
                std::string k = to_lower(trim(line.substr(0, eq)));
                std::string v = trim(line.substr(eq + 1));

                if (k == "name") {
                    it.task.name = v;
                } else if (k == "enabled") {
                    it.task.enabled = parse_bool_str(v, true);
                } else if (k == "use volume shadow copies" || k == "usevsc" || k == "usevss") {
                    it.task.use_vss = parse_bool_str(v, false);
                } else if (k == "source") {
                    parse_cobian_source_entry(v, it);
                } else if (k == "destination") {
                    parse_cobian_dest_entry(v, it);
                } else if (k == "exclusions") {
                    parse_cobian_exclude_entry(v, it);
                } else if (k == "schedule type") {
                    stype = v;
                } else if (k == "time") {
                    stime = v;
                } else if (k == "days of the week" || k == "days") {
                    sdays = v;
                } else if (k == "timer") {
                    sint = v;
                } else if (k == "pre backup events" || k == "pre-backup events" || k == "preevents") {
                    parse_cobian_event_string(v, true, it);
                } else if (k == "post backup events" || k == "post-backup events" || k == "postevents") {
                    parse_cobian_event_string(v, false, it);
                }
            }

            if (!saw_key) continue;
            if (it.task.name.empty() && it.task.sources.empty() && it.original_destinations.empty()) continue;
            apply_cobian_schedule_type(stype, stime, sdays, sint, it);
            finalize_task(it.task, stem);
            res.tasks.push_back(std::move(it));
        }

        if (res.tasks.empty()) {
            res.warnings.push_back("No se encontraron tareas en el archivo .lst de Cobian Backup.");
        }
        return res;
    }

    struct ReflectorSection {
        std::vector<std::pair<std::string, std::string>> entries;

        std::string first_val(const std::string& key_lower) const {
            for (const auto& [k, v] : entries) {
                if (k == key_lower) return v;
            }
            return {};
        }

        std::vector<std::string> all_vals(const std::string& key_lower) const {
            std::vector<std::string> out;
            for (const auto& [k, v] : entries) {
                if (k == key_lower) out.push_back(v);
            }
            return out;
        }
    };

    static std::string extract_ref_uuid(const std::string& val) {
        const std::string marker = "*\xC2\xA7*";
        size_t p1 = val.find(marker);
        if (p1 == std::string::npos) return {};
        p1 += marker.size();
        size_t p2 = val.find(marker, p1);
        if (p2 == std::string::npos) return {};
        return to_lower(trim(val.substr(p1, p2 - p1)));
    }

    static std::string build_remote_uri(const std::string& scheme, const std::string& host, const std::string& dir) {
        std::string h = trim(host);
        std::string d = trim(dir);
        std::string out = scheme + "://";
        out += h.empty() ? "<sin-host>" : h;
        if (!d.empty()) {
            if (d.front() != '/') out.push_back('/');
            out += d;
        }
        return out;
    }

    ImportResult parse_reflector_sections(const std::string& clean, const std::string& source_filename) const {
        const std::string open_prefix = "<\xC2\xA7-";
        const std::string open_suffix = "-\xC2\xA7>";
        const std::string close_prefix = "<\xC2\xA7\xC2\xA7-";
        const std::string sec_sigil = "\xC2\xA7";
        const std::string pair_sep_key = "\xC2\xA7PairSeparator:";

        std::unordered_map<std::string, ReflectorSection> sections;
        std::vector<std::string> section_order;

        std::string cur_id;
        std::string cur_sep = "=";
        ReflectorSection cur_sec;
        bool in_section = false;

        auto flush_section = [&]() {
            if (!in_section || cur_id.empty()) return;
            if (sections.find(cur_id) == sections.end()) {
                section_order.push_back(cur_id);
            }
            sections[cur_id] = std::move(cur_sec);
            cur_sec = ReflectorSection{};
            cur_id.clear();
            cur_sep = "=";
            in_section = false;
        };

        for (const auto& raw_line : split_lines(clean)) {
            std::string line = trim(raw_line);
            if (line.empty()) continue;

            if (line.rfind(close_prefix, 0) == 0) {
                flush_section();
                continue;
            }
            if (line.rfind(open_prefix, 0) == 0) {
                flush_section();
                size_t end_pos = line.find(open_suffix, open_prefix.size());
                if (end_pos != std::string::npos) {
                    cur_id = to_lower(trim(line.substr(open_prefix.size(), end_pos - open_prefix.size())));
                    cur_sep = "=";
                    cur_sec = ReflectorSection{};
                    in_section = !cur_id.empty();
                }
                continue;
            }
            if (!in_section) continue;

            if (line.rfind(sec_sigil, 0) == 0) {
                if (line.size() >= pair_sep_key.size() &&
                    to_lower(line.substr(0, pair_sep_key.size())) == to_lower(pair_sep_key)) {
                    std::string sep = line.substr(pair_sep_key.size());
                    if (!sep.empty()) cur_sep = sep;
                }
                continue;
            }

            size_t sep_pos = line.find(cur_sep);
            if (sep_pos == std::string::npos) continue;
            std::string k = to_lower(trim(line.substr(0, sep_pos)));
            std::string v = trim(line.substr(sep_pos + cur_sep.size()));
            if (!k.empty()) cur_sec.entries.emplace_back(std::move(k), std::move(v));
        }
        flush_section();

        // Collect ordered task UUIDs from BackupTask references; fallback to any section with TaskName.
        std::vector<std::string> task_ids;
        std::set<std::string> seen_task_ids;
        for (const auto& sid : section_order) {
            for (const auto& ref : sections[sid].all_vals("backuptask")) {
                std::string uid = extract_ref_uuid(ref);
                if (!uid.empty() && sections.count(uid) && seen_task_ids.insert(uid).second) {
                    task_ids.push_back(std::move(uid));
                }
            }
        }
        if (task_ids.empty()) {
            for (const auto& sid : section_order) {
                if (!sections[sid].first_val("taskname").empty() && seen_task_ids.insert(sid).second) {
                    task_ids.push_back(sid);
                }
            }
        }

        ImportResult res;
        res.provider_id = id();
        res.provider_name = "Cobian Reflector";
        std::string stem = filename_stem(source_filename);

        auto resolve_endpoint = [&](const std::string& ref_val, bool is_source, ImportedTask& it) {
            std::string uid = extract_ref_uuid(ref_val);
            auto sit = sections.find(uid);
            if (uid.empty() || sit == sections.end()) return;
            const auto& sec = sit->second;
            int kind = parse_int_or(sec.first_val("sdkind"), 1);
            std::string path = sec.first_val("sdpath");

            if (kind == 2) {
                std::string ftp_uid = extract_ref_uuid(sec.first_val("sdftp"));
                auto fit = sections.find(ftp_uid);
                std::string uri = (fit != sections.end())
                    ? build_remote_uri("ftp", fit->second.first_val("ftphost"), fit->second.first_val("ftpinitialdirectory"))
                    : "ftp://<sin-datos>";
                if (is_source) {
                    it.task.enabled = false;
                    it.warnings.push_back("Origen remoto/FTP omitido: " + uri);
                } else {
                    push_unique(it.original_destinations, uri);
                    it.warnings.push_back("Destino FTP/remoto detectado (asigná un destino AoniBackup): " + uri);
                }
                return;
            }
            if (kind == 3) {
                std::string sftp_uid = extract_ref_uuid(sec.first_val("sdsftp"));
                auto fit = sections.find(sftp_uid);
                std::string uri = (fit != sections.end())
                    ? build_remote_uri("sftp", fit->second.first_val("sftphost"), fit->second.first_val("sftpinitialdirectory"))
                    : "sftp://<sin-datos>";
                if (is_source) {
                    const auto port = fit == sections.end() ? "" : fit->second.first_val("sftpport");
                    if (!port.empty() && port != "22") uri.insert(uri.find('/', 7), ":" + port);
                    push_unique(it.task.sources, uri);
                    it.task.enabled = false;
                    it.warnings.push_back("SFTP requiere preparación local y credenciales antes de activar: " + uri);
                } else {
                    push_unique(it.original_destinations, uri);
                    it.warnings.push_back("Destino SFTP/remoto detectado (asigná un destino AoniBackup): " + uri);
                }
                return;
            }

            if (!path.empty()) {
                if (is_source) {
                    push_unique(it.task.sources, path);
                    if (path.starts_with("\\\\") || path.starts_with("//")) {
                        it.task.enabled = false;
                        it.warnings.push_back("El origen UNC requiere una copia local antes de activar: " + path);
                    }
                } else {
                    push_unique(it.original_destinations, path);
                }
            }
        };

        auto resolve_events = [&](const ReflectorSection& tsec,
                                  const std::string& key_lower,
                                  bool is_pre,
                                  bool cancel_on_error,
                                  bool skip_on_error,
                                  ImportedTask& it) {
            for (const auto& ref_val : tsec.all_vals(key_lower)) {
                std::string uid = extract_ref_uuid(ref_val);
                auto eit = sections.find(uid);
                if (uid.empty() || eit == sections.end()) continue;
                const auto& ev = eit->second;
                int ev_type = parse_int_or(ev.first_val("beeventtype"), -1);
                if (ev_type == 0 || ev_type == 1 || ev_type == 2) {
                    std::string cmd = ev.first_val("beparameter1");
                    if (cmd.empty()) cmd = ev.first_val("beargument");
                    if (cmd.empty()) continue;
                    HookConfig h;
                    h.command = strip_quotes(cmd);
                    h.args = split_cmdline_args(ev.first_val("beparameter2"));
                    h.cancel_on_error = cancel_on_error;
                    h.skip_on_error = skip_on_error;
                    if (is_pre) it.task.pre_hooks.push_back(std::move(h));
                    else it.task.post_hooks.push_back(std::move(h));
                } else {
                    it.warnings.push_back(
                        std::string(is_pre ? "Evento Pre no soportado (BEEventType=" : "Evento Post no soportado (BEEventType=") +
                        std::to_string(ev_type) + ").");
                }
            }
        };

        for (const auto& tid : task_ids) {
            const auto& tsec = sections[tid];
            ImportedTask it;
            it.task.name = tsec.first_val("taskname");
            it.original_task_id = tsec.first_val("taskid");
            it.task.schedule.run_if_missed = false;
            const int copies = parse_int_or(tsec.first_val("taskfullcopiestokeep"), 0);
            if (copies > 0) {
                // Reflector counts full sets, not distinct months.
                const int days = tsec.first_val("taskbackuptype") == "0" ? copies : (std::min(copies, 10000) - 1) * 7;
                it.task.retention.daily_min_days = std::max(1, days);
            }
            it.task.enabled = parse_bool_str(tsec.first_val("taskenabled"), true);
            it.task.use_vss = parse_bool_str(tsec.first_val("taskusevolumeshadowcopies"), false);
            bool cancel_pre = parse_bool_str(tsec.first_val("taskcancelifpreeventfails"), false);
            bool skip_post = parse_bool_str(tsec.first_val("taskdonotexecuteposteventsiferror"), false);

            for (const auto& src_ref : tsec.all_vals("tasksource")) {
                resolve_endpoint(src_ref, true, it);
            }
            for (const auto& dst_ref : tsec.all_vals("taskdestination")) {
                resolve_endpoint(dst_ref, false, it);
            }

            for (const auto& ex_ref : tsec.all_vals("taskexcludefilters")) {
                std::string uid = extract_ref_uuid(ex_ref);
                auto fit = sections.find(uid);
                if (uid.empty() || fit == sections.end()) continue;
                std::string mask = fit->second.first_val("fomask");
                if (!mask.empty()) push_unique(it.task.excludes, mask);
                else it.warnings.push_back("Filtro de exclusión sin máscara (FOMask vacío) omitido.");
            }
            if (!tsec.all_vals("taskincludefilters").empty()) {
                it.warnings.push_back("La tarea tenía filtros de inclusión (TaskIncludeFilters) que no se importan automáticamente.");
            }

            for (const auto& sch_ref : tsec.all_vals("taskschedule")) {
                std::string uid = extract_ref_uuid(sch_ref);
                auto sit = sections.find(uid);
                if (uid.empty() || sit == sections.end()) continue;
                const auto& sc_sec = sit->second;
                auto& sc = it.task.schedule;
                int sch_type = parse_int_or(sc_sec.first_val("schschedule"), 6);
                parse_hhmm(sc_sec.first_val("schdateandtime"), sc.hour, sc.minute);

                switch (sch_type) {
                    case 0:
                        sc.kind = ScheduleKind::Manual;
                        it.warnings.push_back("Programación 'Una vez' convertida a Manual.");
                        break;
                    case 1:
                        sc.kind = ScheduleKind::Daily;
                        break;
                    case 2: {
                        sc.kind = ScheduleKind::Weekly;
                        std::vector<int> days;
                        for (const auto& d_str : sc_sec.all_vals("schdaysofweek")) {
                            int d = parse_int_or(d_str, -1);
                            // .NET DayOfWeek: 0=Sun, 1=Mon..6=Sat (also tolerate 7=Sun)
                            int iso = (d == 0 || d == 7) ? 7 : d;
                            if (iso >= 1 && iso <= 7 && std::find(days.begin(), days.end(), iso) == days.end()) {
                                days.push_back(iso);
                            }
                        }
                        std::sort(days.begin(), days.end());
                        sc.days = days.empty() ? std::vector<int>{1, 2, 3, 4, 5} : std::move(days);
                        break;
                    }
                    case 3:
                        sc.kind = ScheduleKind::Daily;
                        it.warnings.push_back("Programación 'Mensual' convertida a Diaria (revisá el horario).");
                        break;
                    case 4:
                        sc.kind = ScheduleKind::Manual;
                        it.warnings.push_back("Programación 'Anual' convertida a Manual.");
                        break;
                    case 5: {
                        sc.kind = ScheduleKind::Interval;
                        int mins = parse_int_or(sc_sec.first_val("schtimer"), 60);
                        sc.interval_minutes = std::max(5, mins);
                        break;
                    }
                    case 7:
                        sc.kind = ScheduleKind::Manual;
                        it.warnings.push_back("Programación 'Al iniciar' convertida a Manual.");
                        break;
                    case 6:
                    default:
                        sc.kind = ScheduleKind::Manual;
                        break;
                }
                break; // primary schedule
            }

            resolve_events(tsec, "taskprebackupevents", true, cancel_pre, false, it);
            resolve_events(tsec, "taskpostbackupevents", false, false, skip_post, it);
            for (const auto& hook : it.task.post_hooks) {
                for (const auto& arg : hook.args) {
                    if (contains_ci(arg, "Complete-Backup.ps1")) {
                        it.task.enabled = false;
                        it.warnings.push_back("Reemplazá el postevento de Cobian que requiere archivos 7z antes de activar.");
                    }
                }
            }

            finalize_task(it.task, stem);
            res.tasks.push_back(std::move(it));
        }

        if (res.tasks.empty()) {
            res.warnings.push_back("No se encontraron tareas en el archivo .lst de Cobian Reflector.");
        }
        return res;
    }
};

// ---- Provider 3: KLS Backup XML profiles (.bkp / .kls / .kbp / .xml) ----

class KlsBackupImporter final : public ImportProvider {
public:
    std::string id() const override { return "kls"; }
    std::string display_name() const override { return "KLS Backup"; }
    std::vector<std::string> file_extensions() const override { return {"bkp", "kls", "kbp", "xml"}; }

    std::vector<DefaultImportLocation> default_locations() const override {
        std::vector<DefaultImportLocation> out;
        const std::vector<std::string> primary_exts = {"bkp", "kls", "kbp"};

        auto scan_kls_root = [&](const wchar_t* env_var) {
            auto base = get_env_path(env_var);
            if (!base) return;
            fs::path root = *base / L"KLS Soft";
            std::error_code ec;
            if (!fs::is_directory(root, ec)) return;
            fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
            if (ec) return;
            for (const auto& entry : it) {
                std::error_code eec;
                if (!entry.is_directory(eec) || eec) continue;
                fs::path sub = entry.path();
                std::string label = wide_to_utf8(sub.filename().wstring());
                if (label.empty()) label = "KLS Backup";
                fs::path profiles = sub / L"Profiles";
                fs::path jobs = sub / L"Jobs";
                if (fs::is_directory(profiles, eec) && !eec) {
                    out.push_back({label, std::move(profiles)});
                } else {
                    eec.clear();
                    if (fs::is_directory(jobs, eec) && !eec) {
                        out.push_back({label, std::move(jobs)});
                    } else if (dir_has_any_extension(sub, primary_exts)) {
                        out.push_back({label, std::move(sub)});
                    }
                }
            }
        };

        scan_kls_root(L"APPDATA");
        scan_kls_root(L"ProgramData");
        scan_kls_root(L"LOCALAPPDATA");
        scan_kls_root(L"ProgramFiles");
        scan_kls_root(L"ProgramFiles(x86)");

        if (auto userprof = get_env_path(L"USERPROFILE")) {
            fs::path docs_kls = *userprof / L"Documents" / L"KLS Backup";
            std::error_code ec;
            if (fs::is_directory(docs_kls, ec) && !ec) {
                out.push_back({"KLS Backup", std::move(docs_kls)});
            }
        }
        return out;
    }

    int detect_confidence(const std::string& utf8_content, const std::string& ext_lower) const override {
        std::string clean = trim(strip_utf8_bom(utf8_content));
        if (clean.empty() || clean.front() != '<') return 0;

        bool kls_root = contains_ci(clean, "<KLSBackup") || contains_ci(clean, "<KLSBackupProfile") ||
                        contains_ci(clean, "<BackupProfile");
        if (kls_root) return 96;

        bool has_profile = contains_ci(clean, "<Profile") || contains_ci(clean, "<Profiles") || contains_ci(clean, "<Job");
        bool has_kls_child = contains_ci(clean, "<BackupItems") || contains_ci(clean, "<Target") ||
                             contains_ci(clean, "<Filters") || contains_ci(clean, "<ExcludeMasks") ||
                             contains_ci(clean, "<BeforeBackup") || contains_ci(clean, "<AfterBackup");
        if (has_profile && has_kls_child) {
            if (ext_lower == "bkp" || ext_lower == "kls" || ext_lower == "kbp") return 92;
            return 82;
        }
        return 0;
    }

    ImportResult parse(const std::string& utf8_content, const std::string& source_filename) const override {
        std::string clean = trim(strip_utf8_bom(utf8_content));
        XmlNode root;
        if (!parse_xml(clean, root)) {
            throw std::runtime_error("No se pudo interpretar el archivo XML de KLS Backup.");
        }

        std::vector<const XmlNode*> profile_nodes;
        std::string rtag = to_lower(local_tag_name(root.tag));
        if (rtag == "profile" || rtag == "klsbackupprofile" || rtag == "backupprofile" || rtag == "job") {
            profile_nodes.push_back(&root);
        } else {
            find_all_ci(root, "Profile", profile_nodes);
            if (profile_nodes.empty()) find_all_ci(root, "BackupProfile", profile_nodes);
            if (profile_nodes.empty()) find_all_ci(root, "Job", profile_nodes);
            if (profile_nodes.empty()) profile_nodes.push_back(&root);
        }

        ImportResult res;
        res.provider_id = id();
        res.provider_name = display_name();
        std::string stem = filename_stem(source_filename);

        for (const XmlNode* pn : profile_nodes) {
            ImportedTask it;
            const XmlNode* gen = child_ci(*pn, "General");
            if (gen) {
                it.task.name = child_text_any(*gen, {"Name", "ProfileName", "Title", "Description"});
                std::string en = child_text_any(*gen, {"Enabled", "Active"});
                if (!en.empty()) it.task.enabled = parse_bool_str(en, true);
                std::string vss = child_text_any(*gen, {"UseVSS", "VSS", "ShadowCopy"});
                if (!vss.empty()) it.task.use_vss = parse_bool_str(vss, false);
            }
            if (it.task.name.empty()) it.task.name = child_text_any(*pn, {"Name", "ProfileName", "Title"});
            if (it.task.name.empty()) it.task.name = attr_ci(*pn, "name");

            std::string en_root = child_text_any(*pn, {"Enabled", "Active"});
            if (!en_root.empty()) it.task.enabled = parse_bool_str(en_root, it.task.enabled);
            std::string vss_root = child_text_any(*pn, {"UseVSS", "VSS", "ShadowCopy"});
            if (!vss_root.empty()) it.task.use_vss = parse_bool_str(vss_root, it.task.use_vss);

            // Sources: <BackupItems>, <Items>, <Sources>
            auto parse_source_node = [&](const XmlNode& item) {
                std::string itype = to_lower(attr_ci(item, "type"));
                if (itype.empty()) itype = to_lower(child_text_ci(item, "Type"));
                if (itype.find("registry") != std::string::npos ||
                    itype.find("sql") != std::string::npos ||
                    itype.find("mysql") != std::string::npos ||
                    itype.find("postgres") != std::string::npos ||
                    itype.find("outlook") != std::string::npos ||
                    itype.find("ftp") != std::string::npos ||
                    itype.find("cloud") != std::string::npos ||
                    itype.find("plugin") != std::string::npos) {
                    std::string label = child_text_any(item, {"Path", "Name", "DisplayName"});
                    if (label.empty()) label = attr_ci(item, "path");
                    it.warnings.push_back("Elemento no soportado omitido (" + itype + "): " + label);
                    return;
                }
                std::string path = child_text_any(item, {"Path", "Folder", "Source", "Value", "File"});
                if (path.empty()) path = attr_ci(item, "path");
                if (path.empty()) path = trim(item.text);
                if (!path.empty()) {
                    if (is_remote_uri(path)) {
                        it.warnings.push_back("Origen remoto omitido: " + path);
                    } else {
                        push_unique(it.task.sources, strip_quotes(path));
                    }
                }
            };

            for (const char* cname : {"BackupItems", "Items", "Sources"}) {
                for (const XmlNode* cont : children_ci(*pn, cname)) {
                    if (cont->children.empty()) {
                        for (const auto& line : split_lines(cont->text)) {
                            std::string p = strip_quotes(line);
                            if (!p.empty()) push_unique(it.task.sources, p);
                        }
                    } else {
                        for (const XmlNode& item : cont->children) {
                            parse_source_node(item);
                        }
                    }
                }
            }

            // Destinations: <Target>, <Targets>, <Destination>, <Destinations>
            auto parse_target_node = [&](const XmlNode& tn) {
                std::string ttype = to_lower(attr_ci(tn, "type"));
                if (ttype.empty()) ttype = to_lower(child_text_ci(tn, "Type"));
                std::string path = child_text_any(tn, {"Path", "Folder", "Location", "Destination", "Value", "Directory"});
                if (path.empty()) path = attr_ci(tn, "path");
                if (path.empty()) path = trim(tn.text);
                if (!path.empty()) {
                    push_unique(it.original_destinations, strip_quotes(path));
                    if (ttype.find("ftp") != std::string::npos ||
                        ttype.find("cloud") != std::string::npos ||
                        ttype.find("s3") != std::string::npos ||
                        ttype.find("webdav") != std::string::npos ||
                        is_remote_uri(path)) {
                        it.warnings.push_back("Destino remoto/nube detectado (asigná un destino AoniBackup): " + path);
                    }
                }
            };

            for (const char* cname : {"Target", "Targets", "Destination", "Destinations"}) {
                for (const XmlNode* cont : children_ci(*pn, cname)) {
                    std::string direct = child_text_any(*cont, {"Path", "Folder", "Location", "Destination", "Directory"});
                    if (!direct.empty() || cont->children.empty()) {
                        parse_target_node(*cont);
                    } else {
                        for (const XmlNode& ch : cont->children) {
                            parse_target_node(ch);
                        }
                    }
                }
            }

            // Exclusions: <Filters>, <Exclusions>, <Exclude>, <ExcludeMasks>
            auto add_excludes_text = [&](const std::string& text) {
                for (const auto& tok : split_delimited_values(text, ";\r\n")) {
                    push_unique(it.task.excludes, tok);
                }
            };
            for (const char* cname : {"Filters", "Exclusions"}) {
                for (const XmlNode* cont : children_ci(*pn, cname)) {
                    std::string mask = child_text_any(*cont, {"Exclude", "ExcludeMasks", "ExcludeFiles", "ExcludeFolders", "Mask"});
                    if (!mask.empty()) add_excludes_text(mask);
                    for (const XmlNode& ch : cont->children) {
                        std::string tag_l = to_lower(local_tag_name(ch.tag));
                        if (tag_l.find("exclude") != std::string::npos || tag_l == "filter" || tag_l == "mask" || tag_l == "item") {
                            std::string val = child_text_any(ch, {"Mask", "Pattern", "Path", "Value"});
                            if (val.empty()) val = attr_ci(ch, "mask");
                            if (val.empty()) val = attr_ci(ch, "pattern");
                            if (val.empty()) val = trim(ch.text);
                            if (!val.empty()) add_excludes_text(val);
                        }
                    }
                }
            }
            for (const char* cname : {"Exclude", "ExcludeMasks"}) {
                for (const XmlNode* cont : children_ci(*pn, cname)) {
                    add_excludes_text(cont->text);
                }
            }

            // Schedule
            if (const XmlNode* sc = child_ci(*pn, "Schedule")) {
                std::string stype = to_lower(child_text_any(*sc, {"Type", "Frequency", "Mode"}));
                std::string stime = child_text_any(*sc, {"Time", "StartTime", "RunAt"});
                std::string sdays = child_text_any(*sc, {"Days", "DaysOfWeek", "WeekDays"});
                std::string sint = child_text_any(*sc, {"IntervalMinutes", "Minutes", "Interval"});
                std::string shours = child_text_any(*sc, {"IntervalHours", "Hours", "EveryHours"});

                parse_hhmm(stime, it.task.schedule.hour, it.task.schedule.minute);
                if (stype == "daily" || stype == "day") {
                    it.task.schedule.kind = ScheduleKind::Daily;
                } else if (stype == "weekly" || stype == "week") {
                    it.task.schedule.kind = ScheduleKind::Weekly;
                    parse_cobian_days(sdays, it.task.schedule.days);
                    if (it.task.schedule.days.empty()) it.task.schedule.days = {1, 2, 3, 4, 5};
                } else if (stype == "interval" || stype == "hourly" || stype == "periodic" || stype == "minutes") {
                    it.task.schedule.kind = ScheduleKind::Interval;
                    int mins = !sint.empty() ? parse_int_or(sint, 60) : (parse_int_or(shours, 1) * 60);
                    it.task.schedule.interval_minutes = std::max(5, mins);
                } else if (stype == "manual" || stype == "none" || stype.empty()) {
                    it.task.schedule.kind = ScheduleKind::Manual;
                } else {
                    it.task.schedule.kind = ScheduleKind::Manual;
                    it.warnings.push_back("Programación KLS no reconocida (" + stype + "), convertida a Manual.");
                }
            }

            // Pre / Post hooks
            auto parse_kls_hooks = [&](std::initializer_list<const char*> names, bool is_pre) {
                for (const char* cname : names) {
                    for (const XmlNode* hn : children_ci(*pn, cname)) {
                        std::string cmd = child_text_any(*hn, {"Command", "Program", "Executable", "File", "Path"});
                        std::string args = child_text_any(*hn, {"Parameters", "Arguments", "Args"});
                        if (cmd.empty() && hn->children.empty()) cmd = trim(hn->text);
                        if (!cmd.empty()) {
                            HookConfig h;
                            h.command = strip_quotes(cmd);
                            h.args = split_cmdline_args(args);
                            if (is_pre) it.task.pre_hooks.push_back(std::move(h));
                            else it.task.post_hooks.push_back(std::move(h));
                        }
                    }
                }
            };
            parse_kls_hooks({"BeforeBackup", "PreBackup", "PreEvents"}, true);
            parse_kls_hooks({"AfterBackup", "PostBackup", "PostEvents"}, false);

            finalize_task(it.task, stem);
            if (!it.task.sources.empty() || !it.original_destinations.empty() || !it.warnings.empty()) {
                res.tasks.push_back(std::move(it));
            }
        }

        if (res.tasks.empty()) {
            res.warnings.push_back("No se encontraron perfiles/tareas en el archivo de KLS Backup.");
        }
        return res;
    }
};

} // namespace

// ---- Encoding-aware text file loader ----

std::string read_text_file_auto_utf8(const fs::path& file_path) {
    std::ifstream is(file_path, std::ios::binary);
    if (!is) {
        throw std::runtime_error("No se pudo abrir el archivo: " + wide_to_utf8(file_path.wstring()));
    }
    std::string bytes((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    if (bytes.empty()) return {};

    // UTF-8 BOM
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        return bytes.substr(3);
    }

    // UTF-16 LE BOM (used by Cobian Backup 11 Gravity .lst files)
    if (bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE) {
        size_t n_chars = (bytes.size() - 2) / 2;
        std::wstring w(n_chars, L'\0');
        std::copy_n(bytes.data() + 2, n_chars * 2, reinterpret_cast<char*>(w.data()));
        return wide_to_utf8(w);
    }

    // UTF-16 BE BOM
    if (bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFE &&
        static_cast<unsigned char>(bytes[1]) == 0xFF) {
        size_t n_chars = (bytes.size() - 2) / 2;
        std::wstring w(n_chars, L'\0');
        for (size_t i = 0; i < n_chars; ++i) {
            unsigned char hi = static_cast<unsigned char>(bytes[2 + i * 2]);
            unsigned char lo = static_cast<unsigned char>(bytes[2 + i * 2 + 1]);
            w[i] = static_cast<wchar_t>((static_cast<uint16_t>(hi) << 8) | lo);
        }
        return wide_to_utf8(w);
    }

    // Validate strict UTF-8; if invalid, fall back to Windows ANSI (CP_ACP)
    int utf8_len = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (utf8_len > 0) {
        return bytes;
    }
    int acp_len = MultiByteToWideChar(
        CP_ACP, 0,
        bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (acp_len <= 0) return bytes;
    std::wstring w(static_cast<size_t>(acp_len), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), w.data(), acp_len);
    return wide_to_utf8(w);
}

// ---- ImporterRegistry ----

const ImporterRegistry& ImporterRegistry::default_registry() {
    static const ImporterRegistry instance = []() {
        ImporterRegistry reg;
        reg.register_provider(std::make_unique<AoniJsonImporter>());
        reg.register_provider(std::make_unique<CobianImporter>());
        reg.register_provider(std::make_unique<KlsBackupImporter>());
        // Future backupers: register additional ImportProvider implementations here.
        return reg;
    }();
    return instance;
}

void ImporterRegistry::register_provider(std::unique_ptr<ImportProvider> provider) {
    if (provider) providers_.push_back(std::move(provider));
}

ImportResult ImporterRegistry::import_file(
    const fs::path& file_path,
    const std::string& forced_provider_id) const {
    std::string content = read_text_file_auto_utf8(file_path);
    std::string fname = wide_to_utf8(file_path.filename().wstring());
    return import_text(content, fname, forced_provider_id);
}

ImportResult ImporterRegistry::import_text(
    const std::string& utf8_content,
    const std::string& filename_hint,
    const std::string& forced_provider_id) const {
    if (!forced_provider_id.empty()) {
        for (const auto& p : providers_) {
            if (p->id() == forced_provider_id) {
                return p->parse(utf8_content, filename_hint);
            }
        }
        throw std::runtime_error("Importador no encontrado: " + forced_provider_id);
    }

    std::string ext;
    size_t dot = filename_hint.rfind('.');
    if (dot != std::string::npos && dot + 1 < filename_hint.size()) {
        ext = to_lower(filename_hint.substr(dot + 1));
    }

    const ImportProvider* best = nullptr;
    int best_score = 0;
    for (const auto& p : providers_) {
        int score = p->detect_confidence(utf8_content, ext);
        if (score > best_score) {
            best_score = score;
            best = p.get();
        }
    }

    if (!best || best_score <= 0) {
        throw std::runtime_error(
            "Formato no reconocido. Formatos soportados actualmente: "
            "Cobian Reflector / Backup 11 (.lst), KLS Backup (.bkp/.kls/.xml) y AoniBackup (.json).");
    }

    return best->parse(utf8_content, filename_hint);
}

std::vector<DiscoveredImportSource> ImporterRegistry::discover_default_sources(
    const std::string& provider_id) const {
    std::vector<DiscoveredImportSource> results;
    std::set<std::wstring> seen_dirs;

    for (const auto& p : providers_) {
        if (!provider_id.empty() && p->id() != provider_id) continue;
        const auto exts = p->file_extensions();

        for (const auto& loc : p->default_locations()) {
            if (loc.directory.empty()) continue;
            std::error_code ec;
            if (!fs::is_directory(loc.directory, ec) || ec) continue;

            std::wstring norm_key = loc.directory.lexically_normal().wstring();
            std::transform(norm_key.begin(), norm_key.end(), norm_key.begin(), [](wchar_t c) {
                return static_cast<wchar_t>(towlower(c));
            });
            while (!norm_key.empty() && (norm_key.back() == L'\\' || norm_key.back() == L'/')) {
                norm_key.pop_back();
            }
            if (!seen_dirs.insert(norm_key).second) continue;

            DiscoveredImportSource src;
            src.provider_id = p->id();
            src.provider_name = p->display_name();
            src.label = loc.label.empty() ? p->display_name() : loc.label;
            src.directory = loc.directory;

            std::error_code it_ec;
            fs::directory_iterator it(loc.directory, fs::directory_options::skip_permission_denied, it_ec);
            if (!it_ec) {
                for (const auto& entry : it) {
                    std::error_code eec;
                    if (!entry.is_regular_file(eec) || eec) continue;
                    std::string ext = to_lower_path_ext(entry.path());
                    if (std::find(exts.begin(), exts.end(), ext) != exts.end()) {
                        src.files.push_back(entry.path());
                    }
                }
            }

            std::sort(src.files.begin(), src.files.end(), [](const fs::path& a, const fs::path& b) {
                std::string af = to_lower(wide_to_utf8(a.filename().wstring()));
                std::string bf = to_lower(wide_to_utf8(b.filename().wstring()));
                bool a_main = (af == "mainlist.lst");
                bool b_main = (bf == "mainlist.lst");
                if (a_main != b_main) return a_main;

                std::string ae = to_lower_path_ext(a);
                std::string be = to_lower_path_ext(b);
                bool a_prim = (ae == "lst" || ae == "bkp" || ae == "kls" || ae == "kbp");
                bool b_prim = (be == "lst" || be == "bkp" || be == "kls" || be == "kbp");
                if (a_prim != b_prim) return a_prim;

                return af < bf;
            });

            results.push_back(std::move(src));
        }
    }

    std::stable_sort(results.begin(), results.end(), [](const DiscoveredImportSource& a, const DiscoveredImportSource& b) {
        return (!a.files.empty()) > (!b.files.empty());
    });

    return results;
}

std::optional<fs::path> ImporterRegistry::best_default_directory(
    const std::string& provider_id) const {
    auto sources = discover_default_sources(provider_id);
    if (sources.empty()) return std::nullopt;
    return sources.front().directory;
}

} // namespace aoni
