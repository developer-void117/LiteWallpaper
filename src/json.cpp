#include "json.h"

#include <cstdlib>
#include <cwchar>

#include "util.h"

namespace {

class Parser {
public:
    explicit Parser(const std::wstring& text) : p_(text.c_str()), end_(p_ + text.size()) {}

    bool Document(Json& out) {
        if (!Value(out, 0)) return false;
        Space();
        return p_ == end_;
    }

private:
    void Space() {
        while (p_ < end_ && (*p_ == L' ' || *p_ == L'\t' || *p_ == L'\r' || *p_ == L'\n')) ++p_;
    }
    bool Take(wchar_t c) {
        Space();
        if (p_ >= end_ || *p_ != c) return false;
        ++p_;
        return true;
    }
    bool Word(const wchar_t* word) {
        const size_t n = wcslen(word);
        if (static_cast<size_t>(end_ - p_) < n || wcsncmp(p_, word, n) != 0) return false;
        p_ += n;
        return true;
    }

    bool String(std::wstring& out) {
        if (!Take(L'"')) return false;
        while (p_ < end_) {
            wchar_t c = *p_++;
            if (c == L'"') return true;
            if (c != L'\\') {
                out += c;
                continue;
            }
            if (p_ >= end_) return false;
            c = *p_++;
            switch (c) {
                case L'"': case L'\\': case L'/': out += c; break;
                case L'b': out += L'\b'; break;
                case L'f': out += L'\f'; break;
                case L'n': out += L'\n'; break;
                case L'r': out += L'\r'; break;
                case L't': out += L'\t'; break;
                case L'u': {
                    if (end_ - p_ < 4) return false;
                    unsigned value = 0;
                    for (int i = 0; i < 4; ++i) {
                        const wchar_t h = *p_++;
                        value <<= 4;
                        if (h >= L'0' && h <= L'9') value |= h - L'0';
                        else if (h >= L'a' && h <= L'f') value |= h - L'a' + 10;
                        else if (h >= L'A' && h <= L'F') value |= h - L'A' + 10;
                        else return false;
                    }
                    out += static_cast<wchar_t>(value);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    bool Value(Json& out, int depth) {
        if (depth > 32) return false;
        Space();
        if (p_ >= end_) return false;
        switch (*p_) {
            case L'{':
                ++p_;
                out.type = Json::Type::Object;
                if (Take(L'}')) return true;
                do {
                    std::pair<std::wstring, Json> member;
                    if (!String(member.first) || !Take(L':') || !Value(member.second, depth + 1)) return false;
                    out.members.push_back(std::move(member));
                } while (Take(L','));
                return Take(L'}');
            case L'[':
                ++p_;
                out.type = Json::Type::Array;
                if (Take(L']')) return true;
                do {
                    if (!Value(out.items.emplace_back(), depth + 1)) return false;
                } while (Take(L','));
                return Take(L']');
            case L'"':
                out.type = Json::Type::String;
                return String(out.string);
            case L't':
                out.type = Json::Type::Bool;
                out.boolean = true;
                return Word(L"true");
            case L'f':
                out.type = Json::Type::Bool;
                return Word(L"false");
            case L'n':
                return Word(L"null");
            default: {
                wchar_t* stop = nullptr;
                out.type = Json::Type::Number;
                out.number = wcstod(p_, &stop);
                if (stop == p_ || stop > end_) return false;
                p_ = stop;
                return true;
            }
        }
    }

    const wchar_t* p_;
    const wchar_t* end_;
};

}  // namespace

std::optional<Json> Json::Parse(const std::string& utf8) {
    std::wstring text = Widen(utf8);
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);
    Json root;
    if (!Parser(text).Document(root)) return std::nullopt;
    return root;
}

const Json* Json::Find(const wchar_t* name) const {
    for (const auto& [key, value] : members) {
        if (key == name) return &value;
    }
    return nullptr;
}

std::wstring Json::Text(const wchar_t* name, const wchar_t* fallback) const {
    const Json* value = Find(name);
    return value && value->type == Type::String ? value->string : fallback;
}

bool Json::Flag(const wchar_t* name, bool fallback) const {
    const Json* value = Find(name);
    return value && value->type == Type::Bool ? value->boolean : fallback;
}

std::wstring JsonQuote(const std::wstring& text) {
    std::wstring out = L"\"";
    for (const wchar_t c : text) {
        if (c == L'"' || c == L'\\') {
            out += L'\\';
            out += c;
        } else if (c < 0x20) {
            wchar_t escaped[8];
            swprintf_s(escaped, L"\\u%04x", c);
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + L"\"";
}
