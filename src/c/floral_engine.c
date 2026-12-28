#include "floral_engine.h"
#include "floral_digits.h"
#include <string.h>

#define F_PI      3.14159265f
#define F_TWO_PI  6.28318530f
#define F_HALF_PI 1.57079633f
#define F_EPS     1e-4f

#define Q_SCALE   16.0f
#define Q_INV     (1.0f / 16.0f)

#define W_UNIT    16    // weight = 1.0 in Q4 fixed-point
#define W_INV     (1.0f / 16.0f)

static inline bool is_multi_contour_mode(const FloralScene *s) {
  return s->shape_mode != FLORAL_SHAPE_FULL;
}

static inline bool is_digit_mode(const FloralScene *s) {
  return s->shape_mode == FLORAL_SHAPE_DIGIT;
}

static inline bool is_cutout_mode(const FloralScene *s) {
#if FLORAL_ENABLE_CUTOUT_MODE
  return s->shape_mode == FLORAL_SHAPE_CUTOUT;
#else
  (void)s;
  return false;
#endif
}

// ---------------------------------------------------------------------------
// Fast, zero-libm math & deterministic PRNG
// ---------------------------------------------------------------------------

typedef struct {
  uint32_t state;
} Rng;

static inline uint32_t rng_next(Rng *r) {
  uint32_t x = r->state;
  if (x == 0) x = 0x5EED1234u;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  r->state = x;
  return x;
}

