#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

// The command line the service gives its host child. It carries the names of the events the two
// share: a name that another local user could guess could also be taken before the service
// creates it, or left waiting to be signalled.
namespace tv::hostargs {

inline constexpr std::wstring_view kStopEventPrefix = L"Global\\TailRemote.ServiceStop.";
inline constexpr std::wstring_view kSasEventPrefix = L"Global\\TailRemote.SendSAS.";
inline constexpr size_t kEventNonceHexLen = 64;

struct ChildArgs {
    std::wstring stopEvent;
    std::wstring sasEvent;
};

// The prefix followed by the random part, in lowercase hex.
inline bool isServiceEventName(std::wstring_view name, std::wstring_view prefix) {
    if (name.size() != prefix.size() + kEventNonceHexLen || !name.starts_with(prefix)) return false;
    for (const wchar_t c : name.substr(prefix.size())) {
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
    }
    return true;
}

inline std::wstring buildChildArgs(const ChildArgs& args) {
    std::wstring out = L"--host";
    if (!args.stopEvent.empty()) out += L" --stop-event " + args.stopEvent;
    if (!args.sasEvent.empty()) out += L" --sas-event " + args.sasEvent;
    return out;
}

// `text` is the command line after the program name. False unless it is a host command line.
inline bool parseChildArgs(std::wstring_view text, ChildArgs& out) {
    const auto next = [&text]() {
        const size_t start = text.find_first_not_of(L' ');
        if (start == std::wstring_view::npos) {
            text = {};
            return std::wstring_view{};
        }
        const size_t end = text.find(L' ', start);
        const std::wstring_view token = text.substr(start, end == std::wstring_view::npos ? end : end - start);
        text = end == std::wstring_view::npos ? std::wstring_view{} : text.substr(end);
        return token;
    };
    if (next() != L"--host") return false;
    ChildArgs parsed;
    for (auto option = next(); !option.empty(); option = next()) {
        const std::wstring_view value = next();
        if (option == L"--stop-event" && isServiceEventName(value, kStopEventPrefix)) {
            parsed.stopEvent = value;
        } else if (option == L"--sas-event" && isServiceEventName(value, kSasEventPrefix)) {
            parsed.sasEvent = value;
        } else {
            return false;
        }
    }
    out = std::move(parsed);
    return true;
}

}
