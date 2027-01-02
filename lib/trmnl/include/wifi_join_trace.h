#pragma once

#include <Arduino.h>
#include <stdint.h>

/**
 * Why the Wi-Fi joins of this wake failed (TRMN-84).
 *
 * WiFi.status() is WL_DISCONNECTED after every kind of failed join, so it can't tell an access point
 * that isn't there from one that refuses or ignores the device. This keeps the driver's reason for each
 * failed attempt, and whether the scan that follows them saw the network.
 */

struct WifiJoinFailure {
  const char *reason; // a string literal: the driver's reason name, or ours
  uint8_t code;       // wifi_err_reason_t; 0 when the join just timed out
  uint32_t ms;
  uint32_t free_heap;
  uint32_t largest_block;
};

static constexpr uint8_t WIFI_JOIN_TRACE_MAX_FAILURES = 4;

struct WifiJoinTrace {
  WifiJoinFailure failures[WIFI_JOIN_TRACE_MAX_FAILURES];
  uint8_t failure_count; // all of them, also those beyond the array
  bool scanned;
  int16_t networks; // what the scan found, or its negative error
  bool seen;        // a saved network was among them; the strongest one follows
  char ap[18];
  uint8_t channel;
  int8_t rssi;
};

/// This wake's joins. Reset it where a join starts.
WifiJoinTrace &wifiJoinTrace(void);
void wifiJoinTraceReset(void);

void wifiJoinTraceAddFailure(WifiJoinTrace &trace, const WifiJoinFailure &failure);

/// One line, for example:
/// "NO_AP_FOUND(201) 2.4s heap 210000/163840, timeout(0) 15.0s heap 209000/163840; scan: 12 networks,
///  ours on ap aa:.. ch 1 -80 dBm"
String wifiJoinTraceText(const WifiJoinTrace &trace);
