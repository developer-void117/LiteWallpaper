#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Just enough JSON for the settings file and GitHub's release reply.
struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::wstring string;
    std::vector<Json> items;
    std::vector<std::pair<std::wstring, Json>> members;

    static std::optional<Json> Parse(const std::string& utf8);

    const Json* Find(const wchar_t* name) const;
    std::wstring Text(const wchar_t* name, const wchar_t* fallback = L"") const;
    bool Flag(const wchar_t* name, bool fallback) const;
};

std::wstring JsonQuote(const std::wstring& text);
