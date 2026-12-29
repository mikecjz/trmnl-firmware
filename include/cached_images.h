#ifndef CACHED_IMAGES_H
#define CACHED_IMAGES_H

// Redraws the current image (after something covered it); false when it could not be drawn.
bool show_last_image(void);
// Same, then sleeps.
void show_last_image_and_sleep(void);
// If this wake is about to end with the loading screen still up, shows the last image, or an error
// screen when there is none.
void replace_loading_screen(void);

#endif // CACHED_IMAGES_H
