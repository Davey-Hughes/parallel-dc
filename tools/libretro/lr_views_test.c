/* The frontend's video views and per-port VMU image screens (core/libretro/lr_views.c):
 * inactive/non-Dreamcast no-ops, 5-screen map layout, top-down XRGB8888
 * conversion with padded pitch, steady-state and run-ahead serial stability,
 * pixel and colour changes, fallback buffer on GET failure or bad pitch, open
 * lend lifetime across refused maps, screens_left_out and status churn,
 * Maple hot-plug / NULL pixels, zero frame dimensions, and reset. */
#include <stdio.h>
#include <string.h>
#include <libretro.h>
#include "types.h"
#include "hw/maple/maple_devs.h"
#include "libretro/lr_views.h"

#define TEST_PORT_VMU_FLAGS ( \
   RETRO_VIDEO_SCREEN_FLAG_NO_INPUT | \
   RETRO_VIDEO_SCREEN_FLAG_SHARP | \
   RETRO_VIDEO_SCREEN_FLAG_NO_SHADER | \
   RETRO_VIDEO_SCREEN_FLAG_PRIVATE)

#define TEST_STATUS_ACTIVE ( \
   RETRO_VIDEO_VIEWS_STATUS_PRESENTS | \
   RETRO_VIDEO_VIEWS_STATUS_SCREENS | \
   RETRO_VIDEO_VIEWS_STATUS_IMAGES)

