#ifndef HOMEBREW_H
#define HOMEBREW_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

// search_homebrew / download_homebrew / install_to_dsi_menu
int hb_handles(const char *name);
char *hb_run(const char *name, const cJSON *in, int *is_error,
             int (*normalize)(const char *, char *, size_t), int (*writable)(const char *));

// Exposed for tests.
int hb_host_allowed(const char *host);
uint16_t hb_crc16(const uint8_t *d, size_t n);
int hb_build_index(const char *full_json_path, const char *index_path, int *count);
int hb_build_forwarder(const uint8_t rom_hdr[0x200], const uint8_t *rom_banner, const char *sd_path,
                       const char code[4], uint8_t **app_out, size_t *app_len);
void hb_make_tmd(const uint8_t *app, size_t len, uint8_t tmd[0x208]);

#endif
