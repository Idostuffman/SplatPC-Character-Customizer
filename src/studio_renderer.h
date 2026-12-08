#pragma once

#include "studio_mesh.h"

#include <cstdint>
#include <vector>

namespace char_customizer {

enum class StudioShadingMode : int {
  Toon = 0,
  Smooth = 1,
  Wireframe = 2,
};

enum class StudioGizmoMode : int {
  Translate = 0,
  Rotate = 1,
  Scale = 2,
};

enum class StudioGizmoAxis : int {
  None = 0,
  X = 1,
  Y = 2,
  Z = 3,
  Uniform = 4,
};

struct GizmoScreenInfo {
  bool visible = false;
  StudioGizmoMode mode = StudioGizmoMode::Translate;
  StudioVec3 world_origin{};
  float origin_sx = 0.0f;
  float origin_sy = 0.0f;
  float axis_end_sx[3]{};
  float axis_end_sy[3]{};
  float axis_dir_x[3]{};
  float axis_dir_y[3]{};
  float pixels_per_unit = 20.0f;
  std::vector<StudioVec2> ring_pts[3];
};

struct StudioCamera {
  float yaw_deg = 18.0f;
  float pitch_deg = 8.0f;
  float distance = 22.0f;
  float target_x = 0.0f;
  float target_y = 7.2f;
  float target_z = 0.0f;
  float fov_deg = 38.0f;

  void set_front() {
    yaw_deg = 0.0f;
    pitch_deg = 6.0f;
    distance = 22.0f;
    target_x = 0.0f;
    target_y = 7.2f;
    target_z = 0.0f;
  }
  void set_back() {
    yaw_deg = 180.0f;
    pitch_deg = 6.0f;
    distance = 22.0f;
    target_x = 0.0f;
    target_y = 7.2f;
    target_z = 0.0f;
  }
  void set_side() {
    yaw_deg = 90.0f;
    pitch_deg = 6.0f;
    distance = 22.0f;
    target_x = 0.0f;
    target_y = 7.2f;
    target_z = 0.0f;
  }
  void set_head_closeup() {
    yaw_deg = 14.0f;
    pitch_deg = 6.0f;
    distance = 11.5f;
    target_x = 0.0f;
    target_y = 11.2f;
    target_z = 0.0f;
  }
  void reset() {
    yaw_deg = 18.0f;
    pitch_deg = 8.0f;
    distance = 22.0f;
    target_x = 0.0f;
    target_y = 7.2f;
    target_z = 0.0f;
    fov_deg = 38.0f;
  }
};

struct StudioRenderOptions {
  uint32_t width = 360u;
  uint32_t height = 420u;
  StudioShadingMode shading = StudioShadingMode::Toon;
  bool show_grid = true;
  bool show_wire_overlay = false;
  int solo_part_index = -1;
  int selected_part_index = -1;
  int hovered_part_index = -1;
  StudioGizmoMode gizmo_mode = StudioGizmoMode::Translate;
  StudioGizmoAxis hovered_axis = StudioGizmoAxis::None;
  StudioGizmoAxis active_axis = StudioGizmoAxis::None;
  bool show_gizmo = true;
  float ink_r = 0.85f;
  float ink_g = 0.22f;
  float ink_b = 0.51f;
  float skin_r = 0.93f;
  float skin_g = 0.77f;
  float skin_b = 0.65f;
  float eye_r = 0.48f;
  float eye_g = 0.27f;
  float eye_b = 0.14f;
};

class StudioRenderer {
public:
  const uint8_t *render(const StudioScene &scene, const StudioCamera &cam,
                        const StudioRenderOptions &opts);
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  const std::vector<uint8_t> &rgba_buffer() const { return rgba_; }

  int pick_part_at(int x, int y) const;
  StudioGizmoAxis hit_test_gizmo(float sx, float sy,
                                 float hit_radius = 13.0f) const;
  const GizmoScreenInfo &gizmo_info() const { return gizmo_info_; }

private:
  void draw_line_3d(const StudioMat4 &vp, const StudioVec3 &a,
                    const StudioVec3 &b, uint8_t r, uint8_t g, uint8_t bl,
                    uint8_t al, float z_bias = 0.0f, bool test_depth = true);
  void draw_thick_line_2d(int x0, int y0, int x1, int y1, uint8_t r, uint8_t g,
                          uint8_t b, uint8_t a, int thickness = 2);
  void draw_filled_rect_2d(int cx, int cy, int half_sz, uint8_t r, uint8_t g,
                           uint8_t b, uint8_t a);
  void draw_line_2d(int x0, int y0, float z0, int x1, int y1, float z1,
                    uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                    bool test_depth);
  void render_gizmo(const StudioScene &scene, const StudioCamera &cam,
                    const StudioMat4 &vp, const StudioRenderOptions &opts);

  uint32_t width_ = 0u;
  uint32_t height_ = 0u;
  std::vector<uint8_t> rgba_;
  std::vector<float> depth_;
  std::vector<int32_t> pick_part_;
  GizmoScreenInfo gizmo_info_{};

  struct ProjectedVert {
    float sx = 0.0f, sy = 0.0f, ndc_z = 1.0f, inv_w = 1.0f;
    float nx = 0.0f, ny = 1.0f, nz = 0.0f;
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
    bool valid = false;
  };
  std::vector<ProjectedVert> proj_cache_;
};

} // namespace char_customizer