#define TEST_ASSERT(cond, msg) do { \
   if (!(cond)) { \
      printf("lr_views_test: FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg)); \
      return 1; \
   } \
} while (0)

/* What lr_views.c takes from the rest of the core */
settings_t settings;
vmu_screen_params_t vmu_screen_params[4];
maple_device *MapleDevices[4][6];

static maple_device fake_vmu_devs[4][2];
static maple_device fake_other_devs[4][2];
static u8 stub_pixels[4][VMU_SCREEN_WIDTH * VMU_SCREEN_HEIGHT];
static bool stub_has_pixels[4];
static bool stub_refresh_changed[4];
static unsigned stub_refresh_calls[4];

MapleDeviceType maple_dev_type(maple_device *dev)
{
   return (MapleDeviceType)dev->type;
}

bool vmu_lcd_refresh(int screen)
{
   if (screen < 0 || screen >= 4)
      return false;
   stub_refresh_calls[screen]++;
   if (stub_refresh_changed[screen])
   {
      stub_refresh_changed[screen] = false;
      return true;
   }
   return false;
}

const u8 *vmu_lcd_pixels(int screen)
{
   if (screen < 0 || screen >= 4)
      return NULL;
   return stub_has_pixels[screen] ? stub_pixels[screen] : NULL;
}

static u32 hash = 2166136261u;
static void mix(u32 v)
{
   int i;
   for (i = 0; i < 4; i++)
   {
      hash ^= v & 0xffu;
      hash *= 16777619u;
      v >>= 8;
   }
}

static void mix_str(const char *s)
{
   if (s == NULL)
   {
      mix(0xdeadbeefu);
      return;
   }
   while (*s)
      mix((u8)*s++);
   mix(0x100u);
}

/* Mock frontend state */
static bool env_knows_status;
static unsigned env_status;
static bool get_buffer_fail;
static bool get_buffer_null_data;
static size_t get_buffer_pitch;
static unsigned get_buffer_calls;
static unsigned get_buffer_screen_calls[RETRO_VIDEO_SCREENS_MAX];
static unsigned get_buffer_bad_args;
static bool set_views_return;
static unsigned mock_left_out;
static unsigned set_views_calls;
static unsigned mock_null_data_violations;

static u8 lent_storage[4][4][VMU_SCREEN_HEIGHT * 256];
static unsigned lent_slot_next[4];
static void *mock_lent_ptr[4];
static size_t mock_lent_pitch[4];
static unsigned mock_held_serial[4];

typedef struct views_snapshot
{
   struct retro_video_views views;
   struct retro_video_view view0;
   bool has_view0;
   struct retro_video_screen screens[RETRO_VIDEO_SCREENS_MAX];
   char screen_names[RETRO_VIDEO_SCREENS_MAX][32];
   bool screen_has_name[RETRO_VIDEO_SCREENS_MAX];
   struct retro_video_screen_image images[4];
   bool has_image[4];
   const void *raw_image_data_ptr[4];
   size_t raw_image_pitch[4];
   u32 captured_pixels[4][VMU_SCREEN_WIDTH * VMU_SCREEN_HEIGHT];
   bool has_captured_pixels[4];
} views_snapshot;

static views_snapshot snap;

static u32 read_u32_unaligned(const u8 *p)
{
   u32 v;
   memcpy(&v, p, sizeof(v));
   return v;
}

static bool fake_env(unsigned cmd, void *data)
{
   mix(0x9000u | cmd);
   switch (cmd)
   {
   case RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS:
      if (!env_knows_status)
      {
         mix(0);
         return false;
      }
      *(unsigned *)data = env_status;
      mix(env_status);
      return true;

   case RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER:
      {
         struct retro_video_screen_buffer *b = (struct retro_video_screen_buffer *)data;
         unsigned p;
         unsigned slot;
         get_buffer_calls++;
         if (b == NULL || b->screen < 1 || b->screen > 4
               || b->width != VMU_SCREEN_WIDTH || b->height != VMU_SCREEN_HEIGHT
               || b->format != RETRO_PIXEL_FORMAT_XRGB8888)
         {
            get_buffer_bad_args++;
            mix(0xbadu);
            return false;
         }
         p = b->screen - 1;
         get_buffer_screen_calls[b->screen]++;
         mix(b->screen);
         mix(b->width);
         mix(b->height);
         mix(b->format);
         if (get_buffer_fail)
         {
            mix(0);
            return false;
         }
         slot = lent_slot_next[p]++ & 3u;
         memset(lent_storage[p][slot], 0xA5, sizeof(lent_storage[p][slot]));
         b->data = get_buffer_null_data ? NULL : (void *)lent_storage[p][slot];
         b->pitch = get_buffer_pitch;
         if (b->data != NULL && b->pitch >= (size_t)VMU_SCREEN_WIDTH * 4)
         {
            mock_lent_ptr[p] = b->data;
            mock_lent_pitch[p] = b->pitch;
         }
         mix((u32)b->pitch);
         mix(b->data != NULL ? 1u : 0u);
         return true;
      }

   case RETRO_ENVIRONMENT_SET_VIDEO_VIEWS:
      {
         const struct retro_video_views *v = (const struct retro_video_views *)data;
         unsigned i;
         unsigned p;
         set_views_calls++;
         memset(&snap, 0, sizeof(snap));
         snap.views = *v;
         mix(v->num_views);
         mix(v->flags);
         mix(v->num_screens);
         if (v->num_views > 0 && v->views != NULL)
         {
            snap.view0 = v->views[0];
            snap.has_view0 = true;
            mix(snap.view0.x);
            mix(snap.view0.y);
            mix(snap.view0.width);
            mix(snap.view0.height);
            mix(snap.view0.screen);
            mix(snap.view0.eye);
         }
         if ((v->flags & RETRO_VIDEO_VIEWS_FLAG_SCREENS) != 0 && v->screens != NULL)
         {
            unsigned count = v->num_screens;
            if (count > RETRO_VIDEO_SCREENS_MAX)
               count = RETRO_VIDEO_SCREENS_MAX;
            for (i = 0; i < count; i++)
            {
               snap.screens[i] = v->screens[i];
               mix(snap.screens[i].flags);
               mix(snap.screens[i].state);
               mix(snap.screens[i].show);
               mix(snap.screens[i].owners);
               mix(snap.screens[i].anchor);
               if (v->screens[i].name != NULL)
               {
                  size_t n = strlen(v->screens[i].name);
                  if (n >= sizeof(snap.screen_names[i]))
                     n = sizeof(snap.screen_names[i]) - 1;
                  memcpy(snap.screen_names[i], v->screens[i].name, n);
                  snap.screen_names[i][n] = '\0';
                  snap.screen_has_name[i] = true;
                  mix_str(snap.screen_names[i]);
               }
            }
            for (p = 0; p < 4 && (p + 1) < count; p++)
            {
               if (v->screens[p + 1].image != NULL)
               {
                  const struct retro_video_screen_image *im = v->screens[p + 1].image;
                  snap.images[p] = *im;
                  snap.has_image[p] = true;
                  snap.raw_image_data_ptr[p] = im->data;
                  snap.raw_image_pitch[p] = im->pitch;
                  mix(im->width);
                  mix(im->height);
                  mix(im->format);
                  mix(im->serial);
                  mix(im->data != NULL ? 1u : 0u);
                  mix((u32)im->pitch);
                  if (im->data != NULL && im->pitch >= (size_t)VMU_SCREEN_WIDTH * 4
                        && im->width == VMU_SCREEN_WIDTH && im->height == VMU_SCREEN_HEIGHT)
                  {
                     unsigned y, x;
                     const u8 *src_bytes = (const u8 *)im->data;
                     for (y = 0; y < VMU_SCREEN_HEIGHT; y++)
                     {
                        const u8 *row = src_bytes + (size_t)y * im->pitch;
                        for (x = 0; x < VMU_SCREEN_WIDTH; x++)
                        {
                           u32 px = read_u32_unaligned(row + (size_t)x * 4);
                           snap.captured_pixels[p][y * VMU_SCREEN_WIDTH + x] = px;
                           mix(px);
                        }
                     }
                     snap.has_captured_pixels[p] = true;
                  }
               }
            }
         }
         if (!set_views_return)
         {
            mix(0x8200u);
            return false;
         }
         if (v->num_views == 0)
         {
            for (p = 0; p < 4; p++)
               mock_held_serial[p] = 0;
            mix(0x8201u);
            return true;
         }
         if ((v->flags & RETRO_VIDEO_VIEWS_FLAG_SCREENS) != 0)
         {
            if (v->screens_left_out != NULL)
               *v->screens_left_out = mock_left_out;
            for (p = 0; p < 4 && (p + 1) < v->num_screens; p++)
            {
               if ((mock_left_out & (1u << (p + 1))) != 0)
                  continue;
               if (v->screens[p + 1].image == NULL)
                  mock_held_serial[p] = 0;
               else
               {
                  const struct retro_video_screen_image *im = v->screens[p + 1].image;
                  if (im->data != NULL)
                  {
                     mock_held_serial[p] = im->serial;
                     if (im->data == mock_lent_ptr[p])
                     {
                        mock_lent_ptr[p] = NULL;
                        mock_lent_pitch[p] = 0;
                     }
                  }
                  else if (mock_held_serial[p] == 0 || mock_held_serial[p] != im->serial)
                  {
                     mock_null_data_violations++;
                  }
               }
            }
         }
         mix(0x8202u | (mock_left_out << 8));
         return true;
      }

   default:
      return false;
   }
}

static void set_default_colors(unsigned p)
{
   vmu_screen_params[p].vmu_pixel_on_R = DEFAULT_VMU_PIXEL_ON_R;
   vmu_screen_params[p].vmu_pixel_on_G = DEFAULT_VMU_PIXEL_ON_G;
   vmu_screen_params[p].vmu_pixel_on_B = DEFAULT_VMU_PIXEL_ON_B;
   vmu_screen_params[p].vmu_pixel_off_R = DEFAULT_VMU_PIXEL_OFF_R;
   vmu_screen_params[p].vmu_pixel_off_G = DEFAULT_VMU_PIXEL_OFF_G;
   vmu_screen_params[p].vmu_pixel_off_B = DEFAULT_VMU_PIXEL_OFF_B;
}

static u32 pack_rgb(u8 r, u8 g, u8 b)
{
   return ((u32)r << 16) | ((u32)g << 8) | (u32)b;
}

static void reset_test_env(void)
{
   unsigned p, s;
   lr_views_reset();
   memset(&settings, 0, sizeof(settings));
   settings.System = DC_PLATFORM_DREAMCAST;
   memset(MapleDevices, 0, sizeof(MapleDevices));
   memset(vmu_screen_params, 0, sizeof(vmu_screen_params));
   for (p = 0; p < 4; p++)
   {
      set_default_colors(p);
      vmu_screen_params[p].vmu_screen_needs_update = false;
      for (s = 0; s < 2; s++)
      {
         memset(&fake_vmu_devs[p][s], 0, sizeof(fake_vmu_devs[p][s]));
         fake_vmu_devs[p][s].type = MDT_SegaVMU;
         fake_vmu_devs[p][s].bus_id = (u8)p;
         fake_vmu_devs[p][s].bus_port = (u8)s;
         memset(&fake_other_devs[p][s], 0, sizeof(fake_other_devs[p][s]));
         fake_other_devs[p][s].type = s == 0 ? MDT_PurupuruPack : MDT_SegaController;
         fake_other_devs[p][s].bus_id = (u8)p;
         fake_other_devs[p][s].bus_port = (u8)s;
      }
   }
   memset(stub_pixels, 0, sizeof(stub_pixels));
   memset(stub_has_pixels, 0, sizeof(stub_has_pixels));
   memset(stub_refresh_changed, 0, sizeof(stub_refresh_changed));
   memset(stub_refresh_calls, 0, sizeof(stub_refresh_calls));

   env_knows_status = true;
   env_status = 0;
   get_buffer_fail = false;
   get_buffer_null_data = false;
   get_buffer_pitch = 256;
   get_buffer_calls = 0;
   memset(get_buffer_screen_calls, 0, sizeof(get_buffer_screen_calls));
   get_buffer_bad_args = 0;
   set_views_return = true;
   mock_left_out = 0;
   set_views_calls = 0;
   mock_null_data_violations = 0;
   memset(lent_slot_next, 0, sizeof(lent_slot_next));
   memset(mock_lent_ptr, 0, sizeof(mock_lent_ptr));
   memset(mock_lent_pitch, 0, sizeof(mock_lent_pitch));
   memset(mock_held_serial, 0, sizeof(mock_held_serial));
   memset(&snap, 0, sizeof(snap));
}

static int test_inactive_statuses(void)
{
   static const unsigned statuses[4] = {
      0,
      RETRO_VIDEO_VIEWS_STATUS_PRESENTS,
      RETRO_VIDEO_VIEWS_STATUS_PRESENTS | RETRO_VIDEO_VIEWS_STATUS_SCREENS,
      RETRO_VIDEO_VIEWS_STATUS_SCREENS | RETRO_VIDEO_VIEWS_STATUS_IMAGES
   };
   unsigned i;

   reset_test_env();
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;

   env_knows_status = false;
   TEST_ASSERT(!lr_views_poll(fake_env), "unknown status should not change active");
   TEST_ASSERT(!lr_views_active(), "unknown status keeps inactive");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(set_views_calls == 0, "unknown status sends no map");

   env_knows_status = true;
   for (i = 0; i < 4; i++)
   {
      env_status = statuses[i];
      TEST_ASSERT(!lr_views_poll(fake_env), "inactive status should return false");
      TEST_ASSERT(!lr_views_active(), "inactive status keeps lr_views_active false");
      lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
      TEST_ASSERT(set_views_calls == 0, "inactive status sends no map");
      TEST_ASSERT(get_buffer_calls == 0, "inactive status requests no buffer");
   }

   /* Active -> inactive before any present must not send a clear map, but still sets needs_update */
   env_status = TEST_STATUS_ACTIVE;
   TEST_ASSERT(lr_views_poll(fake_env), "activate before present");
   vmu_screen_params[0].vmu_screen_needs_update = false;
   env_status = RETRO_VIDEO_VIEWS_STATUS_PRESENTS | RETRO_VIDEO_VIEWS_STATUS_SCREENS;
   TEST_ASSERT(lr_views_poll(fake_env), "deactivate before present");
   TEST_ASSERT(!lr_views_active(), "inactive after drop");
   TEST_ASSERT(set_views_calls == 0, "no clear map when no map was sent");
   TEST_ASSERT(vmu_screen_params[0].vmu_screen_needs_update, "needs_update set even without sent map");
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_non_dreamcast_noop(void)
{
   static const unsigned systems[3] = {
      DC_PLATFORM_NAOMI,
      DC_PLATFORM_NAOMI2,
      DC_PLATFORM_ATOMISWAVE
   };
   unsigned i;

   for (i = 0; i < 3; i++)
   {
      reset_test_env();
      settings.System = systems[i];
      env_status = TEST_STATUS_ACTIVE;
      MapleDevices[0][0] = &fake_vmu_devs[0][0];
      stub_has_pixels[0] = true;

      TEST_ASSERT(!lr_views_poll(fake_env), "non-Dreamcast poll returns false");
      TEST_ASSERT(!lr_views_active(), "non-Dreamcast stays inactive");
      lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
      TEST_ASSERT(set_views_calls == 0, "non-Dreamcast sends no map");
      TEST_ASSERT(get_buffer_calls == 0, "non-Dreamcast requests no buffer");
   }
   return 0;
}

static int test_initial_map_and_layout(void)
{
   static const char *const expected_names[4] = { "VMU A", "VMU B", "VMU C", "VMU D" };
   static const unsigned expected_anchors[4] = {
      RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT,
      RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT,
      RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT,
      RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT
   };
   static const struct retro_video_screen zero_screen = { 0 };
   const float aspect = 4.0f / 3.0f;
   unsigned p;

   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   MapleDevices[1][0] = &fake_other_devs[1][0];
   MapleDevices[2][1] = &fake_vmu_devs[2][1];
   stub_has_pixels[0] = true;
   stub_has_pixels[1] = true; /* no VMU on port 1 -> must still be ABSENT */
   stub_has_pixels[2] = true;

   TEST_ASSERT(lr_views_poll(fake_env), "transition to active returns true");
   TEST_ASSERT(lr_views_active(), "lr_views_active becomes true");
   TEST_ASSERT(!lr_views_poll(fake_env), "steady active poll returns false");

   lr_views_present(fake_env, 640, 480, aspect);
   TEST_ASSERT(set_views_calls == 1, "one SET_VIDEO_VIEWS call");
   TEST_ASSERT(snap.views.flags == RETRO_VIDEO_VIEWS_FLAG_SCREENS, "views flags");
   TEST_ASSERT(snap.views.num_views == 1, "num_views == 1");
   TEST_ASSERT(snap.views.num_screens == 5, "num_screens == 5");
   TEST_ASSERT(snap.has_view0, "view0 provided");
   TEST_ASSERT(snap.view0.x == 0 && snap.view0.y == 0, "view0 origin");
   TEST_ASSERT(snap.view0.width == 640 && snap.view0.height == 480, "view0 size");
   TEST_ASSERT(snap.view0.screen == 0, "view0 screen 0");
   TEST_ASSERT(snap.view0.eye == RETRO_VIDEO_VIEW_EYE_NONE, "view0 eye none");
   TEST_ASSERT(snap.view0.aspect_ratio == aspect, "view0 aspect_ratio");
   TEST_ASSERT(memcmp(&snap.screens[0], &zero_screen, sizeof(zero_screen)) == 0,
         "screens[0] all zero");

   for (p = 0; p < 4; p++)
   {
      unsigned s = p + 1;
      TEST_ASSERT(snap.screen_has_name[s], "VMU screen has name");
      TEST_ASSERT(strcmp(snap.screen_names[s], expected_names[p]) == 0, "exact VMU name");
      TEST_ASSERT(snap.screens[s].flags == TEST_PORT_VMU_FLAGS, "VMU flags");
      TEST_ASSERT(snap.screens[s].owners == (1u << p), "VMU owners");
      TEST_ASSERT(snap.screens[s].show == RETRO_VIDEO_SCREEN_SHOW_HIDDEN, "VMU show hidden");
      TEST_ASSERT(snap.screens[s].base == 0, "VMU base 0");
      TEST_ASSERT(snap.screens[s].size == 0.25f, "VMU size 0.25f");
      TEST_ASSERT(snap.screens[s].anchor == expected_anchors[p], "VMU corner anchor");
      TEST_ASSERT(snap.screens[s].opacity == 0.0f, "VMU opacity 0");
      TEST_ASSERT(snap.screens[s].order == 0 && snap.screens[s].swap_with == 0
            && snap.screens[s].group == 0 && snap.screens[s].blend == 0
            && snap.screens[s].z == 0 && snap.screens[s].x == 0.0f
            && snap.screens[s].y == 0.0f && snap.screens[s].width == 0.0f
            && snap.screens[s].height == 0.0f, "remaining VMU fields zero");

      if (p == 0 || p == 2)
      {
         TEST_ASSERT(snap.screens[s].state == RETRO_VIDEO_SCREEN_STATE_ACTIVE,
               "active port state");
         TEST_ASSERT(snap.has_image[p], "active port has image");
         TEST_ASSERT(snap.images[p].width == 48 && snap.images[p].height == 32,
               "VMU image 48x32");
         TEST_ASSERT(snap.images[p].format == RETRO_PIXEL_FORMAT_XRGB8888,
               "VMU image XRGB8888");
         TEST_ASSERT(snap.images[p].aspect_ratio == 0.0f, "VMU image aspect 0");
         TEST_ASSERT(snap.images[p].serial == 1, "initial serial == 1");
         TEST_ASSERT(snap.raw_image_data_ptr[p] != NULL, "initial data non-NULL");
         TEST_ASSERT(get_buffer_screen_calls[s] == 1, "one GET call for active port");
      }
      else
      {
         TEST_ASSERT(snap.screens[s].state == RETRO_VIDEO_SCREEN_STATE_ABSENT,
               "absent port state");
         TEST_ASSERT(!snap.has_image[p], "absent port image NULL");
         TEST_ASSERT(get_buffer_screen_calls[s] == 0, "zero GET calls for absent port");
      }
   }
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_top_down_flip_and_padded_pitch(void)
{
   u32 on_rgb, off_rgb;
   const u8 *lent;
   unsigned y, x, b;

   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   get_buffer_pitch = 256;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;

   vmu_screen_params[0].vmu_pixel_on_R = 0x12;
   vmu_screen_params[0].vmu_pixel_on_G = 0x34;
   vmu_screen_params[0].vmu_pixel_on_B = 0x56;
   vmu_screen_params[0].vmu_pixel_off_R = 0xAB;
   vmu_screen_params[0].vmu_pixel_off_G = 0xCD;
   vmu_screen_params[0].vmu_pixel_off_B = 0xEF;
   on_rgb = pack_rgb(0x12, 0x34, 0x56);
   off_rgb = pack_rgb(0xAB, 0xCD, 0xEF);

   /* Source is bottom-up: y=0 is bottom row, y=31 is top row */
   stub_pixels[0][0 * VMU_SCREEN_WIDTH + 0] = 0xff;   /* bottom-left */
   stub_pixels[0][0 * VMU_SCREEN_WIDTH + 47] = 1;     /* bottom-right */
   stub_pixels[0][31 * VMU_SCREEN_WIDTH + 0] = 0xff;  /* top-left */

   TEST_ASSERT(lr_views_poll(fake_env), "activate views");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);

   TEST_ASSERT(snap.has_image[0], "image present");
   TEST_ASSERT(snap.raw_image_pitch[0] == 256, "padded pitch preserved");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL, "lent pointer passed");
   TEST_ASSERT(mock_lent_ptr[0] == NULL, "lent buffer consumed");
   TEST_ASSERT(snap.has_captured_pixels[0], "pixels captured");

   /* Row 0 (top) holds source row 31; row 31 (bottom) holds source row 0 */
   TEST_ASSERT(snap.captured_pixels[0][0 * 48 + 0] == on_rgb, "top-left pixel on");
   TEST_ASSERT(snap.captured_pixels[0][0 * 48 + 47] == off_rgb, "top-right pixel off");
   TEST_ASSERT(snap.captured_pixels[0][31 * 48 + 0] == on_rgb, "bottom-left pixel on");
   TEST_ASSERT(snap.captured_pixels[0][31 * 48 + 47] == on_rgb, "bottom-right pixel on");

   lent = (const u8 *)snap.raw_image_data_ptr[0];
   for (y = 0; y < VMU_SCREEN_HEIGHT; y++)
   {
      for (x = 0; x < VMU_SCREEN_WIDTH; x++)
      {
         bool expected_on = (y == 0 && x == 0) || (y == 31 && (x == 0 || x == 47));
         u32 px = read_u32_unaligned(lent + (size_t)y * 256 + (size_t)x * 4);
         TEST_ASSERT(px == (expected_on ? on_rgb : off_rgb), "pixel RGB match");
      }
      for (b = 192; b < 256; b++)
         TEST_ASSERT(lent[(size_t)y * 256 + b] == 0xA5, "padding bytes untouched");
   }
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_steady_state_and_runahead_republish(void)
{
   unsigned refresh_before;

   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;
   stub_pixels[0][5 * 48 + 12] = 0xff;

   TEST_ASSERT(lr_views_poll(fake_env), "activate");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(snap.images[0].serial == 1 && snap.raw_image_data_ptr[0] != NULL,
         "initial upload serial 1");

   get_buffer_calls = 0;
   set_views_calls = 0;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(set_views_calls == 1, "steady state sends map");
   TEST_ASSERT(get_buffer_calls == 0, "steady state calls zero GET");
   TEST_ASSERT(snap.has_image[0] && snap.images[0].serial == 1, "serial stays 1");
   TEST_ASSERT(snap.raw_image_data_ptr[0] == NULL, "steady state passes NULL data");
   TEST_ASSERT(snap.raw_image_pitch[0] == 192, "steady state pitch 192");

   /* Run-ahead savestate republish with identical bytes */
   get_buffer_calls = 0;
   refresh_before = stub_refresh_calls[0];
   stub_refresh_changed[0] = true;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(stub_refresh_calls[0] == refresh_before + 1, "vmu_lcd_refresh called");
   TEST_ASSERT(!stub_refresh_changed[0], "refresh flag consumed");
   TEST_ASSERT(get_buffer_calls == 0, "run-ahead identical pixels call zero GET");
   TEST_ASSERT(snap.images[0].serial == 1, "run-ahead identical pixels keep serial 1");
   TEST_ASSERT(snap.raw_image_data_ptr[0] == NULL, "run-ahead identical passes NULL data");
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_pixel_and_colour_changes_bump_serial(void)
{
   u32 expected_on, expected_off;

   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;

   TEST_ASSERT(lr_views_poll(fake_env), "activate");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(snap.images[0].serial == 1, "initial serial 1");

   get_buffer_calls = 0;
   stub_pixels[0][15 * 48 + 10] = 0xff;
   stub_refresh_changed[0] = true;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "pixel change calls GET");
   TEST_ASSERT(snap.images[0].serial == 2, "pixel change bumps serial to 2");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL, "pixel change sends non-NULL data");
   expected_on = pack_rgb(vmu_screen_params[0].vmu_pixel_on_R,
         vmu_screen_params[0].vmu_pixel_on_G, vmu_screen_params[0].vmu_pixel_on_B);
   TEST_ASSERT(snap.captured_pixels[0][(31 - 15) * 48 + 10] == expected_on,
         "changed pixel has on colour");

   get_buffer_calls = 0;
   vmu_screen_params[0].vmu_pixel_on_R = (u8)(vmu_screen_params[0].vmu_pixel_on_R ^ 0x40);
   vmu_screen_params[0].vmu_pixel_off_B = (u8)(vmu_screen_params[0].vmu_pixel_off_B ^ 0x20);
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "colour change calls GET");
   TEST_ASSERT(snap.images[0].serial == 3, "colour change bumps serial to 3");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL, "colour change sends non-NULL data");
   expected_on = pack_rgb(vmu_screen_params[0].vmu_pixel_on_R,
         vmu_screen_params[0].vmu_pixel_on_G, vmu_screen_params[0].vmu_pixel_on_B);
   expected_off = pack_rgb(vmu_screen_params[0].vmu_pixel_off_R,
         vmu_screen_params[0].vmu_pixel_off_G, vmu_screen_params[0].vmu_pixel_off_B);
   TEST_ASSERT(snap.captured_pixels[0][(31 - 15) * 48 + 10] == expected_on,
         "updated on RGB");
   TEST_ASSERT(snap.captured_pixels[0][0] == expected_off, "updated off RGB");
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_fallback_copy_and_bad_pitch(void)
{
   u32 on_rgb, off_rgb;

   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;
   stub_pixels[0][31 * 48 + 3] = 0xff; /* top row, x=3 -> output row 0, x=3 */
   on_rgb = pack_rgb(vmu_screen_params[0].vmu_pixel_on_R,
         vmu_screen_params[0].vmu_pixel_on_G, vmu_screen_params[0].vmu_pixel_on_B);
   off_rgb = pack_rgb(vmu_screen_params[0].vmu_pixel_off_R,
         vmu_screen_params[0].vmu_pixel_off_G, vmu_screen_params[0].vmu_pixel_off_B);

   TEST_ASSERT(lr_views_poll(fake_env), "activate");

   get_buffer_fail = true;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "GET attempted");
   TEST_ASSERT(snap.has_image[0], "fallback image provided");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL, "fallback data non-NULL");
   TEST_ASSERT(snap.raw_image_pitch[0] == 192, "fallback pitch == 192");
   TEST_ASSERT(snap.images[0].serial == 1, "fallback serial == 1");
   TEST_ASSERT(snap.captured_pixels[0][3] == on_rgb && snap.captured_pixels[0][0] == off_rgb,
         "fallback pixels converted top-down");

   get_buffer_calls = 0;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 0 && snap.raw_image_data_ptr[0] == NULL
         && snap.images[0].serial == 1, "steady state after fallback");

   get_buffer_fail = false;
   get_buffer_pitch = 100;
   stub_pixels[0][0 * 48 + 5] = 0xff;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "GET called on pixel change");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL, "bad pitch fallback data non-NULL");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != mock_lent_ptr[0],
         "bad pitch does not use undersized buffer");
   TEST_ASSERT(snap.raw_image_pitch[0] == 192, "bad pitch fallback pitch == 192");
   TEST_ASSERT(snap.images[0].serial == 2, "bad pitch serial == 2");
   TEST_ASSERT(snap.captured_pixels[0][31 * 48 + 5] == on_rgb, "bad pitch fallback pixels valid");

   get_buffer_null_data = true;
   get_buffer_pitch = 256;
   stub_pixels[0][1 * 48 + 6] = 0xff;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL && snap.raw_image_pitch[0] == 192,
         "NULL buffer fallback pitch == 192");
   TEST_ASSERT(snap.images[0].serial == 3, "NULL buffer serial == 3");
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_open_lend_across_refusal_left_out_and_status_churn(void)
{
   const void *ptr1;
   const void *ptr2;
   const void *ptr3;
   unsigned i;

   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;
   TEST_ASSERT(lr_views_poll(fake_env), "activate");

   /* Refused SET_VIDEO_VIEWS keeps lend open for retry */
   set_views_return = false;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "first GET called");
   ptr1 = snap.raw_image_data_ptr[0];
   TEST_ASSERT(ptr1 != NULL && ptr1 == mock_lent_ptr[0], "first lend opened");

   get_buffer_calls = 0;
   set_views_return = true;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 0, "retry reuses open lend without GET");
   TEST_ASSERT(snap.raw_image_data_ptr[0] == ptr1, "retry passes exact same pointer");
   TEST_ASSERT(snap.images[0].serial == 1, "serial stayed 1 across retry");
   TEST_ASSERT(mock_lent_ptr[0] == NULL, "accepted map consumes open lend");

   /* screens_left_out keeps open lend and held serial until accepted */
   stub_pixels[0][0] ^= 0xff;
   get_buffer_calls = 0;
   mock_left_out = (1u << 1);
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "new pixel bump acquires new lend");
   ptr2 = snap.raw_image_data_ptr[0];
   TEST_ASSERT(ptr2 != NULL && ptr2 == mock_lent_ptr[0], "lend open after left_out");
   TEST_ASSERT(snap.images[0].serial == 2, "serial bumped to 2");
   TEST_ASSERT(mock_held_serial[0] == 1, "frontend still holds serial 1");

   get_buffer_calls = 0;
   mock_left_out = 0;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 0, "left_out retry reuses open lend");
   TEST_ASSERT(snap.raw_image_data_ptr[0] == ptr2, "left_out retry hands in exact same ptr");
   TEST_ASSERT(snap.images[0].serial == 2, "serial still 2");
   TEST_ASSERT(mock_lent_ptr[0] == NULL, "left_out lend consumed once accepted");
   TEST_ASSERT(mock_held_serial[0] == 2, "frontend now holds serial 2");

   /* Status drops IMAGES while a lend is open */
   stub_pixels[0][1] ^= 0xff;
   get_buffer_calls = 0;
   mock_left_out = (1u << 1);
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "acquire lend before status drop");
   ptr3 = snap.raw_image_data_ptr[0];
   TEST_ASSERT(ptr3 != NULL && ptr3 == mock_lent_ptr[0], "ptr3 open");

   for (i = 0; i < 4; i++)
      vmu_screen_params[i].vmu_screen_needs_update = false;
   set_views_calls = 0;
   mock_left_out = 0;
   set_views_return = false;
   env_status = RETRO_VIDEO_VIEWS_STATUS_PRESENTS | RETRO_VIDEO_VIEWS_STATUS_SCREENS;
   TEST_ASSERT(lr_views_poll(fake_env), "dropping IMAGES reports transition");
   TEST_ASSERT(!lr_views_active(), "views became inactive");
   TEST_ASSERT(set_views_calls == 1 && snap.views.num_views == 0,
         "deactivation sends clear map num_views == 0");
   for (i = 0; i < 4; i++)
      TEST_ASSERT(vmu_screen_params[i].vmu_screen_needs_update,
            "vmu_screen_needs_update restored on all 4 ports");
   TEST_ASSERT(mock_lent_ptr[0] == ptr3, "open lend preserved across IMAGES drop");

   TEST_ASSERT(!lr_views_poll(fake_env), "clear retry is not a status transition");
   TEST_ASSERT(set_views_calls == 2 && snap.views.num_views == 0,
         "refused clear retried on the next inactive poll");
   TEST_ASSERT(mock_held_serial[0] == 2, "refused clears keep the held image");

   set_views_return = true;
   TEST_ASSERT(!lr_views_poll(fake_env), "clear acceptance is not a status transition");
   TEST_ASSERT(set_views_calls == 3 && mock_held_serial[0] == 0,
         "accepted clear drops the held image");
   TEST_ASSERT(!lr_views_poll(fake_env) && set_views_calls == 3,
         "accepted clear stops retries");

   env_status = TEST_STATUS_ACTIVE;
   get_buffer_calls = 0;
   TEST_ASSERT(lr_views_poll(fake_env), "returning IMAGES reports transition");
   TEST_ASSERT(lr_views_active(), "views became active again");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 0, "reuses open lend across IMAGES drop without GET");
   TEST_ASSERT(snap.raw_image_data_ptr[0] == ptr3, "passes preserved open lend ptr3");
   TEST_ASSERT(mock_lent_ptr[0] == NULL, "preserved lend consumed");
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_status_recovery_after_refused_clear(void)
{
   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;
   TEST_ASSERT(lr_views_poll(fake_env), "activate");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);

   set_views_return = false;
   env_status = 0;
   TEST_ASSERT(lr_views_poll(fake_env) && !lr_views_active(), "deactivate");
   TEST_ASSERT(set_views_calls == 2 && snap.views.num_views == 0,
         "attempted clear after status loss");

   env_status = TEST_STATUS_ACTIVE;
   set_views_return = true;
   get_buffer_calls = 0;
   TEST_ASSERT(lr_views_poll(fake_env) && lr_views_active(), "reactivate");
   TEST_ASSERT(set_views_calls == 2, "recovery skips the stale clear");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 0 && snap.has_image[0]
         && snap.raw_image_data_ptr[0] == NULL && snap.images[0].serial == 1
         && mock_null_data_violations == 0,
         "recovery reuses the unchanged image held across the refused clear");

   env_status = 0;
   TEST_ASSERT(lr_views_poll(fake_env) && !lr_views_active(), "deactivate again");
   env_status = TEST_STATUS_ACTIVE;
   TEST_ASSERT(lr_views_poll(fake_env) && lr_views_active(), "reactivate after clear");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1 && snap.raw_image_data_ptr[0] != NULL
         && snap.images[0].serial == 1 && mock_null_data_violations == 0,
         "recovery after an accepted clear uploads the unchanged image");
   return 0;
}

