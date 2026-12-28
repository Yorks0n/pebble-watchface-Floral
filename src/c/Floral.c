#include <pebble.h>
#include <stdlib.h>
#include <string.h>
#include "floral_engine.h"

#define SETTINGS_PERSIST_KEY 1

typedef enum {
  DISPLAY_MODE_FLORAL_DIGITS = 0, // Positive: flowers fill the 4 time numerals
  DISPLAY_MODE_CUTOUT_DIGITS = 1, // Negative: full floral garden with 4 carved-out black numerals
  DISPLAY_MODE_FULL_MEDALLION = 2 // Full-screen floral pattern + centered clock pill
} DisplayMode;

typedef struct {
  uint8_t preset;        // FLORAL_PRESET_BLOSSOM (1), DAISY (2), PEONY (3)
  uint8_t display_mode;  // DisplayMode (0, 1, 2)
  bool tap_to_switch;    // Enable wrist tap to cycle presets & seed
} FloralSettings;

// Compact framebuffer cache:
// - Color platforms (PBL_COLOR): 4-bit packed palette (<=13 unique colors per frame, 100% lossless)
// - Monochrome platforms (!PBL_COLOR): exact 1-bit packed pixels
typedef struct {
  uint8_t *buf;
  int16_t w;
  int16_t h;
  int16_t stride;
  bool valid;
  uint8_t digits[4];
#if defined(PBL_COLOR)
  uint8_t pal[16];
  uint8_t pal_len;
#endif
} FbCache;

static Window *s_window;
static Layer *s_canvas_layer;
static FbCache s_cache;

static FloralSettings s_settings;
static uint32_t s_seed = 0x5EEDu;

static uint8_t s_digits[4] = {1, 2, 0, 0};
static char s_time_buf[8] = "12:00";

static void fb_cache_init(GSize size) {
  memset(&s_cache, 0, sizeof(s_cache));
  s_cache.w = size.w;
  s_cache.h = size.h;
#if defined(PBL_COLOR)
  s_cache.stride = (int16_t)((size.w + 1) / 2);
  s_cache.pal[0] = GColorBlack.argb;
  s_cache.pal_len = 1;
#else
  s_cache.stride = (int16_t)((size.w + 7) / 8);
#endif
  size_t total = (size_t)s_cache.stride * (size_t)s_cache.h;
  s_cache.buf = calloc(1, total);
}

static void fb_cache_deinit(void) {
  free(s_cache.buf);
  memset(&s_cache, 0, sizeof(s_cache));
}

static void fb_cache_invalidate(void) {
  s_cache.valid = false;
}

static void fb_cache_reset(void) {
  if (s_cache.buf) {
    memset(s_cache.buf, 0, (size_t)s_cache.stride * (size_t)s_cache.h);
  }
#if defined(PBL_COLOR)
  s_cache.pal[0] = GColorBlack.argb;
  s_cache.pal_len = 1;
#endif
  s_cache.valid = false;
}

#if defined(PBL_COLOR)
static uint8_t fb_pal_find_or_add(uint8_t argb) {
  if (argb == s_cache.pal[0]) return 0;
  for (uint8_t i = 1; i < s_cache.pal_len; i++) {
    if (s_cache.pal[i] == argb) return i;
  }
  if (s_cache.pal_len < 16) {
    uint8_t idx = s_cache.pal_len++;
    s_cache.pal[idx] = argb;
    return idx;
  }
  // Nearest 6-bit RGB222 fallback (safety net if >16 AA shades ever appear)
  int r0 = (argb >> 4) & 3;
  int g0 = (argb >> 2) & 3;
  int b0 = argb & 3;
  uint8_t best_i = 0;
  int best_d = 999;
  for (uint8_t i = 0; i < 16; i++) {
    uint8_t c = s_cache.pal[i];
    int dr = r0 - ((c >> 4) & 3);
    int dg = g0 - ((c >> 2) & 3);
    int db = b0 - (c & 3);
    int d = dr * dr + dg * dg + db * db;
    if (d < best_d) {
      best_d = d;
      best_i = i;
    }
  }
  return best_i;
}

