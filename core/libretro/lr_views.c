/* The frontend's video views and per-port VMU image screens: see lr_views.h */
#include "lr_views.h"
#include <string.h>
#include "types.h"
#include "hw/maple/maple_if.h"

#define LR_VIEWS_VMU_COUNT   4
#define LR_VIEWS_SCREEN_SIZE (VMU_SCREEN_WIDTH * VMU_SCREEN_HEIGHT)
#define LR_VIEWS_MIN_PITCH   ((size_t)VMU_SCREEN_WIDTH * 4)
#define LR_VIEWS_REQ_STATUS  ( \
   RETRO_VIDEO_VIEWS_STATUS_PRESENTS | \
   RETRO_VIDEO_VIEWS_STATUS_SCREENS | \
   RETRO_VIDEO_VIEWS_STATUS_IMAGES)
#define LR_VIEWS_VMU_FLAGS   ( \
   RETRO_VIDEO_SCREEN_FLAG_NO_INPUT | \
   RETRO_VIDEO_SCREEN_FLAG_SHARP | \
   RETRO_VIDEO_SCREEN_FLAG_NO_SHADER | \
   RETRO_VIDEO_SCREEN_FLAG_PRIVATE)

typedef struct lr_views_state
{
   u8 last_pixels[LR_VIEWS_VMU_COUNT][LR_VIEWS_SCREEN_SIZE];
   u32 last_on[LR_VIEWS_VMU_COUNT];
   u32 last_off[LR_VIEWS_VMU_COUNT];
   bool last_valid[LR_VIEWS_VMU_COUNT];
   bool frontend_has_image[LR_VIEWS_VMU_COUNT];
   unsigned frontend_serial[LR_VIEWS_VMU_COUNT];
   unsigned serial[LR_VIEWS_VMU_COUNT];
   void *lent_data[LR_VIEWS_VMU_COUNT];
   size_t lent_pitch[LR_VIEWS_VMU_COUNT];
   u32 fallback_pixels[LR_VIEWS_VMU_COUNT][LR_VIEWS_SCREEN_SIZE];
   bool active;
   bool map_sent;
} lr_views_state;

static lr_views_state views;

static const char *const vmu_names[LR_VIEWS_VMU_COUNT] = {
   "VMU A", "VMU B", "VMU C", "VMU D"
};

static const unsigned vmu_anchors[LR_VIEWS_VMU_COUNT] = {
   RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT,
   RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT,
   RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT,
   RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT
};

static bool port_has_vmu(unsigned port)
{
   return (MapleDevices[port][0] != NULL && maple_dev_type(MapleDevices[port][0]) == MDT_SegaVMU)
       || (MapleDevices[port][1] != NULL && maple_dev_type(MapleDevices[port][1]) == MDT_SegaVMU);
}

static u32 pack_xrgb(u8 r, u8 g, u8 b)
{
   return ((u32)r << 16) | ((u32)g << 8) | (u32)b;
}

static void write_vmu_top_down(void *dst, size_t pitch, const u8 *src,
      u32 on_rgb, u32 off_rgb)
{
   u8 *dst_bytes = (u8 *)dst;
   unsigned out_y;

   for (out_y = 0; out_y < VMU_SCREEN_HEIGHT; out_y++)
   {
      unsigned src_y = VMU_SCREEN_HEIGHT - 1 - out_y;
      const u8 *src_row = src + (size_t)src_y * VMU_SCREEN_WIDTH;
      u8 *dst_row = dst_bytes + (size_t)out_y * pitch;
      unsigned x;

      for (x = 0; x < VMU_SCREEN_WIDTH; x++)
      {
         u32 pixel = src_row[x] != 0 ? on_rgb : off_rgb;
         memcpy(dst_row + (size_t)x * 4, &pixel, sizeof(pixel));
      }
   }
}

static void prepare_vmu_screen(retro_environment_t env, unsigned port,
      struct retro_video_screen *screen, struct retro_video_screen_image *image)
{
   const u8 *src = NULL;
   u32 on_rgb, off_rgb;
   bool changed;

   screen->name = vmu_names[port];
   screen->flags = LR_VIEWS_VMU_FLAGS;
   screen->show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   screen->base = 0;
   screen->size = 0.25f;
   screen->anchor = vmu_anchors[port];
   screen->opacity = 0.0f;
   screen->owners = 1u << port;

   if (port_has_vmu(port))
   {
      vmu_lcd_refresh((int)port);
      src = vmu_lcd_pixels((int)port);
   }
   if (src == NULL)
   {
      screen->state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
      screen->image = NULL;
      return;
   }

   on_rgb = pack_xrgb(vmu_screen_params[port].vmu_pixel_on_R,
         vmu_screen_params[port].vmu_pixel_on_G,
         vmu_screen_params[port].vmu_pixel_on_B);
   off_rgb = pack_xrgb(vmu_screen_params[port].vmu_pixel_off_R,
         vmu_screen_params[port].vmu_pixel_off_G,
         vmu_screen_params[port].vmu_pixel_off_B);

   changed = !views.last_valid[port]
      || on_rgb != views.last_on[port]
      || off_rgb != views.last_off[port]
      || memcmp(src, views.last_pixels[port], LR_VIEWS_SCREEN_SIZE) != 0;

