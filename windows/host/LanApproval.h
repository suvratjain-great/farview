#pragma once
// Turning LAN mode on under the Remote Unlock service needs an administrator.
//
// Its host runs as SYSTEM and can drive the lock screen and UAC prompts, while
// settings.json is writable by the logged-in user. Without this, a program
// running as that user could enable the LAN listener with a passcode of its own
// choosing. The approval is kept in HKLM, which only administrators write.
namespace tv::lan {

// The host's refusal; panel and CLI ask for approval when they see it.
inline constexpr const char* kNeedsApproval = "LAN mode needs administrator approval.";

bool approved();
// Whether an administrator's choice has been written at all.
bool recorded();
void forget();
// Requires elevation (or SYSTEM).
bool setApproved(bool allowed);
// Shows the Windows elevation prompt. True once approval is recorded.
bool requestApproval();

}  // namespace tv::lan
