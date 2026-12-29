#include <Arduino.h>
#include <JPEGDEC.h>
#include <PNGdec.h>
#include <Preferences.h>
#include <WiFi.h>
#include <board_config.h>
#include <color_reduce.h>
#include <display.h>
#include <display_internal.h>
#include <display_widgets.h>
#include <epd_panel_rev.h>
#include <jpeg_render.h>
#include <png_render.h>
#include <power.h>
#include <preferences_persistence.h>
#include <refresh_interval.h>
#include <x4c_panel.h>

#ifdef BOARD_XTEINK_X4_CLASSIC
#include <esp_sleep.h>
#include <filesystem.h>
#include <x4c_full_refresh.h>
#ifdef BOARD_XTEINK_X4_CLASSIC
#include <x4c_refresh_keys.h>
#include <x4c_tap_trace.h>
#endif
#include <x4c_uc8279.h>

#endif

#include "battery.h"
#include "displayed_image.h"
#include "config.h"
#include "messages.h"
#ifdef PARALLEL_EPD
FASTEPD bbep;
#else
BBEPAPER bbep;
#endif // !PARALLEL_EPD

// Selects a bb_epaper panel type and re-applies any board-specific init table.
// The X4C UC8179/UC8279 profiles share bb_epaper's generic 800x480 UC81xx base
// but must load the X4C init sequence every time the type is (re)selected.
void display_set_panel_type(uint32_t panel_type) {
#ifndef PARALLEL_EPD
  bbep.setPanelType((int)panel_type);
#ifdef BOARD_XTEINK_X4_CLASSIC
  if (panel_type == EP75_800x480) { // X4C UC81xx 1-bit base; leave gray/other modes alone
    x4c_apply_panel_overrides(bbep, x4c_active_panel());
  }
#endif
#else
  (void)panel_type;
#endif
}

#ifdef PARALLEL_EPD
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_sleep.h"

// clang-format off
const uint8_t u8_graytable[] = {
/* 0 */  0, 0, 0, 0, 0, 0, 1, 1, 1, 
/* 1 */  0, 0, 1, 1, 1, 2, 2, 1, 1, 
/* 2 */  0, 0, 0, 0, 1, 2, 2, 1, 1,
/* 3 */  1, 1, 2, 2, 1, 1, 1, 1, 2, 
/* 4 */  0, 0, 0, 1, 2, 1, 1, 1, 2, 
/* 5 */  1, 2, 2, 2, 2, 1, 1, 1, 2, 
/* 6 */  0, 0, 1, 1, 2, 2, 1, 1, 2, 
/* 7 */  0, 1, 1, 2, 1, 1, 2, 1, 2, 
/* 8 */  0, 1, 1, 1, 2, 1, 2, 1, 2, 
/* 9 */  0, 1, 1, 1, 1, 2, 2, 1, 2, 
/* 10 */  1, 1, 1, 2, 1, 1, 1, 2, 2, 
/* 11 */  0, 0, 1, 2, 1, 1, 1, 2, 2, 
/* 12 */  0, 0, 0, 1, 2, 1, 1, 2, 2, 
/* 13 */  0, 0, 0, 0, 1, 2, 1, 2, 2, 
/* 14 */  0, 1, 1, 1, 2, 2, 2, 2, 2, 
/* 15 */  0, 0, 0, 0, 0, 0, 0, 0, 2
};
// clang-format on
#endif

#include <api-client/display.h>
#include <config.h>
#include <ctype.h> //iscntrl()
#include <globals.h>
#include <inttypes.h>
#include <trmnl_log.h>

#include "Group5.h"
#include "bmp.h"
#include "png_flip.h"

#ifdef BB_EPAPER
static uint8_t bLightSleepWanted = 0;

static void display_apply_light_sleep(uint8_t enabled) {
#ifdef CMD_CS1_CS2
  bbep.setLightSleep(enabled, pDevice->epd_en_pin);
#else
  bbep.setLightSleep(enabled);
#endif
}

