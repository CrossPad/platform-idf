/* What the test sees of the fake board under wifi_link.cpp. */
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "crosspad/net/WifiNetworkList.hpp"

namespace fake_net {

/* Every esp_wifi_* and netif call, task creation and deletion, in order. */
extern std::vector<std::string> calls;
int count(const std::string& call);

bool taskAlive();
bool radioOn();       // esp_wifi_start() without a later esp_wifi_stop()
bool driverInited();  // esp_wifi_init() without a later esp_wifi_deinit()
size_t queued();
uint64_t nowMs();

/* Runs the control task until its queue is empty or it has deleted itself. */
void pump();
/* Moves the clock, firing the timers that come due, each followed by pump(). */
void advance(uint64_t ms);

/* The driver's events; the control task sees them at the next pump(). */
void driverGotIp(uint32_t ip = 0x0100a8c0);
void driverDisconnected(uint8_t reason);
std::string connectingTo();   // the SSID of the last esp_wifi_set_config()

/* The saved networks and the writes to them. */
extern crosspad::WifiNetworkList saved;
extern int credWrites;                  // put + promote + forget + clear
extern std::vector<std::string> puts;   // "ssid/pass"

extern int bleHeld;       // NetHost::bleHold calls
extern int bleReleased;   // NetHost::bleRelease calls

}  // namespace fake_net
