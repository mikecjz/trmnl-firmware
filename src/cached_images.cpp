#include "cached_images.h"

#include <Preferences.h>
#include <bl.h>
#include <config.h>
#include <cstdlib>
#include <cstring>
#include <display.h>
#include <filesystem.h>
#include <globals.h>
#include <status_screens.h>
#include <trmnl_log.h>

#include "displayed_image.h"

bool show_last_image(void) {
  bool drawn = false;
  int file_size = 0;
  String curPath = preferences.getString(PREFERENCES_CURRENT_PATH_KEY, "");
  if (!curPath.isEmpty()) {
    uint8_t *buf = display_read_file(curPath.c_str(), &file_size);
    if (buf && file_size > 0) {
      drawn = display_show_image(buf, file_size, true);
      if (drawn) DisplayedImage::remember(curPath.c_str());
    }
    free(buf);
  }
  return drawn;
}

void replace_loading_screen(void) {
  if (!DisplayedImage::loading()) return;
  Log_info("The loading screen is still up; showing the last image instead");
  if (!show_last_image()) showMessageWithLogo(API_UNABLE_TO_CONNECT);
}

void show_last_image_and_sleep(void) {
  show_last_image();
  goToSleep();
}
