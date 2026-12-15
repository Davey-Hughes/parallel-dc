/* The frontend's video views and per-port VMU image screens (lr_views.c):
 * status polling, lent buffer acquisition, top-down XRGB8888 pixel
 * conversion, serial diffing and map submission. */
#ifndef LR_VIEWS_H
#define LR_VIEWS_H
#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Whether video views currently own Dreamcast VMU presentation. */
bool lr_views_active(void);
/* Query GET_VIDEO_VIEWS_STATUS on Dreamcast; returns true iff active changed. */
bool lr_views_poll(retro_environment_t env);
/* Present the 5-screen map (Screen 0 game + Screens 1-4 VMU A-D). */
void lr_views_present(retro_environment_t env, unsigned width, unsigned height, float aspect_ratio);
/* Reset all views state and open lend tracking on content unload. */
void lr_views_reset(void);

RETRO_END_DECLS

#endif
