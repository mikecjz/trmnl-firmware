#include <Arduino.h>
#include <ArduinoLog.h>
#include <WiFi.h>
#include <WifiCaptive.h>
#include <api-client/header.h>
#include <bl.h>
#include <config.h>
#include <globals.h>
#include <messages.h>
#include <sleep_session.h>
#include <status_screens.h>
#include <trmnl_log.h>
#include <wifi-helpers.h>
#include <wifi_network.h>
#include <wifi_session.h>

#ifdef BOARD_XTEINK_X4_CLASSIC
#include <x4c_refresh_keys.h>
#endif

#ifdef BOARD_TRMNL_X
#include <modem.h>
#include <touchbar_actions.h>
#include <vector>
#endif

void wifiSessionInit(void) { WifiCaptivePortal.setHostname(getWifiClientHostname()); }

#ifdef BOARD_TRMNL_X
static bool wifiSessionModemNeeded(void) {
  if (!WifiCaptivePortal.isPortalNeeded()) {
    WifiCredentials lastCreds = WifiCaptivePortal.getLastCredentials();
    return lastCreds.is5GHz;
  }
  return true; // captive portal needs modem for 5 GHz
}

static void wifiSessionPrepareModem(void) {
  Log.info("%s [%d]: Checking if we need to use the ESP32-C5 modem...\r\n", __FILE__, __LINE__);
  const bool bModemNeeded = wifiSessionModemNeeded();
  Log.info("%s [%d]: modem needed = %d\n\r", __FILE__, __LINE__, bModemNeeded);

  if (bModemNeeded) {
    modem_reset_target(); // Must be done BEFORE the instantiation of the class since it expects the modem to be ready
    static Modem modemInstance(115200);
    if (modemInstance.isInitialized()) {
      g_modem = &modemInstance;
    } else {
      Log_info("Modem init failed — falling back to 2.4 GHz mode");
      g_modem = nullptr;
    }
  } else {
    g_modem = nullptr;
  }

  // Only scan when the captive portal will be shown (nothing saved, or the user asked for it).
  if (g_modem && WifiCaptivePortal.isPortalNeeded()) {
    // The modem is a separate radio and can see the device's own captive-portal
    // SoftAP over the air; exclude it so it never shows up as a connectable network.
    String ownApSsid = WifiCaptivePortal.getAPSSID();

    Log_info("Portal needed — scanning networks via modem...");
    auto modemNets = g_modem->scanNetworks();
    Log_info("Modem found %d network(s)", modemNets.size());
    std::vector<ExternalNetwork> nets;
    for (auto &n : modemNets) {
      if (n.ssid == ownApSsid) continue;
      nets.push_back({n.ssid, n.rssi, n.open, n.is5GHz, n.enterprise});
    }
    WifiCaptivePortal.setNetworks(nets);

    // Register callback so captive portal can connect 5 GHz networks via modem
    WifiCaptivePortal.setModemConnectCallback([](const String &ssid, const String &pass) {
      return g_modem->connectToNetwork(ssid, pass, getWifiClientHostname());
    });

    // Register callback so the captive portal's Refresh button can trigger a fresh modem scan
    WifiCaptivePortal.setModemScanCallback([ownApSsid]() {
      auto modemNets = g_modem->scanNetworks();
      Log_info("Modem re-scan found %d network(s)", modemNets.size());
      std::vector<ExternalNetwork> nets;
      for (auto &n : modemNets) {
        if (n.ssid == ownApSsid) continue;
        nets.push_back({n.ssid, n.rssi, n.open, n.is5GHz, n.enterprise});
      }
      return nets;
    });

    String modemMac = g_modem->getMacAddress();
    if (!modemMac.isEmpty()) {
      WifiCaptivePortal.setModemMac(modemMac);
    }
  }
}
#endif // BOARD_TRMNL_X

