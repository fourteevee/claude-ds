# Claude DS

An unofficial Claude client for the **Nintendo DSi**, built with [BlocksDS](https://blocksds.skylyrac.net/).
It talks to the Anthropic Messages API over TLS using the DSi's own saved Wi-Fi connections (WPA2 works).
You can chat, draw or take a photo for Claude, and let it look after homebrew on your SD card.

![Claude DS screens](docs/screenshots.png)

*Rendered by the PC preview tool from the app's own drawing code.*

> **Unofficial.** Not made, affiliated with or endorsed by Anthropic or Nintendo. "Claude" is a trademark of
> Anthropic; "Nintendo DSi" is a trademark of Nintendo. You need your own Anthropic API key, and usage is
> billed to you.

> **Status: pre-release.** 1.1.1 was used on a real DSi. Everything added since (homebrew tools, streaming,
> camera, menus, saved chats) passes the PC tests but has not been confirmed on hardware yet. Back up your SD
> card first.

## Features
- Streaming replies, quick-reply buttons, saved chats, long-chat summaries and a small memory file
- On-screen keyboard, stylus drawing canvas and DSi camera, sent to Claude as images
- Web search (optional), usage and cost estimate, light and dark themes
- SD card tools: browse and search, read text files, and with your approval on screen move and copy files,
  download homebrew from [Universal-DB](https://db.universal-team.net), and add DSi Menu icons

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
  (folder listings, text files, system status). Chats and logs are stored unencrypted on the card.
- Claude's tools can't read `config.ini`, can't delete anything, and can't use the file tools on system
  folders. Moves, copies, downloads and icon changes wait for you to press Allow.

## Screens and controls
Top screen: the conversation. Claude's reply appears word by word as it is written.
Bottom screen: tabs for the on-screen keyboard, a PictoChat-style canvas (Draw) and the camera (Photo).
- Send: the Send key, or START. Drawings and photos are sent as pictures, with what you typed as the caption.
- Y: keyboard / drawing. X or the Photo tab: camera (A takes the photo, X flips cameras, B goes back).
- Quick replies: when Claude ends with a short question, answer buttons appear in the empty text box.
  If a reply fails on the network, a "Try again" button resends your message.
- Up/Down: scroll; L/R: scroll a page. B: backspace; while Claude is working, B (or Stop) cancels.
- SELECT or Menu: New chat, Saved chats, Settings, Usage and cost. START+SELECT: quit.
- When Claude asks to change something: A = allow, B = deny (or tap the buttons).
- Closing the lid while Claude replies turns the screens off and finishes the reply, then sleeps.
  If Wi-Fi drops, Claude DS reconnects by itself.

## Settings (Menu > Settings)
Model, max tokens, effort, web search on/off, light/dark theme and logging. They are written back to
`config.ini` (other lines, including the API key, are kept as they are).

## Your data on the SD card (`sd:/_nds/claude/`)
- `chats/` - every conversation, saved after each reply (reopen with Menu > Saved chats).
- `memory.txt` - short facts Claude chose to remember about you (edit or delete it on a PC any time).
- `usage.txt` - today's token totals and estimated cost.
- `logs/` - chat log per day plus the drawings you sent (`save_logs=0` turns this off).
- `installed.txt`, `downloads.txt` - what Claude installed or downloaded; `recycle/` - anything it replaced or removed.
- `udb/` - cached Universal-DB catalog.

## What Claude can do on the console
Read-only: battery/clock/SD space/Wi-Fi, list folders, read small text files, search by filename,
list DSi Menu icons, TWiLight Menu++ play counts. It can save notes and memories freely.
With your approval on screen: move/rename, copy (never overwrites), create folders, download homebrew
from Universal-DB, add a DSi Menu icon, and remove an icon it added (moved to `recycle/`, not deleted).
It can search the web (Anthropic's web search; costs extra per search, can be turned off).
There is no delete tool. `config.ini` and its backup copies cannot be read by Claude.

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
- [cJSON](https://github.com/DaveGamble/cJSON), [Mbed TLS](https://github.com/Mbed-TLS/mbedtls),
  [stb_image_write](https://github.com/nothings/stb)

## License
[GPL-3.0](LICENSE), because the app includes a forwarder template from GPL-licensed projects. Third-party
components keep their own licences: see [THIRD-PARTY.md](THIRD-PARTY.md) and `LICENSES/`.