static int test_hotplug_absent_and_null_pixels(void)
{
   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   MapleDevices[1][0] = &fake_vmu_devs[1][0];
   stub_has_pixels[0] = true;
   stub_has_pixels[1] = false; /* VMU present, vmu_lcd_pixels returns NULL */

   TEST_ASSERT(lr_views_poll(fake_env), "activate");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(snap.screens[1].state == RETRO_VIDEO_SCREEN_STATE_ACTIVE && snap.has_image[0],
         "port 0 active");
   TEST_ASSERT(snap.screens[2].state == RETRO_VIDEO_SCREEN_STATE_ABSENT && !snap.has_image[1],
         "port 1 NULL pixels emits ABSENT + image NULL");
   TEST_ASSERT(get_buffer_screen_calls[2] == 0, "no GET for NULL pixels port");

   MapleDevices[0][0] = NULL;
   get_buffer_calls = 0;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(snap.screens[1].state == RETRO_VIDEO_SCREEN_STATE_ABSENT, "unplugged ABSENT");
   TEST_ASSERT(!snap.has_image[0], "unplugged image NULL");
   TEST_ASSERT(get_buffer_calls == 0, "unplugged makes no GET");

   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   get_buffer_calls = 0;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(snap.screens[1].state == RETRO_VIDEO_SCREEN_STATE_ACTIVE, "replugged ACTIVE");
   TEST_ASSERT(snap.has_image[0] && snap.raw_image_data_ptr[0] != NULL,
         "replugged sends non-NULL data even with matching pixels");
   TEST_ASSERT(get_buffer_calls == 1, "replugged acquires buffer");

   /* Open lend on port 0 via left_out, unplug (ABSENT), then replug -> reuses open lend */
   stub_pixels[0][2] ^= 0xff;
   mock_left_out = (1u << 1);
   get_buffer_calls = 0;
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1 && mock_lent_ptr[0] != NULL, "open lend before unplug");
   {
      const void *kept_lend = mock_lent_ptr[0];
      MapleDevices[0][0] = NULL;
      mock_left_out = 0;
      get_buffer_calls = 0;
      lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
      TEST_ASSERT(snap.screens[1].state == RETRO_VIDEO_SCREEN_STATE_ABSENT && !snap.has_image[0],
            "unplugged with prior open lend emits ABSENT + image NULL");
      TEST_ASSERT(get_buffer_calls == 0 && mock_lent_ptr[0] == kept_lend,
            "open lend kept across ABSENT");

      MapleDevices[0][0] = &fake_vmu_devs[0][0];
      lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
      TEST_ASSERT(get_buffer_calls == 0 && snap.raw_image_data_ptr[0] == kept_lend,
            "replugged reuses preserved open lend without GET");
      TEST_ASSERT(mock_lent_ptr[0] == NULL, "preserved lend consumed on replug");
   }
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

