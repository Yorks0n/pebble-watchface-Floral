#pragma once

#include <pebble.h>

#define FLORAL_ENABLE_CUTOUT_MODE 0 // Set to 1 to re-enable Cutout Digits mode

typedef enum {
  FLORAL_PRESET_BLOSSOM = 1, // Coral side-profile blossoms + smooth veined leaves (MIT Preset 1)
  FLORAL_PRESET_DAISY   = 2, // Golden radial flowers + serrated leaves (MIT Preset 2)
  FLORAL_PRESET_PEONY   = 3, // Pink layered rosette peonies + 3-lobed leaves (MIT Preset 3)
} FloralPreset;

typedef enum {
  FLORAL_SHAPE_FULL   = 0, // Full-screen convex frame (rectangle or round)
  FLORAL_SHAPE_DIGIT  = 1, // Single bold numeral filled with flowers (positive)
  FLORAL_SHAPE_CUTOUT = 2, // Full-screen floral garden with 4 bold numerals carved out (negative)
} FloralShapeMode;

#if defined(PBL_PLATFORM_APLITE)
  #define FLORAL_MAX_SITES      36
  #define FLORAL_MAX_CORNERS    88
  #define FLORAL_MAX_PATHS      36
  #define FLORAL_MAX_PATH_LEN   18
  #define FLORAL_MAX_CLIP_VERTS 16
#elif defined(PBL_PLATFORM_GABBRO)
  #if FLORAL_ENABLE_CUTOUT_MODE
    #define FLORAL_MAX_SITES    100
    #define FLORAL_MAX_CORNERS  224
    #define FLORAL_MAX_PATHS    84
  #else
    #define FLORAL_MAX_SITES    88
    #define FLORAL_MAX_CORNERS  200
    #define FLORAL_MAX_PATHS    76
  #endif
  #define FLORAL_MAX_PATH_LEN   26
  #define FLORAL_MAX_CLIP_VERTS 24
#elif defined(PBL_PLATFORM_EMERY)
  #if FLORAL_ENABLE_CUTOUT_MODE
    #define FLORAL_MAX_SITES    80
    #define FLORAL_MAX_CORNERS  184
    #define FLORAL_MAX_PATHS    68
  #else
    #define FLORAL_MAX_SITES    70
    #define FLORAL_MAX_CORNERS  164
    #define FLORAL_MAX_PATHS    60
  #endif
  #define FLORAL_MAX_PATH_LEN   24
  #define FLORAL_MAX_CLIP_VERTS 16
#elif defined(PBL_PLATFORM_CHALK)
  #if FLORAL_ENABLE_CUTOUT_MODE
    #define FLORAL_MAX_SITES    62
    #define FLORAL_MAX_CORNERS  144
    #define FLORAL_MAX_PATHS    56
    #define FLORAL_MAX_PATH_LEN 22
  #else
    #define FLORAL_MAX_SITES    44
    #define FLORAL_MAX_CORNERS  104
    #define FLORAL_MAX_PATHS    44
    #define FLORAL_MAX_PATH_LEN 20
  #endif
  #define FLORAL_MAX_CLIP_VERTS 16
#else
  #if FLORAL_ENABLE_CUTOUT_MODE
    #define FLORAL_MAX_SITES    62
    #define FLORAL_MAX_CORNERS  144
    #define FLORAL_MAX_PATHS    56
    #define FLORAL_MAX_PATH_LEN 22
  #else
    #define FLORAL_MAX_SITES    46
    #define FLORAL_MAX_CORNERS  112
    #define FLORAL_MAX_PATHS    46
    #define FLORAL_MAX_PATH_LEN 20
  #endif
  #define FLORAL_MAX_CLIP_VERTS 16
#endif

#define FLORAL_MAX_CELL_VERTS   10
#define FLORAL_MAX_CORNER_NBRS  6
#define FLORAL_MAX_CORNER_SITES 5
#if FLORAL_ENABLE_CUTOUT_MODE
  #define FLORAL_MAX_CONTOURS   13   // 1 screen frame + up to 4 digits * 3 contours (e.g. 88:88)
  #define FLORAL_MAX_SHAPE_PTS  172
#else
  #define FLORAL_MAX_CONTOURS   3    // 1 screen frame or 1 digit (up to 3 contours for '8')
  #define FLORAL_MAX_SHAPE_PTS  48   // max 39 pts for digit '8', 24 pts for round frame
#endif

typedef struct {
  float x;
  float y;
} Vec2;

