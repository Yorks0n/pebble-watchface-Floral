#include <pebble.h>
#include <stdlib.h>
#include "floral_engine.h"

#define SETTINGS_PERSIST_KEY      1
#define FLORAL_ENABLE_CUTOUT_MODE 0 // Set to 1 to re-enable Cutout Digits mode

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

static Window *s_window;
static Layer *s_canvas_layer;
static FloralScene *s_scene;

static FloralSettings s_settings;
static uint32_t s_seed = 0x5EEDu;
static bool s_scene_dirty = true;

static uint8_t s_digits[4] = {1, 2, 0, 0};
static char s_time_buf[8] = "12:00";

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

static void update_time_values(struct tm *tick_time) {
  int hour = tick_time->tm_hour;
  if (!clock_is_24h_style()) {
    hour = hour % 12;
    if (hour == 0) hour = 12;
  }
  int min = tick_time->tm_min;
  s_digits[0] = (uint8_t)(hour / 10);
  s_digits[1] = (uint8_t)(hour % 10);
  s_digits[2] = (uint8_t)(min / 10);
  s_digits[3] = (uint8_t)(min % 10);

  strftime(s_time_buf, sizeof(s_time_buf), clock_is_24h_style() ? "%H:%M" : "%I:%M", tick_time);
}

static void draw_time_badge(GContext *ctx, GRect bounds) {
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

#if FLORAL_ENABLE_CUTOUT_MODE
// 2x2 inset numeral slots for Cutout Digits mode (leaves a lush floral border around & between digits)
static void get_cutout_digit_rects(GRect bounds, GRect rects[4]) {
  int16_t w = bounds.size.w;
  int16_t h = bounds.size.h;
  int16_t mx, my, gx, gy;

#if defined(PBL_PLATFORM_GABBRO)
  // 260x260 round: lush floral wreath around 4 bold carved-out 72x79 digits
  mx = 50; my = 44; gx = 14; gy = 14;
#elif defined(PBL_PLATFORM_CHALK)
  // 180x180 round: 48x54 cutout digits inside circular floral border
  mx = 36; my = 31; gx = 12; gy = 10;
#elif defined(PBL_PLATFORM_EMERY)
  // 200x228 rect: 16px outer floral border + 14px corridors -> 77x91 digits
  mx = 16; my = 16; gx = 14; gy = 14;
#else
  // 144x168 rect: 11px outer floral border + 10px corridors -> 56x67 digits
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

static void canvas_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  if (!s_scene) return;

  bool is_round = PBL_IF_ROUND_ELSE(true, false);

  if (s_settings.display_mode == DISPLAY_MODE_FLORAL_DIGITS) {
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, bounds, 0, GCornerNone);

    GRect rects[4];
    get_filled_digit_rects(bounds, rects);

    for (int i = 0; i < 4; i++) {
      uint32_t dseed = s_seed ^ ((uint32_t)(i + 1) * 0x9E3779B9u) ^
                       ((uint32_t)(s_digits[i] + 3) * 0x85EBCA6Bu);
      floral_generate_digit(s_scene, s_digits[i], rects[i], dseed, s_settings.preset);
      floral_render(s_scene, ctx, false);
    }
#if FLORAL_ENABLE_CUTOUT_MODE
  } else if (s_settings.display_mode == DISPLAY_MODE_CUTOUT_DIGITS) {
    if (s_scene_dirty) {
      GRect rects[4];
      get_cutout_digit_rects(bounds, rects);
      floral_generate_cutout(s_scene, bounds.size.w, bounds.size.h, is_round,
                             s_digits, rects, s_seed, s_settings.preset);
      s_scene_dirty = false;
    }
    floral_render(s_scene, ctx, true);
#endif
  } else {
    if (s_scene_dirty) {
      floral_generate(s_scene, bounds.size.w, bounds.size.h, is_round,
                      s_seed, s_settings.preset);
      s_scene_dirty = false;
    }
    floral_render(s_scene, ctx, true);
    draw_time_badge(ctx, bounds);
  }
}

static void handle_minute_tick(struct tm *tick_time, TimeUnits units_changed) {
  (void)units_changed;
  update_time_values(tick_time);
  if (s_settings.display_mode == DISPLAY_MODE_CUTOUT_DIGITS) {
    s_scene_dirty = true;
  }
  layer_mark_dirty(s_canvas_layer);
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
  s_scene_dirty = true;
  layer_mark_dirty(s_canvas_layer);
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
  bool changed = false;

  Tuple *t_preset = dict_find(iter, MESSAGE_KEY_Preset);
  if (t_preset) {
    int p = tuple_to_int(t_preset);
    if (p >= FLORAL_PRESET_BLOSSOM && p <= FLORAL_PRESET_PEONY) {
      s_settings.preset = (uint8_t)p;
      changed = true;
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
      s_settings.display_mode = (uint8_t)m;
      changed = true;
    }
  }

  Tuple *t_tap = dict_find(iter, MESSAGE_KEY_TapToSwitch);
  if (t_tap) {
    s_settings.tap_to_switch = (tuple_to_int(t_tap) != 0);
    apply_tap_subscription();
    changed = true;
  }

  if (changed) {
    save_settings();
    s_scene_dirty = true;
    if (s_canvas_layer) {
      layer_mark_dirty(s_canvas_layer);
    }
  }
}

static void window_load(Window *window) {
  Layer *window_layer = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(window_layer);

  s_scene = calloc(1, sizeof(FloralScene));
  s_canvas_layer = layer_create(bounds);
  layer_set_update_proc(s_canvas_layer, canvas_update_proc);
  layer_add_child(window_layer, s_canvas_layer);
  s_scene_dirty = true;
}

static void window_unload(Window *window) {
  (void)window;
  layer_destroy(s_canvas_layer);
  s_canvas_layer = NULL;
  free(s_scene);
  s_scene = NULL;
}

static void init(void) {
  load_settings();

  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers){
    .load = window_load,
    .unload = window_unload,
  });
  window_stack_push(s_window, true);

  time_t now = time(NULL);
  struct tm *t = localtime(&now);
  update_time_values(t);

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