#ifdef BOARD_XTEINK_X4_CLASSIC
// Snapshot of the cached image that produced the frame on the glass. It is
// read BEFORE the new image is decoded, into static memory on purpose: the
// ~43 KB PNG decoder the partial transport needs later must be able to reuse
// the block the new-image decode just freed, without a small heap allocation
// (or a second framebuffer) fragmenting it. This build has PSRAM disabled, and
// a 48 KB allocation failing here is what left the panel blank on the first
// cut of this change.
static uint8_t s_x4c_prev_png[16384];
static int s_x4c_prev_png_size = 0;

static void x4c_preload_previous_png(void) {
  s_x4c_prev_png_size = 0;
  if (!x4c_uc8279_baseline_valid()) return; // the first paint is a full flash
  const char *path = DisplayedImage::get();
  if (path == nullptr || path[0] == '\0') return;
  const int size = filesystem_file_size(path);
  if (size <= 0 || size > static_cast<int>(sizeof(s_x4c_prev_png))) return;
  if (!filesystem_read_from_file(path, s_x4c_prev_png, static_cast<size_t>(size))) return;
  s_x4c_prev_png_size = size;
}
#endif // BOARD_XTEINK_X4_CLASSIC

bool display_update_epaper(int refreshMode, bool wait, bool writePlane, uint8_t plane) {
#ifdef BOARD_XTEINK_X4_CLASSIC
  // The X4C UC8279 needs a gate-offset-aware upload plus an explicit old plane
  // and the reference trigger sequence; bb_epaper's generic path cannot do it.
  if (x4c_uc8279_active()) {
    const uint32_t flashes_before = x4c_uc8279_flash_count();
    uint8_t *fb = static_cast<uint8_t *>(bbep.getBuffer());
    if (fb == nullptr) {
      Log_error("display_update_epaper: no framebuffer");
      return false;
    }
    const uint16_t w = display_width();
    const uint16_t h = display_height();

    // A full OTP flash is unconditional for a manual (hard) refresh, the
    // server's maximum_compatibility, the boot/first paint and the every-Nth
    // ghosting backstop (choose_refresh_mode() turns all of those into
    // REFRESH_FULL). Everything else is a non-flashing DU partial over the
    // changed bounding box; the transport rebuilds the previous frame from the
    // cached image and diffs it on-device.
    const bool force_full = refreshMode == REFRESH_FULL || force_full_refresh || !x4c_uc8279_baseline_valid();
    bool ok = false;
    bool fb_intact = true;  // the partial transport overwrites `fb` once it starts
    if (!force_full && s_x4c_prev_png_size > 0) {
      const X4cPartialResult result = x4c_uc8279_partial_update(fb, s_x4c_prev_png, s_x4c_prev_png_size, w, h);
      if (result == X4cPartialResult::Failed) fb_intact = false;
      ok = result == X4cPartialResult::Done;
    }
    s_x4c_prev_png_size = 0; // the snapshot is consumed by one paint
    if (!ok && fb_intact) {
      // No trustworthy previous frame (boot, lost cache, wake logo): the
      // controller cannot diff, so take the flash rather than risk corruption.
      ok = x4c_uc8279_full_update(fb, w, h);
    }
    if (ok) {
      x4c_draw_count++;
      // The transport's own counter says whether the glass actually flashed:
      // a write requested as a partial falls back to the OTP flash when the
      // previous frame cannot be trusted (boot, wake logo, lost cache) or the
      // DU did not complete. Re-basing on that keeps the interval honest, and
      // it is the only place all of those funnel through.
      const bool flashed = x4c_uc8279_flash_count() != flashes_before;
      if (flashed) {
        x4c_full_refresh_note_flash();
      } else {
        x4c_full_refresh_note_partial();
      }
      x4c_tap_trace_draw_done(flashed);
      // The owed press is served when its full flash is on the glass, not when
      // the fetch succeeded: a fetch whose draw fails must still be retried.
      if (flashed && force_full_refresh) x4c_refresh_keys_settle();
    }
    if (!ok) x4c_tap_trace_draw_failed(TapDrawFail::PanelUpdate);
    bCanDoPartial = ok && x4c_uc8279_baseline_valid();
    return ok;
  }
#endif
#if defined(BOARD_SEEED_RETERMINAL_E1002) || defined(BOARD_SEEED_RETERMINAL_E1004) || defined(BOARD_TRMNL_GEN2)
    // Light sleep with the WiFi radio running is unsupported
  if (bLightSleepWanted && WiFi.getMode() != WIFI_MODE_NULL) {
    display_apply_light_sleep(false);
  } else {
    display_apply_light_sleep(bLightSleepWanted);
  }
#endif
  if (writePlane) {
    bbep.writePlane(plane);
  }
  if (bbep.capabilities() & (BBEP_3COLOR | BBEP_4COLOR | BBEP_7COLOR)) {
    Log_info("Color EPD, must use full refresh mode");
    refreshMode = REFRESH_FULL;
  } else if (refreshMode == REFRESH_PARTIAL && !bCanDoPartial) {
    refreshMode = REFRESH_FAST;
    Log_info("Can't do partial refresh, no previous image");
  } else if (refreshMode == REFRESH_PARTIAL) {
    Log_info("Have valid previous image in EPD memory, doing partial refresh");
  }
  bbep.refresh(refreshMode, wait);
#ifdef BOARD_XTEINK_X4_CLASSIC
  // Non-UC8279 X4C panels go through bb_epaper's generic path, which reports
  // the mode it ran rather than a flash counter.
  if (refreshMode == REFRESH_FULL) {
    x4c_full_refresh_note_flash();
  } else {
    x4c_full_refresh_note_partial();
  }
#endif
    // The next update can be a partial update because the current is 1-bpp and stays in the EPD RAM
  bCanDoPartial = (bbep.getPanelType() == dpList[active_panel_set_index()][iTempProfile].OneBit);
  return true;
}