typedef struct {
  int16_t width;
  int16_t height;
  bool is_round;
  uint8_t shape_mode; // FloralShapeMode
  uint32_t seed;
  uint8_t preset;
  float scale;

  // Clipping boundary shape: 1..13 contours (outer + cutouts + inner islands, even-odd fill rule)
  Vec2 shape_pts[FLORAL_MAX_SHAPE_PTS];
  uint8_t num_contours;
  uint8_t contour_off[FLORAL_MAX_CONTOURS];
  uint8_t contour_len[FLORAL_MAX_CONTOURS];
  uint8_t contour_is_island[FLORAL_MAX_CONTOURS]; // inner counter holes of cutout digits (0,4,6,8,9)
  float c_x0[FLORAL_MAX_CONTOURS], c_y0[FLORAL_MAX_CONTOURS];
  float c_x1[FLORAL_MAX_CONTOURS], c_y1[FLORAL_MAX_CONTOURS];
  float clip_x0, clip_y0, clip_x1, clip_y1;

  // Primary Voronoi sites & cells
  uint8_t num_sites;
  Vec2 sites[FLORAL_MAX_SITES];
  uint8_t weights[FLORAL_MAX_SITES]; // Q4 fixed weight: 16 = 1.0, 26 = 1.625, 32 = 2.0

  // Cell vertices stored as Q12.4 fixed-point (1/16 px) to save RAM
  int16_t cell_vx[FLORAL_MAX_SITES][FLORAL_MAX_CELL_VERTS];
  int16_t cell_vy[FLORAL_MAX_SITES][FLORAL_MAX_CELL_VERTS];
  int16_t celli[FLORAL_MAX_SITES][FLORAL_MAX_CELL_VERTS];
  uint8_t cell_len[FLORAL_MAX_SITES];

  // Interior Voronoi corners
  uint8_t num_corners;
  Vec2 corner_xs[FLORAL_MAX_CORNERS];
  int16_t corner_ns[FLORAL_MAX_CORNERS][FLORAL_MAX_CORNER_NBRS];
  uint8_t corner_n_len[FLORAL_MAX_CORNERS];
  int16_t corner_ss[FLORAL_MAX_CORNERS][FLORAL_MAX_CORNER_SITES];
  uint8_t corner_s_len[FLORAL_MAX_CORNERS];
  int16_t corner_qs[FLORAL_MAX_CORNERS][FLORAL_MAX_CORNER_NBRS];
  uint8_t corner_q_len[FLORAL_MAX_CORNERS];
  uint8_t visited[FLORAL_MAX_CORNERS];

  // Spanning forest vine paths: >=0 is corner index, <=-2 is site index (-2 - si)
  uint8_t num_paths;
  int16_t paths[FLORAL_MAX_PATHS][FLORAL_MAX_PATH_LEN];
  uint8_t path_len[FLORAL_MAX_PATHS];
  int16_t ends[FLORAL_MAX_PATHS]; // assigned bud site index, or -1

  // Element assignments per site
  int16_t assign[FLORAL_MAX_SITES][3];
  uint8_t assign_len[FLORAL_MAX_SITES];

  // Shared scratch memory (keeps Pebble's 2KB app stack completely safe!)
  union {
    struct {
      Vec2 buf_a[32];
      Vec2 buf_b[32];
      Vec2 new_pos[FLORAL_MAX_CORNERS];
      Vec2 keep[64];
      Vec2 isects[48];
      Vec2 hull[64];
    } gen;
    struct {
      Vec2 vpts[FLORAL_MAX_PATH_LEN + 2];
      Vec2 chords[FLORAL_MAX_PATH_LEN + 1];
      float d[FLORAL_MAX_PATH_LEN + 1];
      float gamma[FLORAL_MAX_PATH_LEN + 2];
      float A[FLORAL_MAX_PATH_LEN + 2];
      float B[FLORAL_MAX_PATH_LEN + 2];
      float C[FLORAL_MAX_PATH_LEN + 2];
      float D[FLORAL_MAX_PATH_LEN + 2];
      float Cp[FLORAL_MAX_PATH_LEN + 2];
      float Dp[FLORAL_MAX_PATH_LEN + 2];
      float alpha[FLORAL_MAX_PATH_LEN + 2];
    } spline;
    struct {
      GPoint gpts[48];
      Vec2 pts0[36];
      Vec2 pts1[16];
      Vec2 pts2[24];
      Vec2 vs[24];
      Vec2 cell[FLORAL_MAX_CELL_VERTS];
      Vec2 segs[6][4];
    } draw;
  } scratch;
} FloralScene;

// Full-screen floral pattern filling the rectangular or circular watchface
void floral_generate(FloralScene *s, int16_t width, int16_t height, bool is_round,
                     uint32_t seed, uint8_t preset);

// Non-overlapping floral pattern filling a single bold digit (0-9) inside rect
void floral_generate_digit(FloralScene *s, uint8_t digit, GRect rect,
                           uint32_t seed, uint8_t preset);

// Full-screen floral garden with 4 bold time digits carved out as negative-space cutouts
void floral_generate_cutout(FloralScene *s, int16_t width, int16_t height, bool is_round,
                            const uint8_t digits[4], const GRect rects[4],
                            uint32_t seed, uint8_t preset);

// Render the generated floral pattern onto a Pebble graphics context
void floral_render(FloralScene *s, GContext *ctx, bool clear_bg);