static bool __attribute__((noinline)) fb_cache_capture_rect(GContext *ctx, GRect r) {
  if (!s_cache.buf) return false;
  int16_t x0 = r.origin.x < 0 ? 0 : r.origin.x;
  int16_t y0 = r.origin.y < 0 ? 0 : r.origin.y;
  int16_t x1 = r.origin.x + r.size.w;
  int16_t y1 = r.origin.y + r.size.h;
  if (x1 > s_cache.w) x1 = s_cache.w;
  if (y1 > s_cache.h) y1 = s_cache.h;
  if (x0 >= x1 || y0 >= y1) return true;

  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (!fb) return false;

  uint8_t last_c = s_cache.pal[0];
  uint8_t last_idx = 0;

  for (int16_t y = y0; y < y1; y++) {
    GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)y);
    int16_t rx0 = x0 > info.min_x ? x0 : info.min_x;
    int16_t rx1 = (x1 - 1) < info.max_x ? (x1 - 1) : info.max_x;
    if (rx0 > rx1) continue;

    const uint8_t *src = info.data;
    uint8_t *dst = s_cache.buf + (size_t)y * (size_t)s_cache.stride;
    int16_t x = rx0;

    if (x & 1) {
      uint8_t c = src[x];
      if (c != last_c) { last_c = c; last_idx = fb_pal_find_or_add(c); }
      dst[x >> 1] = (uint8_t)((dst[x >> 1] & 0x0Fu) | (uint8_t)(last_idx << 4));
      x++;
    }
    for (; x + 1 <= rx1; x += 2) {
      uint8_t c0 = src[x];
      if (c0 != last_c) { last_c = c0; last_idx = fb_pal_find_or_add(c0); }
      uint8_t i0 = last_idx;
      uint8_t c1 = src[x + 1];
      if (c1 != last_c) { last_c = c1; last_idx = fb_pal_find_or_add(c1); }
      dst[x >> 1] = (uint8_t)(i0 | (uint8_t)(last_idx << 4));
    }
    if (x <= rx1) {
      uint8_t c = src[x];
      if (c != last_c) { last_c = c; last_idx = fb_pal_find_or_add(c); }
      dst[x >> 1] = (uint8_t)((dst[x >> 1] & 0xF0u) | last_idx);
    }
  }

  graphics_release_frame_buffer(ctx, fb);
  return true;
}

static bool __attribute__((noinline)) fb_cache_blit_all(GContext *ctx) {
  if (!s_cache.buf) return false;
  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (!fb) return false;

  const uint8_t *pal = s_cache.pal;
  for (int16_t y = 0; y < s_cache.h; y++) {
    GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)y);
    int16_t rx0 = info.min_x < 0 ? 0 : info.min_x;
    int16_t rx1 = info.max_x >= s_cache.w ? (s_cache.w - 1) : info.max_x;
    if (rx0 > rx1) continue;

    const uint8_t *src = s_cache.buf + (size_t)y * (size_t)s_cache.stride;
    uint8_t *dst = info.data;
    int16_t x = rx0;

    if (x & 1) {
      dst[x] = pal[src[x >> 1] >> 4];
      x++;
    }
    for (; x + 1 <= rx1; x += 2) {
      uint8_t b = src[x >> 1];
      dst[x]     = pal[b & 0x0Fu];
      dst[x + 1] = pal[b >> 4];
    }
    if (x <= rx1) {
      dst[x] = pal[src[x >> 1] & 0x0Fu];
    }
  }

  graphics_release_frame_buffer(ctx, fb);
  return true;
}
#else
static bool __attribute__((noinline)) fb_cache_capture_rect(GContext *ctx, GRect r) {
  if (!s_cache.buf) return false;
  int16_t x0 = r.origin.x < 0 ? 0 : r.origin.x;
  int16_t y0 = r.origin.y < 0 ? 0 : r.origin.y;
  int16_t x1 = r.origin.x + r.size.w;
  int16_t y1 = r.origin.y + r.size.h;
  if (x1 > s_cache.w) x1 = s_cache.w;
  if (y1 > s_cache.h) y1 = s_cache.h;
  if (x0 >= x1 || y0 >= y1) return true;

  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (!fb) return false;

  int16_t rx1 = x1 - 1;
  int16_t b0 = x0 >> 3;
  int16_t b1 = rx1 >> 3;
  uint8_t m0 = (uint8_t)(0xFFu << (x0 & 7));
  uint8_t m1 = (uint8_t)(0xFFu >> (7 - (rx1 & 7)));

  for (int16_t y = y0; y < y1; y++) {
    GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)y);
    const uint8_t *src = info.data;
    uint8_t *dst = s_cache.buf + (size_t)y * (size_t)s_cache.stride;
    if (b0 == b1) {
      uint8_t m = m0 & m1;
      dst[b0] = (uint8_t)((dst[b0] & ~m) | (src[b0] & m));
    } else {
      dst[b0] = (uint8_t)((dst[b0] & ~m0) | (src[b0] & m0));
      if (b1 - b0 > 1) {
        memcpy(dst + b0 + 1, src + b0 + 1, (size_t)(b1 - b0 - 1));
      }
      dst[b1] = (uint8_t)((dst[b1] & ~m1) | (src[b1] & m1));
    }
  }

  graphics_release_frame_buffer(ctx, fb);
  return true;
}

