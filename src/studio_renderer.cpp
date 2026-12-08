#include "studio_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace char_customizer {

namespace {

constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
constexpr float kTwoPi = 6.28318530717958647692f;

inline uint8_t clamp_u8(float v) {
  return static_cast<uint8_t>(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f));
}

inline float edge_fn(float ax, float ay, float bx, float by, float cx,
                     float cy) {
  return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

float point_to_segment_dist(float px, float py, float ax, float ay, float bx,
                            float by) {
  const float vx = bx - ax;
  const float vy = by - ay;
  const float wx = px - ax;
  const float wy = py - ay;
  const float c1 = vx * wx + vy * wy;
  if (c1 <= 0.0f)
    return std::hypot(px - ax, py - ay);
  const float c2 = vx * vx + vy * vy;
  if (c2 <= c1)
    return std::hypot(px - bx, py - by);
  const float b = c1 / std::max(1e-6f, c2);
  const float projx = ax + b * vx;
  const float projy = ay + b * vy;
  return std::hypot(px - projx, py - projy);
}

} // namespace

void StudioRenderer::draw_line_2d(int x0, int y0, float z0, int x1, int y1,
                                  float z1, uint8_t r, uint8_t g, uint8_t b,
                                  uint8_t a, bool test_depth) {
  const int w = static_cast<int>(width_);
  const int h = static_cast<int>(height_);
  int dx = std::abs(x1 - x0);
  int sx = x0 < x1 ? 1 : -1;
  int dy = -std::abs(y1 - y0);
  int sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  const int steps = std::max(1, std::max(dx, -dy));
  int step = 0;

  while (true) {
    if (x0 >= 0 && x0 < w && y0 >= 0 && y0 < h) {
      const float t = static_cast<float>(step) / static_cast<float>(steps);
      const float z = z0 + (z1 - z0) * t;
      const size_t idx = static_cast<size_t>(y0) * static_cast<size_t>(w) +
                         static_cast<size_t>(x0);
      if (!test_depth || (z >= 0.0f && z <= depth_[idx])) {
        if (test_depth)
          depth_[idx] = z;
        uint8_t *px = rgba_.data() + idx * 4u;
        const float af = static_cast<float>(a) / 255.0f;
        const float inv = 1.0f - af;
        px[0] = static_cast<uint8_t>(px[0] * inv + r * af);
        px[1] = static_cast<uint8_t>(px[1] * inv + g * af);
        px[2] = static_cast<uint8_t>(px[2] * inv + b * af);
        px[3] = 255u;
      }
    }
    if (x0 == x1 && y0 == y1)
      break;
    const int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
    ++step;
  }
}

void StudioRenderer::draw_thick_line_2d(int x0, int y0, int x1, int y1, uint8_t r,
                                        uint8_t g, uint8_t b, uint8_t a,
                                        int thickness) {
  draw_line_2d(x0, y0, 0.0f, x1, y1, 0.0f, r, g, b, a, false);
  if (thickness >= 2) {
    draw_line_2d(x0 + 1, y0, 0.0f, x1 + 1, y1, 0.0f, r, g, b, a, false);
    draw_line_2d(x0, y0 + 1, 0.0f, x1, y1 + 1, 0.0f, r, g, b, a, false);
  }
  if (thickness >= 3) {
    draw_line_2d(x0 - 1, y0, 0.0f, x1 - 1, y1, 0.0f, r, g, b, a, false);
    draw_line_2d(x0, y0 - 1, 0.0f, x1, y1 - 1, 0.0f, r, g, b, a, false);
  }
}

void StudioRenderer::draw_filled_rect_2d(int cx, int cy, int half_sz, uint8_t r,
                                         uint8_t g, uint8_t b, uint8_t a) {
  const int w = static_cast<int>(width_);
  const int h = static_cast<int>(height_);
  const float af = static_cast<float>(a) / 255.0f;
  const float inv = 1.0f - af;
  for (int y = cy - half_sz; y <= cy + half_sz; ++y) {
    if (y < 0 || y >= h)
      continue;
    for (int x = cx - half_sz; x <= cx + half_sz; ++x) {
      if (x < 0 || x >= w)
        continue;
      const size_t idx =
          static_cast<size_t>(y) * static_cast<size_t>(w) +
          static_cast<size_t>(x);
      uint8_t *px = rgba_.data() + idx * 4u;
      px[0] = static_cast<uint8_t>(px[0] * inv + r * af);
      px[1] = static_cast<uint8_t>(px[1] * inv + g * af);
      px[2] = static_cast<uint8_t>(px[2] * inv + b * af);
      px[3] = 255u;
    }
  }
}