   if (changed)
   {
      if (++views.serial[port] == 0)
         views.serial[port] = 1;
      memcpy(views.last_pixels[port], src, LR_VIEWS_SCREEN_SIZE);
      views.last_on[port] = on_rgb;
      views.last_off[port] = off_rgb;
      views.last_valid[port] = true;
   }

   image->width = VMU_SCREEN_WIDTH;
   image->height = VMU_SCREEN_HEIGHT;
   image->format = RETRO_PIXEL_FORMAT_XRGB8888;
   image->aspect_ratio = 0.0f;
   image->serial = views.serial[port];

   if (changed || !views.frontend_has_image[port]
         || views.frontend_serial[port] != views.serial[port])
   {
      void *dst;
      size_t pitch;

      if (views.lent_data[port] == NULL)
      {
         struct retro_video_screen_buffer buf;
         memset(&buf, 0, sizeof(buf));
         buf.screen = port + 1;
         buf.width = VMU_SCREEN_WIDTH;
         buf.height = VMU_SCREEN_HEIGHT;
         buf.format = RETRO_PIXEL_FORMAT_XRGB8888;
         if (env(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER, &buf)
               && buf.data != NULL && buf.pitch >= LR_VIEWS_MIN_PITCH)
         {
            views.lent_data[port] = buf.data;
            views.lent_pitch[port] = buf.pitch;
         }
      }

      if (views.lent_data[port] != NULL)
      {
         dst = views.lent_data[port];
         pitch = views.lent_pitch[port];
      }
      else
      {
         dst = views.fallback_pixels[port];
         pitch = LR_VIEWS_MIN_PITCH;
      }

      write_vmu_top_down(dst, pitch, src, on_rgb, off_rgb);
      image->data = dst;
      image->pitch = pitch;
   }
   else
   {
      image->data = NULL;
      image->pitch = LR_VIEWS_MIN_PITCH;
   }

   screen->state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   screen->image = image;
}

bool lr_views_active(void)
{
   return views.active;
}

bool lr_views_poll(retro_environment_t env)
{
   unsigned status = 0;
   bool want_active = false;
   bool changed;

   if (settings.System == DC_PLATFORM_DREAMCAST && env != NULL
         && env(RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status))
      want_active = (status & LR_VIEWS_REQ_STATUS) == LR_VIEWS_REQ_STATUS;

   changed = (want_active != views.active);
   views.active = want_active;
   if (!want_active)
   {
      if (changed)
      {
         unsigned p;
         for (p = 0; p < LR_VIEWS_VMU_COUNT; p++)
            vmu_screen_params[p].vmu_screen_needs_update = true;
      }

      /* A refused clear leaves the map and its images in effect. */
      if (views.map_sent && env != NULL)
      {
         struct retro_video_views clear_map;
         memset(&clear_map, 0, sizeof(clear_map));
         if (env(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &clear_map))
         {
            views.map_sent = false;
            memset(views.frontend_has_image, 0, sizeof(views.frontend_has_image));
            memset(views.frontend_serial, 0, sizeof(views.frontend_serial));
         }
      }
   }
   return changed;
}

void lr_views_present(retro_environment_t env, unsigned width, unsigned height,
      float aspect_ratio)
{
   struct retro_video_views map;
   struct retro_video_view view0;
   struct retro_video_screen screens[1 + LR_VIEWS_VMU_COUNT];
   struct retro_video_screen_image images[LR_VIEWS_VMU_COUNT];
   unsigned left_out = 0;
   unsigned p;

   if (!views.active || env == NULL || width == 0 || height == 0)
      return;

   memset(&map, 0, sizeof(map));
   memset(&view0, 0, sizeof(view0));
   memset(screens, 0, sizeof(screens));
   memset(images, 0, sizeof(images));

   view0.x = 0;
   view0.y = 0;
   view0.width = width;
   view0.height = height;
   view0.screen = 0;
   view0.eye = RETRO_VIDEO_VIEW_EYE_NONE;
   view0.aspect_ratio = aspect_ratio;

   for (p = 0; p < LR_VIEWS_VMU_COUNT; p++)
      prepare_vmu_screen(env, p, &screens[p + 1], &images[p]);

   map.views = &view0;
   map.num_views = 1;
   map.flags = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.num_screens = 1 + LR_VIEWS_VMU_COUNT;
   map.screens = screens;
   map.screens_left_out = &left_out;

   if (env(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map))
   {
      views.map_sent = true;
      for (p = 0; p < LR_VIEWS_VMU_COUNT; p++)
      {
         if ((left_out & (1u << (p + 1))) != 0)
            continue;
         if (screens[p + 1].image != NULL)
         {
            views.frontend_has_image[p] = true;
            views.frontend_serial[p] = views.serial[p];
            if (images[p].data != NULL && images[p].data == views.lent_data[p])
            {
               views.lent_data[p] = NULL;
               views.lent_pitch[p] = 0;
            }
         }
         else
         {
            views.frontend_has_image[p] = false;
            views.frontend_serial[p] = 0;
         }
      }
   }
}

void lr_views_reset(void)
{
   memset(&views, 0, sizeof(views));
}