static inline float rng_unit(Rng *r) {
  return (float)(rng_next(r) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

static inline float rng_range(Rng *r, float lo, float hi) {
  return lo + rng_unit(r) * (hi - lo);
}

static inline float f_abs(float x) {
  return x < 0.0f ? -x : x;
}

static inline int16_t f_round_i16(float x) {
  return (int16_t)(x >= 0.0f ? (x + 0.5f) : (x - 0.5f));
}

static float f_sqrt(float x) {
  if (x <= 0.0f) return 0.0f;
  uint32_t i;
  memcpy(&i, &x, sizeof(i));
  i = 0x1fbd1df5u + (i >> 1);
  float y;
  memcpy(&y, &i, sizeof(y));
  y = 0.5f * (y + x / y);
  y = 0.5f * (y + x / y);
  y = 0.5f * (y + x / y);
  return y;
}

static float f_sin(float rad) {
  int32_t a = (int32_t)(rad * ((float)TRIG_MAX_ANGLE / F_TWO_PI));
  return (float)sin_lookup(a) * (1.0f / (float)TRIG_MAX_RATIO);
}

static float f_cos(float rad) {
  int32_t a = (int32_t)(rad * ((float)TRIG_MAX_ANGLE / F_TWO_PI));
  return (float)cos_lookup(a) * (1.0f / (float)TRIG_MAX_RATIO);
}

static float f_atan2(float y, float x) {
  if (x == 0.0f && y == 0.0f) return 0.0f;
  float ax = f_abs(x);
  float ay = f_abs(y);
  float a = (ax < ay) ? (ax / ay) : (ay / ax);
  float s = a * a;
  float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
  if (ay > ax) r = F_HALF_PI - r;
  if (x < 0.0f) r = F_PI - r;
  if (y < 0.0f) r = -r;
  return r;
}

// ---------------------------------------------------------------------------
// 2D Vector & Polygon Helpers
// ---------------------------------------------------------------------------

static inline Vec2 v_add(Vec2 a, Vec2 b) { return (Vec2){a.x + b.x, a.y + b.y}; }
static inline Vec2 v_sub(Vec2 a, Vec2 b) { return (Vec2){a.x - b.x, a.y - b.y}; }
static inline Vec2 v_mul(Vec2 a, float s) { return (Vec2){a.x * s, a.y * s}; }
static inline Vec2 v_lerp(Vec2 a, Vec2 b, float t) {
  return (Vec2){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}
static inline float v_dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
static inline float v_cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
static inline float v_len2(Vec2 a) { return a.x * a.x + a.y * a.y; }
static inline float v_len(Vec2 a) { return f_sqrt(a.x * a.x + a.y * a.y); }
static inline Vec2 v_dir(Vec2 a) {
  float l = v_len(a);
  if (l < 1e-5f) return (Vec2){1.0f, 0.0f};
  float inv = 1.0f / l;
  return (Vec2){a.x * inv, a.y * inv};
}
static inline Vec2 v_perp(Vec2 a) { return (Vec2){-a.y, a.x}; }
static inline Vec2 v_rot(Vec2 v, float ang) {
  float c = f_cos(ang), s = f_sin(ang);
  return (Vec2){v.x * c - v.y * s, v.x * s + v.y * c};
}

static inline Vec2 cell_pt(const FloralScene *s, int si, int vi) {
  return (Vec2){s->cell_vx[si][vi] * Q_INV, s->cell_vy[si][vi] * Q_INV};
}

static inline void set_cell_pt(FloralScene *s, int si, int vi, Vec2 p) {
  s->cell_vx[si][vi] = f_round_i16(p.x * Q_SCALE);
  s->cell_vy[si][vi] = f_round_i16(p.y * Q_SCALE);
}

static float calc_turn(Vec2 p0, Vec2 p1, Vec2 p2) {
  Vec2 a = v_sub(p1, p0);
  Vec2 b = v_sub(p2, p1);
  return f_atan2(v_cross(a, b), v_dot(a, b));
}

static float poly_area(const Vec2 *pts, int n) {
  float area = 0.0f;
  for (int i = 0; i < n; i++) {
    int j = (i + 1) % n;
    area += pts[i].x * pts[j].y - pts[j].x * pts[i].y;
  }
  return area * 0.5f;
}

static Vec2 poly_centroid(const Vec2 *pts, int n) {
  if (n <= 0) return (Vec2){0.0f, 0.0f};
  float area = 0.0f, cx = 0.0f, cy = 0.0f;
  for (int i = 0; i < n; i++) {
    int j = (i + 1) % n;
    float c = pts[i].x * pts[j].y - pts[j].x * pts[i].y;
    area += c;
    cx += (pts[i].x + pts[j].x) * c;
    cy += (pts[i].y + pts[j].y) * c;
  }
  area *= 0.5f;
  if (f_abs(area) < 1e-3f) {
    float sx = 0.0f, sy = 0.0f;
    for (int i = 0; i < n; i++) { sx += pts[i].x; sy += pts[i].y; }
    return (Vec2){sx / n, sy / n};
  }
  float inv = 1.0f / (6.0f * area);
  return (Vec2){cx * inv, cy * inv};
}

static void compute_contour_bbox(FloralScene *s, int c) {
  const Vec2 *pts = &s->shape_pts[s->contour_off[c]];
  int n = s->contour_len[c];
  if (n <= 0) return;
  float x0 = pts[0].x, x1 = pts[0].x, y0 = pts[0].y, y1 = pts[0].y;
  for (int i = 1; i < n; i++) {
    if (pts[i].x < x0) x0 = pts[i].x;
    if (pts[i].x > x1) x1 = pts[i].x;
    if (pts[i].y < y0) y0 = pts[i].y;
    if (pts[i].y > y1) y1 = pts[i].y;
  }
  s->c_x0[c] = x0; s->c_y0[c] = y0;
  s->c_x1[c] = x1; s->c_y1[c] = y1;
}

static bool pt_in_poly_evenodd(Vec2 p, const Vec2 *poly, int n) {
  bool inside = false;
  for (int i = 0, j = n - 1; i < n; j = i++) {
    float yi = poly[i].y, yj = poly[j].y;
    if (((yi > p.y) != (yj > p.y)) &&
        (p.x < (poly[j].x - poly[i].x) * (p.y - yi) / (yj - yi) + poly[i].x)) {
      inside = !inside;
    }
  }
  return inside;
}

// Multi-contour even-odd point-in-shape with fast per-contour bbox rejection
static bool pt_in_shape(Vec2 p, const FloralScene *s) {
  if (p.x < s->clip_x0 || p.x > s->clip_x1 || p.y < s->clip_y0 || p.y > s->clip_y1) {
    return false;
  }
  int cnt = 0;
  for (int c = 0; c < s->num_contours; c++) {
    if (p.x < s->c_x0[c] || p.x > s->c_x1[c] || p.y < s->c_y0[c] || p.y > s->c_y1[c]) {
      continue;
    }
    if (pt_in_poly_evenodd(p, &s->shape_pts[s->contour_off[c]], s->contour_len[c])) {
      cnt++;
    }
  }
  return (cnt & 1) != 0;
}

static bool pt_in_convex_poly(Vec2 p, const Vec2 *poly, int n) {
  if (n < 3) return false;
  bool has_pos = false, has_neg = false;
  for (int i = 0; i < n; i++) {
    int j = (i + 1) % n;
    float c = v_cross(v_sub(poly[j], poly[i]), v_sub(p, poly[i]));
    if (c > 0.02f) has_pos = true;
    else if (c < -0.02f) has_neg = true;
    if (has_pos && has_neg) return false;
  }
  return true;
}

static float dist_pt_to_seg(Vec2 p, Vec2 a, Vec2 b) {
  Vec2 ab = v_sub(b, a);
  float len2 = v_len2(ab);
  if (len2 < 1e-6f) return v_len(v_sub(p, a));
  float t = v_dot(v_sub(p, a), ab) / len2;
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;
  return v_len(v_sub(p, v_add(a, v_mul(ab, t))));
}

static float dist_pt_to_line(Vec2 p, Vec2 a, Vec2 b) {
  Vec2 ab = v_sub(b, a);
  float len2 = v_len2(ab);
  if (len2 < 1e-6f) return 0.0f;
  float t = v_dot(v_sub(p, a), ab) / len2;
  Vec2 proj = v_add(a, v_mul(ab, t));
  return v_len(v_sub(p, proj));
}

static bool pt_on_shape_boundary(Vec2 p, const FloralScene *s, float tol) {
  for (int c = 0; c < s->num_contours; c++) {
    if (p.x < s->c_x0[c] - tol || p.x > s->c_x1[c] + tol ||
        p.y < s->c_y0[c] - tol || p.y > s->c_y1[c] + tol) {
      continue;
    }
    const Vec2 *poly = &s->shape_pts[s->contour_off[c]];
    int n = s->contour_len[c];
    for (int i = 0; i < n; i++) {
      int j = (i + 1) % n;
      if (dist_pt_to_seg(p, poly[i], poly[j]) < tol) {
        return true;
      }
    }
  }
  return false;
}

static bool seg_seg_intersect(Vec2 a0, Vec2 a1, Vec2 b0, Vec2 b1, Vec2 *out) {
  Vec2 r = v_sub(a1, a0);
  Vec2 s = v_sub(b1, b0);
  float denom = v_cross(r, s);
  if (f_abs(denom) < 1e-6f) return false;
  Vec2 qp = v_sub(b0, a0);
  float t = v_cross(qp, s) / denom;
  float u = v_cross(qp, r) / denom;
  if (t >= -1e-4f && t <= 1.0001f && u >= -1e-4f && u <= 1.0001f) {
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    *out = v_add(a0, v_mul(r, t));
    return true;
  }
  return false;
}

static int convex_hull_2d(Vec2 *pts, int n, Vec2 *hull, int max_hull) {
  if (n <= 2) {
    int m = (n < max_hull) ? n : max_hull;
    for (int i = 0; i < m; i++) hull[i] = pts[i];
    return m;
  }
  for (int i = 1; i < n; i++) {
    Vec2 key = pts[i];
    int j = i - 1;
    while (j >= 0 && (pts[j].x > key.x || (pts[j].x == key.x && pts[j].y > key.y))) {
      pts[j + 1] = pts[j];
      j--;
    }
    pts[j + 1] = key;
  }
  int u = 0;
  for (int i = 0; i < n; i++) {
    if (u == 0 || v_len2(v_sub(pts[i], pts[u - 1])) > 0.04f) {
      pts[u++] = pts[i];
    }
  }
  n = u;
  if (n < 3) {
    for (int i = 0; i < n && i < max_hull; i++) hull[i] = pts[i];
    return n;
  }

  int k = 0;
  for (int i = 0; i < n; i++) {
    while (k >= 2 && v_cross(v_sub(hull[k - 1], hull[k - 2]), v_sub(pts[i], hull[k - 2])) <= 0.0f) {
      k--;
    }
    if (k < max_hull) hull[k++] = pts[i];
  }
  int t = k + 1;
  for (int i = n - 2; i >= 0; i--) {
    while (k >= t && v_cross(v_sub(hull[k - 1], hull[k - 2]), v_sub(pts[i], hull[k - 2])) <= 0.0f) {
      k--;
    }
    if (k < max_hull) hull[k++] = pts[i];
  }
  return (k > 1) ? (k - 1) : k;
}

static int clip_halfplane(const Vec2 *in, int n, Vec2 *out, int max_out, Vec2 mid, Vec2 norm) {
  if (n < 3) return 0;
  int m = 0;
  Vec2 a = in[n - 1];
  float da = v_dot(v_sub(a, mid), norm);
  for (int i = 0; i < n; i++) {
    Vec2 b = in[i];
    float db = v_dot(v_sub(b, mid), norm);
    if (da >= 0.0f) {
      if (m < max_out) out[m++] = a;
    }
    if ((da >= 0.0f && db < 0.0f) || (da < 0.0f && db >= 0.0f)) {
      float t = da / (da - db);
      if (m < max_out) out[m++] = v_lerp(a, b, t);
    }
    a = b;
    da = db;
  }
  int clean = 0;
  for (int i = 0; i < m; i++) {
    Vec2 prev = out[(i + m - 1) % m];
    if (v_len2(v_sub(out[i], prev)) > 0.09f) {
      out[clean++] = out[i];
    }
  }
  return clean;
}

static Vec2 ray_polygon(Vec2 q0, Vec2 q1, const Vec2 *poly, int n) {
  Vec2 rd = v_sub(q1, q0);
  float best_t = 1e9f;
  bool hit = false;
  for (int i = 0; i < n; i++) {
    Vec2 p0 = poly[i];
    Vec2 p1 = poly[(i + 1) % n];
    Vec2 sd = v_sub(p1, p0);
    float denom = v_cross(rd, sd);
    if (f_abs(denom) < 1e-6f) continue;
    Vec2 qp = v_sub(p0, q0);
    float t = v_cross(qp, sd) / denom;
    float u = v_cross(qp, rd) / denom;
    if (t >= 0.0f && u >= -1e-3f && u <= 1.001f) {
      if (t < best_t) {
        best_t = t;
        hit = true;
      }
    }
  }
  if (!hit) return q1;
  return v_add(q0, v_mul(rd, best_t));
}

static Vec2 cubic_bezier(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, float t) {
  float u = 1.0f - t;
  float uu = u * u;
  float tt = t * t;
  float b0 = uu * u;
  float b1 = 3.0f * uu * t;
  float b2 = 3.0f * u * tt;
  float b3 = tt * t;
  return (Vec2){
    b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x,
    b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y
  };
}

static Vec2 quad_bezier(Vec2 p0, Vec2 p1, Vec2 p2, float t) {
  float u = 1.0f - t;
  return (Vec2){
    u * u * p0.x + 2.0f * u * t * p1.x + t * t * p2.x,
    u * u * p0.y + 2.0f * u * t * p1.y + t * t * p2.y
  };
}

// ---------------------------------------------------------------------------
// Graph Helper Functions
// ---------------------------------------------------------------------------

static void add_corner_edge(int16_t adj[][FLORAL_MAX_CORNER_NBRS], uint8_t *lens, int a, int b) {
  if (a < 0 || b < 0 || a == b) return;
  for (int i = 0; i < lens[a]; i++) {
    if (adj[a][i] == b) return;
  }
  if (lens[a] < FLORAL_MAX_CORNER_NBRS) {
    adj[a][lens[a]++] = (int16_t)b;
  }
}

static void add_corner_site(FloralScene *s, int ci, int si) {
  if (ci < 0 || si < 0) return;
  for (int i = 0; i < s->corner_s_len[ci]; i++) {
    if (s->corner_ss[ci][i] == si) return;
  }
  if (s->corner_s_len[ci] < FLORAL_MAX_CORNER_SITES) {
    s->corner_ss[ci][s->corner_s_len[ci]++] = (int16_t)si;
  }
}

static int find_or_add_corner(FloralScene *s, Vec2 v, int16_t mask) {
  if (mask < 0) return -1;
  float tol2 = is_multi_contour_mode(s) ? 0.36f : 0.64f;
  for (int i = 0; i < s->num_corners; i++) {
    if (v_len2(v_sub(s->corner_xs[i], v)) < tol2) {
      return i;
    }
  }
  if (s->num_corners >= FLORAL_MAX_CORNERS) return -1;
  int idx = s->num_corners++;
  s->corner_xs[idx] = v;
  s->corner_n_len[idx] = 0;
  s->corner_s_len[idx] = 0;
  s->corner_q_len[idx] = 0;
  s->visited[idx] = 0;
  return idx;
}

// ---------------------------------------------------------------------------
// Shape Builders: Full-Screen Frame, Single Digit, or Cutout Garden
// ---------------------------------------------------------------------------

static float append_screen_contour(FloralScene *s) {
  float margin = 3.0f;
  int c = s->num_contours;
  uint8_t off = (c == 0) ? 0 : (uint8_t)(s->contour_off[c - 1] + s->contour_len[c - 1]);
  s->contour_off[c] = off;
  s->contour_is_island[c] = 0;

  if (s->is_round) {
    float cx = s->width * 0.5f;
    float cy = s->height * 0.5f;
    float r = (s->width < s->height ? s->width : s->height) * 0.5f - margin;
    s->contour_len[c] = FLORAL_MAX_CLIP_VERTS;
    for (int i = 0; i < FLORAL_MAX_CLIP_VERTS; i++) {
      float a = ((float)i / (float)FLORAL_MAX_CLIP_VERTS) * F_TWO_PI;
      s->shape_pts[off + i] = (Vec2){cx + f_cos(a) * r, cy + f_sin(a) * r};
    }
    s->clip_x0 = cx - r; s->clip_y0 = cy - r;
    s->clip_x1 = cx + r; s->clip_y1 = cy + r;
  } else {
    float x0 = margin, y0 = margin;
    float x1 = s->width - margin, y1 = s->height - margin;
    s->contour_len[c] = 4;
    s->shape_pts[off + 0] = (Vec2){x0, y0};
    s->shape_pts[off + 1] = (Vec2){x1, y0};
    s->shape_pts[off + 2] = (Vec2){x1, y1};
    s->shape_pts[off + 3] = (Vec2){x0, y1};
    s->clip_x0 = x0; s->clip_y0 = y0;
    s->clip_x1 = x1; s->clip_y1 = y1;
  }
  compute_contour_bbox(s, c);
  s->num_contours++;
  return f_abs(poly_area(&s->shape_pts[off], s->contour_len[c]));
}

static float append_digit_contours(FloralScene *s, uint8_t digit, GRect rect, bool mark_islands) {
  if (digit > 9) digit = 0;
  const DigitGlyph *g = &s_digit_glyphs[digit];

  float ox = (float)rect.origin.x;
  float oy = (float)rect.origin.y;
  float rw = (float)rect.size.w;
  float rh = (float)rect.size.h;

  uint8_t total = (s->num_contours == 0)
                    ? 0
                    : (uint8_t)(s->contour_off[s->num_contours - 1] +
                                s->contour_len[s->num_contours - 1]);

  float net_area = 0.0f;
  for (int gc = 0; gc < g->num_contours; gc++) {
    if (s->num_contours >= FLORAL_MAX_CONTOURS) break;
    uint16_t src_off = g->contours[gc].offset;
    uint8_t cnt = g->contours[gc].count;
    if (total + cnt > FLORAL_MAX_SHAPE_PTS) break;

    int c = s->num_contours;
    s->contour_off[c] = total;
    s->contour_len[c] = cnt;
    s->contour_is_island[c] = (mark_islands && gc > 0) ? 1 : 0;

    for (int k = 0; k < cnt; k++) {
      float nx = (float)s_digit_pts[src_off + k][0] * 0.01f;
      float ny = (float)s_digit_pts[src_off + k][1] * 0.01f;
      s->shape_pts[total + k] = (Vec2){ ox + nx * rw, oy + ny * rh };
    }
    compute_contour_bbox(s, c);
    float ca = f_abs(poly_area(&s->shape_pts[total], cnt));
    net_area += (gc == 0) ? ca : -ca;
    total += cnt;
    s->num_contours++;
  }
  return net_area > 0.0f ? net_area : 0.0f;
}

// ---------------------------------------------------------------------------
// Pipeline Steps 1 - 5: MIT Non-Overlapping Floral Pattern Algorithm
// ---------------------------------------------------------------------------

static void poisson_sample(FloralScene *s, Rng *rng, int n_samp, int n_big, uint8_t big_w) {
  if (n_samp > FLORAL_MAX_SITES) n_samp = FLORAL_MAX_SITES;
  if (n_big >= n_samp) n_big = n_samp / 4;

  int candidates = is_multi_contour_mode(s) ? 14 : 18;
  // Preserve any pre-seeded sites (e.g. cutout island anchors)
  int start_i = s->num_sites;

  for (int i = start_i; i < n_samp; i++) {
    bool is_heavy = (i - start_i) < n_big;
    float best_d = -1.0f;
    Vec2 best_p = { (s->clip_x0 + s->clip_x1) * 0.5f, (s->clip_y0 + s->clip_y1) * 0.5f };
    bool found = false;

    for (int j = 0; j < candidates; j++) {
      Vec2 p = best_p;
      bool inside = false;
      for (int tries = 0; tries < 24; tries++) {
        p.x = rng_range(rng, s->clip_x0, s->clip_x1);
        p.y = rng_range(rng, s->clip_y0, s->clip_y1);
        if (pt_in_shape(p, s)) { inside = true; break; }
      }
      if (!inside) continue;

      if (s->shape_mode == FLORAL_SHAPE_FULL && is_heavy) {
        float pad = 16.0f * s->scale;
        if (s->is_round) {
          float dx = p.x - s->width * 0.5f;
          float dy = p.y - s->height * 0.5f;
          float r_lim = s->width * 0.5f - pad;
          if (dx * dx + dy * dy > r_lim * r_lim) continue;
        } else {
          if (p.x < pad || p.x > s->width - pad || p.y < pad || p.y > s->height - pad) continue;
        }
        float cdx = f_abs(p.x - s->width * 0.5f);
        float cdy = f_abs(p.y - s->height * 0.5f);
#if defined(PBL_PLATFORM_GABBRO)
        if (cdx < 58.0f && cdy < 44.0f) continue;
#elif defined(PBL_PLATFORM_EMERY)
        if (cdx < 46.0f && cdy < 32.0f) continue;
#else
        if (cdx < 38.0f && cdy < 26.0f) continue;
#endif
      } else if (is_multi_contour_mode(s) && is_heavy) {
        float bnd_pad = is_cutout_mode(s) ? (5.0f * s->scale) : (3.0f * s->scale);
        if (pt_on_shape_boundary(p, s, bnd_pad) && j < candidates - 3) continue;
      }

      float d = 1e9f;
      for (int k = 0; k < s->num_sites; k++) {
        float w = (float)s->weights[k] * W_INV;
        float dk = v_len(v_sub(p, s->sites[k])) / w;
        if (dk < d) d = dk;
      }
      if (d > best_d) {
        best_d = d;
        best_p = p;
        found = true;
      }
    }

    if (found) {
      s->sites[s->num_sites] = best_p;
      s->weights[s->num_sites] = is_heavy ? big_w : W_UNIT;
      s->num_sites++;
    }
  }
}

// Hull-based approximate clipping against arbitrary multi-contour shape (exact orntxt.dh method)
static int convexclip_shape(FloralScene *s, const Vec2 *poly, int pn,
                            Vec2 *out_hull, int16_t *out_mask) {
  if (pn < 3) return 0;
  Vec2 *keep = s->scratch.gen.keep;
  Vec2 *isects = s->scratch.gen.isects;
  Vec2 *hull = s->scratch.gen.hull;
  int kn = 0, in = 0;

  // Compute poly bbox for fast contour skipping
  float px0 = poly[0].x, px1 = poly[0].x, py0 = poly[0].y, py1 = poly[0].y;
  for (int i = 0; i < pn; i++) {
    if (poly[i].x < px0) px0 = poly[i].x;
    if (poly[i].x > px1) px1 = poly[i].x;
    if (poly[i].y < py0) py0 = poly[i].y;
    if (poly[i].y > py1) py1 = poly[i].y;
    if (pt_in_shape(poly[i], s) && kn < 64) {
      keep[kn++] = poly[i];
    }
  }

  for (int c = 0; c < s->num_contours; c++) {
    // Fast bbox reject
    if (s->c_x1[c] < px0 - 0.5f || s->c_x0[c] > px1 + 0.5f ||
        s->c_y1[c] < py0 - 0.5f || s->c_y0[c] > py1 + 0.5f) {
      continue;
    }
    const Vec2 *cp = &s->shape_pts[s->contour_off[c]];
    int cn = s->contour_len[c];
    for (int k = 0; k < cn; k++) {
      Vec2 e0 = cp[k];
      Vec2 e1 = cp[(k + 1) % cn];
      if (e0.x >= px0 - 0.5f && e0.x <= px1 + 0.5f &&
          e0.y >= py0 - 0.5f && e0.y <= py1 + 0.5f &&
          pt_in_convex_poly(e0, poly, pn)) {
        if (kn < 64) keep[kn++] = e0;
        if (in < 48) isects[in++] = e0;
      }
      for (int i = 0; i < pn; i++) {
        Vec2 p0 = poly[i];
        Vec2 p1 = poly[(i + 1) % pn];
        Vec2 hit;
        if (seg_seg_intersect(p0, p1, e0, e1, &hit)) {
          if (kn < 64) keep[kn++] = hit;
          if (in < 48) isects[in++] = hit;
        }
      }
    }
  }

  if (kn < 3) return 0;
  int hn = convex_hull_2d(keep, kn, hull, 64);

  while (hn > FLORAL_MAX_CELL_VERTS) {
    int drop = 0;
    float min_e = 1e9f;
    for (int k = 0; k < hn; k++) {
      float el = v_len2(v_sub(hull[(k + 1) % hn], hull[k]));
      if (el < min_e) { min_e = el; drop = k; }
    }
    for (int k = drop; k < hn - 1; k++) hull[k] = hull[k + 1];
    hn--;
  }

  int interior_cnt = 0;
  for (int i = 0; i < hn; i++) {
    out_hull[i] = hull[i];
    int16_t m = 0;
    for (int j = 0; j < in; j++) {
      if (v_len2(v_sub(isects[j], hull[i])) < 0.36f) {
        m = -1;
        break;
      }
    }
    out_mask[i] = m;
    if (m >= 0) interior_cnt++;
  }
  // For positive digits, allow boundary corners on tiny tip cells so vines enter tips;
  // for cutout mode, keep cutout edges strictly boundary-masked so vines never cross black digits!
  if (interior_cnt == 0 && is_digit_mode(s)) {
    for (int i = 0; i < hn; i++) out_mask[i] = 0;
  }
  return hn;
}

static void build_primary_voronoi(FloralScene *s) {
  Vec2 *buf_a = s->scratch.gen.buf_a;
  Vec2 *buf_b = s->scratch.gen.buf_b;
  float local_r = 36.2f * s->scale * (is_cutout_mode(s) ? 1.55f : 1.85f);
  if (local_r < 11.0f) local_r = 11.0f;

  for (int i = 0; i < s->num_sites; i++) {
    Vec2 si = s->sites[i];
    int n;
    if (!is_multi_contour_mode(s)) {
      n = s->contour_len[0];
      for (int k = 0; k < n; k++) buf_a[k] = s->shape_pts[k];
    } else {
      float r = (s->weights[i] > W_UNIT) ? (local_r * 1.40f) : local_r;
      n = 8;
      for (int k = 0; k < 8; k++) {
        float a = ((float)k / 8.0f) * F_TWO_PI;
        buf_a[k] = (Vec2){ si.x + f_cos(a) * r, si.y + f_sin(a) * r };
      }
    }

    Vec2 *cur = buf_a;
    Vec2 *nxt = buf_b;

    for (int j = 0; j < s->num_sites; j++) {
      if (j == i) continue;
      Vec2 sj = s->sites[j];
      float max_r2 = 0.0f;
      for (int k = 0; k < n; k++) {
        float r2 = v_len2(v_sub(cur[k], si));
        if (r2 > max_r2) max_r2 = r2;
      }
      Vec2 diff = v_sub(si, sj);
      if (v_len2(diff) > 4.0f * max_r2 + 4.0f) continue;

      Vec2 mid = v_mul(v_add(si, sj), 0.5f);
      n = clip_halfplane(cur, n, nxt, 32, mid, diff);
      Vec2 *tmp = cur; cur = nxt; nxt = tmp;
      if (n < 3) break;
    }

    if (is_multi_contour_mode(s)) {
      Vec2 clipped[FLORAL_MAX_CELL_VERTS];
      int16_t mask[FLORAL_MAX_CELL_VERTS];
      int cn = convexclip_shape(s, cur, n, clipped, mask);
      s->cell_len[i] = (uint8_t)cn;
      for (int k = 0; k < cn; k++) {
        set_cell_pt(s, i, k, clipped[k]);
        s->celli[i][k] = mask[k];
      }
    } else {
      while (n > FLORAL_MAX_CELL_VERTS) {
        int best_drop = 0;
        float min_e = 1e9f;
        for (int k = 0; k < n; k++) {
          float el = v_len2(v_sub(cur[(k + 1) % n], cur[k]));
          if (el < min_e) { min_e = el; best_drop = k; }
        }
        for (int k = best_drop; k < n - 1; k++) cur[k] = cur[k + 1];
        n--;
      }
      s->cell_len[i] = (uint8_t)n;
      int interior_cnt = 0;
      for (int k = 0; k < n; k++) {
        set_cell_pt(s, i, k, cur[k]);
        bool bnd = pt_on_shape_boundary(cur[k], s, 0.75f);
        s->celli[i][k] = bnd ? -1 : 0;
        if (!bnd) interior_cnt++;
      }
      if (interior_cnt == 0) {
        for (int k = 0; k < n; k++) s->celli[i][k] = 0;
      }
    }
  }

  s->num_corners = 0;
  for (int i = 0; i < s->num_sites; i++) {
    int n = s->cell_len[i];
    if (n < 3) continue;
    int idx0 = find_or_add_corner(s, cell_pt(s, i, n - 1), s->celli[i][n - 1]);
    for (int j = 0; j < n; j++) {
      int idx1 = find_or_add_corner(s, cell_pt(s, i, j), s->celli[i][j]);
      s->celli[i][j] = (int16_t)idx1;
      if (idx1 >= 0) add_corner_site(s, idx1, i);
      // In multi-contour mode, verify the edge midpoint stays inside shape so vines never bridge across cutout digits!
      if (idx0 >= 0 && idx1 >= 0) {
        bool edge_ok = true;
        if (is_multi_contour_mode(s)) {
          Vec2 mid = v_mul(v_add(s->corner_xs[idx0], s->corner_xs[idx1]), 0.5f);
          if (!pt_in_shape(mid, s)) edge_ok = false;
        }
        if (edge_ok) {
          add_corner_edge(s->corner_ns, s->corner_n_len, idx0, idx1);
          add_corner_edge(s->corner_ns, s->corner_n_len, idx1, idx0);
        }
      }
      idx0 = idx1;
    }
  }
}

static void relax_corners(FloralScene *s) {
  Vec2 *buf_a = s->scratch.gen.buf_a;
  Vec2 *buf_b = s->scratch.gen.buf_b;
  Vec2 *new_pos = s->scratch.gen.new_pos;
  float span = (s->clip_x1 - s->clip_x0) + (s->clip_y1 - s->clip_y0);

  for (int i = 0; i < s->num_corners; i++) {
    Vec2 ci = s->corner_xs[i];
    new_pos[i] = ci;

    buf_a[0] = (Vec2){ci.x - span, ci.y - span};
    buf_a[1] = (Vec2){ci.x + span, ci.y - span};
    buf_a[2] = (Vec2){ci.x + span, ci.y + span};
    buf_a[3] = (Vec2){ci.x - span, ci.y + span};
    int n = 4;
    Vec2 *cur = buf_a;
    Vec2 *nxt = buf_b;

    for (int j = 0; j < s->num_corners; j++) {
      if (j == i) continue;
      Vec2 cj = s->corner_xs[j];
      Vec2 diff = v_sub(ci, cj);
      float d2 = v_len2(diff);
      if (d2 < 1e-4f) continue;

      if (n >= 3 && j > 6) {
        float max_r2 = 0.0f;
        for (int k = 0; k < n; k++) {
          float r2 = v_len2(v_sub(cur[k], ci));
          if (r2 > max_r2) max_r2 = r2;
        }
        if (d2 > 4.0f * max_r2 + 4.0f) continue;
      }

      Vec2 mid = v_mul(v_add(ci, cj), 0.5f);
      n = clip_halfplane(cur, n, nxt, 32, mid, diff);
      Vec2 *tmp = cur; cur = nxt; nxt = tmp;
      if (n < 3) break;
    }

    if (n < 3) continue;
    bool outside = false;
    for (int k = 0; k < n; k++) {
      if (!pt_in_shape(cur[k], s)) {
        outside = true;
        break;
      }
    }
    if (outside) continue;

    Vec2 c = poly_centroid(cur, n);
    Vec2 f = v_mul(v_sub(c, ci), 0.5f);
    for (int j = 0; j < s->corner_s_len[i]; j++) {
      int si = s->corner_ss[i][j];
      if (s->weights[si] > W_UNIT) {
        float w_excess = (float)(s->weights[si] - W_UNIT) * W_INV;
        f = v_add(f, v_mul(v_sub(ci, s->sites[si]), w_excess * 0.10f));
      }
    }
    Vec2 cand = v_add(ci, f);
    if (pt_in_shape(cand, s)) {
      new_pos[i] = cand;
    }
  }

  for (int i = 0; i < s->num_corners; i++) {
    s->corner_xs[i] = new_pos[i];
  }
}

static void sync_cells_after_relax(FloralScene *s) {
  Vec2 poly[FLORAL_MAX_CELL_VERTS];
  for (int i = 0; i < s->num_sites; i++) {
    int n = s->cell_len[i];
    for (int j = 0; j < n; j++) {
      int idx = s->celli[i][j];
      if (idx >= 0) {
        set_cell_pt(s, i, j, s->corner_xs[idx]);
      }
      poly[j] = cell_pt(s, i, j);
    }
    if (n >= 3) {
      Vec2 c = poly_centroid(poly, n);
      if (pt_in_shape(c, s)) {
        s->sites[i] = c;
      }
    }
  }
}

static void walk_path(FloralScene *s, int prv, int cur) {
  if (s->num_paths >= FLORAL_MAX_PATHS) return;
  if (cur < 0 || s->visited[cur]) return;

  int pi = s->num_paths;
  int len = 0;
  if (prv != -1) {
    s->paths[pi][len++] = (int16_t)prv;
  }

  while (len < FLORAL_MAX_PATH_LEN - 2) {
    if (s->visited[cur]) break;
    s->paths[pi][len++] = (int16_t)cur;
    s->visited[cur] = 1;

    int next_c = -1;
    int capture_site = -1;
    float best_abs_ang = 1e9f;

    for (int i = 0; i < s->corner_n_len[cur]; i++) {
      int nb = s->corner_ns[cur][i];
      if (s->visited[nb]) continue;

      if (len > 1) {
        int q = s->paths[pi][len - 2];
        Vec2 p0 = (q < -1) ? s->sites[-q - 2] : s->corner_xs[q];
        Vec2 p1 = s->corner_xs[cur];
        Vec2 p2 = s->corner_xs[nb];
        float ang = calc_turn(p0, p1, p2);

        if (ang > -F_PI * 0.25f && ang < F_HALF_PI) {
          int bob = -1;
          for (int k = 0; k < s->corner_s_len[nb]; k++) {
            int si = s->corner_ss[nb][k];
            if (s->weights[si] > W_UNIT && s->assign_len[si] == 0) {
              float ang2 = calc_turn(p1, p2, s->sites[si]);
              if (f_abs(ang2) < F_HALF_PI) {
                bob = si;
                break;
              }
            }
          }
          if (bob != -1) {
            next_c = nb;
            capture_site = bob;
            break;
          }
          float aa = f_abs(ang);
          if (aa < best_abs_ang) {
            best_abs_ang = aa;
            next_c = nb;
          }
        }
      } else {
        next_c = nb;
        break;
      }
    }

    if (next_c < 0) break;
    if (capture_site >= 0) {
      s->assign[capture_site][0] = (int16_t)next_c;
      s->assign_len[capture_site] = 1;
      s->visited[next_c] = 1;
      s->paths[pi][len++] = (int16_t)next_c;
      s->paths[pi][len++] = (int16_t)(-2 - capture_site);
      break;
    }
    cur = next_c;
  }

  if (len > 1) {
    s->path_len[pi] = (uint8_t)len;
    s->ends[pi] = -1;
    s->num_paths++;
  }
}

static void build_spanning_forest(FloralScene *s) {
  s->num_paths = 0;
  for (int i = 0; i < s->num_sites; i++) s->assign_len[i] = 0;
  for (int i = 0; i < s->num_corners; i++) s->visited[i] = 0;

  while (s->num_paths < FLORAL_MAX_PATHS) {
    bool progress = false;

    for (int k = 0; k < s->num_paths && !progress; k++) {
      for (int i = 1; i < s->path_len[k] - 1 && !progress; i++) {
        int node = s->paths[k][i];
        if (node < 0) continue;
        for (int j = 0; j < s->corner_n_len[node]; j++) {
          int nb = s->corner_ns[node][j];
          if (!s->visited[nb]) {
            s->visited[node]++;
            walk_path(s, node, nb);
            progress = true;
            break;
          }
        }
      }
    }
    if (progress) continue;

    for (int i = 0; i < s->num_sites && !progress; i++) {
      if (s->weights[i] <= W_UNIT || s->assign_len[i] > 0) continue;
      for (int j = 0; j < s->cell_len[i]; j++) {
        int ci = s->celli[i][j];
        if (ci < 0 || s->visited[ci]) continue;
        s->assign[i][0] = (int16_t)ci;
        s->assign_len[i] = 1;
        walk_path(s, -2 - i, ci);
        progress = true;
        break;
      }
    }
    if (progress) continue;

    for (int i = 0; i < s->num_corners; i++) {
      if (!s->visited[i]) {
        walk_path(s, -1, i);
        progress = true;
        break;
      }
    }
    if (!progress) break;
  }

  for (int i = 0; i < s->num_paths; i++) {
    for (int j = 0; j < s->path_len[i] - 1; j++) {
      int a = s->paths[i][j];
      int b = s->paths[i][j + 1];
      if (a >= 0 && b >= 0) {
        add_corner_edge(s->corner_qs, s->corner_q_len, a, b);
        add_corner_edge(s->corner_qs, s->corner_q_len, b, a);
      }
    }
  }
}

static int plan_bud(FloralScene *s, int idx0, int idx1) {
  if (idx1 < 0) return -1;
  if (s->visited[idx1] > 1) return -1;
  Vec2 p0 = (idx0 < -1) ? s->sites[-idx0 - 2] : s->corner_xs[idx0];
  Vec2 p1 = s->corner_xs[idx1];

  float max_area = 0.0f;
  int best_si = -1;
  Vec2 poly[FLORAL_MAX_CELL_VERTS];

  for (int j = 0; j < s->corner_s_len[idx1]; j++) {
    int si = s->corner_ss[idx1][j];
    if (s->assign_len[si] > 0) continue;
    float ang = f_abs(calc_turn(p0, p1, s->sites[si]));
    if (ang >= F_HALF_PI) continue;
    int n = s->cell_len[si];
    for (int k = 0; k < n; k++) poly[k] = cell_pt(s, si, k);
    float area = f_abs(poly_area(poly, n));
    if (area > max_area) {
      max_area = area;
      best_si = si;
    }
  }
  if (best_si < 0) return -1;
  s->assign[best_si][0] = (int16_t)idx1;
  s->assign_len[best_si] = 1;
  return best_si;
}

static void assign_ornaments(FloralScene *s) {
  for (int i = 0; i < s->num_paths; i++) {
    int plen = s->path_len[i];
    if (plen < 2) continue;
    int e = s->paths[i][plen - 1];
    if (e >= 0 && plen < FLORAL_MAX_PATH_LEN) {
      for (int k = 0; k < s->corner_s_len[e]; k++) {
        int si = s->corner_ss[e][k];
        if (s->weights[si] > W_UNIT && s->assign_len[si] == 0) {
          s->paths[i][plen++] = (int16_t)(-2 - si);
          s->path_len[i] = (uint8_t)plen;
          s->assign[si][0] = (int16_t)e;
          s->assign_len[si] = 1;
          break;
        }
      }
    }
    s->ends[i] = (int16_t)plan_bud(s, s->paths[i][plen - 2], s->paths[i][plen - 1]);
  }

  for (int i = 0; i < s->num_sites; i++) {
    if (s->assign_len[i] > 0) continue;
    int n = s->cell_len[i];
    if (n < 3) continue;

    float best_d = 0.0f;
    int m0 = -1, m1 = -1, m2 = -1;

    for (int j = 0; j < n; j++) {
      int a = s->celli[i][j];
      int b = s->celli[i][(j + 1) % n];
      if (a < 0 || b < 0) continue;

      bool has_vine = false;
      for (int k = 0; k < s->corner_q_len[a]; k++) {
        if (s->corner_qs[a][k] == b) { has_vine = true; break; }
      }
      if (!has_vine) continue;

      Vec2 p0 = s->corner_xs[a];
      Vec2 p1 = s->corner_xs[b];
      float far_d = 0.0f;
      int far_k = -1;
      for (int k = 0; k < n; k++) {
        if (k == j || k == (j + 1) % n) continue;
        float d = dist_pt_to_line(cell_pt(s, i, k), p0, p1);
        if (d > far_d) { far_d = d; far_k = k; }
      }
      if (far_k >= 0 && far_d > best_d) {
        best_d = far_d;
        m0 = a; m1 = b; m2 = far_k;
      }
    }

    if (m0 >= 0) {
      s->assign[i][0] = (int16_t)m0;
      s->assign[i][1] = (int16_t)m1;
      s->assign[i][2] = (int16_t)m2;
      s->assign_len[i] = 3;
    } else if (is_multi_contour_mode(s)) {
      // Dense fill for narrow digit strokes or cutout corridors/islands!
      int best_v = -1;
      int far_v = -1;
      float best_d2 = -1.0f;

      for (int j = 0; j < n; j++) {
        int c = s->celli[i][j];
        if (c >= 0 && s->corner_q_len[c] > 0) {
          Vec2 p_base = cell_pt(s, i, j);
          for (int k = 0; k < n; k++) {
            if (k == j) continue;
            float d2 = v_len2(v_sub(cell_pt(s, i, k), p_base));
            if (d2 > best_d2) { best_d2 = d2; best_v = j; far_v = k; }
          }
        }
      }

      if (best_v < 0) {
        for (int j = 0; j < n; j++) {
          Vec2 pj = cell_pt(s, i, j);
          for (int k = j + 1; k < n; k++) {
            float d2 = v_len2(v_sub(cell_pt(s, i, k), pj));
            if (d2 > best_d2) { best_d2 = d2; best_v = j; far_v = k; }
          }
        }
      }

      if (best_v >= 0 && far_v >= 0 && best_d2 > 14.0f) {
        s->assign[i][0] = (int16_t)(-1 - best_v);
        s->assign[i][1] = (int16_t)(-1 - best_v);
        s->assign[i][2] = (int16_t)far_v;
        s->assign_len[i] = 3;
      }
    }
  }
}

void floral_generate(FloralScene *s, int16_t width, int16_t height, bool is_round,
                     uint32_t seed, uint8_t preset) {
  memset(s, 0, sizeof(FloralScene));
  s->width = width;
  s->height = height;
  s->is_round = is_round;
  s->shape_mode = FLORAL_SHAPE_FULL;
  s->seed = seed ? seed : 0x5EEDu;
  s->preset = (preset >= 1 && preset <= 3) ? preset : FLORAL_PRESET_BLOSSOM;

  float area = append_screen_contour(s);
  const float ref_cell = 36.2f;

#if defined(PBL_PLATFORM_APLITE)
  int n_samp = 34;
#elif defined(PBL_PLATFORM_GABBRO)
  int n_samp = 84;
#elif defined(PBL_PLATFORM_EMERY)
  int n_samp = 66;
#elif defined(PBL_PLATFORM_CHALK)
  int n_samp = 42;
#else
  int n_samp = 44;
#endif
  if (n_samp > FLORAL_MAX_SITES) n_samp = FLORAL_MAX_SITES;
  int n_big = n_samp / 8;
  if (n_big < 4) n_big = 4;

  s->scale = f_sqrt(area / (float)n_samp) / ref_cell;
  if (s->scale < 0.45f) s->scale = 0.45f;
  if (s->scale > 1.25f) s->scale = 1.25f;

  Rng rng = { .state = s->seed };
  poisson_sample(s, &rng, n_samp, n_big, 2 * W_UNIT);
  build_primary_voronoi(s);

  relax_corners(s);
  relax_corners(s);
  relax_corners(s);
  sync_cells_after_relax(s);

  build_spanning_forest(s);
  assign_ornaments(s);
}

void floral_generate_digit(FloralScene *s, uint8_t digit, GRect rect,
                           uint32_t seed, uint8_t preset) {
  memset(s, 0, sizeof(FloralScene));
  s->width = rect.size.w;
  s->height = rect.size.h;
  s->is_round = false;
  s->shape_mode = FLORAL_SHAPE_DIGIT;
  s->seed = seed ? seed : 0x5EEDu;
  s->preset = (preset >= 1 && preset <= 3) ? preset : FLORAL_PRESET_BLOSSOM;

  s->clip_x0 = (float)rect.origin.x;
  s->clip_y0 = (float)rect.origin.y;
  s->clip_x1 = (float)(rect.origin.x + rect.size.w);
  s->clip_y1 = (float)(rect.origin.y + rect.size.h);

  float area = append_digit_contours(s, digit, rect, false);
  if (area < 100.0f) area = 100.0f;
  const float ref_cell = 36.2f;

#if defined(PBL_PLATFORM_GABBRO)
  float cell_area = 92.0f;
  int max_digit_sites = 58;
#elif defined(PBL_PLATFORM_EMERY)
  float cell_area = 105.0f;
  int max_digit_sites = 58;
#elif defined(PBL_PLATFORM_CHALK)
  float cell_area = 76.0f;
  int max_digit_sites = 32;
#else
  float cell_area = 84.0f;
  int max_digit_sites = 40;
#endif

  int n_samp = (int)(area / cell_area + 0.5f);
  if (n_samp < 20) n_samp = 20;
  if (n_samp > max_digit_sites) n_samp = max_digit_sites;
  if (n_samp > FLORAL_MAX_SITES) n_samp = FLORAL_MAX_SITES;

  int n_big = (n_samp + 4) / 8;
  if (n_big < 3) n_big = 3;

  s->scale = f_sqrt(area / (float)n_samp) / ref_cell;
  if (s->scale < 0.26f) s->scale = 0.26f;
  if (s->scale > 0.70f) s->scale = 0.70f;

  Rng rng = { .state = s->seed };
  poisson_sample(s, &rng, n_samp, n_big, 26);
  build_primary_voronoi(s);

  relax_corners(s);
  relax_corners(s);
  sync_cells_after_relax(s);

  build_spanning_forest(s);
  assign_ornaments(s);
}

#if FLORAL_ENABLE_CUTOUT_MODE
void floral_generate_cutout(FloralScene *s, int16_t width, int16_t height, bool is_round,
                            const uint8_t digits[4], const GRect rects[4],
                            uint32_t seed, uint8_t preset) {
  memset(s, 0, sizeof(FloralScene));
  s->width = width;
  s->height = height;
  s->is_round = is_round;
  s->shape_mode = FLORAL_SHAPE_CUTOUT;
  s->seed = seed ? seed : 0x5EEDu;
  s->preset = (preset >= 1 && preset <= 3) ? preset : FLORAL_PRESET_BLOSSOM;

  // Contour 0 = display frame; Contours 1..K = 4 cutout numerals (with inner islands marked!)
  float screen_area = append_screen_contour(s);
  float digits_area = 0.0f;
  for (int i = 0; i < 4; i++) {
    digits_area += append_digit_contours(s, digits[i], rects[i], true);
  }
  float garden_area = screen_area - digits_area;
  if (garden_area < 2000.0f) garden_area = 2000.0f;

  // Pre-seed guaranteed floral island anchors inside inner holes of 0, 4, 6, 8, 9
  // so every counter hole stays crisp and unmistakable even on 144x168 screens!
  for (int c = 1; c < s->num_contours; c++) {
    if (!s->contour_is_island[c]) continue;
    if (s->num_sites >= FLORAL_MAX_SITES - 12) break;
    const Vec2 *pts = &s->shape_pts[s->contour_off[c]];
    int cn = s->contour_len[c];
    float ha = f_abs(poly_area(pts, cn));
    if (ha < 55.0f) continue;

    if (ha > 420.0f && (s->c_y1[c] - s->c_y0[c]) > (s->c_x1[c] - s->c_x0[c]) * 1.35f) {
      // Tall oval hole (e.g. digit '0'): seed 2 balanced anchors vertically
      float cx = (s->c_x0[c] + s->c_x1[c]) * 0.5f;
      Vec2 p_top = { cx, s->c_y0[c] + (s->c_y1[c] - s->c_y0[c]) * 0.32f };
      Vec2 p_bot = { cx, s->c_y0[c] + (s->c_y1[c] - s->c_y0[c]) * 0.68f };
      if (pt_in_shape(p_top, s)) {
        s->sites[s->num_sites] = p_top;
        s->weights[s->num_sites++] = W_UNIT;
      }
      if (pt_in_shape(p_bot, s) && s->num_sites < FLORAL_MAX_SITES - 12) {
        s->sites[s->num_sites] = p_bot;
        s->weights[s->num_sites++] = W_UNIT;
      }
    } else {
      Vec2 hc = poly_centroid(pts, cn);
      if (pt_in_shape(hc, s)) {
        s->sites[s->num_sites] = hc;
        s->weights[s->num_sites++] = W_UNIT;
      }
    }
  }

  const float ref_cell = 36.2f;
#if defined(PBL_PLATFORM_GABBRO)
  int n_samp = 96;
#elif defined(PBL_PLATFORM_EMERY)
  int n_samp = 78;
#elif defined(PBL_PLATFORM_CHALK)
  int n_samp = 54;
#else
  int n_samp = 60;
#endif
  if (n_samp > FLORAL_MAX_SITES) n_samp = FLORAL_MAX_SITES;
  int n_big = (n_samp - s->num_sites) / 7;
  if (n_big < 5) n_big = 5;

  s->scale = f_sqrt(garden_area / (float)n_samp) / ref_cell;
  if (s->scale < 0.36f) s->scale = 0.36f;
  if (s->scale > 0.85f) s->scale = 0.85f;

  Rng rng = { .state = s->seed };
  poisson_sample(s, &rng, n_samp, n_big, 28); // weight 1.75 for crisp flowers around cutouts
  build_primary_voronoi(s);

  relax_corners(s);
  relax_corners(s);
  sync_cells_after_relax(s);

  build_spanning_forest(s);
  assign_ornaments(s);
}
#endif

// ---------------------------------------------------------------------------
// Step 6 & 7: Hobby Splines & Procedural Botanical Rendering (All 3 Presets)
// ---------------------------------------------------------------------------

typedef struct {
  GColor bg;
  GColor ink;
  GColor leaf;
  GColor vine;
  GColor flower;
} FloralPalette;

static FloralPalette get_palette(uint8_t preset) {
#if defined(PBL_COLOR)
  if (preset == FLORAL_PRESET_DAISY) {
    return (FloralPalette){
      .bg     = GColorBlack,
      .ink    = GColorBlack,
      .leaf   = GColorMayGreen,
      .vine   = GColorPastelYellow,
      .flower = GColorChromeYellow,
    };
  } else if (preset == FLORAL_PRESET_PEONY) {
    return (FloralPalette){
      .bg     = GColorBlack,
      .ink    = GColorBlack,
      .leaf   = GColorCeleste,
      .vine   = GColorPastelYellow,
      .flower = GColorRichBrilliantLavender,
    };
  } else {
    return (FloralPalette){
      .bg     = GColorBlack,
      .ink    = GColorBlack,
      .leaf   = GColorMintGreen,
      .vine   = GColorPastelYellow,
      .flower = GColorSunsetOrange,
    };
  }
#else
  (void)preset;
  return (FloralPalette){
    .bg     = GColorBlack,
    .ink    = GColorBlack,
    .leaf   = GColorWhite,
    .vine   = GColorWhite,
    .flower = GColorWhite,
  };
#endif
}

#define NOINLINE __attribute__((noinline))

static NOINLINE void draw_filled_outlined_poly(FloralScene *s, GContext *ctx, const Vec2 *pts, int n,
                                      GColor fill_c, GColor stroke_c, uint8_t stroke_w) {
  if (n < 3) return;
  GPoint *gpts = s->scratch.draw.gpts;
  if (n > 48) n = 48;
  for (int i = 0; i < n; i++) {
    gpts[i].x = f_round_i16(pts[i].x);
    gpts[i].y = f_round_i16(pts[i].y);
  }
  GPath path = {
    .num_points = (uint32_t)n,
    .points = gpts,
    .rotation = 0,
    .offset = GPointZero
  };
  graphics_context_set_fill_color(ctx, fill_c);
  gpath_draw_filled(ctx, &path);
  graphics_context_set_stroke_color(ctx, stroke_c);
  graphics_context_set_stroke_width(ctx, stroke_w);
  gpath_draw_outline(ctx, &path);
}

static void draw_polyline(GContext *ctx, const Vec2 *pts, int n, GColor stroke_c, uint8_t stroke_w) {
  if (n < 2) return;
  graphics_context_set_stroke_color(ctx, stroke_c);
  graphics_context_set_stroke_width(ctx, stroke_w);
  GPoint prev = { f_round_i16(pts[0].x), f_round_i16(pts[0].y) };
  for (int i = 1; i < n; i++) {
    GPoint cur = { f_round_i16(pts[i].x), f_round_i16(pts[i].y) };
    if (cur.x != prev.x || cur.y != prev.y) {
      graphics_draw_line(ctx, prev, cur);
      prev = cur;
    }
  }
}

static float hobby_rho(float alpha, float beta) {
  const float c = 2.0f / 3.0f;
  float denom = 1.0f + c * f_cos(beta) + (1.0f - c) * f_cos(alpha);
  if (f_abs(denom) < 0.05f) denom = 0.05f;
  return 2.0f / denom;
}

static NOINLINE void draw_hobby_vine(FloralScene *s, GContext *ctx, const Vec2 *pts, int num_pts,
                            GColor stroke_c, uint8_t stroke_w) {
  int n = num_pts - 1;
  if (n < 1) return;

  graphics_context_set_stroke_color(ctx, stroke_c);
  graphics_context_set_stroke_width(ctx, stroke_w);

  if (n == 1) {
    GPoint a = { f_round_i16(pts[0].x), f_round_i16(pts[0].y) };
    GPoint b = { f_round_i16(pts[1].x), f_round_i16(pts[1].y) };
    graphics_draw_line(ctx, a, b);
    return;
  }

  const int MAX_N = FLORAL_MAX_PATH_LEN + 1;
  if (n >= MAX_N) n = MAX_N - 1;

  Vec2 *chords = s->scratch.spline.chords;
  float *d     = s->scratch.spline.d;
  float *gamma = s->scratch.spline.gamma;
  float *A     = s->scratch.spline.A;
  float *B     = s->scratch.spline.B;
  float *C     = s->scratch.spline.C;
  float *D     = s->scratch.spline.D;
  float *Cp    = s->scratch.spline.Cp;
  float *Dp    = s->scratch.spline.Dp;
  float *alpha = s->scratch.spline.alpha;

  for (int i = 0; i < n; i++) {
    chords[i] = v_sub(pts[i + 1], pts[i]);
    d[i] = v_len(chords[i]);
    if (d[i] < 0.25f) d[i] = 0.25f;
  }

  gamma[0] = 0.0f;
  for (int i = 1; i < n; i++) {
    Vec2 v = chords[i - 1], w = chords[i];
    gamma[i] = f_atan2(w.y * v.x - w.x * v.y, v.x * w.x + v.y * w.y);
  }
  gamma[n] = 0.0f;

  const float omega = 1.0f;
  A[0] = 0.0f;
  B[0] = 2.0f + omega;
  C[0] = 2.0f * omega + 1.0f;
  D[0] = -C[0] * gamma[1];

  for (int i = 1; i < n; i++) {
    float inv_dm = 1.0f / d[i - 1];
    float inv_di = 1.0f / d[i];
    A[i] = inv_dm;
    B[i] = 2.0f * (inv_dm + inv_di);
    C[i] = inv_di;
    D[i] = -(2.0f * gamma[i] * inv_dm + gamma[i + 1] * inv_di);
  }

  A[n] = 2.0f * omega + 1.0f;
  B[n] = 2.0f + omega;
  C[n] = 0.0f;
  D[n] = 0.0f;

  Cp[0] = C[0] / B[0];
  Dp[0] = D[0] / B[0];
  for (int i = 1; i <= n; i++) {
    float denom = B[i] - Cp[i - 1] * A[i];
    if (f_abs(denom) < 1e-5f) denom = 1e-5f;
    Cp[i] = C[i] / denom;
    Dp[i] = (D[i] - Dp[i - 1] * A[i]) / denom;
  }
  alpha[n] = Dp[n];
  for (int i = n - 1; i >= 0; i--) {
    alpha[i] = Dp[i] - Cp[i] * alpha[i + 1];
  }

  float clamp_ratio = is_cutout_mode(s) ? 0.42f : (is_digit_mode(s) ? 0.50f : 0.75f);
  const int SUBS = is_digit_mode(s) ? 4 : 6;

  GPoint prev = { f_round_i16(pts[0].x), f_round_i16(pts[0].y) };
  for (int i = 0; i < n; i++) {
    float beta = (i < n - 1) ? (-gamma[i + 1] - alpha[i + 1]) : (-alpha[n]);
    float a_len = hobby_rho(alpha[i], beta) * d[i] / 3.0f;
    float b_len = hobby_rho(beta, alpha[i]) * d[i] / 3.0f;
    float max_h = d[i] * clamp_ratio;
    if (a_len > max_h) a_len = max_h;
    if (b_len > max_h) b_len = max_h;

    Vec2 c0 = v_add(pts[i], v_mul(v_dir(v_rot(chords[i], alpha[i])), a_len));
    Vec2 c1 = v_sub(pts[i + 1], v_mul(v_dir(v_rot(chords[i], -beta)), b_len));

    for (int st = 1; st <= SUBS; st++) {
      float t = (float)st / (float)SUBS;
      Vec2 v = cubic_bezier(pts[i], c0, c1, pts[i + 1], t);
      GPoint cur = { f_round_i16(v.x), f_round_i16(v.y) };
      if (cur.x != prev.x || cur.y != prev.y) {
        graphics_draw_line(ctx, prev, cur);
        prev = cur;
      }
    }
  }
}

static NOINLINE void draw_petal(FloralScene *s, GContext *ctx, Vec2 q0, Vec2 q1, Vec2 e,
                       GColor fill_c, GColor ink_c) {
  Vec2 tip_l = v_add(v_lerp(q0, q1, 0.9f), v_mul(e, 0.3f));
  Vec2 tip_r = v_sub(v_lerp(q0, q1, 0.9f), v_mul(e, 0.3f));
  Vec2 mid_l = v_add(v_lerp(q0, q1, 0.3f), v_mul(e, 1.2f));
  Vec2 mid_r = v_sub(v_lerp(q0, q1, 0.3f), v_mul(e, 1.2f));

  Vec2 *pts = s->scratch.draw.pts0;
  int n = 0;
  int s_side = is_digit_mode(s) ? 4 : 6;
  int s_tip  = is_digit_mode(s) ? 3 : 4;
  for (int i = 0; i < s_side; i++) {
    pts[n++] = cubic_bezier(q0, mid_l, v_add(q1, e), tip_l, (float)i / (float)s_side);
  }
  for (int i = 0; i < s_tip; i++) {
    pts[n++] = cubic_bezier(tip_l, v_add(q1, v_mul(e, 0.1f)), v_sub(q1, v_mul(e, 0.1f)), tip_r,
                            (float)i / (float)s_tip);
  }
  for (int i = 0; i < s_side; i++) {
    pts[n++] = cubic_bezier(tip_r, v_sub(q1, e), mid_r, q0, (float)i / (float)s_side);
  }
  draw_filled_outlined_poly(s, ctx, pts, n, fill_c, ink_c, 1);
}

static NOINLINE void draw_stamen_cluster(const FloralScene *s, GContext *ctx, Vec2 q0, Vec2 p1, float sz,
                                int count, Rng *rng, GColor fill_c, GColor ink_c) {
  if (is_digit_mode(s) && sz < 5.0f) return;
  int16_t r_tip = f_round_i16(2.3f * s->scale);
  if (r_tip < 1) r_tip = 1;
  if (s->shape_mode == FLORAL_SHAPE_FULL && r_tip < 2) r_tip = 2;

  int n_draw = is_digit_mode(s) ? (count / 2 + 1) : count;
  for (int j = 0; j < n_draw; j++) {
    float a1 = rng_range(rng, 0.0f, F_TWO_PI);
    float r1 = rng_range(rng, 0.0f, sz * 0.34f);
    Vec2 og = { p1.x + f_cos(a1) * r1, p1.y + f_sin(a1) * r1 };
    GPoint g0 = { f_round_i16(q0.x), f_round_i16(q0.y) };
    GPoint g1 = { f_round_i16(og.x), f_round_i16(og.y) };

    graphics_context_set_stroke_color(ctx, ink_c);
    graphics_context_set_stroke_width(ctx, is_digit_mode(s) ? 1 : 2);
    graphics_draw_line(ctx, g0, g1);

    graphics_context_set_fill_color(ctx, fill_c);
    graphics_fill_circle(ctx, g1, r_tip);
    if (r_tip >= 2) {
      graphics_context_set_stroke_color(ctx, ink_c);
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_circle(ctx, g1, r_tip);
    }
  }
}

static NOINLINE void draw_leaf(FloralScene *s, GContext *ctx, int si, const FloralPalette *pal,
                      bool veins_only) {
  int16_t a0 = s->assign[si][0];
  int16_t a1 = s->assign[si][1];
  Vec2 p2 = s->sites[si];
  Vec2 p3 = cell_pt(s, si, s->assign[si][2]);

  Vec2 p0, p1, q0, d;
  if (a0 < 0) {
    q0 = cell_pt(s, si, -1 - a0);
    Vec2 axis = v_sub(p3, q0);
    float al = v_len(axis);
    if (al < 2.0f) return;
    d = v_mul(v_dir(v_perp(axis)), al * (is_cutout_mode(s) ? 0.22f : 0.26f));
    p0 = v_sub(q0, d);
    p1 = v_add(q0, d);
  } else {
    p0 = s->corner_xs[a0];
    p1 = s->corner_xs[a1];
    q0 = v_mul(v_add(p0, p1), 0.5f);
    d = v_mul(v_sub(p1, p0), 0.5f);
  }

  Vec2 q1 = v_mul(v_add(q0, p2), 0.5f);
  Vec2 q2 = p2;
  float tip_t = is_cutout_mode(s)
                  ? ((s->preset == FLORAL_PRESET_BLOSSOM) ? 0.50f : 0.62f)
                  : ((s->preset == FLORAL_PRESET_BLOSSOM) ? 0.60f : 0.72f);
  Vec2 q3 = v_lerp(p2, p3, tip_t);

  float l = v_len(v_sub(p3, q0));
  if (l < 2.0f) return;
  if (v_len(d) < l * 0.16f) {
    d = v_mul(v_dir(d), l * 0.16f);
  }
  d = v_mul(d, is_cutout_mode(s) ? 1.12f : 1.25f);

  if (s->preset == FLORAL_PRESET_PEONY) {
    if (veins_only) return;
    Vec2 *cell = s->scratch.draw.cell;
    int cn = s->cell_len[si];
    for (int k = 0; k < cn; k++) cell[k] = cell_pt(s, si, k);

    Vec2 e = v_sub(q3, q0);
    Vec2 f = v_dir(v_perp(e));
    Vec2 q4 = v_sub(ray_polygon(q2, v_add(q2, f), cell, cn), v_mul(f, 2.2f * s->scale));
    Vec2 q5 = v_add(ray_polygon(q2, v_sub(q2, f), cell, cn), v_mul(f, 2.2f * s->scale));

    Vec2 q6 = v_mul(v_add(v_add(q4, q2), v_mul(q0, 2.0f)), 0.25f);
    Vec2 q7 = v_mul(v_add(v_add(q5, q2), v_mul(q0, 2.0f)), 0.25f);
    Vec2 q8 = v_mul(v_add(p0, q0), 0.5f);
    Vec2 q9 = v_mul(v_add(p1, q0), 0.5f);

    Vec2 (*segs)[4] = s->scratch.draw.segs;
    Vec2 d0 = v_sub(q4, q8);
    segs[0][0] = q0; segs[0][1] = q8;
    segs[0][2] = v_add(v_lerp(q8, q4, 0.5f), v_mul(v_perp(d0), 0.15f)); segs[0][3] = q4;
    Vec2 d1 = v_sub(q6, q4);
    segs[1][0] = q4;
    segs[1][1] = v_add(v_lerp(q4, q6, 0.3f), v_mul(v_perp(d1), 0.15f));
    segs[1][2] = v_add(v_lerp(q4, q6, 0.6f), v_mul(v_perp(d1), 0.15f)); segs[1][3] = q6;
    Vec2 d2 = v_sub(q3, q6);
    segs[2][0] = q6;
    segs[2][1] = v_add(v_lerp(q6, q3, 0.3f), v_mul(v_perp(d2), 0.15f));
    segs[2][2] = v_add(v_lerp(q6, q3, 0.6f), v_mul(v_perp(d2), 0.15f)); segs[2][3] = q3;
    Vec2 d3 = v_sub(q7, q3);
    segs[3][0] = q3;
    segs[3][1] = v_add(v_lerp(q3, q7, 0.3f), v_mul(v_perp(d3), 0.15f));
    segs[3][2] = v_add(v_lerp(q3, q7, 0.6f), v_mul(v_perp(d3), 0.15f)); segs[3][3] = q7;
    Vec2 d4 = v_sub(q5, q7);
    segs[4][0] = q7;
    segs[4][1] = v_add(v_lerp(q7, q5, 0.3f), v_mul(v_perp(d4), 0.15f));
    segs[4][2] = v_add(v_lerp(q7, q5, 0.6f), v_mul(v_perp(d4), 0.15f)); segs[4][3] = q5;
    Vec2 d5 = v_sub(q9, q5);
    segs[5][0] = q5;
    segs[5][1] = v_add(v_lerp(q5, q9, 0.5f), v_mul(v_perp(d5), 0.15f));
    segs[5][2] = q9; segs[5][3] = q0;

    Vec2 *pts = s->scratch.draw.pts0;
    int pn = 0;
    int subs = is_digit_mode(s) ? 4 : 6;
    for (int sc = 0; sc < 6; sc++) {
      for (int st = 0; st < subs; st++) {
        pts[pn++] = cubic_bezier(segs[sc][0], segs[sc][1], segs[sc][2], segs[sc][3],
                                 (float)st / (float)subs);
      }
    }
    draw_filled_outlined_poly(s, ctx, pts, pn, pal->leaf, pal->ink, 1);
    return;
  }

  Vec2 *pts0 = s->scratch.draw.pts0;
  int n0 = 0;
  const int HALF = (is_digit_mode(s) || s->preset == FLORAL_PRESET_DAISY) ? 8 : 10;
  for (int i = 0; i < HALF; i++) {
    float t = (float)i / (float)HALF;
    pts0[n0++] = cubic_bezier(q0, v_sub(q1, d), v_sub(q2, v_mul(d, 0.65f)), q3, t);
  }
  for (int i = 0; i < HALF; i++) {
    float t = (float)i / (float)HALF;
    pts0[n0++] = cubic_bezier(q3, v_add(q2, v_mul(d, 0.65f)), v_add(q1, d), q0, t);
  }

  Vec2 *pts1 = s->scratch.draw.pts1;
  int n1 = (s->preset == FLORAL_PRESET_DAISY) ? (HALF * 2 / 3) : (HALF * 4 / 5);
  if (n1 < 3) n1 = 3;
  for (int i = 0; i < n1; i++) {
    Vec2 v0 = pts0[i];
    Vec2 v1 = pts0[n0 - 1 - i];
    pts1[i] = v_add(v_mul(v0, 0.6f), v_mul(v1, 0.4f));
  }

  float larea = f_abs(poly_area(pts0, n0));
  float s2 = s->scale * s->scale;

  if (!veins_only) {
    if (s->preset == FLORAL_PRESET_DAISY) {
      Vec2 *pts3 = s->scratch.draw.pts2;
      for (int i = 0; i < n0; i++) {
        int ii = (i < HALF) ? i : (n0 - 1 - i);
        int j = (ii * n1) / HALF;
        if (j >= n1) j = n1 - 1;
        float wave = f_sin((float)i * 2.5f) * 0.22f + (is_cutout_mode(s) ? 1.08f : 1.15f);
        pts3[i] = v_lerp(pts1[j], pts0[i], wave);
      }
      draw_filled_outlined_poly(s, ctx, pts3, n0, pal->leaf, pal->ink, 1);
    } else {
      draw_filled_outlined_poly(s, ctx, pts0, n0, pal->leaf, pal->ink, 1);
    }
  } else {
    float min_vein_area = is_digit_mode(s) ? 55.0f : (90.0f * s2);
    if (larea > min_vein_area) {
      draw_polyline(ctx, pts1, n1, pal->ink, 1);
    }
    if (!is_digit_mode(s)) {
      float side_thresh = (s->preset == FLORAL_PRESET_DAISY) ? (200.0f * s2) : (320.0f * s2);
      if (larea > side_thresh) {
        for (int i = 2; i < n1 - 2; i += 2) {
          float t = ((float)i / (float)n1) * 0.7f + 0.3f;
          int j = (int)((float)HALF * t);
          if (j >= HALF) j = HALF - 1;
          Vec2 v_edge = ((i / 2) & 1) ? pts0[j] : pts0[n0 - 1 - j];
          Vec2 seg[2] = { pts1[i], v_lerp(pts1[i], v_edge, 0.7f) };
          draw_polyline(ctx, seg, 2, pal->ink, 1);
        }
      }
    }
  }
}

static void shuffle_u8(uint8_t *arr, int n, Rng *rng) {
  for (int i = n - 1; i > 0; i--) {
    int j = (int)(rng_next(rng) % (uint32_t)(i + 1));
    uint8_t tmp = arr[i]; arr[i] = arr[j]; arr[j] = tmp;
  }
}

static NOINLINE void draw_flower(FloralScene *s, GContext *ctx, int ci, int si,
                        const FloralPalette *pal, Rng *rng) {
  Vec2 p0 = s->corner_xs[ci];
  Vec2 p1 = s->sites[si];
  Vec2 dp = v_sub(p1, p0);
  float sz = v_len(dp);
  if (sz < 1.0f) return;

  Vec2 *cell = s->scratch.draw.cell;
  int cn = s->cell_len[si];
  for (int k = 0; k < cn; k++) cell[k] = cell_pt(s, si, k);
  float cut_shrink = is_cutout_mode(s) ? 0.88f : 1.0f;

  if (s->preset == FLORAL_PRESET_BLOSSOM) {
    Vec2 q0 = v_lerp(p0, p1, 0.3f);
    float ang0 = f_atan2(dp.y, dp.x);

    Vec2 *vs = s->scratch.draw.vs;
    int vn = 0;
    const int N_RAYS = is_digit_mode(s) ? 18 : 24;
    for (int i = 0; i < N_RAYS; i++) {
      float ang = ((float)i / (float)(N_RAYS - 1) - 0.5f) * F_PI + ang0;
      Vec2 q1 = { q0.x + f_cos(ang), q0.y + f_sin(ang) };
      Vec2 q2 = ray_polygon(q0, q1, cell, cn);
      if (v_len(v_sub(q2, q0)) > sz * 0.85f) {
        vs[vn++] = q2;
      }
    }
    int start = (vn > 2) ? 1 : 0;
    int count = (vn > 2) ? (vn - 2) : vn;
    if (count < 2) return;

    uint8_t idcs[24];
    for (int i = 0; i < count; i++) idcs[i] = (uint8_t)(start + i);
    shuffle_u8(idcs, count, rng);

    int max_p = is_digit_mode(s) ? 6 : 8;
    int nn = count > max_p ? max_p : count;
    for (int i = 0; i < nn; i++) {
      int idx = idcs[i];
      float t = (float)(idx - start) / (float)(count > 1 ? count - 1 : 1);
      float ti = (float)i / (float)nn;
      float sh = (i > nn / 2) ? 0.30f : 0.10f;

      if (i == nn / 2) {
        draw_stamen_cluster(s, ctx, q0, p1, sz, 6, rng, pal->flower, pal->ink);
      }

      Vec2 q1 = v_add(v_mul(v_sub(vs[idx], q0), (1.0f - sh - ti * 0.1f) * cut_shrink), q0);
      Vec2 e = v_perp(v_sub(q1, q0));
      float w = f_sin(t * F_PI);
      e = v_mul(v_dir(e), sz * (w * 0.10f + 0.24f) * cut_shrink);
      draw_petal(s, ctx, q0, q1, e, pal->flower, pal->ink);
    }
  } else {
    Vec2 q0 = v_lerp(p0, p1, 0.9f);
    Vec2 *vs = s->scratch.draw.vs;
    int vn = 0;
    float avgl = 0.0f;
    const int N_RAYS = is_digit_mode(s) ? 10 : 12;

    for (int i = 0; i < N_RAYS; i++) {
      float ang = ((float)i / (float)N_RAYS) * F_TWO_PI + rng_range(rng, -0.05f, 0.05f);
      Vec2 q1 = { q0.x + f_cos(ang), q0.y + f_sin(ang) };
      Vec2 q2 = ray_polygon(q0, q1, cell, cn);
      float l = v_len(v_sub(q2, q0));
      if (l > sz * 0.40f) {
        avgl += l;
        vs[vn++] = q2;
      }
    }
    if (vn < 3) return;
    avgl /= (float)vn;

    uint8_t idcs[14];
    for (int i = 0; i < vn; i++) idcs[i] = (uint8_t)i;
    shuffle_u8(idcs, vn, rng);

    int max_p = is_digit_mode(s) ? 9 : 12;
    int nn = vn > max_p ? max_p : vn;
    for (int i = 0; i < nn; i++) {
      int idx = idcs[i];
      float ti = (float)i / (float)nn;
      Vec2 dir_v = v_sub(vs[idx], q0);
      float raw_l = v_len(dir_v);
      float l;
      Vec2 e;

      if (s->preset == FLORAL_PRESET_DAISY) {
        l = (raw_l * 0.55f + avgl * 0.35f) * cut_shrink;
        Vec2 q1 = v_add(q0, v_mul(v_dir(dir_v), l));
        e = v_mul(v_dir(v_perp(v_sub(q1, q0))), avgl * 0.16f * cut_shrink);
        draw_petal(s, ctx, q0, q1, e, pal->flower, pal->ink);
      } else {
        l = (raw_l * 0.55f + avgl * 0.40f) * ((1.0f - ti) * 0.5f + 0.5f) * cut_shrink;
        Vec2 q1 = v_add(q0, v_mul(v_dir(dir_v), l));
        e = v_mul(v_dir(v_perp(v_sub(q1, q0))), l * 0.44f);
        draw_petal(s, ctx, q0, q1, e, pal->flower, pal->ink);
      }
    }
    draw_stamen_cluster(s, ctx, q0, p1, sz, 8, rng, pal->flower, pal->ink);
  }
}

static void draw_oval_bud(FloralScene *s, GContext *ctx, Vec2 center, float rx, float ry,
                          float off_x, float off_y, float costh, float sinth,
                          GColor fill_c, GColor ink_c) {
  Vec2 *pts = s->scratch.draw.pts0;
  const int N = is_digit_mode(s) ? 10 : 14;
  for (int j = 0; j < N; j++) {
    float a = ((float)j / (float)N) * F_TWO_PI;
    float x = f_cos(a) * rx + off_x;
    float y = f_sin(a) * ry + off_y;
    pts[j].x = x * costh - y * sinth + center.x;
    pts[j].y = x * sinth + y * costh + center.y;
  }
  draw_filled_outlined_poly(s, ctx, pts, N, fill_c, ink_c, 1);
}

static NOINLINE void draw_bud_flowers_pass(FloralScene *s, GContext *ctx, int pi,
                                  const FloralPalette *pal) {
  int end_si = s->ends[pi];
  if (end_si < 0) return;
  int last_c = s->paths[pi][s->path_len[pi] - 1];
  if (last_c < 0) return;

  Vec2 p0 = s->corner_xs[last_c];
  Vec2 p1 = s->sites[end_si];
  float sc = s->scale * (is_cutout_mode(s) ? 0.88f : 1.0f);

  if (s->preset == FLORAL_PRESET_DAISY) {
    Vec2 base_d = v_sub(p1, p0);
    for (int k = 0; k < 3; k++) {
      float th = ((float)k - 1.0f) * 0.35f;
      Vec2 d = v_rot(base_d, th);
      Vec2 q1 = v_add(p0, d);
      Vec2 e = v_mul(v_dir(v_perp(d)), 3.2f * sc);
      draw_petal(s, ctx, p0, q1, e, pal->flower, pal->ink);
    }
  } else if (s->preset == FLORAL_PRESET_PEONY) {
    float th = f_atan2(p1.y - p0.y, p1.x - p0.x);
    draw_oval_bud(s, ctx, p1, 7.2f * sc, 6.2f * sc, 0.0f, 0.0f,
                  f_cos(th), f_sin(th), pal->flower, pal->ink);
  }
}

static NOINLINE void draw_bud_calyx_pass(FloralScene *s, GContext *ctx, int pi,
                                const FloralPalette *pal) {
  int end_si = s->ends[pi];
  if (end_si < 0) return;
  int last_c = s->paths[pi][s->path_len[pi] - 1];
  if (last_c < 0) return;

  Vec2 p0 = s->corner_xs[last_c];
  Vec2 p1 = s->sites[end_si];
  float sc = s->scale * (is_cutout_mode(s) ? 0.88f : 1.0f);

  if (s->preset == FLORAL_PRESET_BLOSSOM) {
    float th = f_atan2(p1.y - p0.y, p1.x - p0.x);
    float ct = f_cos(th), st = f_sin(th);
    draw_oval_bud(s, ctx, p1, 6.8f * sc, 5.8f * sc, 1.8f * sc, 0.0f, ct, st, pal->leaf, pal->ink);
    draw_oval_bud(s, ctx, p1, 8.2f * sc, 5.8f * sc, 3.2f * sc, -1.6f * sc, ct, st, pal->leaf, pal->ink);
  } else if (s->preset == FLORAL_PRESET_DAISY) {
    Vec2 d = v_mul(v_sub(p1, p0), 0.35f);
    Vec2 e = v_mul(v_perp(d), 1.4f);
    Vec2 tip = v_add(p0, d);
    Vec2 *pts = s->scratch.draw.pts0;
    int n = 0;
    for (int k = 0; k < 6; k++) pts[n++] = quad_bezier(p0, v_sub(tip, e), tip, (float)k / 6.0f);
    for (int k = 0; k < 6; k++) pts[n++] = quad_bezier(tip, v_add(tip, e), p0, (float)k / 6.0f);
    draw_filled_outlined_poly(s, ctx, pts, n, pal->leaf, pal->ink, 1);
  } else if (s->preset == FLORAL_PRESET_PEONY) {
    Vec2 dp = v_sub(p1, p0);
    Vec2 dp_dir = v_dir(dp);
    Vec2 e = v_mul(v_dir(v_perp(dp)), 17.0f * sc);
    Vec2 q0 = v_sub(p1, v_mul(dp_dir, 13.0f * sc));

    for (int k = 0; k < 2; k++) {
      Vec2 q3 = v_add(p1, v_mul(e, (float)k - 0.5f));
      Vec2 q1 = v_lerp(q0, q3, 0.3f);
      Vec2 q2 = v_lerp(q0, q3, 0.7f);
      Vec2 d = v_mul(v_perp(v_sub(q3, q0)), 0.25f);

      Vec2 *pts = s->scratch.draw.pts0;
      int n = 0;
      for (int st = 0; st < 6; st++) {
        pts[n++] = cubic_bezier(q0, v_sub(q1, d), v_sub(q2, v_mul(d, 0.65f)), q3, (float)st / 6.0f);
      }
      for (int st = 0; st < 6; st++) {
        pts[n++] = cubic_bezier(q3, v_add(q2, v_mul(d, 0.65f)), v_add(q1, d), q0, (float)st / 6.0f);
      }
      draw_filled_outlined_poly(s, ctx, pts, n, pal->leaf, pal->ink, 1);
    }
  }
}

void floral_render(FloralScene *s, GContext *ctx, bool clear_bg) {
  FloralPalette pal = get_palette(s->preset);

#if defined(PBL_COLOR)
  graphics_context_set_antialiased(ctx, true);
#endif

  if (clear_bg) {
    graphics_context_set_fill_color(ctx, pal.bg);
    graphics_fill_rect(ctx, GRect(0, 0, s->width, s->height), 0, GCornerNone);
  }

  // 1. Leaves
  for (int i = 0; i < s->num_sites; i++) {
    if (s->assign_len[i] == 3) {
      draw_leaf(s, ctx, i, &pal, false);
    }
  }

  // 2. Leaf veins
  for (int i = 0; i < s->num_sites; i++) {
    if (s->assign_len[i] == 3) {
      draw_leaf(s, ctx, i, &pal, true);
    }
  }

  // 3. Vines
  uint8_t vine_halo_w, vine_core_w;
  if (is_digit_mode(s)) {
    vine_halo_w = 3;
    vine_core_w = 1;
  } else if (is_cutout_mode(s)) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
    vine_halo_w = 4;
    vine_core_w = 2;
#else
    vine_halo_w = 3;
    vine_core_w = 1;
#endif
  } else {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
    vine_halo_w = 5;
    vine_core_w = 3;
#else
    vine_halo_w = 4;
    vine_core_w = 2;
#endif
  }

  Vec2 *vpts = s->scratch.spline.vpts;
  for (int pass = 0; pass < 2; pass++) {
    GColor vc = (pass == 0) ? pal.ink : pal.vine;
    uint8_t vw = (pass == 0) ? vine_halo_w : vine_core_w;
    for (int i = 0; i < s->num_paths; i++) {
      int vn = 0;
      for (int j = 0; j < s->path_len[i]; j++) {
        int q = s->paths[i][j];
        vpts[vn++] = (q < -1) ? s->sites[-q - 2] : s->corner_xs[q];
      }
      if (s->ends[i] >= 0) {
        Vec2 end_pt = s->sites[s->ends[i]];
        if (s->preset == FLORAL_PRESET_DAISY && vn > 0) {
          end_pt = v_lerp(vpts[vn - 1], end_pt, 0.25f);
        }
        vpts[vn++] = end_pt;
      }
      draw_hobby_vine(s, ctx, vpts, vn, vc, vw);
    }
  }

  // 4. Flowers + fallen petals
  Rng rng = { .state = s->seed ^ 0x9E3779B9u };

  for (int i = 0; i < s->num_paths; i++) {
    draw_bud_flowers_pass(s, ctx, i, &pal);
  }

  for (int i = 0; i < s->num_paths; i++) {
    for (int j = 0; j < s->path_len[i]; j++) {
      if (s->paths[i][j] < -1) {
        int j1 = (j > 0) ? (j - 1) : (j + 1);
        if (j1 < s->path_len[i] && s->paths[i][j1] >= 0) {
          draw_flower(s, ctx, s->paths[i][j1], -s->paths[i][j] - 2, &pal, &rng);
        }
      }
    }
  }

  for (int i = 0; i < s->num_sites; i++) {
    if (s->assign_len[i] != 0) continue;
    float a = rng_range(&rng, 0.0f, F_TWO_PI);
    float len = 7.0f * s->scale;
    Vec2 d = { f_cos(a) * len, f_sin(a) * len };
    Vec2 q0 = v_sub(s->sites[i], d);
    Vec2 q1 = v_add(s->sites[i], d);
    Vec2 e = v_mul(v_perp(d), 0.65f);
    draw_petal(s, ctx, q0, q1, e, pal.flower, pal.ink);
  }

  // 5. Buds / sepals
  for (int i = 0; i < s->num_paths; i++) {
    draw_bud_calyx_pass(s, ctx, i, &pal);
  }

  // 6. Cutout mode filigree framing: crisp black edge moat + delicate 1px vine-gold contour
  // around each carved-out numeral (and its inner islands) for instant glanceable legibility!
  if (is_cutout_mode(s)) {
    for (int pass = 0; pass < 2; pass++) {
      GColor sc = (pass == 0) ? pal.ink : pal.vine;
      uint8_t sw = (pass == 0) ? 3 : 1;
      graphics_context_set_stroke_color(ctx, sc);
      graphics_context_set_stroke_width(ctx, sw);

      for (int c = 1; c < s->num_contours; c++) {
        const Vec2 *pts = &s->shape_pts[s->contour_off[c]];
        int cn = s->contour_len[c];
        if (cn < 3) continue;
        GPoint prev = { f_round_i16(pts[cn - 1].x), f_round_i16(pts[cn - 1].y) };
        for (int k = 0; k < cn; k++) {
          GPoint cur = { f_round_i16(pts[k].x), f_round_i16(pts[k].y) };
          graphics_draw_line(ctx, prev, cur);
          prev = cur;
        }
      }
    }
  }
}
