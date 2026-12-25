// Replaces one function of DSWiFi 0.4.2, wifi_lwip_update() (the Makefile passes --wrap to the
// linker). DSWiFi calls it about 60 times per second in its own thread. The original
//  1. runs lwIP's timers there without lwIP's lock. Threads change at every interrupt, so a
//     timer could change the connection lists in the middle of another thread's change.
//  2. stops the timers while the Wi-Fi link is down. A blocking connect or send then waits
//     forever, because its time limit is one of those timers.
// lwIP's own thread runs the same timers with the lock, whatever the link does: leaving them
// to it solves both.
#include <dswifi9.h>
#include <dswifi_version.h>
#include <stdbool.h>
#include <stdint.h>

#include "wifi_fix.h"

#if DSWIFI_MAJOR != 0 || DSWIFI_MINOR != 4 || DSWIFI_REVISION != 2
#error "Another DSWiFi version: check whether wifi_lwip_update() still needs this, and still looks like this."
#endif

// Internals of the library (not in its headers)
extern bool wifi_lwip_enabled;
extern volatile uint8_t *WifiData;      // first byte: the state of the ARM7 side
#define STATE_ASSOCIATED 5
void wifi_netif_set_up(void);           // both do nothing if it is so already
void wifi_netif_set_down(void);
bool wifi_netif_is_up(void);

void __wrap_wifi_lwip_update(void);
void __wrap_wifi_lwip_update(void)
{
    if (!wifi_lwip_enabled) return;
    if (WifiData[0] == STATE_ASSOCIATED) wifi_netif_set_up();
    else wifi_netif_set_down();
}

// Wifi_AssocStatus() says "associated" for good once a connection was made, also after it is lost.
int wifi_status(void)
{
    int a = Wifi_AssocStatus();
    return a == ASSOCSTATUS_ASSOCIATED && !wifi_netif_is_up() ? ASSOCSTATUS_DISCONNECTED : a;
}