void StudioRenderer::draw_line_3d(const StudioMat4 &vp, const StudioVec3 &a,
                                  const StudioVec3 &b, uint8_t r, uint8_t g,
                                  uint8_t bl, uint8_t al, float z_bias,
                                  bool test_depth) {
  float ax = 0, ay = 0, az = 0, aw = 0;
  float bx = 0, by = 0, bz = 0, bw = 0;
  vp.project_point(a, ax, ay, az, aw);
  vp.project_point(b, bx, by, bz, bw);
  if (aw <= 0.1f || bw <= 0.1f)
    return;
  const float inv_wa = 1.0f / aw;
  const float inv_wb = 1.0f / bw;
  const float sx0 = (ax * inv_wa * 0.5f + 0.5f) * static_cast<float>(width_);
  const float sy0 = (0.5f - ay * inv_wa * 0.5f) * static_cast<float>(height_);
  const float sz0 = (az * inv_wa) * 0.5f + 0.5f + z_bias;
  const float sx1 = (bx * inv_wb * 0.5f + 0.5f) * static_cast<float>(width_);
  const float sy1 = (0.5f - by * inv_wb * 0.5f) * static_cast<float>(height_);
  const float sz1 = (bz * inv_wb) * 0.5f + 0.5f + z_bias;
  draw_line_2d(static_cast<int>(sx0), static_cast<int>(sy0), sz0,
               static_cast<int>(sx1), static_cast<int>(sy1), sz1, r, g, bl, al,
               test_depth);
}