static bool __attribute__((noinline)) fb_cache_blit_all(GContext *ctx) {
  if (!s_cache.buf) return false;
  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (!fb) return false;

  for (int16_t y = 0; y < s_cache.h; y++) {
    GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)y);
    memcpy(info.data, s_cache.buf + (size_t)y * (size_t)s_cache.stride, (size_t)s_cache.stride);
  }

  graphics_release_frame_buffer(ctx, fb);
  return true;
}
#endif

static void load_default_settings(void) {
  s_settings.preset = FLORAL_PRESET_BLOSSOM;
  s_settings.display_mode = DISPLAY_MODE_FLORAL_DIGITS;
  s_settings.tap_to_switch = true;
}

static void load_settings(void) {
  load_default_settings();
  if (persist_exists(SETTINGS_PERSIST_KEY)) {
    persist_read_data(SETTINGS_PERSIST_KEY, &s_settings, sizeof(s_settings));
  }
  if (s_settings.preset < FLORAL_PRESET_BLOSSOM || s_settings.preset > FLORAL_PRESET_PEONY) {
    s_settings.preset = FLORAL_PRESET_BLOSSOM;
  }
  if (s_settings.display_mode > DISPLAY_MODE_FULL_MEDALLION) {
    s_settings.display_mode = DISPLAY_MODE_FLORAL_DIGITS;
  }
#if !FLORAL_ENABLE_CUTOUT_MODE
  if (s_settings.display_mode == DISPLAY_MODE_CUTOUT_DIGITS) {
    s_settings.display_mode = DISPLAY_MODE_FLORAL_DIGITS;
  }
#endif
}

static void save_settings(void) {
  persist_write_data(SETTINGS_PERSIST_KEY, &s_settings, sizeof(s_settings));
}

static bool update_time_values(struct tm *tick_time) {
  int hour = tick_time->tm_hour;
  if (!clock_is_24h_style()) {
    hour = hour % 12;
    if (hour == 0) hour = 12;
  }
  int min = tick_time->tm_min;
  uint8_t next_digits[4] = {
    (uint8_t)(hour / 10),
    (uint8_t)(hour % 10),
    (uint8_t)(min / 10),
    (uint8_t)(min % 10),
  };
  char next_buf[8];
  strftime(next_buf, sizeof(next_buf), clock_is_24h_style() ? "%H:%M" : "%I:%M", tick_time);

  bool changed = (memcmp(s_digits, next_digits, sizeof(s_digits)) != 0) ||
                 (strcmp(s_time_buf, next_buf) != 0);
  if (changed) {
    memcpy(s_digits, next_digits, sizeof(s_digits));
    memcpy(s_time_buf, next_buf, sizeof(s_time_buf));
  }
  return changed;
}

static void __attribute__((noinline)) draw_time_badge(GContext *ctx, GRect bounds) {
#if defined(PBL_PLATFORM_GABBRO)
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD);
  int16_t pad_x = 14;
  int16_t pill_h = 36;
  int16_t text_y_off = 0;
  uint8_t border_w = 2;
#elif defined(PBL_PLATFORM_EMERY)
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD);
  int16_t pad_x = 12;
  int16_t pill_h = 34;
  int16_t text_y_off = -1;
  uint8_t border_w = 1;
#else
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  int16_t pad_x = 10;
  int16_t pill_h = 30;
  int16_t text_y_off = -1;
  uint8_t border_w = 1;