static void display_select_one_bit_panel(bool only_if_changed = false) {
  bool custom_pins = pDevice->epd_mosi_pin != 0 || pDevice->epd_sck_pin != 0;
  int one_bit = dpList[active_panel_set_index()][custom_pins ? iTempProfile : 0].OneBit;
  if (only_if_changed && bbep.getPanelType() == one_bit) {
    return;
  }
  if (custom_pins) {
    // display_set_panel_type(), not bbep.setPanelType(): the latter restores
    // bb_epaper's generic init table, which overwrites the X4C UC8279 init
    // (TRES 800x600, GSST, PSR) and makes the controller scan our 600-row
    // gate-120 stream twice.
    display_set_panel_type(one_bit);
    bbep.initIO(pDevice->epd_dc_pin, pDevice->epd_rst_pin, pDevice->epd_busy_pin, pDevice->epd_cs_pin,
                pDevice->epd_mosi_pin, pDevice->epd_sck_pin, 8000000);
  } else {
    bbep.begin(one_bit);
  }
}

// Message screens are 1-bit
void display_prepare_message(void) {
  display_select_one_bit_panel(true);
  bbep.setMemoryMode(BBEP_MODE_1BPP); // use 1-bit mode to save memory
  bbep.allocBuffer(false);
}

#endif // BB_EPAPER

/**
 * @brief Function to init the display
 * @param none
 * @return none
 */