void StudioRenderer::render_gizmo(const StudioScene &scene,
                                  const StudioCamera &cam, const StudioMat4 &vp,
                                  const StudioRenderOptions &opts) {
  gizmo_info_ = GizmoScreenInfo{};
  gizmo_info_.mode = opts.gizmo_mode;
  if (!opts.show_gizmo || opts.selected_part_index < 0 ||
      static_cast<size_t>(opts.selected_part_index) >= scene.parts.size()) {
    return;
  }
  const StudioSubmesh &part = scene.parts[opts.selected_part_index];
  if (!part.visible || part.verts.empty())
    return;

  const StudioMat4 model = studio_transform_matrix(part.transform, part.pivot);
  const StudioVec3 origin = model.transform_point(part.pivot);

  float ox = 0, oy = 0, oz = 0, ow = 0;
  vp.project_point(origin, ox, oy, oz, ow);
  if (ow <= 0.2f)
    return;

  const float fw = static_cast<float>(width_);
  const float fh = static_cast<float>(height_);
  gizmo_info_.visible = true;
  gizmo_info_.world_origin = origin;
  gizmo_info_.origin_sx = (ox / ow * 0.5f + 0.5f) * fw;
  gizmo_info_.origin_sy = (0.5f - oy / ow * 0.5f) * fh;

  const float axis_len = std::clamp(cam.distance * 0.19f, 1.4f, 6.2f);
  const StudioVec3 dirs[3] = {
      {1.0f, 0.0f, 0.0f},
      {0.0f, 1.0f, 0.0f},
      {0.0f, 0.0f, 1.0f},
  };
  const uint8_t base_col[3][3] = {
      {245u, 72u, 72u},
      {72u, 235u, 110u},
      {78u, 155u, 255u},
  };

  float sum_ppu = 0.0f;
  int ppu_cnt = 0;
  for (int ai = 0; ai < 3; ++ai) {
    const StudioVec3 tip = origin + dirs[ai] * axis_len;
    float tx = 0, ty = 0, tz = 0, tw = 0;
    vp.project_point(tip, tx, ty, tz, tw);
    if (tw > 0.2f) {
      gizmo_info_.axis_end_sx[ai] = (tx / tw * 0.5f + 0.5f) * fw;
      gizmo_info_.axis_end_sy[ai] = (0.5f - ty / tw * 0.5f) * fh;
    } else {
      gizmo_info_.axis_end_sx[ai] = gizmo_info_.origin_sx;
      gizmo_info_.axis_end_sy[ai] = gizmo_info_.origin_sy;
    }
    const float dx = gizmo_info_.axis_end_sx[ai] - gizmo_info_.origin_sx;
    const float dy = gizmo_info_.axis_end_sy[ai] - gizmo_info_.origin_sy;
    const float slen = std::hypot(dx, dy);
    if (slen > 1.0f) {
      gizmo_info_.axis_dir_x[ai] = dx / slen;
      gizmo_info_.axis_dir_y[ai] = dy / slen;
      sum_ppu += slen / axis_len;
      ++ppu_cnt;
    } else {
      gizmo_info_.axis_dir_x[ai] = (ai == 0) ? 1.0f : 0.0f;
      gizmo_info_.axis_dir_y[ai] = (ai == 1) ? -1.0f : 0.0f;
    }
  }
  gizmo_info_.pixels_per_unit =
      (ppu_cnt > 0) ? std::max(4.0f, sum_ppu / static_cast<float>(ppu_cnt))
                    : 20.0f;

  auto pick_color = [&](int axis_idx, uint8_t &r, uint8_t &g, uint8_t &b,
                        int &thick) {
    const StudioGizmoAxis ax = static_cast<StudioGizmoAxis>(axis_idx + 1);
    if (opts.active_axis == ax) {
      r = 255u;
      g = 255u;
      b = 255u;
      thick = 3;
    } else if (opts.hovered_axis == ax) {
      r = 255u;
      g = 235u;
      b = 90u;
      thick = 3;
    } else {
      r = base_col[axis_idx][0];
      g = base_col[axis_idx][1];
      b = base_col[axis_idx][2];
      thick = 2;
    }
  };

  if (opts.gizmo_mode == StudioGizmoMode::Rotate) {
    constexpr int kSegs = 28;
    const float rad_world = axis_len * 0.85f;
    for (int ai = 0; ai < 3; ++ai) {
      uint8_t r = 0, g = 0, b = 0;
      int thick = 2;
      pick_color(ai, r, g, b, thick);
      const StudioVec3 u = (ai == 0) ? dirs[1] : ((ai == 1) ? dirs[2] : dirs[0]);
      const StudioVec3 v = (ai == 0) ? dirs[2] : ((ai == 1) ? dirs[0] : dirs[1]);
      gizmo_info_.ring_pts[ai].clear();
      gizmo_info_.ring_pts[ai].reserve(kSegs + 1);
      for (int s = 0; s <= kSegs; ++s) {
        const float ang = (static_cast<float>(s) / kSegs) * kTwoPi;
        const StudioVec3 pt =
            origin + (u * std::cos(ang) + v * std::sin(ang)) * rad_world;
        float px = 0, py = 0, pz = 0, pw = 0;
        vp.project_point(pt, px, py, pz, pw);
        if (pw > 0.2f) {
          gizmo_info_.ring_pts[ai].push_back(
              {(px / pw * 0.5f + 0.5f) * fw, (0.5f - py / pw * 0.5f) * fh});
        }
      }
      for (size_t s = 1; s < gizmo_info_.ring_pts[ai].size(); ++s) {
        const auto &p0 = gizmo_info_.ring_pts[ai][s - 1u];
        const auto &p1 = gizmo_info_.ring_pts[ai][s];
        draw_thick_line_2d(static_cast<int>(p0.x), static_cast<int>(p0.y),
                           static_cast<int>(p1.x), static_cast<int>(p1.y), r, g,
                           b, 240u, thick);
      }
    }
  } else {
    const int ox_i = static_cast<int>(gizmo_info_.origin_sx);
    const int oy_i = static_cast<int>(gizmo_info_.origin_sy);
    for (int ai = 0; ai < 3; ++ai) {
      uint8_t r = 0, g = 0, b = 0;
      int thick = 2;
      pick_color(ai, r, g, b, thick);
      const int tx_i = static_cast<int>(gizmo_info_.axis_end_sx[ai]);
      const int ty_i = static_cast<int>(gizmo_info_.axis_end_sy[ai]);
      draw_thick_line_2d(ox_i, oy_i, tx_i, ty_i, r, g, b, 245u, thick);
      if (opts.gizmo_mode == StudioGizmoMode::Scale) {
        draw_filled_rect_2d(tx_i, ty_i, 4, r, g, b, 250u);
      } else {
        // Arrowhead wings
        const float dx = gizmo_info_.axis_dir_x[ai];
        const float dy = gizmo_info_.axis_dir_y[ai];
        const float px = -dy;
        const float py = dx;
        const float back = 10.0f;
        const float wing = 5.0f;
        const int ax1 = static_cast<int>(gizmo_info_.axis_end_sx[ai] -
                                         dx * back + px * wing);
        const int ay1 = static_cast<int>(gizmo_info_.axis_end_sy[ai] -
                                         dy * back + py * wing);
        const int ax2 = static_cast<int>(gizmo_info_.axis_end_sx[ai] -
                                         dx * back - px * wing);
        const int ay2 = static_cast<int>(gizmo_info_.axis_end_sy[ai] -
                                         dy * back - py * wing);
        draw_thick_line_2d(tx_i, ty_i, ax1, ay1, r, g, b, 245u, thick);
        draw_thick_line_2d(tx_i, ty_i, ax2, ay2, r, g, b, 245u, thick);
      }
    }
    const bool uni_hi = (opts.active_axis == StudioGizmoAxis::Uniform ||
                         opts.hovered_axis == StudioGizmoAxis::Uniform);
    draw_filled_rect_2d(ox_i, oy_i, 4, uni_hi ? 255u : 230u,
                        uni_hi ? 235u : 235u, uni_hi ? 90u : 245u, 250u);
  }
}

