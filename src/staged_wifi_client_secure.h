#pragma once

#include <WiFiClientSecure.h>
#include <esp_arduino_version.h>
#include <fetch_trace.h>

// The step the last failed connect stopped at: Connect from a client that doesn't track it.
FetchStep lastConnectStep(void);
void setLastConnectStep(FetchStep step);

// Fills in the TLS progress of the last failed handshake, and the memory free at that moment.
void readTlsFailure(FetchAttempt &failure);

#if ESP_ARDUINO_VERSION_MAJOR >= 3
// WiFiClientSecure for setInsecure() use that does the DNS lookup, the TCP connect and the TLS handshake
// one at a time, so a failure can name its step. The stock connect() returns 0 for all three.
class StagedWiFiClientSecure : public WiFiClientSecure {
public:
  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char *host, uint16_t port) override;
  void stop() override; // startTLS() calls it when the handshake fails: the last look at the connection

private:
  int connectStaged(IPAddress ip, uint16_t port, const char *host);
  void recordFailure();

  bool _handshaking = false;
};
#else
using StagedWiFiClientSecure = WiFiClientSecure; // no startTLS()
#endif