void display_init(void) {
  if (pDevice == NULL) {
    hw_config_init(DEVICE_MODEL);
  }
  Log_info("dev module start");
  iTempProfile = preferences.getUInt(PREFERENCES_TEMP_PROFILE, TEMP_PROFILE_DEFAULT);
  Log_info("Saved temperature profile: %" PRIu32, iTempProfile);
#ifdef BB_EPAPER
  Log_info("BB e-Paper init");
#ifdef BOARD_SEEED_STICKY
// Special case for the Sticky - it shares the SPI bus with the uSD card, so the EPD CS line
// must be the only one active at a time
  pinMode(8, OUTPUT); // SD card CS (shared SPI with EPD)
  digitalWrite(8, 1); // SD CS disabled
  pinMode(47, OUTPUT);
  digitalWrite(47, 1); // enable EPD power
  pinMode(10, OUTPUT); // SD card enable (if it's powered down, the SPI bus may be blocked)
  digitalWrite(10, 1);
#endif // BOARD_SEEED_STICKY

#ifdef BOARD_ZECTRIX_NOTE4
  pinMode(6, OUTPUT); // EPD power enable
  pinMode(17, OUTPUT); // Battery LDO enable
  digitalWrite(6, HIGH);
  digitalWrite(17, HIGH);
#endif // BOARD_ZECTRIX_NOTE4

#ifdef BOARD_XTEINK_X4_CLASSIC
  // Resolve SSD1677 / UC8179 / UC8279 before bb_epaper claims the SPI pins.
  // The probe bit-bangs MOSI; get_panel_rev() below re-reads it later for the
  // Panel-Rev header, and bb_epaper's initIO then takes the bus back.
  x4c_detect_panel(pDevice);
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_UNDEFINED) {
    // Cold boot or a software reset (OTA, crash): the panel RAM and this RTC
    // baseline are not guaranteed to agree. Start from the known clean full
    // flash instead of trusting a cached image.
    x4c_uc8279_invalidate_baseline();
  }
#endif

    // Read the panel ID after any board-specific power/CS setup, but before bb_epaper takes over the SPI pins.
    // Only on the first call: the bit-banged read detaches SCK/MOSI from the SPI peripheral, and
    // SPI.begin() is a no-op once the bus is running, so a second read would leave the panel unreachable.
  static bool panel_rev_read = false;
  if (!panel_rev_read) {
    panel_rev = get_panel_rev();
    panel_rev_read = true;
    Log_info("Panel ID = 0x%08x\n", panel_rev);
  }
  if (strcmp(DEVICE_MODEL, "xiao_epaper_mini") == 0 && panel_rev == 0x40000000) {
    // New 4.26" panel needs a different ePaper configuration
    Log_info("Detected newer 4.26 inch panel type; switching profiles...");
    hw_config_init("xiao_epaper_mini_b");
  }
  if (pDevice->epd_mosi_pin != 0 || pDevice->epd_sck_pin != 0) {
    display_set_panel_type(dpList[active_panel_set_index()][iTempProfile].OneBit); // must be set BEFORE calling initio
    bbep.initIO(pDevice->epd_dc_pin, pDevice->epd_rst_pin, pDevice->epd_busy_pin, pDevice->epd_cs_pin,
                pDevice->epd_mosi_pin, pDevice->epd_sck_pin, 8000000);
  } else { // it's a pre-defined PCB+display in bb_epaper
    bbep.begin(dpList[active_panel_set_index()][0].OneBit);
  }
  if (strcmp(DEVICE_MODEL, "seeed_sticky_b") == 0 && bbep.testPanelType() == BBEP_CHIP_SSD16xx) {
    // New 3.97" panel needs a different ePaper configuration
    Log_info("Detected SSD1677 (old) Sticky panel type; switching profiles...");
    hw_config_init("seeed_sticky");
  } else {
    Log_info("Detected SSD2677 (new) Sticky panel type");
  }
#else // Parallel eink devices
#if defined(BOARD_SEEED_RETERMINAL_E1003)
  bbep.initIT8951(EPD_MOSI_PIN, EPD_MISO_PIN, EPD_SCK_PIN, EPD_CS_PIN, EPD_BUSY_PIN, EPD_RST_PIN, EPD_EN_PIN,
                  EPD_VCC_EN);
  bbep.setPanelSize(BBEP_DISPLAY_ED103TC2);
#else // normal parallel eink devices
  bbep.initPanel(pDevice->iBoardType);
  if (pDevice->iPanelSize != BB_PANEL_NONE) {
    bbep.setPanelSize(pDevice->iPanelSize);
  }
#endif
#ifdef BOARD_TRMNL_X
//    bbep.initPanel(BB_PANEL_TRMNL_X);
  bbep.setPasses(3, 3); // The 10.3" panel needs fewer pushes