static int test_zero_dims_and_reset(void)
{
   reset_test_env();
   env_status = TEST_STATUS_ACTIVE;
   MapleDevices[0][0] = &fake_vmu_devs[0][0];
   stub_has_pixels[0] = true;
   TEST_ASSERT(lr_views_poll(fake_env), "activate");

   set_views_calls = 0;
   get_buffer_calls = 0;
   lr_views_present(fake_env, 0, 480, 4.0f / 3.0f);
   lr_views_present(fake_env, 640, 0, 4.0f / 3.0f);
   TEST_ASSERT(set_views_calls == 0 && get_buffer_calls == 0, "zero dims no-op");

   mock_left_out = (1u << 1);
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(mock_lent_ptr[0] != NULL && snap.images[0].serial == 1, "open lend before reset");

   set_views_calls = 0;
   lr_views_reset();
   TEST_ASSERT(!lr_views_active(), "reset clears active");
   TEST_ASSERT(set_views_calls == 0, "reset sends no map");

   /* Content unload drops the frontend's open lends too */
   mock_lent_ptr[0] = NULL;
   mock_held_serial[0] = 0;
   mock_left_out = 0;
   get_buffer_calls = 0;

   TEST_ASSERT(lr_views_poll(fake_env), "poll after reset sees transition to active");
   lr_views_present(fake_env, 640, 480, 4.0f / 3.0f);
   TEST_ASSERT(get_buffer_calls == 1, "fresh GET after reset (lent_data cleared)");
   TEST_ASSERT(snap.images[0].serial == 1, "serial restarted at 1 after reset");
   TEST_ASSERT(snap.raw_image_data_ptr[0] != NULL, "fresh upload after reset");
   TEST_ASSERT(get_buffer_bad_args == 0 && mock_null_data_violations == 0, "mock invariants");
   return 0;
}

