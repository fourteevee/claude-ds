# Changelog

## 1.3.1
Fixes from a code review of 1.3.0.
- Security: file tools reject path segments ending in a dot or space, which could get past the protection of
  `config.ini` and the system folders; Claude DS's own record files can't be replaced through them either.
- Security: the approval dialog ignores input for its first 0.7 seconds, so a key press already under way can't
  approve a change.
- Fixed memory corruption when taking photos, and an out-of-bounds read on damaged zip files.
- "Try again" no longer repeats downloads or installs that had already finished.
- Empty replies are explained; "Max tokens" now offers 2048 to 16384 (default 8192).
- Web search results display correctly, and Stop works during downloads.

## 1.3.0
Streaming replies, saved chats, quick replies, summaries of long chats, memory file, web search, camera,
settings screen, usage and cost, dark theme, lid and Wi-Fi handling, low-battery warning, play stats, homebrew
update check, and removal of icons Claude DS added.

## 1.2.1
New font (Monogram).

## 1.2.0
Search and download homebrew from Universal-DB; add DSi Menu icons.

## 1.1.1
Fixed a crash while sending larger requests.
