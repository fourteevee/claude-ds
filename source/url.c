// URL splitting shared by the downloader and the homebrew tools.
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "net.h"

int url_split(const char *url, char *host, size_t hn, char *path, size_t pn)
{
    if (strncasecmp(url, "https://", 8) != 0) return -1;
    const char *h = url + 8;
    size_t l = strcspn(h, "/?#");
    if (l == 0 || l >= hn) return -1;
    for (size_t i = 0; i < l; i++)
        if (!(isalnum((unsigned char)h[i]) || h[i] == '.' || h[i] == '-')) return -1;  // no ports, no userinfo
    memcpy(host, h, l); host[l] = '\0';
    for (char *p = host; *p; p++) *p = (char)tolower((unsigned char)*p);
    const char *p = h + l;
    if (*p == '#') p = "";
    if (snprintf(path, pn, "%s%s", *p == '/' ? "" : "/", p) >= (int)pn) return -1;
    char *hash = strchr(path, '#');
    if (hash) *hash = '\0';
    for (const char *q = path; *q; q++)
        if ((unsigned char)*q <= ' ' || (unsigned char)*q >= 127) return -1;
    return 0;
}