#endif
// #elif defined( BOARD_TRMNL_X_SENSORIAS3 )
//     bbep.initPanel(BB_PANEL_V7_RAW);
//     bbep.setPanelSize(1280, 720, BB_PANEL_FLAG_MIRROR_X, -1600);
// #elif defined( BOARD_TRMNL_X_SENSORIAC5 )
//     bbep.initPanel(BB_PANEL_SENSORIA_C5);
// #elif defined(BOARD_TRMNL_X_PAPERS3)
//     bbep.initPanel(BB_PANEL_M5PAPERS3);
// #elif defined(BOARD_TRMNL_X_LILYGO)
//     bbep.initPanel(BB_PANEL_EPDIY_V7);
//     bbep.setPanelSize(960, 540);
#endif // bb_epaper
  Log_info("dev module end");
}

/**
 * @brief Enable or disable light sleep at runtime
 * @param enabled true to enable light sleep, false to disable
 * @return none
 */
void display_set_light_sleep(uint8_t enabled) {
#ifdef BB_EPAPER
  bLightSleepWanted = enabled;
  display_apply_light_sleep(enabled);
#endif
}

// Clear any ghosting on the X display by wiping it black/white many times
void display_wipe(void) {
#ifdef BB_EPAPER

#ifdef BOARD_XTEINK_X4_CLASSIC
  if (x4c_uc8279_active()) {
    // Each pass is a full OTP-waveform flash (~1.5 s); two passes clear ghosting
    // without the 60-iteration loop the desktop panels use.
    display_set_panel_type(dpList[active_panel_set_index()][iTempProfile].OneBit);
    bbep.fillScreen(BBEP_WHITE);
    const uint8_t *fb = static_cast<const uint8_t *>(bbep.getBuffer());
    bool flashed = false;
    for (int i = 0; i < 2; i++) {
      flashed |= x4c_uc8279_full_update(fb, display_width(), display_height());
    }
    // A deliberate ghost-clearing flash counts as the last full refresh.
    if (flashed) x4c_full_refresh_note_flash();
    return;
  }
#endif

#ifdef BOARD_TRMNL_4CLR
  int refreshCount = 2;
#else
  int refreshCount = 60;
#endif

  display_set_panel_type(dpList[active_panel_set_index()][iTempProfile].OneBit);
  bbep.fillScreen(BBEP_WHITE);
  for (int i = 0; i < refreshCount; i++) {
    bbep.refresh(REFRESH_FULL); // 2 to 3 minutes of Black/White clearing of the display
  }
  bbep.sleep((bbep.capabilities() & BBEP_4COLOR) ? DEEP_SLEEP : LIGHT_SLEEP);
#else
  bbep.setMode(BB_MODE_1BPP);
  bbep.fillScreen(BBEP_WHITE);
  for (int i = 0; i < 100; i++) { // 200 black/white cycles should remove any ghosting
    bbep.fullUpdate(CLEAR_SLOW, true);
  }
  bbep.einkPower(0); // power off the display
#endif
} /* display_wipe() */

/**
 * @brief Function to sleep the ESP32 while saving power
 * @param u32Millis represents the sleep time in milliseconds
 * @return none
 */
void display_sleep(uint32_t u32Millis) {
#ifdef DO_NOT_LIGHT_SLEEP
  delay(u32Millis);
#else
    // Runtime control for light sleep (true = enabled, false = disabled)
  static bool light_sleep_enabled = true;
#ifdef BOARD_TRMNL_GEN2
  // Light sleep with the WiFi radio running hangs the ESP32-C5
  bool wifi_on = WiFi.getMode() != WIFI_MODE_NULL;
#else
  bool wifi_on = false;
#endif
  if (!light_sleep_enabled || wifi_on) {
    delay(u32Millis);
  } else {
    esp_sleep_enable_timer_wakeup(u32Millis * 1000L);
    esp_light_sleep_start();
  }
#endif
}

/**
 * @brief Function to reset the display
 * @param none
 * @return none
 */
void display_reset(void) {
  Log_info("e-Paper Clear start");
  bbep.fillScreen(BBEP_WHITE);
#ifdef BB_EPAPER
  display_set_light_sleep(true);
  if (!display_update_epaper(apiDisplayResult.response.maximum_compatibility ? REFRESH_FULL : REFRESH_FAST, true)) {
    Log_error("display_reset: e-paper update failed");
  }
#else
  bbep.fullUpdate();
#endif
  Log_info("e-Paper Clear end");
  // DEV_Delay_ms(500);
}

