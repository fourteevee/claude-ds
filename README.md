# Claude DS

An unofficial Claude client for the **Nintendo DSi**, built with [BlocksDS](https://blocksds.skylyrac.net/).
It talks to the Anthropic Messages API over TLS using the DSi's own saved Wi-Fi connections (WPA2 works).
You can chat, draw or take a photo for Claude, and let it look after homebrew on your SD card.

![Claude DS screens](docs/screenshots.png)

*Rendered by the PC preview tool from the app's own drawing code.*

> **Unofficial.** Not made, affiliated with or endorsed by Anthropic or Nintendo. "Claude" is a trademark of
> Anthropic; "Nintendo DSi" is a trademark of Nintendo. You need your own Anthropic API key, and usage is
> billed to you.

> **Status:** 1.4.0 is a pre-release. An earlier build of it ran on a real DSi: chat, sessions, typing, music and small programs
> worked, but the camera, long approval questions and downloads could freeze it. The fixes for that, the photo picker and the
> rescue tool have only been tested on a PC so far (the rescues also in an emulator). 1.3.1 is the last version confirmed on a real DSi. Back up your SD card before installing.

## Features
- Streaming replies, quick-reply buttons, sessions you can save, long-chat summaries and a small memory file
- On-screen keyboard (tap, swipe or D-pad), drawing canvas, DSi camera and photos from the SD card, sent to Claude as images
- Voice input through a speech-to-text service you choose (optional)
- Quiet background music: five original loops
- Web search (optional), usage and cost estimate, light and dark themes
- SD card tools: browse and search, read text files, and with your approval on screen move and copy files,
  download homebrew from [Universal-DB](https://db.universal-team.net), and add DSi Menu icons
- Downloads from any other HTTPS site, each behind a red warning
- Small C programs that Claude writes and runs on the DSi itself, and assembly patches for DS games (always on a copy)
- Friend rescues in Pokemon Mystery Dungeon: Explorers of Time, Darkness and Sky, solved in the save file

## Requirements
- A DSi or DSi XL with homebrew access: hiyaCFW (for a DSi Menu icon) or TWiLight Menu++. DSi mode is
  required, so an original DS or DS Lite won't work.
- An [Anthropic API key](https://platform.claude.com/settings/keys) with credits. Claude.ai subscription
  logins can't be used by third-party apps.
- For `install_to_dsi_menu`: hiyaCFW, plus `sd:/_nds/ntr-forwarder/sdcard.nds` and nds-bootstrap
  (see the [DS-Homebrew wiki](https://wiki.ds-homebrew.com/ds-index/forwarders.html?tab=dsi-sd-card)).

## Install
1. Download the zip from [Releases](../../releases) and back up your SD card.
2. **TWiLight Menu++:** copy `ClaudeDS.dsi` and the `_nds` folder to the root of the SD card.
   **hiyaCFW, with a DSi Menu icon:** copy the `title` folder too. The DSi Menu shows 39 icons at most, so
   make sure there is a free slot.
3. In `sd:/_nds/claude/`, copy `config.ini.example` to `config.ini` and set `api_key=` to your key.
4. Set up Wi-Fi in System Settings > Internet if you haven't already, then start Claude DS.

## Privacy and safety
- **Your API key is stored as plain text on the SD card.** Use a separate key with a spending limit, and
  revoke it if you lose the card.
- What you type, draw or photograph goes to Anthropic, along with whatever Claude's tools read from the card
  (folder listings, text files, system status). Saved sessions and logs are stored unencrypted on the card.
- A session is only written to the card if you save it. The log then also gets its text; for unsaved sessions it only
  has technical lines such as errors, request sizes and the names of downloaded files.
- Voice input sends your recording to the speech service in `config.ini`, not to Anthropic.
- **Files from other sites are not checked by anyone.** DS programs have full access to the SD card, including your
  API key, once you start them. The red warning shows the site and file name; only allow what you trust.
- Claude's tools can't read `config.ini`, can't delete anything, and can't use the file tools on system
  folders. Moves, copies, downloads, icon changes, patches, solved rescues and programs that write files wait for you to press Allow.

## Screens and controls
The title screen comes first: Start new session, Load saved session, Settings.

Top screen: the conversation. Claude's reply appears word by word as it is written.
Bottom screen: tabs for the on-screen keyboard, a PictoChat-style canvas (Draw) and photos (Photo).
- Send: the Send key, or START. Drawings and photos are sent as pictures, with what you typed as the caption.
- Y: keyboard / drawing. X: camera (A takes the photo, X flips cameras, B goes back).
- Photo tab: take a photo, or choose a JPEG from `/DCIM`, `/photo`, `/pictures`, `/images` or `/downloads` on the SD
  card. Large ones are made smaller first, and EXIF data (date, place, camera) is not sent.
- Symbols: `?123` and then `=\<`. On the letter page, Shift gives the second character of a key as on a PC (`1` -> `!`).
- Swipe typing: slide the stylus over the letters of a word and lift it. Spaces are added by themselves, also after the word. If the word
  is wrong, tap one of the others below the text, or press B to take it back. It knows about 10,000 English words.
- Typing without the stylus: the D-pad moves over the keys, A types, B deletes. Up from the top row goes into the
  text, where the D-pad moves the cursor. With the stylus, tap or drag in the text to move the cursor.
- Save: keeps this session, and keeps it up to date after every reply.
- Mic: speak, then Done. The music fades out first. The text appears at the cursor, so you can correct it.
- Quick replies: when Claude ends with a short question, answer buttons appear in the empty text box.
  If a reply fails on the network, a "Try again" button resends your message.
- L/R: scroll (hold to keep going). B: backspace; while Claude is working, B (or Stop) cancels.
- SELECT or Menu: save, new session, saved sessions (X or the x button deletes one), settings, usage, title screen.
  START+SELECT: quit.
- When Claude asks to change something: A = allow, B = deny (or tap the buttons).
  The red warning for unchecked downloads uses X = allow, B = cancel. Long requests scroll with Up/Down.
- Closing the lid while Claude replies turns the screens off and finishes the reply, then sleeps.
  If Wi-Fi drops, Claude DS reconnects by itself.

## Settings (Menu > Settings)
Model, max tokens, effort, web search on/off, light/dark theme, logging, music and its volume. They are written back to
`config.ini` (other lines, including the API key, are kept as they are).

### Voice input
Claude's API takes no audio, so a separate service has to turn speech into text. Anything with an OpenAI-style
`audio/transcriptions` address works: for example [Groq](https://console.groq.com/docs/speech-to-text), or
[whisper.cpp](https://github.com/ggml-org/whisper.cpp)'s server on your own PC. Set `stt_url`, `stt_key` and
`stt_model` in `config.ini`; the example file has both. Plain `http://` is only accepted for addresses in your own network.

## Your data on the SD card (`sd:/_nds/claude/`)
- `chats/` - the sessions you saved.
- `music/` - the background tracks.
- `memory.txt` - short facts Claude chose to remember about you (edit or delete it on a PC any time).
- `usage.txt` - today's token totals and estimated cost.
- `logs/` - log per day; for saved sessions also the text and the drawings you sent (`save_logs=0` turns this off).
- `installed.txt`, `downloads.txt` - what Claude installed or downloaded; `recycle/` - anything it replaced or removed.
- `udb/` - cached Universal-DB catalog.

## What Claude can do on the console
Read-only: battery/clock/SD space/Wi-Fi, list folders, read small text files, search by filename,
list DSi Menu icons, TWiLight Menu++ play counts. It can save notes and memories freely.
With your approval on screen: move/rename, copy (never overwrites), create folders, download homebrew
from Universal-DB, add a DSi Menu icon, and remove an icon it added (moved to `recycle/`, not deleted).
It can search the web (Anthropic's web search; costs extra per search, can be turned off).
There is no delete tool. `config.ini` and its backup copies cannot be read by Claude.

## Programs, patches and other downloads
- `download_file` fetches one file from any HTTPS address into a folder outside the system folders. Every download
  shows the red warning, and so does a redirect to another site. Nothing is overwritten.
- `extract_zip` unpacks an archive (or part of it) into a folder.
- `run_program` compiles C written by Claude with a small built-in compiler and runs it in a sandbox: it can read and
  write only the files named in the request, and stops at its time limit. Writing files needs your approval.
- `rom_info`, `read_rom_code`, `search_rom` and `patch_rom` read and patch the code of DS games. A patch goes into a
  new copy; the original is never changed. Use games you own.

## Pokemon Mystery Dungeon rescues
When your team faints in Explorers of Time, Darkness or Sky and you choose to wait for a rescue, ask Claude to solve it:
"solve all my PMD rescues", or name the game. `pmd_rescue` looks through the `.sav` files on the SD card, shows which saves it will change, and after your approval answers the SOS mail the way
the game does when you type in an A-OK password. Then pick **Revive Team** in the game's main menu.
- The old save is copied to `/_nds/claude/recycle/` first. Copies in folders named "backup" are left alone unless you name that folder or file.
- It works even if the story has not unlocked the Friend Rescue menu yet.
- For a game cartridge, type the SOS password to Claude and it gives you the A-OK password.
- Checked with Sky (US and Europe) and Darkness (US) in an emulator; Time (US) works the same way. Japanese versions and
  Red and Blue Rescue Team are not supported.

## Homebrew tools

- `search_homebrew` searches the Universal-DB catalog (db.universal-team.net/data/full.json, cached in
  `/_nds/claude/udb/` for 3 days; only DS apps are kept).
- `download_homebrew` saves a file the catalog lists to `/roms/nds/Homebrew/`, after on-screen approval.
  HTTPS only, hosts limited to GitHub, Codeberg, GitLab and Universal-DB (checked on every redirect);
  only .nds/.dsi, or one inside a .zip. Never overwrites unless asked to update (`replace_existing`), and
  then the old copy goes to `recycle/`.
- `check_homebrew_updates` (only when you ask) compares versions recorded in `downloads.txt`, and file
  sizes for other files in `/roms/nds/Homebrew/`, with the catalog.
- `remove_dsi_menu_icon` removes only icons listed in `installed.txt`.
- `install_to_dsi_menu` adds a DSi Menu icon as an SD-card forwarder built from the bundled
  NDSForwarder template (`assets/forwarder-template.nds`, path field at 0x1DD74, stored as
  `/roms/...` because the forwarder prefixes `sd:/`). It only adds a new `title/00030004/<id>` folder,
  respects the 39-icon limit, refuses duplicates, and logs to `/_nds/claude/installed.txt`.

## Building
Install the [BlocksDS toolchain](https://blocksds.skylyrac.net/docs/setup/) and its Mbed TLS package
(`wf-pacman -S blocksds-toolchain blocksds-mbedtls`), then:

    export WONDERFUL_TOOLCHAIN=/opt/wonderful
    make
    python3 tools/package.py                     # writes install-package/
    tools/install_claudeds.sh /path/to/sdcard    # optional; only adds files

`tools/update_claudeds.sh <sd root> <backup dir>` updates an existing install and keeps the old files.

The PC tests need gcc, Python 3 with Pillow, and a host build of Mbed TLS 3.6. They use the network and
download two homebrew files:

    MBEDTLS=/path/to/mbedtls tools/run_host_tests.sh

`tools/host_repl.c` is a PC version of the same client. The system prompt (`BASE_PROMPT` in
`source/claude.c`) describes the author's SD card layout; adjust it if yours differs.

## Credits
- Claude DS by [fourteevee](https://github.com/fourteevee), written with Claude Code and reviewed with Claude.
- [BlocksDS](https://github.com/blocksds/sdk): libnds, DSWiFi, and the camera example this app's camera code follows
- [NDSForwarder-DSi](https://github.com/lifehackerhansol/NDSForwarder-DSi) by lifehackerhansol and
  [NTR_Forwarder](https://github.com/RocketRobz/NTR_Forwarder) by RocketRobz: the bundled forwarder template and
  the method for building icons. They build on work by JeffRuLz, Apache Thunder, Chishm, WinterMute and sverx.
- [NAND Title Manager](https://github.com/Epicpkmn11/NTM) and [maketmd](https://github.com/Tuxality/maketmd):
  reference for the title format
- [Universal-DB](https://github.com/Universal-Team/db) by Universal-Team: homebrew catalog
- [Monogram](https://datagoblin.itch.io/monogram) by datagoblin: the font
- [SCOWL](http://wordlist.aspell.net/) by Kevin Atkinson: the spelling dictionary behind the swipe word list
- [cJSON](https://github.com/DaveGamble/cJSON), [Mbed TLS](https://github.com/Mbed-TLS/mbedtls),
  [stb_image_write](https://github.com/nothings/stb)

## License
[GPL-3.0](LICENSE), because the app includes a forwarder template from GPL-licensed projects. Third-party
components keep their own licences: see [THIRD-PARTY.md](THIRD-PARTY.md) and `LICENSES/`.