#endif

  GSize text_sz = graphics_text_layout_get_content_size(
    s_time_buf, font, bounds, GTextOverflowModeWordWrap, GTextAlignmentCenter);

  int16_t pill_w = text_sz.w + pad_x * 2;
  int16_t pill_x = (bounds.size.w - pill_w) / 2;
  int16_t pill_y = (bounds.size.h - pill_h) / 2;

  GRect pill = GRect(pill_x, pill_y, pill_w, pill_h);
  uint16_t radius = (uint16_t)(pill_h / 2);

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, GRect(pill_x - 3, pill_y - 3, pill_w + 6, pill_h + 6),
                     radius + 3, GCornersAll);

#if defined(PBL_COLOR)
  graphics_context_set_stroke_color(ctx, GColorPastelYellow);
  graphics_context_set_text_color(ctx, GColorPastelYellow);
#else
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_context_set_text_color(ctx, GColorWhite);
#endif
  graphics_context_set_stroke_width(ctx, border_w);
  graphics_draw_round_rect(ctx, pill, radius);

  GRect text_rect = GRect(pill_x, pill_y + text_y_off, pill_w, pill_h + 6);
  graphics_draw_text(ctx, s_time_buf, font, text_rect,
                     GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
}

// 2x2 big numeral slots for positive Floral Digits mode
static void get_filled_digit_rects(GRect bounds, GRect rects[4]) {
  int16_t w = bounds.size.w;
  int16_t h = bounds.size.h;
  int16_t mx, my, gx, gy;

#if defined(PBL_PLATFORM_GABBRO)
  mx = 44; my = 37; gx = 8; gy = 8;
#elif defined(PBL_PLATFORM_CHALK)
  mx = 32; my = 26; gx = 6; gy = 6;
#elif defined(PBL_PLATFORM_EMERY)
  mx = 6; my = 6; gx = 8; gy = 8;
#else
  mx = 4; my = 4; gx = 6; gy = 6;
#endif

  int16_t dw = (w - mx * 2 - gx) / 2;
  int16_t dh = (h - my * 2 - gy) / 2;

  rects[0] = GRect(mx,           my,           dw, dh);
  rects[1] = GRect(mx + dw + gx, my,           dw, dh);
  rects[2] = GRect(mx,           my + dh + gy, dw, dh);
  rects[3] = GRect(mx + dw + gx, my + dh + gy, dw, dh);
}

// Non-overlapping full-screen quadrant tile owning digit slot i (splits right through the gaps)
static GRect get_digit_tile_rect(GRect bounds, int idx) {
  int16_t w = bounds.size.w;
  int16_t h = bounds.size.h;
  int16_t mx = w / 2;
  int16_t my = h / 2;
  switch (idx) {
    case 0:  return GRect(0,  0,  mx,     my);
    case 1:  return GRect(mx, 0,  w - mx, my);
    case 2:  return GRect(0,  my, mx,     h - my);
    default: return GRect(mx, my, w - mx, h - my);
  }
}

static uint32_t digit_slot_seed(int slot, uint8_t digit) {
  return s_seed ^ ((uint32_t)(slot + 1) * 0x9E3779B9u) ^
         ((uint32_t)(digit + 3) * 0x85EBCA6Bu);
}

#if FLORAL_ENABLE_CUTOUT_MODE
// 2x2 inset numeral slots for Cutout Digits mode (leaves a lush floral border around & between digits)
static void get_cutout_digit_rects(GRect bounds, GRect rects[4]) {
  int16_t w = bounds.size.w;
  int16_t h = bounds.size.h;
  int16_t mx, my, gx, gy;

#if defined(PBL_PLATFORM_GABBRO)
  mx = 50; my = 44; gx = 14; gy = 14;
#elif defined(PBL_PLATFORM_CHALK)
  mx = 36; my = 31; gx = 12; gy = 10;
#elif defined(PBL_PLATFORM_EMERY)
  mx = 16; my = 16; gx = 14; gy = 14;
#else
  mx = 11; my = 12; gx = 10; gy = 10;
#endif

  int16_t dw = (w - mx * 2 - gx) / 2;
  int16_t dh = (h - my * 2 - gy) / 2;

  rects[0] = GRect(mx,           my,           dw, dh);
  rects[1] = GRect(mx + dw + gx, my,           dw, dh);
  rects[2] = GRect(mx,           my + dh + gy, dw, dh);
  rects[3] = GRect(mx + dw + gx, my + dh + gy, dw, dh);
}
#endif

