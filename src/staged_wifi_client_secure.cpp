#include "staged_wifi_client_secure.h"

#include <WiFi.h>

static FetchStep last_step = FetchStep::Connect;

FetchStep lastConnectStep(void) { return last_step; }
void setLastConnectStep(FetchStep step) { last_step = step; }

#if ESP_ARDUINO_VERSION_MAJOR >= 3
int StagedWiFiClientSecure::connect(IPAddress ip, uint16_t port) { return connectStaged(ip, port, nullptr); }

int StagedWiFiClientSecure::connect(const char *host, uint16_t port) {
  setLastConnectStep(FetchStep::Dns);
  IPAddress address;
  if (!WiFi.hostByName(host, address)) return 0;
  return connectStaged(address, port, host);
}

int StagedWiFiClientSecure::connectStaged(IPAddress ip, uint16_t port, const char *host) {
  setLastConnectStep(FetchStep::Tcp);
  setPlainStart(); // connect() then stops after TCP and startTLS() does the handshake
  if (!WiFiClientSecure::connect(ip, port, host, nullptr, nullptr, nullptr)) return 0;
  setLastConnectStep(FetchStep::Tls);
  if (!startTLS()) return 0;
  setLastConnectStep(FetchStep::Connect);
  return 1;
}
#endif