int StudioRenderer::pick_part_at(int x, int y) const {
  const int w = static_cast<int>(width_);
  const int h = static_cast<int>(height_);
  if (x < 0 || x >= w || y < 0 || y >= h || pick_part_.empty())
    return -1;
  const int32_t direct =
      pick_part_[static_cast<size_t>(y) * static_cast<size_t>(w) +
                 static_cast<size_t>(x)];
  if (direct >= 0)
    return direct;
  for (int r = 1; r <= 3; ++r) {
    for (int dy = -r; dy <= r; ++dy) {
      for (int dx = -r; dx <= r; ++dx) {
        const int nx = x + dx;
        const int ny = y + dy;
        if (nx < 0 || nx >= w || ny < 0 || ny >= h)
          continue;
        const int32_t p =
            pick_part_[static_cast<size_t>(ny) * static_cast<size_t>(w) +
                       static_cast<size_t>(nx)];
        if (p >= 0)
          return p;
      }
    }
  }
  return -1;
}

StudioGizmoAxis StudioRenderer::hit_test_gizmo(float sx, float sy,
                                               float hit_radius) const {
  if (!gizmo_info_.visible)
    return StudioGizmoAxis::None;
  if (gizmo_info_.mode != StudioGizmoMode::Rotate) {
    if (std::hypot(sx - gizmo_info_.origin_sx, sy - gizmo_info_.origin_sy) <=
        hit_radius * 0.9f) {
      return StudioGizmoAxis::Uniform;
    }
  }
  float best_dist = hit_radius;
  StudioGizmoAxis best = StudioGizmoAxis::None;
  if (gizmo_info_.mode == StudioGizmoMode::Rotate) {
    for (int ai = 0; ai < 3; ++ai) {
      const auto &pts = gizmo_info_.ring_pts[ai];
      for (size_t s = 1; s < pts.size(); ++s) {
        const float d = point_to_segment_dist(sx, sy, pts[s - 1u].x,
                                              pts[s - 1u].y, pts[s].x,
                                              pts[s].y);
        if (d < best_dist) {
          best_dist = d;
          best = static_cast<StudioGizmoAxis>(ai + 1);
        }
      }
    }
  } else {
    for (int ai = 0; ai < 3; ++ai) {
      const float d = point_to_segment_dist(
          sx, sy, gizmo_info_.origin_sx, gizmo_info_.origin_sy,
          gizmo_info_.axis_end_sx[ai], gizmo_info_.axis_end_sy[ai]);
      if (d < best_dist) {
        best_dist = d;
        best = static_cast<StudioGizmoAxis>(ai + 1);
      }
    }
  }
  return best;
}

