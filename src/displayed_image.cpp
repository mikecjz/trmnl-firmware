#include "displayed_image.h"

#include <string.h>

#include "esp_attr.h"

namespace DisplayedImage {
    // SPIFFS path of the image currently on the display
  RTC_DATA_ATTR static char szPrevFile[36] = {0};
  RTC_DATA_ATTR static bool covered = false;
  RTC_DATA_ATTR static bool loadingShown = false;

    // filename must already be a 32-byte fixed SPIFFS path (see Storage::fix_file_name)
  void remember(const char *filename) {
    strncpy(szPrevFile, filename, sizeof(szPrevFile) - 1);
    szPrevFile[sizeof(szPrevFile) - 1] = '\0';
    covered = false;
    loadingShown = false;
  }

  void cover() {
    covered = true;
    loadingShown = false; // a message replaced the loading screen
  }

  void coverWithLoading() {
    covered = true;
    loadingShown = true;
  }

  void clearLoading() { loadingShown = false; }

  bool loading() { return loadingShown; }

  bool exists() { return !covered && szPrevFile[0] != '\0'; }

  bool matches(const char *filename) { return !covered && strcmp(szPrevFile, filename) == 0; }

  char *get() { return szPrevFile; }
} // namespace DisplayedImage