/**
 * @brief Function to read the display height
 * @return uint16_t - height of display in pixels
 */
uint16_t display_height() { return bbep.height(); }

/**
 * @brief Function to read the display width
 * @return uint16_t - width of display in pixels
 */
uint16_t display_width() { return bbep.width(); }

// Draws a PNG, JPEG, Group5 or BMP image into the panel driver and picks the refresh mode it needs;
// false when there was no memory to draw it
static bool draw_image(uint8_t *image_buffer, int data_size, int *pRefreshMode, bool *pAlloc) {
  bool isPNG = data_size >= 4 && MOTOLONG(image_buffer) == (int32_t)0x89504e47;
  auto width = display_width();
  auto height = display_height();
  bool bAlloc = false;
#ifdef BB_EPAPER
  int iRefreshMode = REFRESH_FULL; // assume full (slow) refresh
#else
  int iRefreshMode = 0;
#endif

#ifdef BB_EPAPER
  display_select_one_bit_panel();
#endif // BB_EPAPER
  if (isPNG == true && data_size < MAX_IMAGE_SIZE) {
    Log_info("Drawing PNG");
    iRefreshMode = png_to_epd(image_buffer, data_size, false);
    if (iRefreshMode < 0) return false; // no decoder memory, or no frame buffer
  } else if (MOTOSHORT(image_buffer) == 0xffd8) {
    Log_info("Drawing JPEG");
    iRefreshMode = jpeg_to_epd(image_buffer, data_size);
  } else // uncompressed BMP or Group5 compressed image
  {
    if (*(uint16_t *)image_buffer == BB_BITMAP_MARKER) {
      // G5 compressed image
      BB_BITMAP *pBBB = (BB_BITMAP *)image_buffer;
#ifdef BB_EPAPER
      bbep.setMemoryMode(BBEP_MODE_1BPP); // use 1-bit mode to save memory
      if (bbep.allocBuffer(false) != BBEP_SUCCESS) {
        Log_info("Error allocating bb_epaper frame buffer");
        return false;
      }
      bAlloc = true;
#endif
      //    int x = (width - pBBB->width)/2;
      //    int y = (height - pBBB->height)/2; // center it
      // place it in the lower right corner
      int x = (width - pBBB->width);
      int y = (height - pBBB->height);
      if (x > 0 || y > 0) // only clear if the image is smaller than the display
      {
        bbep.fillScreen(BBEP_WHITE);
      }
      bbep.loadG5Image(image_buffer, x, y, BBEP_WHITE, BBEP_BLACK);
#ifdef BOARD_TRMNL_X
      display_draw_battery_icon(bbep.width() - DISPLAY_BATTERY_ICON_W - DISPLAY_BATTERY_ICON_MARGIN,
                                DISPLAY_BATTERY_ICON_MARGIN);
#endif // BOARD_TRMNL_X
    } else {
      // This work-around is due to a lack of RAM; the correct method would be to use loadBMP()
      const int iBmpWidth = image_buffer[18] | (image_buffer[19] << 8);
      const int iBmpHeight = image_buffer[22] | (image_buffer[23] << 8);
      bmpNormalizePolarity(image_buffer, image_buffer + 62,
                           (iBmpWidth / 8) * iBmpHeight); // palette may be [white, black]
      flip_image(image_buffer + 62, iBmpWidth, iBmpHeight, false); // fix bottom-up bitmap images
#ifdef BB_EPAPER
      bbep.setMemoryMode(BBEP_MODE_1BPP);
      bbep.setBuffer(image_buffer + 62); // uncompressed 1-bpp bitmap
#endif // BB_EPAPER
    }
#ifdef BB_EPAPER
    bbep.writePlane(); // send image data to the EPD (converting it if needed to 4/6-clr)
    iRefreshMode = REFRESH_PARTIAL;
#endif // BB_EPAPER
    iUpdateCount = 1; // use partial update
  }
  *pRefreshMode = iRefreshMode;
  *pAlloc = bAlloc;
  return true;
}