void wifiSessionConnect(bool should_show_error_now) {
#ifdef BOARD_TRMNL_X
  wifiSessionPrepareModem();
#endif

  WiFi.mode(WIFI_STA); // explicitly set mode, esp defaults to STA+AP

// uncomment this to hardcode WiFi credentials (useful for testing wifi errors, etc.)
// #define HARDCODED_WIFI
#ifdef HARDCODED_WIFI
  WifiCredentials hardcodedCreds = {.ssid = "ssid-goes-here", .pswd = "password-goes-here"};
  Log_info("Hardcoded WiFi: connecting to SSID '%s'", hardcodedCreds.ssid.c_str());
  auto connectResult = WifiCaptivePortal.connect(hardcodedCreds);
  Log_info("Hardcoded WiFi: connect result '%s'", wifiStatusStr(connectResult));
// goToSleep();
#else

  if (!WifiCaptivePortal.isPortalNeeded()) {
    // WiFi saved, connection
    Log.info("%s [%d]: WiFi saved\r\n", __FILE__, __LINE__);
    int connection_res = connectWithSavedCredentials() ? 1 : 0;

    Log.info("%s [%d]: Connection result: %d, WiFI Status: %d\r\n", __FILE__, __LINE__, connection_res, WiFi.status());

    // Check if connected
    if (connection_res) {
      String ip = String(WiFi.localIP());
      Log.info("%s [%d]:wifi_connection [DEBUG]: Connected: %s\r\n", __FILE__, __LINE__, ip.c_str());
      preferences.putInt(PREFERENCES_CONNECT_WIFI_RETRY_COUNT, 1);
    } else {
      if (should_show_error_now) {
        showMessageWithLogo(WIFI_FAILED);
      }

      // Why the join failed (driver disconnect reason or timeout), the network's signal from the scan,
      // how this boot started (reset reason, raw wake cause), and where the Wi-Fi retry ladder stands.
      // WiFi.RSSI() in the log stamp reads 0 while disconnected, and sleep_duration stays 0 without NTP.
      const WifiConnectFailure failure = WifiCaptivePortal.getLastConnectFailure();
      const char *reason = failure.timedOut ? "timeout" : WiFi.disconnectReasonName(failure.disconnectReason);
      const String apRssi = failure.apSeen ? String(failure.apRssi) : String("not seen");
      String boardDetails = "";
#ifdef BOARD_XTEINK_X4_CLASSIC
      // Which keys woke this boot (EXT1) and whether it owes a manual refresh: one owed at attempt 0
      // re-wakes in 100 ms after this failure (arm_x4c_wake_keys()), one at attempt 1 is dropped.
      uint8_t owedAttempt = 0;
      const bool owed = x4c_refresh_keys_peek_owed(&owedAttempt);
      char x4cDetails[64];
      snprintf(x4cDetails, sizeof(x4cDetails), ", ext1 keys: 0x%03x, owed refresh: %s",
               wakeup_reason == ESP_SLEEP_WAKEUP_EXT1 ? (unsigned)esp_sleep_get_ext1_wakeup_status() : 0u,
               owed ? (owedAttempt == 0 ? "attempt 0" : "attempt 1+") : "none");
      boardDetails = x4cDetails;
#endif
      Log_fatal_submit("Connection failed! WL Status: %d, reason: %s, AP RSSI: %s, reset: %s, wake cause: %d, "
                       "wifi retry: %d, awake: %lu ms, battery: %.2fV%s",
                       WiFi.status(), reason, apRssi.c_str(), resetReasonName(esp_reset_reason()).c_str(),
                       (int)wakeup_reason, preferences.getInt(PREFERENCES_CONNECT_WIFI_RETRY_COUNT, 1),
                       (unsigned long)millis(), battery_voltage, boardDetails.c_str());

      wifiErrorDeepSleep();
    }
  } else {
    // WiFi credentials are not saved, or the user asked for the settings - start captive portal
    Log.info("%s [%d]: WiFi NOT saved or portal requested\r\n", __FILE__, __LINE__);

    Log_info("FW version %s", Messages::firmware_version().c_str());

    showMessageWithLogo(WIFI_CONNECT, "", false, Messages::firmware_version().c_str(), WifiCaptivePortal.getAPSSID());
    WifiCaptivePortal.setResetSettingsCallback(resetDeviceCredentials);
#ifdef BOARD_TRMNL_X
    // Device builders hold the middle of the touch bar to check it and ship the device
    WifiCaptivePortal.setPortalTickCallback([]() {
      if (touchbar_poll_ship_check()) {
        showMessageWithLogo(WIFI_CONNECT, "", false, Messages::firmware_version().c_str(),
                            WifiCaptivePortal.getAPSSID());
      }
    });
#endif
    bool portal_ok = WifiCaptivePortal.startPortal();
    if (!portal_ok) {
      WiFi.disconnect(true);

      showMessageWithLogo(WIFI_FAILED);

      Log_error("Failed to connect or hit timeout");

      // Go to deep sleep
      wifiErrorDeepSleep();
    }
    Log.info("%s [%d]: WiFi connected\r\n", __FILE__, __LINE__);
    preferences.putInt(PREFERENCES_CONNECT_WIFI_RETRY_COUNT, 1);
  }

#endif
}
