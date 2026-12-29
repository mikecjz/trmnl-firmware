#pragma once

// Tracks which image is physically on the display, surviving deep sleep,
// so the next wakeup can skip repainting when the server re-serves it.
namespace DisplayedImage {
  void remember(const char *filename);
  void cover(); // the loading screen is over it: exists() and matches() are false until the next remember()
  void coverWithLoading(); // cover(), and the loading screen must not be what a wake leaves behind
  void clearLoading(); // something else was drawn over the loading screen
  bool loading(); // the loading screen is still on the display
  bool exists();
  bool matches(const char *filename);
  char *get(); // the last image drawn, also while covered
} // namespace DisplayedImage