// Saves the temperature profile the server asked for, when it changed
static void save_temp_profile_from_api(void) {
  // Cached/menu redraws can happen before this wake has fetched a display response.
  if (!apiDisplayResult.received) return;
  if (iTempProfile != apiDisplayResult.response.temp_profile) {
    iTempProfile = apiDisplayResult.response.temp_profile;
    Log_info("Saving new temperature profile (%" PRIu32 ") to FLASH", iTempProfile);
    preferences.putUInt(PREFERENCES_TEMP_PROFILE, iTempProfile);
  }
}

#ifdef BB_EPAPER
// True when this paint must be a full (flashing) refresh, server settings aside.
static bool full_refresh_required(void) {
  if (apiDisplayResult.response.maximum_compatibility == true) {
    Log_info("%s [%d]: Full refresh: server asked for maximum compatibility\r\n", __FILE__, __LINE__);
    return true;
  }
#ifdef BOARD_XTEINK_X4_CLASSIC
  // Elapsed time since the last full flash, not a paint count: the server's
  // full_refresh_interval (default 3600 s) sets the cadence, and it is re-read
  // every paint, so a changed value applies to the very next one.
  if (x4c_full_refresh_due(apiDisplayResult.response.full_refresh_interval)) {
    Log_info("%s [%d]: Full refresh due: age %u s, interval %u s\r\n", __FILE__, __LINE__,
             (unsigned)x4c_full_refresh_age_seconds(), (unsigned)apiDisplayResult.response.full_refresh_interval);
    return true;
  }
  return false;
#else
  return (iUpdateCount & 7) == 0; // force full refresh every 8 partials
#endif
}

// Adjusts the image's refresh mode for the refresh count, the server's settings and the panel
static int choose_refresh_mode(int iRefreshMode, bool *pWait) {
  bool bWait = *pWait;
  if (force_full_refresh) {
    // The refresh key was pressed: clear ghosting with one full panel refresh,
    // even when the image is unchanged. display_session.cpp has already skipped
    // the unchanged-image short-circuit for this wake. The UC8279 path treats
    // this as an unconditional OTP flash; restart the partial/ghosting counter.
    Log_info("%s [%d]: Manual refresh: forcing full refresh\r\n", __FILE__, __LINE__);
    iRefreshMode = REFRESH_FULL;
    iUpdateCount = 0;
  } else if (full_refresh_required()) {
    Log_info("%s [%d]: Forcing full refresh; desired refresh mode was: %d\r\n", __FILE__, __LINE__, iRefreshMode);
    iRefreshMode = REFRESH_FULL;
  }
  int refresh_seconds = refreshInterval.seconds();
  if (refresh_seconds >= 30 * 60 && iRefreshMode == REFRESH_PARTIAL) {
    // For users who set updates 30 minutes or longer, use the "fast" update to prevent ghosting
    Log_info("%s [%d]: Forcing fast refresh (not partial) since the TRMNL refresh_rate is set to > 30 min\n", __FILE__,
             __LINE__);
    iRefreshMode = REFRESH_FAST;
  }
  if (bbep.capabilities() & (BBEP_4GRAY | BBEP_4COLOR | BBEP_3COLOR | BBEP_7COLOR)) bWait = 1;
  if (!bWait) {
    iRefreshMode = REFRESH_FAST; // fast update when showing loading screen
  }
  Log_info("%s [%d]: EPD refresh mode: %d\r\n", __FILE__, __LINE__, iRefreshMode);
  *pWait = bWait;
  return iRefreshMode;
}

