#include "SteamLocator.h"

#include <cctype>

namespace i2v {

namespace {

struct Tok {
    enum Kind { Str, Open, Close, End } kind;
    std::string text;
};

std::vector<Tok> lex(const std::string& s) {
    std::vector<Tok> out;
    size_t p = 0;
    while (p < s.size()) {
        char c = s[p];
        if (std::isspace((unsigned char)c)) { ++p; continue; }
        if (c == '/' && p + 1 < s.size() && s[p + 1] == '/') {
            while (p < s.size() && s[p] != '\n') ++p;
            continue;
        }
        if (c == '{') { out.push_back({Tok::Open, ""}); ++p; continue; }
        if (c == '}') { out.push_back({Tok::Close, ""}); ++p; continue; }
        if (c == '"') {
            ++p;
            std::string t;
            while (p < s.size() && s[p] != '"') {
                if (s[p] == '\\' && p + 1 < s.size()) {
                    char e = s[p + 1];
                    t += e == 'n' ? '\n' : e == 't' ? '\t' : e;
                    p += 2;
                    continue;
                }
                t += s[p++];
            }
            ++p;
            out.push_back({Tok::Str, t});
            continue;
        }
        // Unquoted token
        std::string t;
        while (p < s.size() && !std::isspace((unsigned char)s[p]) && s[p] != '{' && s[p] != '}' && s[p] != '"') t += s[p++];
        out.push_back({Tok::Str, t});
    }
    out.push_back({Tok::End, ""});
    return out;
}

bool isNumber(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (!std::isdigit((unsigned char)c)) return false;
    return true;
}

}  // namespace

std::vector<std::string> parseLibraryFolders(const std::string& text) {
    std::vector<std::string> libs;
    auto toks = lex(text);
    int depth = 0;
    for (size_t i = 0; i + 1 < toks.size(); ++i) {
        const Tok& t = toks[i];
        if (t.kind == Tok::Open) { ++depth; continue; }
        if (t.kind == Tok::Close) { --depth; continue; }
        if (t.kind != Tok::Str || toks[i + 1].kind != Tok::Str) continue;
        const std::string& key = t.text;
        const std::string& val = toks[i + 1].text;
        // New format: "N" { "path" "..." }. Old format: "N" "path" at depth 1.
        if (key == "path" || (depth == 1 && isNumber(key) && !val.empty() && !isNumber(val))) {
            bool dup = false;
            for (auto& l : libs) if (l == val) dup = true;
            if (!dup) libs.push_back(val);
        }
        ++i;  // skip value
    }
    return libs;
}

std::string parseAcfInstallDir(const std::string& text) {
    auto toks = lex(text);
    for (size_t i = 0; i + 1 < toks.size(); ++i)
        if (toks[i].kind == Tok::Str && toks[i + 1].kind == Tok::Str) {
            std::string k = toks[i].text;
            for (auto& c : k) c = char(std::tolower((unsigned char)c));
            if (k == "installdir") return toks[i + 1].text;
            ++i;
        }
    return "";
}

}  // namespace i2v
