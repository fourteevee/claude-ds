# Third-party components

| Component | Where | Licence |
|---|---|---|
| NDSForwarder-DSi (lifehackerhansol) SD-card template, built from NTR_Forwarder (RocketRobz; from NTR Launcher by Apache Thunder and NitroHax by Chishm) | `assets/forwarder-template.nds`, `source/fwd_template.h` | GPL-3.0; the forwarder source files state GPL-2.0-or-later (`LICENSE`) |
| Icon and TMD building, ported from NDSForwarder-DSi, NAND Title Manager and maketmd | `source/homebrew.c`, `tools/maketmd.py`, `tools/ntm_fixheader.py` | GPL-3.0 (`LICENSE`) |
| Mbed TLS | linked | Apache-2.0 (`LICENSES/mbedtls.txt`) |
| DSWiFi | linked | MIT (`LICENSES/dswifi.txt`) |
| lwIP (in DSWiFi) | linked | BSD-3-Clause (`LICENSES/lwip.txt`) |
| libnds | linked | Zlib (`LICENSES/libnds.txt`) |
| FatFs (in libnds) | linked | FatFs licence (`LICENSES/fatfs.txt`) |
| BlocksDS startup code | linked | MPL-2.0 and Zlib (`LICENSES/blocksds-crts-*.txt`) |
| libath6k (DSi Wi-Fi) | linked | Zlib and CC0 (`LICENSES/libath6k-zlib.txt`, `LICENSES/cc0-1.0.txt`) |
| picolibc | linked | BSD-style, see https://github.com/picolibc/picolibc/blob/main/COPYING.picolibc |
| cJSON (Dave Gamble) | `source/cJSON.*` | MIT (`LICENSES/cjson.txt`) |
| stb_image_write (Sean Barrett), one local change marked in the file | `source/stb_image_write.h` | MIT / public domain (`LICENSES/stb_image_write.txt`) |
| Camera colour conversion, from the BlocksDS camera example | `source/photo.c` | CC0 (`LICENSES/cc0-1.0.txt`) |
| Monogram font (datagoblin) | `assets/fonts/monogram.ttf`, `source/font.h` | CC0 (`LICENSES/cc0-1.0.txt`) |
| Word list for swipe typing, filtered with the en_US dictionary made from SCOWL (Kevin Atkinson and others) | `source/swipe_words.h` | SCOWL licence, BSD-like (`LICENSES/scowl.txt`) |
| Universal-DB catalog snapshot (Universal-Team), test data only | `tools/fixtures/udb-full.json` | GPL-3.0 (`LICENSE`) |
| Root CA certificates | `certs/`, `source/cacerts.h`, `source/cacerts_web.h` | public certificates of their issuers |

`source/rescue.c` contains no code from others. The idea of answering an SOS mail with a generated A-OK mail comes from the
"Pokemon Explorers AOK Mail Generator" archived at https://syphist.com/pmd/explorers/aok.php. The save layout was worked out
with the symbols of the pmdsky-debug project (https://github.com/UsernameFodder/pmdsky-debug), which are not included.

Source for the forwarder template: https://github.com/RocketRobz/NTR_Forwarder and
https://github.com/lifehackerhansol/NDSForwarder-DSi. BlocksDS sources: https://github.com/blocksds
