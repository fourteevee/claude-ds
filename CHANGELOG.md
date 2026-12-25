# Changelog

## 1.4.0
- Title screen: start a new session, load a saved one, settings, credits.
- **Sessions are no longer saved by themselves.** Press Save (or Menu > Save session) to keep one; from then on it
  saves after every reply, as does a session you loaded. Leaving an unsaved session asks first. Saved sessions can
  be deleted from the list. The log leaves out what was said in unsaved sessions.
- Claude can download files from any HTTPS site, each one behind a red full-screen warning, and extract zips.
- Claude can write small C programs and run them on the DSi (its own compiler and a sandbox: a program sees only
  the files you approved).
- Claude can inspect DS games and patch their code with ARM/Thumb assembly. It always makes a patched copy.
- Pokemon Mystery Dungeon rescues: ask Claude to solve one, or all, and it finds the saves of Explorers of Time, Darkness
  and Sky (and hacks of them) that wait for a rescue and answers the SOS in the save. Each save is backed up first.
- Claude can read web pages it was given or found (when web search is on).
- Swipe typing (English): slide the stylus from letter to letter; other guesses appear below the text. A space follows
  each word, and moves behind punctuation typed after it.
- New keyboard layout: around the letters only keys of a normal ANSI keyboard, Shift types their second characters,
  and all other symbols are on two extra pages (`?123` and `=\<`).
- Photos can be chosen from the SD card (JPEG), with previews. They are turned upright; their EXIF data, such as
  the place, is not sent.
- The keyboard works with the D-pad and A; the cursor can be moved with the stylus or the D-pad.
- Background music: five original loops, with volume setting and off.
- Voice input through a speech-to-text service of your choice (needs setting up in `config.ini`).
- Approval dialogs show everything: long requests scroll instead of being cut off.
- Saved sessions keep working after an update or a changed `memory.txt`.
- Fixed: the app could hang for good when the Wi-Fi connection was lost, and did not notice the loss or reconnect.
- Fixed: DSWiFi ran network timers in two threads at once, which could damage the list of connections.
- Fixed: the camera could freeze the app, in the preview or when taking a photo.
- If the app ever stops responding, a screen now shows where, and the log lists the steps before it.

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