// Refreshes the panel with the drawn image; false when the update failed
static bool refresh_epaper(int iRefreshMode, bool bWait, bool bAlloc) {
  static int i426Workaround = 0;
#ifdef DO_NOT_LIGHT_SLEEP
  display_set_light_sleep(false);
#else
  display_set_light_sleep(true);
#endif // DO_NOT_LIGHT_SLEEP
  if (bbep.getPanelType() == EP397_800x480 && iRefreshMode == REFRESH_FAST) {
    // Seeed Sticky: fast refresh on this panel isn't working and full refresh = fast
    iRefreshMode = REFRESH_FULL;
  }
  if (!display_update_epaper(iRefreshMode, bWait, bAlloc)) {
    Log_error("display_show_image: e-paper update failed");
    if (bAlloc) {
      bbep.freeBuffer();
    }
    return false;
  }

  if ((bbep.getPanelType() == EP426_800x480 || bbep.getPanelType() == EP426_800x480_4GRAY ||
       bbep.getPanelType() == EP397_800x480 ||
       bbep.getPanelType() == EP397_800x480_4GRAY) /* && iRefreshMode == REFRESH_PARTIAL*/) {
    i426Workaround = 1; // need to re-initialize the controller for another update before sleeping
  }
  if (bAlloc) {
    bbep.freeBuffer();
  }
  return true;
}
#else
// Pushes the drawn image to the panel with the right clearing passes
static void refresh_fastepd(bool bSkipClear) {
  {
    int rc = bbep.setCustomMatrix(u8_graytable, sizeof(u8_graytable));
    Log_info("%s [%d]: setCustomMatrix returned %d\r\n", __FILE__, __LINE__, rc);

 //   if (bbep.getPreviousMode() != BB_MODE_NONE && (bbep.getMode() == BB_MODE_1BPP || bbep.getMode() ==
 //   BB_MODE_2BPP)) {
    //       Log_info("%s [%d]: Using partial update since we have a copy of the previous image\n", __FILE__, __LINE__);
    //       bbep.setPasses(6,6);
    //       bbep.partialUpdate(false); // we have a previous image to diff against; use a non-flickering update
    //   } else {
    // bWait=false means loading screen: skip clearing passes so it appears
    // faster. Ghosting from the previous image is acceptable since the
    // real content refresh (bWait=true) immediately follows.
    int iClearMode = bSkipClear                                        ? CLEAR_NONE
                     : ((iUpdateCount & 7) == 0 || (iTempProfile > 0)) ? CLEAR_SLOW
                                                                       : CLEAR_FAST;
    Log_info("fullUpdate clear mode = %d\n", iClearMode);
    bbep.fullUpdate(iClearMode, false);
    //   }
  }
}
#endif // BB_EPAPER

/**
 * @brief Function to show the image on the display
 * @param image_buffer pointer to the uint8_t image buffer
 * @return none
 */
bool display_show_image(uint8_t *image_buffer, int data_size, bool bWait, bool bSkipClear) {
  int iRefreshMode;
  bool bAlloc;

  Log_info("display_show_image start");
  Log_info("maximum_compatibility = %d\n", apiDisplayResult.response.maximum_compatibility);
#ifdef BOARD_XTEINK_X4_CLASSIC
  // Read the previous image before the new PNG decoder takes the heap, so the
  // partial path can reuse that same block afterwards (see x4c_preload_previous_png).
  x4c_preload_previous_png();
#endif
  if (!draw_image(image_buffer, data_size, &iRefreshMode, &bAlloc)) {
#ifdef BOARD_XTEINK_X4_CLASSIC
    s_x4c_prev_png_size = 0;
#endif
    return false;
  }
  Log_info("Display refresh start");
  save_temp_profile_from_api();
#ifdef BB_EPAPER
  iRefreshMode = choose_refresh_mode(iRefreshMode, &bWait);
  if (!refresh_epaper(iRefreshMode, bWait, bAlloc)) {
    return false;
  }
#else
  refresh_fastepd(bSkipClear);
#endif
  iUpdateCount++;
  DisplayedImage::clearLoading(); // showWakeLogo() sets it again after drawing the loading screen
  Log_info("display_show_image end");
  return true;
}
/**
 * @brief Function to got the display to the sleep
 * @param none
 * @return none
 */
void display_sleep(void) {
  Log_info("Goto Sleep...");
#ifdef BB_EPAPER
  bbep.sleep((bbep.capabilities() & BBEP_4COLOR) ? DEEP_SLEEP : LIGHT_SLEEP);
#else
  bbep.einkPower(0);
  bbep.deInit();
#endif
}