const uint8_t *StudioRenderer::render(const StudioScene &scene,
                                      const StudioCamera &cam,
                                      const StudioRenderOptions &opts) {
  width_ = std::max(64u, opts.width);
  height_ = std::max(64u, opts.height);
  const size_t px_count = static_cast<size_t>(width_) * height_;
  rgba_.resize(px_count * 4u);
  depth_.assign(px_count, 1.0f);
  pick_part_.assign(px_count, -1);

  const float fw = static_cast<float>(width_);
  const float fh = static_cast<float>(height_);
  for (uint32_t y = 0; y < height_; ++y) {
    const float ty = static_cast<float>(y) / fh;
    const float base_r = 0.09f - 0.05f * ty;
    const float base_g = 0.10f - 0.05f * ty;
    const float base_b = 0.14f - 0.07f * ty;
    for (uint32_t x = 0; x < width_; ++x) {
      const float dx = (static_cast<float>(x) / fw - 0.5f) * 2.0f;
      const float dy = (ty - 0.45f) * 2.0f;
      const float glow =
          std::max(0.0f, 1.0f - (dx * dx + dy * dy) * 0.65f) * 0.06f;
      const size_t idx = (static_cast<size_t>(y) * width_ + x) * 4u;
      rgba_[idx + 0u] = clamp_u8(base_r + glow);
      rgba_[idx + 1u] = clamp_u8(base_g + glow);
      rgba_[idx + 2u] = clamp_u8(base_b + glow * 1.4f);
      rgba_[idx + 3u] = 255u;
    }
  }

  const float yaw = cam.yaw_deg * kDeg2Rad;
  const float pitch = std::clamp(cam.pitch_deg, -80.0f, 80.0f) * kDeg2Rad;
  const float dist = std::clamp(cam.distance, 3.0f, 80.0f);
  const StudioVec3 target{cam.target_x, cam.target_y, cam.target_z};
  const StudioVec3 eye{
      target.x + dist * std::cos(pitch) * std::sin(yaw),
      target.y + dist * std::sin(pitch),
      target.z + dist * std::cos(pitch) * std::cos(yaw),
  };
  const StudioVec3 view_dir = vec3_normalize(eye - target);

  const StudioMat4 view = StudioMat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
  const StudioMat4 proj =
      StudioMat4::perspective(cam.fov_deg, fw / fh, 0.3f, 200.0f);
  const StudioMat4 vp = proj * view;

  if (opts.show_grid) {
    constexpr float kGridHalf = 8.0f;
    for (int g = -8; g <= 8; g += 2) {
      const float fg = static_cast<float>(g);
      const bool center = (g == 0);
      draw_line_3d(vp, {-kGridHalf, 0.0f, fg}, {kGridHalf, 0.0f, fg},
                   center ? 140u : 68u, center ? 70u : 74u,
                   center ? 80u : 88u, 150u, 0.0f, true);
      draw_line_3d(vp, {fg, 0.0f, -kGridHalf}, {fg, 0.0f, kGridHalf},
                   center ? 70u : 68u, center ? 110u : 74u,
                   center ? 160u : 88u, 150u, 0.0f, true);
    }
  }

  const StudioVec3 key_dir = vec3_normalize({0.55f, 0.80f, 0.65f});
  const StudioVec3 fill_dir = vec3_normalize({-0.65f, 0.35f, 0.35f});

  for (size_t pi = 0; pi < scene.parts.size(); ++pi) {
    const StudioSubmesh &part = scene.parts[pi];
    if (!part.visible)
      continue;
    if (opts.solo_part_index >= 0 &&
        static_cast<int>(pi) != opts.solo_part_index)
      continue;
    if (part.verts.empty() || part.indices.size() < 3u)
      continue;

    const bool is_selected = (static_cast<int>(pi) == opts.selected_part_index);
    const bool is_hovered = (static_cast<int>(pi) == opts.hovered_part_index);

    float base_r = part.color_r;
    float base_g = part.color_g;
    float base_b = part.color_b;
    if (part.tint_mode == StudioTintMode::InkColor) {
      base_r = opts.ink_r;
      base_g = opts.ink_g;
      base_b = opts.ink_b;
    } else if (part.tint_mode == StudioTintMode::SkinColor) {
      base_r = opts.skin_r;
      base_g = opts.skin_g;
      base_b = opts.skin_b;
    } else if (part.tint_mode == StudioTintMode::EyeColor) {
      base_r = opts.eye_r;
      base_g = opts.eye_g;
      base_b = opts.eye_b;
    }

    const StudioMat4 model = studio_transform_matrix(part.transform, part.pivot);
    const StudioMat4 mvp = vp * model;

    proj_cache_.resize(part.verts.size());
    for (size_t vi = 0; vi < part.verts.size(); ++vi) {
      const StudioVertex &sv = part.verts[vi];
      const StudioVec3 wp = model.transform_point({sv.x, sv.y, sv.z});
      const StudioVec3 wn =
          vec3_normalize(model.transform_dir({sv.nx, sv.ny, sv.nz}));
      float cx = 0, cy = 0, cz = 0, cw = 0;
      mvp.project_point({sv.x, sv.y, sv.z}, cx, cy, cz, cw);
      ProjectedVert pv{};
      pv.wx = wp.x;
      pv.wy = wp.y;
      pv.wz = wp.z;
      pv.nx = wn.x;
      pv.ny = wn.y;
      pv.nz = wn.z;
      if (cw > 0.1f) {
        const float inv_w = 1.0f / cw;
        pv.sx = (cx * inv_w * 0.5f + 0.5f) * fw;
        pv.sy = (0.5f - cy * inv_w * 0.5f) * fh;
        pv.ndc_z = (cz * inv_w) * 0.5f + 0.5f;
        pv.inv_w = inv_w;
        pv.valid = (pv.ndc_z >= 0.0f && pv.ndc_z <= 1.0f);
      }
      proj_cache_[vi] = pv;
    }

    const bool wire_only = (opts.shading == StudioShadingMode::Wireframe);
    const int iw = static_cast<int>(width_);
    const int ih = static_cast<int>(height_);

    for (size_t k = 0; k + 2u < part.indices.size(); k += 3u) {
      const uint32_t i0 = part.indices[k];
      const uint32_t i1 = part.indices[k + 1u];
      const uint32_t i2 = part.indices[k + 2u];
      if (i0 >= proj_cache_.size() || i1 >= proj_cache_.size() ||
          i2 >= proj_cache_.size())
        continue;
      const ProjectedVert &v0 = proj_cache_[i0];
      const ProjectedVert &v1 = proj_cache_[i1];
      const ProjectedVert &v2 = proj_cache_[i2];
      if (!v0.valid || !v1.valid || !v2.valid)
        continue;

      const float area = edge_fn(v0.sx, v0.sy, v1.sx, v1.sy, v2.sx, v2.sy);
      if (area >= -0.05f)
        continue;
      const float inv_area = 1.0f / area;

      const int min_x = std::max(
          0, static_cast<int>(std::floor(std::min({v0.sx, v1.sx, v2.sx}))));
      const int max_x = std::min(
          iw - 1, static_cast<int>(std::ceil(std::max({v0.sx, v1.sx, v2.sx}))));
      const int min_y = std::max(
          0, static_cast<int>(std::floor(std::min({v0.sy, v1.sy, v2.sy}))));
      const int max_y = std::min(
          ih - 1, static_cast<int>(std::ceil(std::max({v0.sy, v1.sy, v2.sy}))));
      if (min_x > max_x || min_y > max_y)
        continue;

      for (int y = min_y; y <= max_y; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        for (int x = min_x; x <= max_x; ++x) {
          const float px = static_cast<float>(x) + 0.5f;
          const float w0 =
              edge_fn(v1.sx, v1.sy, v2.sx, v2.sy, px, py) * inv_area;
          const float w1 =
              edge_fn(v2.sx, v2.sy, v0.sx, v0.sy, px, py) * inv_area;
          const float w2 = 1.0f - w0 - w1;
          if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
            continue;

          const float z = w0 * v0.ndc_z + w1 * v1.ndc_z + w2 * v2.ndc_z;
          const size_t pidx = static_cast<size_t>(y) * width_ + x;
          if (z >= depth_[pidx])
            continue;
          depth_[pidx] = z;
          pick_part_[pidx] = static_cast<int32_t>(pi);

          uint8_t *dst = rgba_.data() + pidx * 4u;
          if (wire_only) {
            dst[0] = static_cast<uint8_t>(base_r * 38.0f + (is_selected ? 25 : 8));
            dst[1] = static_cast<uint8_t>(base_g * 38.0f + (is_selected ? 45 : 10));
            dst[2] = static_cast<uint8_t>(base_b * 38.0f + (is_selected ? 60 : 14));
            dst[3] = 255u;
            continue;
          }

          const StudioVec3 n = vec3_normalize({
              w0 * v0.nx + w1 * v1.nx + w2 * v2.nx,
              w0 * v0.ny + w1 * v1.ny + w2 * v2.ny,
              w0 * v0.nz + w1 * v1.nz + w2 * v2.nz,
          });
          const float ndl = std::max(0.0f, vec3_dot(n, key_dir));
          const float fill = std::max(0.0f, vec3_dot(n, fill_dir));
          const float rim_val = std::max(0.0f, 1.0f - std::max(0.0f, vec3_dot(n, view_dir)));
          const float rim = std::pow(rim_val, 2.6f);

          float light = 0.0f;
          float spec = 0.0f;
          if (opts.shading == StudioShadingMode::Toon) {
            const float band =
                (ndl > 0.36f) ? 1.00f : (ndl > 0.12f ? 0.66f : 0.42f);
            light = band + fill * 0.16f + rim * 0.28f;
            if (part.slot == StudioPartSlot::Hair ||
                part.slot == StudioPartSlot::Eyes) {
              const StudioVec3 half_v = vec3_normalize(key_dir + view_dir);
              const float ndh = std::max(0.0f, vec3_dot(n, half_v));
              if (ndh > 0.88f)
                spec = 0.25f;
            }
          } else {
            light = 0.28f + ndl * 0.72f + fill * 0.22f + rim * 0.18f;
          }

          float out_r = base_r * light + spec;
          float out_g = base_g * light + spec;
          float out_b = base_b * light + spec;
          if (is_selected && rim_val > 0.46f) {
            const float sel_mix = std::min(0.85f, (rim_val - 0.46f) * 1.8f);
            out_r = out_r * (1.0f - sel_mix) + 0.35f * sel_mix;
            out_g = out_g * (1.0f - sel_mix) + 0.92f * sel_mix;
            out_b = out_b * (1.0f - sel_mix) + 1.00f * sel_mix;
          } else if (is_hovered && rim_val > 0.55f) {
            out_r += 0.12f;
            out_g += 0.12f;
            out_b += 0.14f;
          }

          dst[0] = clamp_u8(std::min(1.0f, out_r));
          dst[1] = clamp_u8(std::min(1.0f, out_g));
          dst[2] = clamp_u8(std::min(1.0f, out_b));
          dst[3] = 255u;
        }
      }

      if (wire_only || opts.show_wire_overlay) {
        const uint8_t wr = is_selected ? 100u : (wire_only ? clamp_u8(base_r * 0.85f + 0.15f) : 230u);
        const uint8_t wg = is_selected ? 235u : (wire_only ? clamp_u8(base_g * 0.85f + 0.15f) : 240u);
        const uint8_t wb = is_selected ? 255u : (wire_only ? clamp_u8(base_b * 0.85f + 0.15f) : 255u);
        const uint8_t wa = wire_only ? 230u : 110u;
        const float zb = -0.0005f;
        draw_line_2d(static_cast<int>(v0.sx), static_cast<int>(v0.sy),
                     v0.ndc_z + zb, static_cast<int>(v1.sx),
                     static_cast<int>(v1.sy), v1.ndc_z + zb, wr, wg, wb, wa,
                     true);
        draw_line_2d(static_cast<int>(v1.sx), static_cast<int>(v1.sy),
                     v1.ndc_z + zb, static_cast<int>(v2.sx),
                     static_cast<int>(v2.sy), v2.ndc_z + zb, wr, wg, wb, wa,
                     true);
        draw_line_2d(static_cast<int>(v2.sx), static_cast<int>(v2.sy),
                     v2.ndc_z + zb, static_cast<int>(v0.sx),
                     static_cast<int>(v0.sy), v0.ndc_z + zb, wr, wg, wb, wa,
                     true);
      }
    }
  }

  render_gizmo(scene, cam, vp, opts);
  return rgba_.data();
}

} // namespace char_customizer