typedef int (*test_fn)(void);
typedef struct test_case
{
   const char *name;
   test_fn fn;
} test_case;

int main(void)
{
   static const test_case cases[] = {
      { "inactive_statuses", test_inactive_statuses },
      { "non_dreamcast_noop", test_non_dreamcast_noop },
      { "initial_map_and_layout", test_initial_map_and_layout },
      { "top_down_flip_and_padded_pitch", test_top_down_flip_and_padded_pitch },
      { "steady_state_and_runahead_republish", test_steady_state_and_runahead_republish },
      { "pixel_and_colour_changes_bump_serial", test_pixel_and_colour_changes_bump_serial },
      { "fallback_copy_and_bad_pitch", test_fallback_copy_and_bad_pitch },
      { "open_lend_across_refusal_left_out_and_status_churn",
        test_open_lend_across_refusal_left_out_and_status_churn },
      { "hotplug_absent_and_null_pixels", test_hotplug_absent_and_null_pixels },
      { "zero_dims_and_reset", test_zero_dims_and_reset },
      { "status_recovery_after_refused_clear", test_status_recovery_after_refused_clear }
   };
   unsigned i;
   unsigned count = (unsigned)(sizeof(cases) / sizeof(cases[0]));

   for (i = 0; i < count; i++)
   {
      if (cases[i].fn() != 0)
      {
         printf("lr_views_test: FAIL in %s\n", cases[i].name);
         return 1;
      }
      printf("test %u %s %08x\n", i + 1, cases[i].name, (unsigned)hash);
   }
   printf("done %08x\n", (unsigned)hash);
   return 0;
}