static void __attribute__((noinline)) render_floral_digits(GContext *ctx, GRect bounds) {
  GRect rects[4];
  get_filled_digit_rects(bounds, rects);

  // Fast path: cache is valid -> blit cached frame, then recompute ONLY changed digit slot(s)!
  if (s_cache.valid && fb_cache_blit_all(ctx)) {
    uint8_t dirty_mask = 0;
    for (int i = 0; i < 4; i++) {
      if (s_digits[i] != s_cache.digits[i]) {
        dirty_mask |= (uint8_t)(1u << i);
      }
    }
    if (dirty_mask == 0) {
      return; // Pure OS redraw (e.g. notification dismissed): zero Voronoi, zero allocation!
    }

    FloralScene *scene = calloc(1, sizeof(FloralScene));
    if (!scene) return;

    for (int i = 0; i < 4; i++) {
      if (!(dirty_mask & (1u << i))) continue;

      GRect tile = get_digit_tile_rect(bounds, i);
      graphics_context_set_fill_color(ctx, GColorBlack);
      graphics_fill_rect(ctx, tile, 0, GCornerNone);

      floral_generate_digit(scene, s_digits[i], rects[i],
                            digit_slot_seed(i, s_digits[i]), s_settings.preset);
      floral_render(scene, ctx, false);

      if (fb_cache_capture_rect(ctx, tile)) {
        s_cache.digits[i] = s_digits[i];
      } else {
        s_cache.valid = false;
      }
    }
    free(scene);
    return;
  }

  // Full regeneration path (first render, preset/mode change, or wrist tap)
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);

  FloralScene *scene = calloc(1, sizeof(FloralScene));
  if (!scene) return;

  for (int i = 0; i < 4; i++) {
    floral_generate_digit(scene, s_digits[i], rects[i],
                          digit_slot_seed(i, s_digits[i]), s_settings.preset);
    floral_render(scene, ctx, false);
  }
  free(scene);

  fb_cache_reset();
  if (fb_cache_capture_rect(ctx, bounds)) {
    memcpy(s_cache.digits, s_digits, sizeof(s_digits));
    s_cache.valid = true;
  }
}

static void __attribute__((noinline)) render_full_medallion(GContext *ctx, GRect bounds, bool is_round) {
  // Fast path: blit cached floral background and redraw ONLY the centered clock pill!
  if (s_cache.valid && fb_cache_blit_all(ctx)) {
    draw_time_badge(ctx, bounds);
    return;
  }

  // Full regeneration path: render clean floral background, cache it, then draw clock pill on top
  FloralScene *scene = calloc(1, sizeof(FloralScene));
  if (!scene) return;

  floral_generate(scene, bounds.size.w, bounds.size.h, is_round, s_seed, s_settings.preset);
  floral_render(scene, ctx, true);
  free(scene);

  fb_cache_reset();
  if (fb_cache_capture_rect(ctx, bounds)) {
    s_cache.valid = true;
  }

  draw_time_badge(ctx, bounds);
}

#if FLORAL_ENABLE_CUTOUT_MODE
static void __attribute__((noinline)) render_cutout_digits(GContext *ctx, GRect bounds, bool is_round) {
  if (s_cache.valid && memcmp(s_cache.digits, s_digits, sizeof(s_digits)) == 0 &&
      fb_cache_blit_all(ctx)) {
    return;
  }

  FloralScene *scene = calloc(1, sizeof(FloralScene));
  if (!scene) return;

  GRect rects[4];
  get_cutout_digit_rects(bounds, rects);
  floral_generate_cutout(scene, bounds.size.w, bounds.size.h, is_round,
                         s_digits, rects, s_seed, s_settings.preset);
  floral_render(scene, ctx, true);
  free(scene);

  fb_cache_reset();
  if (fb_cache_capture_rect(ctx, bounds)) {
    memcpy(s_cache.digits, s_digits, sizeof(s_digits));
    s_cache.valid = true;
  }
}
#endif

static void canvas_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  bool is_round = PBL_IF_ROUND_ELSE(true, false);

  if (s_settings.display_mode == DISPLAY_MODE_FLORAL_DIGITS) {
    render_floral_digits(ctx, bounds);
#if FLORAL_ENABLE_CUTOUT_MODE
  } else if (s_settings.display_mode == DISPLAY_MODE_CUTOUT_DIGITS) {
    render_cutout_digits(ctx, bounds, is_round);
#endif
  } else {
    render_full_medallion(ctx, bounds, is_round);
  }
}

