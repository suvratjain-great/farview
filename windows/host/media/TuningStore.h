#pragma once
// Where the encoder switches (EncoderTuning.h) are kept: REG_DWORD values under
// SOFTWARE\Farview\Tuning. A host running as SYSTEM, as under Remote unlock,
// reads only HKLM, which administrators alone write. A host running as the user
// also reads HKCU, whose values win: they affect that user's own host only.
#include "../ServiceIdentity.h"
#include "EncoderTuning.h"
#include <windows.h>
#include <atomic>
#include <string>

namespace tv {

// Where the video code writes what it did with the switches. Set by the host's
// network code, which has the log; null in the tests.
inline std::atomic<void (*)(const std::string&)> tuningLog{nullptr};

inline constexpr const wchar_t* kTuningKey = L"SOFTWARE\\Farview\\Tuning";

inline EncoderTuning readEncoderTuning() {
    static const bool system = runningAsSystem();
    EncoderTuning tuning;
    auto from = [&](HKEY hive) {
        auto value = [&](const wchar_t* name, void (*set)(EncoderTuning&, uint32_t)) {
            DWORD data = 0, size = sizeof(data);
            if (RegGetValueW(hive, kTuningKey, name, RRF_RT_REG_DWORD | 0x00010000 /* 64-bit view */, nullptr, &data,
                             &size) == ERROR_SUCCESS)
                set(tuning, data);
        };
        value(L"VbvMilliseconds", setVbvMs);
        value(L"H264KeyframeSeconds", setH264KeyframeSeconds);
        value(L"QualityVsSpeed", setQualityVsSpeed);
    };
    from(HKEY_LOCAL_MACHINE);
    if (!system) from(HKEY_CURRENT_USER);
    return tuning;
}

}  // namespace tv
