#pragma once
#include <string>

// This build has no automatic updater: it never asks a server for new versions.
// What remains are the file helpers other parts of the app rely on.
namespace tv::updater {

// Reads FILEVERSION from the current executable's version resource (fallback "1.0.0").
std::string currentVersion();

// Computes lowercase 64-hex SHA-256 of a file using Windows CNG (BCrypt).
std::string computeFileSha256(const std::wstring& filePath);

// Returns the raw WinVerifyTrust status for a file (ERROR_SUCCESS on valid signature).
long verifyAuthenticodeSignature(const std::wstring& filePath);

} // namespace tv::updater