static void handle_minute_tick(struct tm *tick_time, TimeUnits units_changed) {
  (void)units_changed;
  if (!update_time_values(tick_time)) return;
  if (s_canvas_layer) {
    layer_mark_dirty(s_canvas_layer);
  }
}

static void handle_accel_tap(AccelAxisType axis, int32_t direction) {
  (void)axis;
  (void)direction;
  if (!s_settings.tap_to_switch) return;

  s_settings.preset++;
  if (s_settings.preset > FLORAL_PRESET_PEONY) {
    s_settings.preset = FLORAL_PRESET_BLOSSOM;
    s_seed = s_seed * 1664525u + 1013904223u;
  }
  save_settings();
  fb_cache_invalidate();
  if (s_canvas_layer) {
    layer_mark_dirty(s_canvas_layer);
  }
}

static void apply_tap_subscription(void) {
  accel_tap_service_unsubscribe();
  if (s_settings.tap_to_switch) {
    accel_tap_service_subscribe(handle_accel_tap);
  }
}

static int tuple_to_int(const Tuple *t) {
  if (!t) return 0;
  if (t->type == TUPLE_CSTRING) {
    return atoi(t->value->cstring);
  }
  return (int)t->value->int32;
}

static void inbox_received_handler(DictionaryIterator *iter, void *context) {
  (void)context;
  bool settings_changed = false;
  bool visual_changed = false;

  Tuple *t_preset = dict_find(iter, MESSAGE_KEY_Preset);
  if (t_preset) {
    int p = tuple_to_int(t_preset);
    if (p >= FLORAL_PRESET_BLOSSOM && p <= FLORAL_PRESET_PEONY &&
        s_settings.preset != (uint8_t)p) {
      s_settings.preset = (uint8_t)p;
      settings_changed = true;
      visual_changed = true;
    }
  }

  Tuple *t_mode = dict_find(iter, MESSAGE_KEY_DisplayMode);
  if (t_mode) {
    int m = tuple_to_int(t_mode);
    if (m >= DISPLAY_MODE_FLORAL_DIGITS && m <= DISPLAY_MODE_FULL_MEDALLION) {
#if !FLORAL_ENABLE_CUTOUT_MODE
      if (m == DISPLAY_MODE_CUTOUT_DIGITS) {
        m = DISPLAY_MODE_FLORAL_DIGITS;
      }
#endif
      if (s_settings.display_mode != (uint8_t)m) {
        s_settings.display_mode = (uint8_t)m;
        settings_changed = true;
        visual_changed = true;
      }
    }
  }

  Tuple *t_tap = dict_find(iter, MESSAGE_KEY_TapToSwitch);
  if (t_tap) {
    bool tap = (tuple_to_int(t_tap) != 0);
    if (s_settings.tap_to_switch != tap) {
      s_settings.tap_to_switch = tap;
      apply_tap_subscription();
      settings_changed = true;
    }
  }

  if (settings_changed) {
    save_settings();
  }
  if (visual_changed) {
    fb_cache_invalidate();
    if (s_canvas_layer) {
      layer_mark_dirty(s_canvas_layer);
    }
  }
}

static void window_load(Window *window) {
  Layer *window_layer = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(window_layer);

  fb_cache_init(bounds.size);

  s_canvas_layer = layer_create(bounds);
  layer_set_update_proc(s_canvas_layer, canvas_update_proc);
  layer_add_child(window_layer, s_canvas_layer);
}

static void window_unload(Window *window) {
  (void)window;
  layer_destroy(s_canvas_layer);
  s_canvas_layer = NULL;
  fb_cache_deinit();
}

static void init(void) {
  load_settings();

  time_t now = time(NULL);
  struct tm *t = localtime(&now);
  update_time_values(t);

  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers){
    .load = window_load,
    .unload = window_unload,
  });
  window_stack_push(s_window, true);

  tick_timer_service_subscribe(MINUTE_UNIT, handle_minute_tick);
  apply_tap_subscription();

  app_message_register_inbox_received(inbox_received_handler);
  app_message_open(128, 64);
}

static void deinit(void) {
  accel_tap_service_unsubscribe();
  tick_timer_service_unsubscribe();
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
