#include "studio_ui.h"

#include "appearance_registry.h"
#include "customizer_hooks.h"
#include "studio_library.h"
#include "studio_mesh.h"
#include "studio_renderer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace char_customizer {

namespace {

enum class StudioTab : int {
  Character = 0,
  SceneAndGear = 1,
  ModelEditor = 2,
  ImportAndLibrary = 3,
  PresetsAndOptions = 4,
};

struct SwatchSlot {
  uint64_t epoch = 0u;
  uint32_t rgb_key = 0xFFFFFFFFu;
  uint64_t tex_id = 0u;
};

struct StudioUiState {
  StudioTab active_tab = StudioTab::Character;
  int hair_cat_filter = 0; // 0=All, 1=S1, 2=S2, 3=S3, 4=Custom
  int gear_slot_filter = 0; // 0=Headgear, 1=Clothes, 2=Shoes
  char gear_search[64] = "";

  // 3D Viewer & Camera state
  StudioCamera camera{};
  StudioShadingMode shading = StudioShadingMode::Toon;
  bool show_grid = true;
  bool show_wire_overlay = false;
  bool show_gizmo = true;
  bool turntable = false;
  int solo_part_index = -1;
  double last_time_s = 0.0;

  // Interactive 3D Selection & Gizmo state
  int selected_part_index = -1;
  int hovered_part_index = -1;
  StudioGizmoMode gizmo_mode = StudioGizmoMode::Translate;
  StudioGizmoAxis locked_axis = StudioGizmoAxis::None; // None = Auto hit-test
  StudioGizmoAxis hovered_axis = StudioGizmoAxis::None;
  StudioGizmoAxis active_axis = StudioGizmoAxis::None;

  // Viewport texture & screen-rect tracking
  uint64_t view_tex_id = 0u;
  uint64_t view_tex_epoch = 0u;
  uint32_t view_w = 340u;
  uint32_t view_h = 390u;
  float vp_x0 = 0.0f;
  float vp_y0 = 0.0f;
  bool vp_rect_valid = false;
  bool scene_dirty = true;
  bool render_dirty = true;

  // Mouse interaction state
  bool lmb_was_down = false;
  bool lmb_dragging_gizmo = false;
  bool rmb_dragging = false;
  bool mmb_dragging = false;
  bool ctrl_z_was_down = false;
  bool ctrl_y_was_down = false;
  int last_mouse_x = 0;
  int last_mouse_y = 0;
  float last_imgui_mx = 0.0f;
  float last_imgui_my = 0.0f;
  StudioSnapshot pre_drag_snapshot{};

  // Cached scene, renderer & history
  StudioScene scene{};
  StudioRenderer renderer{};
  StudioHistory history{};
  std::string base_scene_key;

  // Gear catalog cache
  bool gear_scanned = false;
  std::vector<GearCatalogEntry> gear_catalog;

  // Import & Library state
  char import_path[512] = "";
  char import_name[128] = "";
  int import_slot_idx = 1; // 0=Body, 1=Hair, 2=Headgear, 3=Clothes, 4=Shoes, 5=Accessory
  int import_game_idx = 3; // 0=S1, 1=S2, 2=S3, 3=Custom
  bool has_preview_mesh = false;
  StudioSubmesh preview_mesh{};
  ModelCompatibilityReport preview_report{};

  // Presets & Library cache
  bool presets_loaded = false;
  std::vector<CharacterPreset> presets;
  bool library_loaded = false;
  std::vector<LibraryAsset> library_assets;
  char preset_name[128] = "";

  // Non-blocking native file dialog
  AsyncFileDialog file_dialog{};
  AsyncFileDialog::Mode pending_dialog_mode = AsyncFileDialog::Mode::OpenModel;
  CharacterPreset pending_export_preset{};

  // Status banner
  std::string status_banner;
  bool status_is_warning = false;
};

StudioUiState &ui_state() {
  static StudioUiState s;
  return s;
}

template <typename T, typename Pred>
size_t find_index_or_zero(const std::vector<T> &items, Pred pred) {
  for (size_t i = 0; i < items.size(); ++i) {
    if (pred(items[i]))
      return i;
  }
  return 0u;
}

bool choice_button(const SplatModUi *ui, const SplatModUiEx *ex,
                   const char *label, bool active, float w = 0.0f) {
  if (!active) {
    return ex ? ex->button_ex(ui->user, label, w, 24.0f)
              : ui->button(ui->user, label, w);
  }
  if (ex) {
    ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, 0.22f, 0.56f, 0.96f,
                         0.92f);
    ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED, 0.30f, 0.64f,
                         1.00f, 1.00f);
    ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_ACTIVE, 0.16f, 0.46f,
                         0.86f, 1.00f);
    const bool clicked = ex->button_ex(ui->user, label, w, 24.0f);
    ex->pop_style_color(ui->user, 3);
    return clicked;
  }
  const std::string marked = std::string("[") + label + "]";
  return ui->button(ui->user, marked.c_str(), w);
}

void begin_row(const SplatModUi *ui, const SplatModUiEx *ex, const char *label,
               float col_x) {
  ui->text(ui->user, label);
  ui->same_line(ui->user);
  if (ex)
    ex->set_cursor_x(ui->user, col_x);
}

void draw_swatch(const SplatModUi *ui, const SplatModUiEx *ex, size_t slot_idx,
                 float r, float g, float b) {
  static std::array<SwatchSlot, 4> s_swatches{};
  if (!ex || slot_idx >= s_swatches.size())
    return;
  ui->same_line(ui->user);

  auto to_u8 = [](float v) -> uint8_t {
    return static_cast<uint8_t>(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f));
  };
  const uint8_t cr = to_u8(r);
  const uint8_t cg = to_u8(g);
  const uint8_t cb = to_u8(b);
  const uint32_t rgb_key = (static_cast<uint32_t>(cr) << 16u) |
                           (static_cast<uint32_t>(cg) << 8u) |
                           static_cast<uint32_t>(cb);

  if (ex->create_rgba_texture && ex->image_rounded) {
    SwatchSlot &sw = s_swatches[slot_idx];
    const uint64_t cur_epoch =
        ex->texture_epoch ? ex->texture_epoch(ui->user) : 0u;
    if (sw.tex_id == 0u || sw.epoch != cur_epoch || sw.rgb_key != rgb_key) {
      if (sw.tex_id != 0u && sw.epoch == cur_epoch && ex->destroy_texture) {
        ex->destroy_texture(ui->user, sw.tex_id);
      }
      sw.tex_id = 0u;
      uint8_t rgba[4u * 4u * 4u];
      for (size_t i = 0u; i < 16u; ++i) {
        rgba[i * 4u + 0u] = cr;
        rgba[i * 4u + 1u] = cg;
        rgba[i * 4u + 2u] = cb;
        rgba[i * 4u + 3u] = 255u;
      }
      sw.tex_id = ex->create_rgba_texture(ui->user, rgba, 4u, 4u);
      sw.epoch = cur_epoch;
      sw.rgb_key = rgb_key;
    }
    if (sw.tex_id != 0u) {
      ex->image_rounded(ui->user, sw.tex_id, 18.0f, 18.0f, 3.0f, 0.85f, 0.85f,
                        0.90f, 0.45f);
      return;
    }
  }
}

StudioPartSlot import_idx_to_slot(int idx) {
  switch (idx) {
  case 0:
    return StudioPartSlot::Body;
  case 1:
    return StudioPartSlot::Hair;
  case 2:
    return StudioPartSlot::Headgear;
  case 3:
    return StudioPartSlot::Clothes;
  case 4:
    return StudioPartSlot::Shoes;
  default:
    return StudioPartSlot::Accessory;
  }
}

const char *import_game_tag(int idx) {
  switch (idx) {
  case 0:
    return "Splatoon 1";
  case 1:
    return "Splatoon 2";
  case 2:
    return "Splatoon 3";
  default:
    return "Custom";
  }
}

StudioSnapshot capture_snapshot(const CustomizerConfig &cfg,
                                const StudioUiState &st,
                                const std::string &label) {
  StudioSnapshot snap{};
  snap.config = cfg;
  snap.parts = st.scene.parts;
  snap.selected_part_index = st.selected_part_index;
  snap.label = label;
  return snap;
}

void restore_snapshot(AppearanceRegistry &reg, CustomizerConfig &cfg,
                      StudioUiState &st, const StudioSnapshot &snap) {
  cfg = snap.config;
  st.scene.parts = snap.parts;
  st.selected_part_index = snap.selected_part_index;
  if (st.selected_part_index >= static_cast<int>(st.scene.parts.size())) {
    st.selected_part_index =
        st.scene.parts.empty() ? -1 : static_cast<int>(st.scene.parts.size()) - 1;
  }
  reg.set_config(cfg);
  reg.save_config();
  st.render_dirty = true;
}

void push_undo(const CustomizerConfig &cfg, StudioUiState &st,
               const std::string &label) {
  st.history.push(capture_snapshot(cfg, st, label));
}

void perform_undo(AppearanceRegistry &reg, CustomizerConfig &cfg,
                  StudioUiState &st) {
  StudioSnapshot prev{};
  if (st.history.undo(capture_snapshot(cfg, st, "current"), prev)) {
    restore_snapshot(reg, cfg, st, prev);
    st.status_banner = "Undid: " + prev.label;
    st.status_is_warning = false;
  }
}

void perform_redo(AppearanceRegistry &reg, CustomizerConfig &cfg,
                  StudioUiState &st) {
  StudioSnapshot next{};
  if (st.history.redo(capture_snapshot(cfg, st, "current"), next)) {
    restore_snapshot(reg, cfg, st, next);
    st.status_banner = "Redid action.";
    st.status_is_warning = false;
  }
}

std::string make_base_scene_key(const CustomizerConfig &cfg) {
  return std::to_string(static_cast<int>(cfg.body_model)) + "|" +
         cfg.hairstyle_id + "|" + (cfg.show_hair ? "1" : "0") + "|" +
         (cfg.hide_headgear ? "1" : "0") + "|" + cfg.preview_headgear_szs +
         "|" + cfg.preview_clothes_szs + "|" + cfg.preview_shoes_szs;
}

void rebuild_base_scene_preserving_custom(const AppearanceRegistry &reg,
                                          const CustomizerConfig &cfg,
                                          StudioUiState &st) {
  // Preserve any custom-added parts in the scene
  std::vector<StudioSubmesh> custom_parts;
  for (auto &p : st.scene.parts) {
    if (p.is_custom_added)
      custom_parts.push_back(std::move(p));
  }
  st.scene.parts.clear();

  const ResolvedAppearance res = reg.resolve(cfg);
  const std::string pack_path = reg.player_pack_path();
  std::vector<StudioSubmesh> char_meshes;
  if (!pack_path.empty()) {
    load_player_pack_character_meshes(
        pack_path, res.local.body_model, res.local.hairstyle,
        cfg.hair_transform_override, cfg.show_hair, char_meshes, nullptr);
  }
  for (auto &m : char_meshes)
    st.scene.parts.push_back(std::move(m));

  auto append_gear_szs = [&](const std::string &szs, StudioPartSlot slot,
                             bool force_hidden) {
    if (szs.empty() || force_hidden)
      return;
    std::vector<StudioSubmesh> gm;
    if (load_mesh_bfres_szs(szs, slot, gm, nullptr)) {
      for (auto &m : gm) {
        m.slot = slot;
        st.scene.parts.push_back(std::move(m));
      }
    }
  };
  append_gear_szs(cfg.preview_headgear_szs, StudioPartSlot::Headgear,
                  cfg.hide_headgear);
  append_gear_szs(cfg.preview_clothes_szs, StudioPartSlot::Clothes, false);
  append_gear_szs(cfg.preview_shoes_szs, StudioPartSlot::Shoes, false);

  for (auto &cp : custom_parts)
    st.scene.parts.push_back(std::move(cp));

  if (st.selected_part_index >= static_cast<int>(st.scene.parts.size()))
    st.selected_part_index = -1;
  if (st.selected_part_index < 0) {
    for (size_t i = 0; i < st.scene.parts.size(); ++i) {
      if (st.scene.parts[i].slot == StudioPartSlot::Hair) {
        st.selected_part_index = static_cast<int>(i);
        break;
      }
    }
  }

  st.base_scene_key = make_base_scene_key(cfg);
  st.scene_dirty = false;
  st.render_dirty = true;
}

StudioSubmesh *selected_part_ptr(StudioUiState &st) {
  if (st.selected_part_index < 0 ||
      static_cast<size_t>(st.selected_part_index) >= st.scene.parts.size()) {
    return nullptr;
  }
  return &st.scene.parts[st.selected_part_index];
}

void sync_if_hair_part(const StudioSubmesh &part, CustomizerConfig &cfg,
                       AppearanceRegistry &reg) {
  if (part.slot == StudioPartSlot::Hair && !part.is_custom_added) {
    cfg.hair_transform_override = studio_to_hair_param_transform(part.transform);
    reg.set_config(cfg);
    reg.save_config();
  }
}

bool get_imgui_mouse_pos(const SplatModUi *ui, const SplatModUiEx *ex,
                         float &out_x, float &out_y) {
#ifdef _WIN32
  POINT pt{};
  if (!GetCursorPos(&pt))
    return false;
  HWND hwnd = GetForegroundWindow();
  if (!hwnd)
    return false;
  RECT rc{};
  if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0)
    return false;
  if (!ScreenToClient(hwnd, &pt))
    return false;
  float vp_w = static_cast<float>(rc.right);
  float vp_h = static_cast<float>(rc.bottom);
  if (ex && ex->get_viewport_size) {
    ex->get_viewport_size(ui->user, &vp_w, &vp_h);
  }
  out_x = static_cast<float>(pt.x) * (vp_w / static_cast<float>(rc.right));
  out_y = static_cast<float>(pt.y) * (vp_h / static_cast<float>(rc.bottom));
  return true;
#else
  (void)ui;
  (void)ex;
  (void)out_x;
  (void)out_y;
  return false;
#endif
}

void handle_viewport_interaction(const SplatModUi *ui, const SplatModUiEx *ex,
                                 AppearanceRegistry &reg,
                                 CustomizerConfig &cfg, StudioUiState &st) {
#ifdef _WIN32
  // Keyboard shortcuts Ctrl+Z / Ctrl+Y
  const bool ctrl_down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool z_down = ctrl_down && ((GetAsyncKeyState('Z') & 0x8000) != 0);
  const bool y_down = ctrl_down && ((GetAsyncKeyState('Y') & 0x8000) != 0);
  if (z_down && !st.ctrl_z_was_down)
    perform_undo(reg, cfg, st);
  if (y_down && !st.ctrl_y_was_down)
    perform_redo(reg, cfg, st);
  st.ctrl_z_was_down = z_down;
  st.ctrl_y_was_down = y_down;

  float mx = 0.0f, my = 0.0f;
  if (!get_imgui_mouse_pos(ui, ex, mx, my))
    return;

  const float vx = mx - st.vp_x0;
  const float vy = my - st.vp_y0;
  const bool inside_vp =
      st.vp_rect_valid && vx >= 0.0f && vy >= 0.0f &&
      vx < static_cast<float>(st.view_w) &&
      vy < static_cast<float>(st.view_h);

  // Orbit (Right Mouse) and Pan (Middle Mouse)
  const bool rmb_down = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
  const bool mmb_down = (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
  POINT raw_pt{};
  GetCursorPos(&raw_pt);

  if (rmb_down && (inside_vp || st.rmb_dragging)) {
    if (!st.rmb_dragging) {
      st.rmb_dragging = true;
      st.last_mouse_x = raw_pt.x;
      st.last_mouse_y = raw_pt.y;
    } else {
      const int dx = raw_pt.x - st.last_mouse_x;
      const int dy = raw_pt.y - st.last_mouse_y;
      if (dx != 0 || dy != 0) {
        st.camera.yaw_deg += static_cast<float>(dx) * 0.65f;
        st.camera.pitch_deg =
            std::clamp(st.camera.pitch_deg + static_cast<float>(dy) * 0.45f,
                       -75.0f, 75.0f);
        st.last_mouse_x = raw_pt.x;
        st.last_mouse_y = raw_pt.y;
        st.turntable = false;
        st.render_dirty = true;
      }
    }
  } else {
    st.rmb_dragging = false;
  }

  if (mmb_down && (inside_vp || st.mmb_dragging)) {
    if (!st.mmb_dragging) {
      st.mmb_dragging = true;
      st.last_mouse_x = raw_pt.x;
      st.last_mouse_y = raw_pt.y;
    } else {
      const int dx = raw_pt.x - st.last_mouse_x;
      const int dy = raw_pt.y - st.last_mouse_y;
      if (dx != 0 || dy != 0) {
        const float yaw_r = st.camera.yaw_deg * (3.14159265f / 180.0f);
        const float pan_s = st.camera.distance * 0.002f;
        st.camera.target_x -= std::cos(yaw_r) * static_cast<float>(dx) * pan_s;
        st.camera.target_z += std::sin(yaw_r) * static_cast<float>(dx) * pan_s;
        st.camera.target_y += static_cast<float>(dy) * pan_s;
        st.last_mouse_x = raw_pt.x;
        st.last_mouse_y = raw_pt.y;
        st.render_dirty = true;
      }
    }
  } else {
    st.mmb_dragging = false;
  }

  // Hover highlight inside viewport
  if (inside_vp && !st.lmb_dragging_gizmo) {
    const StudioGizmoAxis ha =
        (st.locked_axis != StudioGizmoAxis::None &&
         st.renderer.gizmo_info().visible)
            ? st.locked_axis
            : st.renderer.hit_test_gizmo(vx, vy, 14.0f);
    if (ha != st.hovered_axis) {
      st.hovered_axis = ha;
      st.render_dirty = true;
    }
    const int hp = (ha == StudioGizmoAxis::None)
                       ? st.renderer.pick_part_at(static_cast<int>(vx),
                                                  static_cast<int>(vy))
                       : -1;
    if (hp != st.hovered_part_index) {
      st.hovered_part_index = hp;
      st.render_dirty = true;
    }
  } else if (!inside_vp && !st.lmb_dragging_gizmo) {
    if (st.hovered_axis != StudioGizmoAxis::None ||
        st.hovered_part_index != -1) {
      st.hovered_axis = StudioGizmoAxis::None;
      st.hovered_part_index = -1;
      st.render_dirty = true;
    }
  }

  // Left Mouse Down/Drag/Up for Gizmo Manipulation & 3D Part Picking
  const bool lmb_down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
  if (lmb_down && !st.lmb_was_down && inside_vp) {
    StudioGizmoAxis hit_ax = st.renderer.hit_test_gizmo(vx, vy, 15.0f);
    if (hit_ax == StudioGizmoAxis::None &&
        st.locked_axis != StudioGizmoAxis::None &&
        st.renderer.gizmo_info().visible) {
      hit_ax = st.locked_axis;
    }
    if (hit_ax != StudioGizmoAxis::None && selected_part_ptr(st) != nullptr) {
      st.lmb_dragging_gizmo = true;
      st.active_axis = hit_ax;
      st.last_imgui_mx = mx;
      st.last_imgui_my = my;
      st.pre_drag_snapshot =
          capture_snapshot(cfg, st, "3D Gizmo Edit");
      st.render_dirty = true;
    } else {
      const int picked = st.renderer.pick_part_at(static_cast<int>(vx),
                                                  static_cast<int>(vy));
      if (picked != st.selected_part_index) {
        st.selected_part_index = picked;
        st.render_dirty = true;
        if (picked >= 0 &&
            static_cast<size_t>(picked) < st.scene.parts.size()) {
          st.status_banner =
              "Selected: " + st.scene.parts[picked].name;
          st.status_is_warning = false;
        }
      }
    }
  } else if (lmb_down && st.lmb_dragging_gizmo) {
    const float dx = mx - st.last_imgui_mx;
    const float dy = my - st.last_imgui_my;
    st.last_imgui_mx = mx;
    st.last_imgui_my = my;
    StudioSubmesh *part = selected_part_ptr(st);
    if (part && (dx != 0.0f || dy != 0.0f)) {
      const GizmoScreenInfo &gi = st.renderer.gizmo_info();
      const float ppu = std::max(4.0f, gi.pixels_per_unit);
      int ax_i = 0;
      if (st.active_axis == StudioGizmoAxis::Y)
        ax_i = 1;
      else if (st.active_axis == StudioGizmoAxis::Z)
        ax_i = 2;

      const float proj = (st.active_axis == StudioGizmoAxis::Uniform)
                             ? (dx - dy)
                             : (dx * gi.axis_dir_x[ax_i] +
                                dy * gi.axis_dir_y[ax_i]);

      if (st.gizmo_mode == StudioGizmoMode::Translate) {
        if (st.active_axis == StudioGizmoAxis::Uniform) {
          const float yaw_r = st.camera.yaw_deg * (3.14159265f / 180.0f);
          part->transform.pos_x += std::cos(yaw_r) * (dx / ppu);
          part->transform.pos_z -= std::sin(yaw_r) * (dx / ppu);
          part->transform.pos_y -= (dy / ppu);
        } else {
          const float delta = proj / ppu;
          if (ax_i == 0)
            part->transform.pos_x += delta;
          else if (ax_i == 1)
            part->transform.pos_y += delta;
          else
            part->transform.pos_z += delta;
        }
      } else if (st.gizmo_mode == StudioGizmoMode::Rotate) {
        const float deg = (dx - dy) * 0.75f;
        if (ax_i == 0)
          part->transform.rot_x += deg;
        else if (ax_i == 1)
          part->transform.rot_y += deg;
        else
          part->transform.rot_z += deg;
      } else if (st.gizmo_mode == StudioGizmoMode::Scale) {
        const float sdelta = proj / std::max(25.0f, ppu * 1.4f);
        if (st.active_axis == StudioGizmoAxis::Uniform) {
          const float factor = std::clamp(1.0f + sdelta, 0.2f, 3.0f);
          part->transform.scale_x =
              std::clamp(part->transform.scale_x * factor, 0.05f, 5.0f);
          part->transform.scale_y =
              std::clamp(part->transform.scale_y * factor, 0.05f, 5.0f);
          part->transform.scale_z =
              std::clamp(part->transform.scale_z * factor, 0.05f, 5.0f);
        } else {
          if (ax_i == 0)
            part->transform.scale_x =
                std::clamp(part->transform.scale_x + sdelta, 0.05f, 5.0f);
          else if (ax_i == 1)
            part->transform.scale_y =
                std::clamp(part->transform.scale_y + sdelta, 0.05f, 5.0f);
          else
            part->transform.scale_z =
                std::clamp(part->transform.scale_z + sdelta, 0.05f, 5.0f);
        }
      }
      sync_if_hair_part(*part, cfg, reg);
      st.render_dirty = true;
    }
  } else if (!lmb_down && st.lmb_dragging_gizmo) {
    st.lmb_dragging_gizmo = false;
    st.active_axis = StudioGizmoAxis::None;
    st.history.push(st.pre_drag_snapshot);
    st.render_dirty = true;
  }
  st.lmb_was_down = lmb_down;
#else
  (void)ui;
  (void)ex;
  (void)reg;
  (void)cfg;
  (void)st;
#endif
}

void render_viewer_panel(const SplatModUi *ui, const SplatModUiEx *ex,
                         AppearanceRegistry &reg, CustomizerConfig &cfg,
                         const CustomizerRuntimeStats &stats,
                         StudioUiState &st, float panel_w) {
  const double now_s = (ex && ex->get_time) ? ex->get_time(ui->user) : 0.0;
  const double dt = (st.last_time_s > 0.0 && now_s > st.last_time_s)
                        ? std::min(0.1, now_s - st.last_time_s)
                        : 0.016;
  st.last_time_s = now_s;
  if (st.turntable) {
    st.camera.yaw_deg =
        std::fmod(st.camera.yaw_deg + static_cast<float>(dt * 38.0), 360.0f);
    st.render_dirty = true;
  }

  // Sync base character scene if body/hair/gear selection changed
  const std::string cur_key = make_base_scene_key(cfg);
  if (st.scene_dirty || cur_key != st.base_scene_key) {
    rebuild_base_scene_preserving_custom(reg, cfg, st);
  }

  // Interactive Gizmo Mode & Axis Lock Toolbar
  if (choice_button(ui, ex, "Move##gz_m",
                    st.gizmo_mode == StudioGizmoMode::Translate)) {
    st.gizmo_mode = StudioGizmoMode::Translate;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Rotate##gz_r",
                    st.gizmo_mode == StudioGizmoMode::Rotate)) {
    st.gizmo_mode = StudioGizmoMode::Rotate;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Scale##gz_s",
                    st.gizmo_mode == StudioGizmoMode::Scale)) {
    st.gizmo_mode = StudioGizmoMode::Scale;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Auto##ax_a",
                    st.locked_axis == StudioGizmoAxis::None)) {
    st.locked_axis = StudioGizmoAxis::None;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "X##ax_x",
                    st.locked_axis == StudioGizmoAxis::X)) {
    st.locked_axis = StudioGizmoAxis::X;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Y##ax_y",
                    st.locked_axis == StudioGizmoAxis::Y)) {
    st.locked_axis = StudioGizmoAxis::Y;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Z##ax_z",
                    st.locked_axis == StudioGizmoAxis::Z)) {
    st.locked_axis = StudioGizmoAxis::Z;
  }

  const uint32_t target_w =
      static_cast<uint32_t>(std::clamp(panel_w - 16.0f, 220.0f, 440.0f));
  const uint32_t target_h =
      static_cast<uint32_t>(std::clamp(static_cast<float>(target_w) * 1.02f,
                                       230.0f, 410.0f));
  if (target_w != st.view_w || target_h != st.view_h) {
    st.view_w = target_w;
    st.view_h = target_h;
    st.render_dirty = true;
  }

  const ResolvedAppearance resolved = reg.resolve(cfg);
  StudioRenderOptions ropts{};
  ropts.width = st.view_w;
  ropts.height = st.view_h;
  ropts.shading = st.shading;
  ropts.show_grid = st.show_grid;
  ropts.show_wire_overlay = st.show_wire_overlay;
  ropts.solo_part_index = st.solo_part_index;
  ropts.selected_part_index = st.selected_part_index;
  ropts.hovered_part_index = st.hovered_part_index;
  ropts.gizmo_mode = st.gizmo_mode;
  ropts.hovered_axis = st.hovered_axis;
  ropts.active_axis = st.active_axis;
  ropts.show_gizmo = st.show_gizmo;
  ropts.skin_r = resolved.local.skin_tone.preview_r;
  ropts.skin_g = resolved.local.skin_tone.preview_g;
  ropts.skin_b = resolved.local.skin_tone.preview_b;
  ropts.eye_r = resolved.local.eye_color.preview_r;
  ropts.eye_g = resolved.local.eye_color.preview_g;
  ropts.eye_b = resolved.local.eye_color.preview_b;
  if (stats.has_active_ink_color) {
    ropts.ink_r = stats.active_ink_r;
    ropts.ink_g = stats.active_ink_g;
    ropts.ink_b = stats.active_ink_b;
  } else {
    const auto favs = reg.resolve_favorite_ink_colors(cfg);
    if (!favs.empty()) {
      ropts.ink_r = favs[0].r;
      ropts.ink_g = favs[0].g;
      ropts.ink_b = favs[0].b;
    } else {
      ropts.ink_r = 0.855f;
      ropts.ink_g = 0.216f;
      ropts.ink_b = 0.506f;
    }
  }

  static uint32_t s_last_color_sig = 0u;
  const uint32_t color_sig =
      (static_cast<uint32_t>(ropts.ink_r * 255.0f) << 16u) ^
      (static_cast<uint32_t>(ropts.skin_r * 255.0f) << 8u) ^
      static_cast<uint32_t>(ropts.eye_r * 255.0f);
  if (color_sig != s_last_color_sig) {
    s_last_color_sig = color_sig;
    st.render_dirty = true;
  }

  const uint64_t epoch =
      (ex && ex->texture_epoch) ? ex->texture_epoch(ui->user) : 0u;
  if (epoch != st.view_tex_epoch) {
    st.view_tex_id = 0u;
    st.view_tex_epoch = epoch;
    st.render_dirty = true;
  }

  if (ex && ex->create_rgba_texture && ex->image_rounded) {
    if (st.render_dirty || st.view_tex_id == 0u) {
      const uint8_t *rgba = st.renderer.render(st.scene, st.camera, ropts);
      if (st.view_tex_id != 0u && st.view_tex_epoch == epoch &&
          ex->destroy_texture) {
        ex->destroy_texture(ui->user, st.view_tex_id);
      }
      st.view_tex_id =
          ex->create_rgba_texture(ui->user, rgba, st.view_w, st.view_h);
      st.view_tex_epoch = epoch;
      st.render_dirty = false;
    }
    st.vp_x0 = ex->get_cursor_x(ui->user);
    st.vp_y0 = ex->get_cursor_y(ui->user);
    st.vp_rect_valid = true;
    if (st.view_tex_id != 0u) {
      ex->image_rounded(ui->user, st.view_tex_id,
                        static_cast<float>(st.view_w),
                        static_cast<float>(st.view_h), 6.0f, 0.30f, 0.36f,
                        0.46f, 0.70f);
    }
  } else {
    st.vp_rect_valid = false;
    ui->text_colored(ui->user, 0.75f, 0.75f, 0.80f, 1.0f,
                     "3D Viewport requires SplatModUiEx texture support.");
  }

  // Handle mouse picking, gizmo dragging, orbit, pan & Ctrl+Z/Y
  handle_viewport_interaction(ui, ex, reg, cfg, st);

  // Selected part status line
  if (const StudioSubmesh *sp = selected_part_ptr(st)) {
    char sel_buf[160];
    std::snprintf(sel_buf, sizeof(sel_buf),
                  "Selected: %s [%s] | LMB: Pick/Gizmo | RMB: Orbit",
                  sp->name.c_str(), studio_part_slot_name(sp->slot));
    ui->text_colored(ui->user, 0.42f, 0.92f, 1.0f, 1.0f, sel_buf);
  } else {
    ui->text_colored(ui->user, 0.68f, 0.70f, 0.76f, 1.0f,
                     "Click any 3D part to select | RMB: Orbit | MMB: Pan");
  }

  // Camera & Shading controls
  if (choice_button(ui, ex, "Front##cam_f", false)) {
    st.camera.set_front();
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Side##cam_s", false)) {
    st.camera.set_side();
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Back##cam_b", false)) {
    st.camera.set_back();
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Face##cam_h", false)) {
    st.camera.set_head_closeup();
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Spin##cam_t", st.turntable)) {
    st.turntable = !st.turntable;
  }

  int yaw_i = static_cast<int>(std::lround(st.camera.yaw_deg));
  if (ui->slider_int(ui->user, "Orbit Yaw##vyaw", &yaw_i, -180, 180,
                     "%d deg")) {
    st.camera.yaw_deg = static_cast<float>(yaw_i);
    st.turntable = false;
    st.render_dirty = true;
  }
  int zoom_i = static_cast<int>(std::lround(st.camera.distance));
  if (ui->slider_int(ui->user, "Zoom##vzoom", &zoom_i, 6, 42, "%d")) {
    st.camera.distance = static_cast<float>(zoom_i);
    st.render_dirty = true;
  }

  if (choice_button(ui, ex, "Toon##sh_0",
                    st.shading == StudioShadingMode::Toon)) {
    st.shading = StudioShadingMode::Toon;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Smooth##sh_1",
                    st.shading == StudioShadingMode::Smooth)) {
    st.shading = StudioShadingMode::Smooth;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Wire##sh_2",
                    st.shading == StudioShadingMode::Wireframe)) {
    st.shading = StudioShadingMode::Wireframe;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Grid##vgrid", st.show_grid)) {
    st.show_grid = !st.show_grid;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Gizmo##vgiz", st.show_gizmo)) {
    st.show_gizmo = !st.show_gizmo;
    st.render_dirty = true;
  }
}

bool draw_character_tab(const SplatModUi *ui, const SplatModUiEx *ex,
                        AppearanceRegistry &reg, CustomizerConfig &cfg,
                        const CustomizerRuntimeStats &stats,
                        StudioUiState &st) {
  bool changed = false;
  const float col_x = ex ? (ex->get_cursor_x(ui->user) + 92.0f) : 0.0f;

  ui->separator_text(ui->user, "Character Base");
  begin_row(ui, ex, "Body Model", col_x);
  if (choice_button(ui, ex, "Girl##body_0",
                    cfg.body_model == BodyModelId::Girl)) {
    push_undo(cfg, st, "Change Body Model");
    cfg.body_model = BodyModelId::Girl;
    changed = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Boy##body_1",
                    cfg.body_model == BodyModelId::Boy)) {
    push_undo(cfg, st, "Change Body Model");
    cfg.body_model = BodyModelId::Boy;
    changed = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Octoling##body_2",
                    cfg.body_model == BodyModelId::Octoling)) {
    push_undo(cfg, st, "Change Body Model");
    cfg.body_model = BodyModelId::Octoling;
    changed = true;
  }

  begin_row(ui, ex, "Run Style", col_x);
  if (choice_button(ui, ex, "Match##run_0",
                    cfg.run_style == RunStyleId::MatchBody)) {
    cfg.run_style = RunStyleId::MatchBody;
    changed = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Girl Run##run_1",
                    cfg.run_style == RunStyleId::Girl)) {
    cfg.run_style = RunStyleId::Girl;
    changed = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Boy Run##run_2",
                    cfg.run_style == RunStyleId::Boy)) {
    cfg.run_style = RunStyleId::Boy;
    changed = true;
  }

  ui->separator_text(ui->user, "Hairstyles (Cross-Game)");
  if (choice_button(ui, ex, "All##hc0", st.hair_cat_filter == 0))
    st.hair_cat_filter = 0;
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Splat 1##hc1", st.hair_cat_filter == 1))
    st.hair_cat_filter = 1;
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Splat 2##hc2", st.hair_cat_filter == 2))
    st.hair_cat_filter = 2;
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Splat 3##hc3", st.hair_cat_filter == 3))
    st.hair_cat_filter = 3;
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Custom##hc4", st.hair_cat_filter == 4))
    st.hair_cat_filter = 4;

  const auto hairs = reg.hairstyles();
  int shown = 0;
  for (size_t i = 0; i < hairs.size(); ++i) {
    const auto &h = hairs[i];
    if (st.hair_cat_filter == 1 && h.category != "Splatoon 1")
      continue;
    if (st.hair_cat_filter == 2 && h.category != "Splatoon 2")
      continue;
    if (st.hair_cat_filter == 3 && h.category != "Splatoon 3")
      continue;
    if (st.hair_cat_filter == 4 && h.category != "Custom Pack")
      continue;
    if ((shown % 2) != 0)
      ui->same_line(ui->user);
    const std::string lbl =
        h.display_name + " (" + h.category + ")##hair_" + h.id;
    if (choice_button(ui, ex, lbl.c_str(), cfg.hairstyle_id == h.id, 195.0f)) {
      push_undo(cfg, st, "Change Hairstyle");
      cfg.hairstyle_id = h.id;
      changed = true;
    }
    ++shown;
  }

  ui->separator_text(ui->user, "Eyes & Skin");
  const auto eyes = reg.eye_colors();
  const size_t e_idx = find_index_or_zero(
      eyes, [&](const EyeColorDef &e) { return e.id == cfg.eye_color_id; });
  begin_row(ui, ex, "Eye Color", col_x);
  if (ui->button(ui->user, " < ##ep", 0.0f) && !eyes.empty()) {
    push_undo(cfg, st, "Change Eye Color");
    cfg.eye_color_id = eyes[(e_idx + eyes.size() - 1u) % eyes.size()].id;
    changed = true;
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, " > ##en", 0.0f) && !eyes.empty()) {
    push_undo(cfg, st, "Change Eye Color");
    cfg.eye_color_id = eyes[(e_idx + 1u) % eyes.size()].id;
    changed = true;
  }
  if (!eyes.empty()) {
    draw_swatch(ui, ex, 0u, eyes[e_idx].preview_r, eyes[e_idx].preview_g,
                eyes[e_idx].preview_b);
    ui->same_line(ui->user);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s [%zu/%zu]",
                  eyes[e_idx].display_name.c_str(), e_idx + 1u, eyes.size());
    ui->text(ui->user, buf);
  }

  const auto skins = reg.skin_tones();
  const size_t s_idx = find_index_or_zero(
      skins, [&](const SkinToneDef &s) { return s.id == cfg.skin_tone_id; });
  begin_row(ui, ex, "Skin Tone", col_x);
  if (ui->button(ui->user, " < ##sp", 0.0f) && !skins.empty()) {
    push_undo(cfg, st, "Change Skin Tone");
    cfg.skin_tone_id = skins[(s_idx + skins.size() - 1u) % skins.size()].id;
    changed = true;
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, " > ##sn", 0.0f) && !skins.empty()) {
    push_undo(cfg, st, "Change Skin Tone");
    cfg.skin_tone_id = skins[(s_idx + 1u) % skins.size()].id;
    changed = true;
  }
  if (!skins.empty()) {
    draw_swatch(ui, ex, 1u, skins[s_idx].preview_r, skins[s_idx].preview_g,
                skins[s_idx].preview_b);
    ui->same_line(ui->user);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s [%zu/%zu]",
                  skins[s_idx].display_name.c_str(), s_idx + 1u, skins.size());
    ui->text(ui->user, buf);
  }

  ui->separator_text(ui->user, "Ink Color Favorites");
  const auto all_inks = reg.ink_colors();
  const auto active_favs = reg.resolve_favorite_ink_colors(cfg);
  if (active_favs.empty()) {
    ui->text_colored(ui->user, 0.72f, 0.72f, 0.76f, 1.0f,
                     "Mode: Game Default (click colors to favorite)");
  } else {
    char mbuf[96];
    if (active_favs.size() == 1u) {
      std::snprintf(mbuf, sizeof(mbuf), "Mode: Fixed (%s)",
                    active_favs[0].display_name.c_str());
    } else {
      std::snprintf(mbuf, sizeof(mbuf), "Mode: Random (%zu favorites)",
                    active_favs.size());
    }
    ui->text_colored(ui->user, 0.45f, 0.90f, 1.0f, 1.0f, mbuf);
    if (stats.has_active_ink_color) {
      draw_swatch(ui, ex, 2u, stats.active_ink_r, stats.active_ink_g,
                  stats.active_ink_b);
    }
    ui->same_line(ui->user);
    if (ui->button(ui->user, "Clear##ink_clr", 0.0f)) {
      cfg.favorite_ink_colors.clear();
      changed = true;
    }
  }

  for (size_t i = 0; i < all_inks.size(); ++i) {
    const auto &c = all_inks[i];
    if ((i % 4u) != 0u)
      ui->same_line(ui->user);
    const bool sel =
        std::find(cfg.favorite_ink_colors.begin(), cfg.favorite_ink_colors.end(),
                  c.id) != cfg.favorite_ink_colors.end();
    char lbl[80];
    std::snprintf(lbl, sizeof(lbl), "%s %s##ik_%s", sel ? "*" : " ",
                  c.display_name.c_str(), c.id.c_str());
    bool tog = false;
    if (ex) {
      ex->push_style_var_f(ui->user, SPLATMOD_VAR_FRAME_BORDER_SIZE, 1.5f);
      if (sel) {
        const float luma = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
        const float tc = (luma > 0.50f) ? 0.06f : 0.98f;
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, c.r, c.g, c.b, 0.95f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED,
                             std::min(1.0f, c.r + 0.12f),
                             std::min(1.0f, c.g + 0.12f),
                             std::min(1.0f, c.b + 0.12f), 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_ACTIVE, c.r * 0.8f,
                             c.g * 0.8f, c.b * 0.8f, 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_TEXT, tc, tc, tc, 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BORDER, 1.0f, 1.0f, 1.0f,
                             0.95f);
        tog = ex->button_ex(ui->user, lbl, 96.0f, 24.0f);
        ex->pop_style_color(ui->user, 5);
      } else {
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON,
                             c.r * 0.22f + 0.08f, c.g * 0.22f + 0.08f,
                             c.b * 0.22f + 0.08f, 0.95f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED,
                             c.r * 0.36f + 0.12f, c.g * 0.36f + 0.12f,
                             c.b * 0.36f + 0.12f, 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_ACTIVE,
                             c.r * 0.50f + 0.10f, c.g * 0.50f + 0.10f,
                             c.b * 0.50f + 0.10f, 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BORDER, c.r, c.g, c.b,
                             0.95f);
        tog = ex->button_ex(ui->user, lbl, 96.0f, 24.0f);
        ex->pop_style_color(ui->user, 4);
      }
      ex->pop_style_var(ui->user, 1);
    } else {
      tog = ui->button(ui->user, lbl, 96.0f);
    }
    if (tog) {
      auto it = std::find(cfg.favorite_ink_colors.begin(),
                          cfg.favorite_ink_colors.end(), c.id);
      if (it != cfg.favorite_ink_colors.end())
        cfg.favorite_ink_colors.erase(it);
      else
        cfg.favorite_ink_colors.push_back(c.id);
      changed = true;
    }
  }
  return changed;
}

bool draw_scene_and_gear_tab(const SplatModUi *ui, const SplatModUiEx *ex,
                             AppearanceRegistry &reg, CustomizerConfig &cfg,
                             StudioUiState &st) {
  bool changed = false;

  ui->separator_text(ui->user, "Scene Outliner (3D Parts)");
  size_t marked_cnt = 0u;
  std::vector<size_t> marked_indices;
  for (size_t i = 0; i < st.scene.parts.size(); ++i) {
    auto &p = st.scene.parts[i];
    if (p.marked_for_combine) {
      ++marked_cnt;
      marked_indices.push_back(i);
    }
    char c_lbl[32], v_lbl[32], s_lbl[96], d_lbl[32], r_lbl[32];
    std::snprintf(c_lbl, sizeof(c_lbl), "##cmb_%zu", i);
    std::snprintf(v_lbl, sizeof(v_lbl), "%s##vis_%zu", p.visible ? "V" : "-", i);
    std::snprintf(s_lbl, sizeof(s_lbl), "%s [%s]##sel_%zu", p.name.c_str(),
                  studio_part_slot_name(p.slot), i);
    std::snprintf(d_lbl, sizeof(d_lbl), "Dup##dup_%zu", i);
    std::snprintf(r_lbl, sizeof(r_lbl), "Del##del_%zu", i);

    ui->checkbox(ui->user, c_lbl, &p.marked_for_combine);
    ui->same_line(ui->user);
    if (choice_button(ui, ex, v_lbl, p.visible, 26.0f)) {
      push_undo(cfg, st, "Toggle Part Visibility");
      p.visible = !p.visible;
      st.render_dirty = true;
    }
    ui->same_line(ui->user);
    if (choice_button(ui, ex, s_lbl,
                      st.selected_part_index == static_cast<int>(i), 175.0f)) {
      st.selected_part_index = static_cast<int>(i);
      st.render_dirty = true;
    }
    ui->same_line(ui->user);
    if (ui->button(ui->user, d_lbl, 0.0f)) {
      push_undo(cfg, st, "Duplicate Part");
      st.scene.parts.push_back(duplicate_submesh(p));
      st.selected_part_index = static_cast<int>(st.scene.parts.size()) - 1;
      st.render_dirty = true;
      break;
    }
    ui->same_line(ui->user);
    if (ui->button(ui->user, r_lbl, 0.0f)) {
      push_undo(cfg, st, "Remove Part");
      st.scene.parts.erase(st.scene.parts.begin() + static_cast<ptrdiff_t>(i));
      if (st.selected_part_index >= static_cast<int>(st.scene.parts.size()))
        st.selected_part_index = -1;
      st.render_dirty = true;
      break;
    }
  }

  ui->begin_disabled(ui->user, marked_cnt < 2u);
  if (ui->button(ui->user, "Combine Marked Parts##cmb_go", 0.0f)) {
    StudioSubmesh merged{};
    if (combine_submeshes(st.scene.parts, marked_indices, "Combined Mesh",
                          StudioPartSlot::Hair, merged)) {
      push_undo(cfg, st, "Combine Parts");
      for (auto &p : st.scene.parts)
        p.marked_for_combine = false;
      st.scene.parts.push_back(std::move(merged));
      st.selected_part_index = static_cast<int>(st.scene.parts.size()) - 1;
      st.status_banner = "Combined " + std::to_string(marked_cnt) + " parts.";
      st.status_is_warning = false;
      st.render_dirty = true;
    }
  }
  ui->end_disabled(ui->user);
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Solo Selected##solo_sel", 0.0f)) {
    st.solo_part_index = (st.solo_part_index == st.selected_part_index)
                             ? -1
                             : st.selected_part_index;
    st.render_dirty = true;
  }

  ui->separator_text(ui->user, "In-Game Options");
  if (ui->checkbox(ui->user, "Invisible headgear (immediate)##inv_h",
                   &cfg.hide_headgear)) {
    changed = true;
    st.scene_dirty = true;
  }
  if (ui->checkbox(ui->user, "Hide hair under helmets##hide_hh",
                   &cfg.preserve_helmet_hide_hair)) {
    changed = true;
  }
  if (ui->checkbox(ui->user, "Show hair mesh##show_hair_cb", &cfg.show_hair)) {
    push_undo(cfg, st, "Toggle Hair");
    changed = true;
    st.scene_dirty = true;
  }

  ui->separator_text(ui->user, "Splatoon Gear Previewer");
  if (!st.gear_scanned) {
    st.gear_catalog = scan_game_gear_catalog(reg.game_dir());
    st.gear_scanned = true;
  }
  if (choice_button(ui, ex, "Headgear##gf0", st.gear_slot_filter == 0))
    st.gear_slot_filter = 0;
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Clothes##gf1", st.gear_slot_filter == 1))
    st.gear_slot_filter = 1;
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Shoes##gf2", st.gear_slot_filter == 2))
    st.gear_slot_filter = 2;
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Clear Gear##gclr", 0.0f)) {
    push_undo(cfg, st, "Clear Gear");
    cfg.preview_headgear_szs.clear();
    cfg.preview_clothes_szs.clear();
    cfg.preview_shoes_szs.clear();
    changed = true;
    st.scene_dirty = true;
  }

  ui->input_text(ui->user, "Filter##gflt", "e.g. CAP, JKT, SLO...",
                 st.gear_search, sizeof(st.gear_search));

  const StudioPartSlot wanted = (st.gear_slot_filter == 0)
                                    ? StudioPartSlot::Headgear
                                    : ((st.gear_slot_filter == 1)
                                           ? StudioPartSlot::Clothes
                                           : StudioPartSlot::Shoes);
  std::string q = st.gear_search;
  for (char &c : q)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

  const std::string &cur_sel = (wanted == StudioPartSlot::Headgear)
                                   ? cfg.preview_headgear_szs
                                   : ((wanted == StudioPartSlot::Clothes)
                                          ? cfg.preview_clothes_szs
                                          : cfg.preview_shoes_szs);
  int count = 0;
  for (const auto &g : st.gear_catalog) {
    if (g.slot != wanted)
      continue;
    if (!q.empty()) {
      std::string lid = g.id;
      for (char &c : lid)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (lid.find(q) == std::string::npos)
        continue;
    }
    if ((count % 3) != 0)
      ui->same_line(ui->user);
    const std::string lbl = g.display_name + "##gear_" + g.id;
    if (choice_button(ui, ex, lbl.c_str(), cur_sel == g.szs_path, 128.0f)) {
      push_undo(cfg, st, "Equip Gear Preview");
      const std::string next = (cur_sel == g.szs_path) ? "" : g.szs_path;
      if (wanted == StudioPartSlot::Headgear)
        cfg.preview_headgear_szs = next;
      else if (wanted == StudioPartSlot::Clothes)
        cfg.preview_clothes_szs = next;
      else
        cfg.preview_shoes_szs = next;
      changed = true;
      st.scene_dirty = true;
    }
    if (++count >= 24)
      break;
  }
  return changed;
}

bool draw_model_editor_tab(const SplatModUi *ui, const SplatModUiEx *ex,
                           AppearanceRegistry &reg, CustomizerConfig &cfg,
                           StudioUiState &st) {
  bool changed = false;
  StudioSubmesh *part = selected_part_ptr(st);
  if (!part) {
    ui->text_wrapped(
        ui->user,
        "Click any part in the 3D Viewport (or in Scene & Gear) to edit its "
        "position, rotation, scale, color, and geometry.");
    return false;
  }

  ui->separator_text(ui->user, "Selected Component");
  char phead[160];
  std::snprintf(phead, sizeof(phead), "%s  [%s | %zu verts | %zu tris]",
                part->name.c_str(), studio_part_slot_name(part->slot),
                part->verts.size(), part->indices.size() / 3u);
  ui->text_colored(ui->user, 0.42f, 0.92f, 1.0f, 1.0f, phead);

  bool tf_changed = false;
  StudioTransform tf = part->transform;
  auto float_slider = [&](const char *lbl, float &val, float min_v, float max_v,
                          float step, const char *fmt) {
    int iv = static_cast<int>(std::lround(val / step));
    const int imin = static_cast<int>(std::lround(min_v / step));
    const int imax = static_cast<int>(std::lround(max_v / step));
    if (ui->slider_int(ui->user, lbl, &iv, imin, imax, fmt)) {
      push_undo(cfg, st, "Edit Transform");
      val = static_cast<float>(iv) * step;
      tf_changed = true;
    }
  };

  ui->separator_text(ui->user, "Position (0.1 unit steps)");
  float_slider("Pos X##px", tf.pos_x, -6.0f, 6.0f, 0.1f, "%d");
  float_slider("Pos Y##py", tf.pos_y, -6.0f, 6.0f, 0.1f, "%d");
  float_slider("Pos Z##pz", tf.pos_z, -6.0f, 6.0f, 0.1f, "%d");

  ui->separator_text(ui->user, "Rotation (Degrees)");
  float_slider("Rot X##rx", tf.rot_x, -180.0f, 180.0f, 1.0f, "%d deg");
  float_slider("Rot Y##ry", tf.rot_y, -180.0f, 180.0f, 1.0f, "%d deg");
  float_slider("Rot Z##rz", tf.rot_z, -180.0f, 180.0f, 1.0f, "%d deg");

  ui->separator_text(ui->user, "Scale (%)");
  int uni_pct = static_cast<int>(
      std::lround((tf.scale_x + tf.scale_y + tf.scale_z) * 100.0f / 3.0f));
  if (ui->slider_int(ui->user, "Uniform Scale##usc", &uni_pct, 10, 350,
                     "%d %%")) {
    push_undo(cfg, st, "Scale Part");
    const float s = static_cast<float>(uni_pct) * 0.01f;
    tf.scale_x = s;
    tf.scale_y = s;
    tf.scale_z = s;
    tf_changed = true;
  }
  float_slider("Scale X##sx", tf.scale_x, 0.1f, 3.5f, 0.05f, "%d");
  float_slider("Scale Y##sy", tf.scale_y, 0.1f, 3.5f, 0.05f, "%d");
  float_slider("Scale Z##sz", tf.scale_z, 0.1f, 3.5f, 0.05f, "%d");

  if (tf_changed) {
    part->transform = tf;
    sync_if_hair_part(*part, cfg, reg);
    st.render_dirty = true;
  }

  ui->separator_text(ui->user, "Material Tint");
  if (choice_button(ui, ex, "Custom RGB##tm0",
                    part->tint_mode == StudioTintMode::Fixed)) {
    push_undo(cfg, st, "Change Tint Mode");
    part->tint_mode = StudioTintMode::Fixed;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Ink##tm1",
                    part->tint_mode == StudioTintMode::InkColor)) {
    push_undo(cfg, st, "Change Tint Mode");
    part->tint_mode = StudioTintMode::InkColor;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Skin##tm2",
                    part->tint_mode == StudioTintMode::SkinColor)) {
    push_undo(cfg, st, "Change Tint Mode");
    part->tint_mode = StudioTintMode::SkinColor;
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (choice_button(ui, ex, "Eye##tm3",
                    part->tint_mode == StudioTintMode::EyeColor)) {
    push_undo(cfg, st, "Change Tint Mode");
    part->tint_mode = StudioTintMode::EyeColor;
    st.render_dirty = true;
  }
  if (part->tint_mode == StudioTintMode::Fixed) {
    int cr = static_cast<int>(std::lround(part->color_r * 100.0f));
    int cg = static_cast<int>(std::lround(part->color_g * 100.0f));
    int cb = static_cast<int>(std::lround(part->color_b * 100.0f));
    if (ui->slider_int(ui->user, "Red##c_r", &cr, 0, 100, "%d %%")) {
      part->color_r = static_cast<float>(cr) * 0.01f;
      st.render_dirty = true;
    }
    if (ui->slider_int(ui->user, "Green##c_g", &cg, 0, 100, "%d %%")) {
      part->color_g = static_cast<float>(cg) * 0.01f;
      st.render_dirty = true;
    }
    if (ui->slider_int(ui->user, "Blue##c_b", &cb, 0, 100, "%d %%")) {
      part->color_b = static_cast<float>(cb) * 0.01f;
      st.render_dirty = true;
    }
  }

  ui->separator_text(ui->user, "Mesh Tools");
  if (ui->button(ui->user, "Auto-Fit Head##ed_afh", 0.0f)) {
    push_undo(cfg, st, "Auto-Fit Head");
    part->transform = compute_auto_fit_transform(*part, StudioPartSlot::Hair);
    sync_if_hair_part(*part, cfg, reg);
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Auto-Fit Body##ed_afb", 0.0f)) {
    push_undo(cfg, st, "Auto-Fit Body");
    part->transform = compute_auto_fit_transform(*part, StudioPartSlot::Body);
    sync_if_hair_part(*part, cfg, reg);
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Center Pivot##ed_cp", 0.0f)) {
    push_undo(cfg, st, "Center Pivot");
    center_submesh_pivot(*part);
    st.render_dirty = true;
  }
  if (ui->button(ui->user, "Recompute Normals##ed_rn", 0.0f)) {
    push_undo(cfg, st, "Recompute Normals");
    recompute_submesh_normals(*part);
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Reset Transform##ed_rt", 0.0f)) {
    push_undo(cfg, st, "Reset Transform");
    part->transform = StudioTransform{};
    sync_if_hair_part(*part, cfg, reg);
    st.render_dirty = true;
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Use as In-Game Hair##ed_uh", 0.0f)) {
    const std::string slug = sanitize_slug(part->name);
    const std::string pack_id = "lib_" + slug;
    const std::filesystem::path pack_dir =
        std::filesystem::path(reg.packs_dir()) / pack_id;
    const std::filesystem::path obj_out = pack_dir / "hair.obj";
    std::string err;
    if (export_submesh_to_obj(*part, obj_out.string(), true, &err)) {
      std::filesystem::path pjson_p = pack_dir / "pack.json";
      FILE *fp = std::fopen(pjson_p.string().c_str(), "wb");
      if (fp) {
        std::fprintf(fp,
                     "{\n  \"id\": \"%s\",\n  \"display_name\": \"%s\",\n  "
                     "\"obj\": \"hair.obj\",\n  \"vanilla_fallback_model\": 0\n}\n",
                     pack_id.c_str(), part->name.c_str());
        std::fclose(fp);
      }
      reg.reload_packs();
      cfg.hairstyle_id = pack_id;
      cfg.hair_transform_override = HairParamTransform{};
      changed = true;
      st.status_banner = "Compiled '" + part->name + "' as In-Game Hair.";
      st.status_is_warning = false;
    } else {
      st.status_banner = err;
      st.status_is_warning = true;
    }
  }
  return changed;
}

bool draw_import_and_library_tab(const SplatModUi *ui, const SplatModUiEx *ex,
                                 AppearanceRegistry &reg,
                                 CustomizerConfig &cfg, StudioUiState &st) {
  bool changed = false;
  if (!st.library_loaded) {
    st.library_assets = list_library_assets(reg.library_dir());
    st.library_loaded = true;
  }

  ui->separator_text(ui->user, "Import Custom 3D Model (.obj/.glb/.gltf/.stl/.szs)");
  ui->input_text(ui->user, "File Path##imp_p",
                 "Path to .obj, .glb, .gltf, .stl, or .szs...", st.import_path,
                 sizeof(st.import_path));
  ui->same_line(ui->user);
  ui->begin_disabled(ui->user, st.file_dialog.is_running());
  if (ui->button(ui->user, "Browse...##imp_br", 0.0f)) {
    st.pending_dialog_mode = AsyncFileDialog::Mode::OpenModel;
    st.file_dialog.start(AsyncFileDialog::Mode::OpenModel);
  }
  ui->end_disabled(ui->user);

  ui->input_text(ui->user, "Asset Name##imp_n", "Display name",
                 st.import_name, sizeof(st.import_name));

  ui->text(ui->user, "Target Slot:");
  ui->same_line(ui->user);
  const char *slot_names[] = {"Body", "Hair", "Headgear", "Clothes", "Shoes",
                              "Accessory"};
  for (int i = 0; i < 6; ++i) {
    if (i > 0)
      ui->same_line(ui->user);
    char lbl[32];
    std::snprintf(lbl, sizeof(lbl), "%s##isl%d", slot_names[i], i);
    if (choice_button(ui, ex, lbl, st.import_slot_idx == i)) {
      st.import_slot_idx = i;
      if (st.has_preview_mesh) {
        st.preview_report = check_model_compatibility(
            st.preview_mesh, import_idx_to_slot(st.import_slot_idx));
      }
    }
  }

  ui->text(ui->user, "Source Game:");
  ui->same_line(ui->user);
  const char *game_names[] = {"Splatoon 1", "Splatoon 2", "Splatoon 3",
                              "Custom"};
  for (int i = 0; i < 4; ++i) {
    if (i > 0)
      ui->same_line(ui->user);
    char lbl[32];
    std::snprintf(lbl, sizeof(lbl), "%s##igm%d", game_names[i], i);
    if (choice_button(ui, ex, lbl, st.import_game_idx == i))
      st.import_game_idx = i;
  }

  if (ui->button(ui->user, "Load Preview##imp_prev", 0.0f)) {
    std::string err;
    StudioSubmesh loaded{};
    const StudioPartSlot slot = import_idx_to_slot(st.import_slot_idx);
    if (load_custom_mesh_any(st.import_path, slot, loaded, &err)) {
      st.preview_mesh = std::move(loaded);
      if (st.import_name[0] != '\0')
        st.preview_mesh.name = st.import_name;
      else
        std::snprintf(st.import_name, sizeof(st.import_name), "%s",
                      st.preview_mesh.name.c_str());
      st.preview_report = check_model_compatibility(st.preview_mesh, slot);
      st.has_preview_mesh = true;
      st.status_banner = "Loaded '" + st.preview_mesh.name + "'. Click 'Add to 3D Scene' to place it.";
      st.status_is_warning = !st.preview_report.compatible;
    } else {
      st.has_preview_mesh = false;
      st.status_banner = err;
      st.status_is_warning = true;
    }
  }

  if (st.has_preview_mesh) {
    ui->same_line(ui->user);
    if (ui->button(ui->user, "Add to 3D Scene##imp_add3d", 0.0f)) {
      push_undo(cfg, st, "Add Imported Part");
      StudioSubmesh placed = st.preview_mesh;
      placed.uid = next_studio_part_uid();
      placed.is_custom_added = true;
      placed.slot = import_idx_to_slot(st.import_slot_idx);
      if (placed.slot == StudioPartSlot::Hair)
        placed.tint_mode = StudioTintMode::InkColor;
      st.scene.parts.push_back(std::move(placed));
      st.selected_part_index = static_cast<int>(st.scene.parts.size()) - 1;
      st.gizmo_mode = StudioGizmoMode::Translate;
      st.render_dirty = true;
      st.status_banner = "Added to 3D Scene (drag gizmo to position).";
      st.status_is_warning = false;
    }
    ui->same_line(ui->user);
    ui->begin_disabled(ui->user, selected_part_ptr(st) == nullptr);
    if (ui->button(ui->user, "Replace Selected##imp_rep", 0.0f)) {
      if (StudioSubmesh *sp = selected_part_ptr(st)) {
        push_undo(cfg, st, "Replace Part");
        replace_submesh_geometry(*sp, st.preview_mesh, true);
        st.render_dirty = true;
        st.status_banner = "Replaced geometry of '" + sp->name + "'.";
        st.status_is_warning = false;
      }
    }
    ui->end_disabled(ui->user);

    ui->same_line(ui->user);
    if (ui->button(ui->user, "Auto-Fit##imp_af", 0.0f)) {
      const StudioPartSlot slot = import_idx_to_slot(st.import_slot_idx);
      st.preview_mesh.transform =
          compute_auto_fit_transform(st.preview_mesh, slot);
      st.preview_report = check_model_compatibility(st.preview_mesh, slot);
    }
    ui->same_line(ui->user);
    ui->begin_disabled(ui->user, !st.preview_report.compatible);
    if (ui->button(ui->user, "Save to Library##imp_lib", 0.0f)) {
      std::string err;
      LibraryAsset asset{};
      const StudioPartSlot slot = import_idx_to_slot(st.import_slot_idx);
      if (import_asset_to_library(
              reg.library_dir(), reg.packs_dir(), st.import_path,
              st.import_name, slot, import_game_tag(st.import_game_idx),
              st.preview_mesh.transform, asset, &err)) {
        reg.reload_packs();
        st.library_assets = list_library_assets(reg.library_dir());
        st.status_banner = "Saved '" + asset.display_name + "' to Library.";
        st.status_is_warning = false;
      } else {
        st.status_banner = err;
        st.status_is_warning = true;
      }
    }
    ui->end_disabled(ui->user);

    char cbuf[160];
    std::snprintf(cbuf, sizeof(cbuf),
                  "Compatibility: %s | Verts: %zu | Tris: %zu | Extent: %.2f",
                  st.preview_report.compatible
                      ? (st.preview_report.needs_adjustment ? "NEEDS FIT" : "OK")
                      : "INCOMPATIBLE",
                  st.preview_report.vertex_count,
                  st.preview_report.triangle_count,
                  st.preview_report.max_extent);
    ui->text_colored(ui->user,
                     st.preview_report.compatible
                         ? (st.preview_report.needs_adjustment ? 0.96f : 0.35f)
                         : 0.96f,
                     st.preview_report.compatible ? 0.85f : 0.38f, 0.38f, 1.0f,
                     cbuf);
    for (const auto &e : st.preview_report.errors)
      ui->text_colored(ui->user, 0.96f, 0.40f, 0.40f, 1.0f, e.c_str());
    for (const auto &w : st.preview_report.warnings)
      ui->text_colored(ui->user, 0.96f, 0.78f, 0.30f, 1.0f, w.c_str());
    for (const auto &ins : st.preview_report.instructions)
      ui->text_wrapped(ui->user, ins.c_str());
  }

  ui->separator_text(ui->user, "Custom Asset Library");
  for (size_t i = 0; i < st.library_assets.size(); ++i) {
    const auto &a = st.library_assets[i];
    char line[160];
    std::snprintf(line, sizeof(line), "%s [%s | %s]", a.display_name.c_str(),
                  studio_part_slot_name(a.slot), a.game_tag.c_str());
    ui->text(ui->user, line);
    ui->same_line(ui->user);
    char albl[32], rlbl[32], dlbl[32];
    std::snprintf(albl, sizeof(albl), "Add##la_%zu", i);
    std::snprintf(rlbl, sizeof(rlbl), "Replace##lr_%zu", i);
    std::snprintf(dlbl, sizeof(dlbl), "Del##ld_%zu", i);
    if (ui->button(ui->user, albl, 0.0f)) {
      StudioSubmesh m{};
      if (load_custom_mesh_any(a.mesh_path, a.slot, m, nullptr)) {
        push_undo(cfg, st, "Add Library Asset");
        m.name = a.display_name;
        m.is_custom_added = true;
        if (m.slot == StudioPartSlot::Hair)
          m.tint_mode = StudioTintMode::InkColor;
        st.scene.parts.push_back(std::move(m));
        st.selected_part_index = static_cast<int>(st.scene.parts.size()) - 1;
        st.render_dirty = true;
      }
    }
    ui->same_line(ui->user);
    ui->begin_disabled(ui->user, selected_part_ptr(st) == nullptr);
    if (ui->button(ui->user, rlbl, 0.0f)) {
      StudioSubmesh m{};
      if (StudioSubmesh *sp = selected_part_ptr(st)) {
        if (load_custom_mesh_any(a.mesh_path, a.slot, m, nullptr)) {
          push_undo(cfg, st, "Replace With Library Asset");
          replace_submesh_geometry(*sp, m, true);
          st.render_dirty = true;
        }
      }
    }
    ui->end_disabled(ui->user);
    ui->same_line(ui->user);
    if (ui->button(ui->user, dlbl, 0.0f)) {
      delete_library_asset(reg.library_dir(), reg.packs_dir(), a.id);
      reg.reload_packs();
      st.library_assets = list_library_assets(reg.library_dir());
      break;
    }
  }
  return changed;
}

bool draw_presets_and_options_tab(const SplatModUi *ui, const SplatModUiEx *,
                                  AppearanceRegistry &reg,
                                  CustomizerConfig &cfg,
                                  const CustomizerRuntimeStats &stats,
                                  StudioUiState &st) {
  bool changed = false;
  if (!st.presets_loaded) {
    st.presets = list_presets(reg.presets_dir());
    st.presets_loaded = true;
  }

  ui->separator_text(ui->user, "Character Presets (Full Scene & Parts)");
  ui->input_text(ui->user, "Preset Name##pr_n", "e.g. Octo Neon Studio",
                 st.preset_name, sizeof(st.preset_name));
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Save Preset##pr_sv", 0.0f)) {
    CharacterPreset p{};
    p.name = (st.preset_name[0] != '\0') ? st.preset_name : "My Preset";
    p.id = sanitize_slug(p.name);
    p.config = cfg;
    p.config.active_preset_name = p.name;
    for (const auto &sp : st.scene.parts) {
      StudioPartState ps{};
      ps.name = sp.name;
      ps.slot = sp.slot;
      ps.visible = sp.visible;
      ps.transform = sp.transform;
      ps.color_r = sp.color_r;
      ps.color_g = sp.color_g;
      ps.color_b = sp.color_b;
      ps.tint_mode = sp.tint_mode;
      ps.source_path = sp.source_path;
      ps.is_custom_added = sp.is_custom_added;
      p.part_states.push_back(std::move(ps));
    }
    std::string err;
    if (save_preset(reg.presets_dir(), p, &err)) {
      cfg.active_preset_name = p.name;
      st.presets = list_presets(reg.presets_dir());
      changed = true;
      st.status_banner = "Saved complete preset '" + p.name + "'.";
      st.status_is_warning = false;
    } else {
      st.status_banner = err;
      st.status_is_warning = true;
    }
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Import JSON##pr_imp", 0.0f)) {
    st.pending_dialog_mode = AsyncFileDialog::Mode::OpenJson;
    st.file_dialog.start(AsyncFileDialog::Mode::OpenJson);
  }

  for (size_t i = 0; i < st.presets.size(); ++i) {
    const auto &p = st.presets[i];
    ui->text(ui->user, p.name.c_str());
    ui->same_line(ui->user);
    char b_ld[32], b_ex[32], b_dl[32];
    std::snprintf(b_ld, sizeof(b_ld), "Load##prl%zu", i);
    std::snprintf(b_ex, sizeof(b_ex), "Export##pre%zu", i);
    std::snprintf(b_dl, sizeof(b_dl), "Delete##prd%zu", i);
    if (ui->button(ui->user, b_ld, 0.0f)) {
      push_undo(cfg, st, "Load Preset");
      cfg = p.config;
      cfg.active_preset_name = p.name;
      // Clear custom parts and rebuild base, then apply saved part_states
      st.scene.parts.clear();
      rebuild_base_scene_preserving_custom(reg, cfg, st);
      for (const auto &ps : p.part_states) {
        if (ps.is_custom_added && !ps.source_path.empty()) {
          StudioSubmesh m{};
          if (load_custom_mesh_any(ps.source_path, ps.slot, m, nullptr)) {
            m.name = ps.name;
            m.visible = ps.visible;
            m.transform = ps.transform;
            m.color_r = ps.color_r;
            m.color_g = ps.color_g;
            m.color_b = ps.color_b;
            m.tint_mode = ps.tint_mode;
            m.is_custom_added = true;
            st.scene.parts.push_back(std::move(m));
          }
        } else {
          for (auto &sp : st.scene.parts) {
            if (!sp.is_custom_added && sp.slot == ps.slot &&
                sp.name == ps.name) {
              sp.visible = ps.visible;
              sp.transform = ps.transform;
              sp.color_r = ps.color_r;
              sp.color_g = ps.color_g;
              sp.color_b = ps.color_b;
              sp.tint_mode = ps.tint_mode;
              break;
            }
          }
        }
      }
      changed = true;
      st.render_dirty = true;
      st.status_banner = "Loaded preset '" + p.name + "'.";
      st.status_is_warning = false;
    }
    ui->same_line(ui->user);
    if (ui->button(ui->user, b_ex, 0.0f)) {
      st.pending_export_preset = p;
      st.pending_dialog_mode = AsyncFileDialog::Mode::SaveJson;
      st.file_dialog.start(AsyncFileDialog::Mode::SaveJson, p.id + ".json");
    }
    ui->same_line(ui->user);
    if (ui->button(ui->user, b_dl, 0.0f)) {
      delete_preset(reg.presets_dir(), p.id);
      st.presets = list_presets(reg.presets_dir());
      break;
    }
  }

  ui->separator_text(ui->user, "Export Customized 3D Model");
  if (ui->button(ui->user, "Export Scene as .OBJ...##exp_obj", 0.0f)) {
    st.pending_dialog_mode = AsyncFileDialog::Mode::SaveObj;
    st.file_dialog.start(AsyncFileDialog::Mode::SaveObj, "splatoon_custom.obj");
  }

  ui->separator_text(ui->user, "Mod Options & Diagnostics");
  if (ui->checkbox(ui->user, "Enable custom appearances##opt_en",
                   &cfg.custom_appearances_enabled))
    changed = true;
  if (ui->checkbox(ui->user, "Vanilla appearance mode##opt_van",
                   &cfg.vanilla_appearance_mode))
    changed = true;
  if (ui->checkbox(ui->user, "Multiplayer compatibility (vanilla wire)##opt_mp",
                   &cfg.multiplayer_compatibility))
    changed = true;

  if (ui->button(ui->user, "Reload Packs##opt_rlp", 0.0f)) {
    reg.reload_packs();
    st.library_assets = list_library_assets(reg.library_dir());
    std::string status;
    const bool ok = rebuild_active_appearance(&status);
    st.status_is_warning = !ok;
    st.status_banner = status;
    st.scene_dirty = true;
  }

  char diag[192];
  std::snprintf(diag, sizeof(diag),
                "Hooks: %u/%u (native: %u/%u) | Applied: %u | Plaza: %s",
                stats.hooks_installed, stats.hooks_total,
                stats.native_hooks_installed, stats.native_hooks_total,
                stats.hook_hits, stats.in_plaza ? "Yes" : "No");
  ui->text_colored(ui->user, 0.65f, 0.65f, 0.70f, 1.0f, diag);
  return changed;
}

} // namespace

int draw_studio_menu_page(const SplatModUi *ui) {
  if (!ui)
    return SPLATMOD_MENU_STAY;

  auto &reg = AppearanceRegistry::instance();
  CustomizerConfig cfg = reg.config();
  StudioUiState &st = ui_state();
  const SplatModUiEx *ex =
      (ui->ex && ui->ex->struct_size >= sizeof(SplatModUiEx)) ? ui->ex
                                                              : nullptr;

  // Poll non-blocking file dialog completion
  std::string dlg_path;
  bool dlg_cancelled = false;
  if (st.file_dialog.poll_result(dlg_path, dlg_cancelled) && !dlg_cancelled &&
      !dlg_path.empty()) {
    if (st.pending_dialog_mode == AsyncFileDialog::Mode::OpenModel) {
      std::snprintf(st.import_path, sizeof(st.import_path), "%s",
                    dlg_path.c_str());
      const std::string stem =
          std::filesystem::path(dlg_path).stem().string();
      std::snprintf(st.import_name, sizeof(st.import_name), "%s", stem.c_str());
      st.status_banner = "Selected file: " + stem;
      st.status_is_warning = false;
    } else if (st.pending_dialog_mode == AsyncFileDialog::Mode::SaveObj) {
      std::string err;
      if (export_scene_to_obj(st.scene, dlg_path, &err)) {
        st.status_banner = "Exported 3D model to " + dlg_path;
        st.status_is_warning = false;
      } else {
        st.status_banner = err;
        st.status_is_warning = true;
      }
    } else if (st.pending_dialog_mode == AsyncFileDialog::Mode::SaveJson) {
      std::string err;
      if (export_preset_to_path(st.pending_export_preset, dlg_path, &err)) {
        st.status_banner = "Exported preset JSON.";
        st.status_is_warning = false;
      } else {
        st.status_banner = err;
        st.status_is_warning = true;
      }
    } else if (st.pending_dialog_mode == AsyncFileDialog::Mode::OpenJson) {
      CharacterPreset imp{};
      std::string err;
      if (import_preset_from_path(dlg_path, reg.presets_dir(), imp, &err)) {
        st.presets = list_presets(reg.presets_dir());
        push_undo(cfg, st, "Import Preset");
        cfg = imp.config;
        reg.set_config(cfg);
        reg.save_config();
        st.scene_dirty = true;
        st.status_banner = "Imported & loaded preset '" + imp.name + "'.";
        st.status_is_warning = false;
      } else {
        st.status_banner = err;
        st.status_is_warning = true;
      }
    }
  }

  const CustomizerRuntimeStats stats = get_runtime_stats();

  // ---- Header Bar ----
  ui->text_colored(ui->user, 0.45f, 0.90f, 1.0f, 1.0f,
                   "Splatoon 3D Character Studio");
  ui->same_line(ui->user);
  ui->begin_disabled(ui->user, !st.history.can_undo());
  char undo_lbl[48];
  std::snprintf(undo_lbl, sizeof(undo_lbl), "Undo (%zu)##hdr_un",
                st.history.undo_count());
  if (ui->button(ui->user, undo_lbl, 0.0f))
    perform_undo(reg, cfg, st);
  ui->end_disabled(ui->user);

  ui->same_line(ui->user);
  ui->begin_disabled(ui->user, !st.history.can_redo());
  char redo_lbl[48];
  std::snprintf(redo_lbl, sizeof(redo_lbl), "Redo (%zu)##hdr_rd",
                st.history.redo_count());
  if (ui->button(ui->user, redo_lbl, 0.0f))
    perform_redo(reg, cfg, st);
  ui->end_disabled(ui->user);

  ui->same_line(ui->user);
  const char *apply_lbl =
      stats.in_plaza ? "Apply & Reload Plaza##hdr_ap" : "Apply##hdr_ap";
  if (choice_button(ui, ex, apply_lbl, true)) {
    reg.set_config(cfg);
    reg.save_config();
    request_ink_color_reroll();
    std::string status;
    const bool built_ok = rebuild_active_appearance(&status);
    st.status_is_warning = !built_ok;
    if (request_plaza_reload()) {
      st.status_banner = status + " - Reloading Plaza";
      return SPLATMOD_MENU_CLOSE;
    }
    st.status_banner = status + " (applies on next spawn)";
  }
  ui->same_line(ui->user);
  if (ui->button(ui->user, "Reset##hdr_rst", 0.0f)) {
    push_undo(cfg, st, "Reset to Vanilla");
    reg.reset_to_vanilla();
    reg.save_config();
    cfg = reg.config();
    st.scene.parts.clear();
    request_ink_color_reroll();
    std::string status;
    const bool built_ok = rebuild_active_appearance(&status);
    st.status_is_warning = !built_ok;
    st.scene_dirty = true;
    if (request_plaza_reload()) {
      st.status_banner = status + " - Reloading Plaza";
      return SPLATMOD_MENU_CLOSE;
    }
    st.status_banner = status;
  }

  ui->separator(ui->user);

  float avail_w = 800.0f, avail_h = 540.0f;
  if (ex && ex->get_avail_size)
    ex->get_avail_size(ui->user, &avail_w, &avail_h);

  const bool split_layout = (ex && ex->begin_child && avail_w >= 640.0f);
  const float child_h = std::max(320.0f, avail_h - 42.0f);
  const float left_w = split_layout ? std::clamp(avail_w * 0.43f, 260.0f, 450.0f)
                                    : avail_w;

  bool changed = false;

  if (split_layout) {
    if (ex->begin_child(ui->user, "##studio_left", left_w, child_h, true)) {
      render_viewer_panel(ui, ex, reg, cfg, stats, st, left_w);
    }
    ex->end_child(ui->user);
    ui->same_line(ui->user);
    const float right_w = std::max(260.0f, avail_w - left_w - 10.0f);
    if (ex->begin_child(ui->user, "##studio_right", right_w, child_h, true)) {
      if (choice_button(ui, ex, "Character##tb0",
                        st.active_tab == StudioTab::Character))
        st.active_tab = StudioTab::Character;
      ui->same_line(ui->user);
      if (choice_button(ui, ex, "Scene & Gear##tb1",
                        st.active_tab == StudioTab::SceneAndGear))
        st.active_tab = StudioTab::SceneAndGear;
      ui->same_line(ui->user);
      if (choice_button(ui, ex, "Model Editor##tb2",
                        st.active_tab == StudioTab::ModelEditor))
        st.active_tab = StudioTab::ModelEditor;
      ui->same_line(ui->user);
      if (choice_button(ui, ex, "Import & Library##tb3",
                        st.active_tab == StudioTab::ImportAndLibrary))
        st.active_tab = StudioTab::ImportAndLibrary;
      ui->same_line(ui->user);
      if (choice_button(ui, ex, "Presets & Options##tb4",
                        st.active_tab == StudioTab::PresetsAndOptions))
        st.active_tab = StudioTab::PresetsAndOptions;
      ui->separator(ui->user);

      switch (st.active_tab) {
      case StudioTab::Character:
        changed |= draw_character_tab(ui, ex, reg, cfg, stats, st);
        break;
      case StudioTab::SceneAndGear:
        changed |= draw_scene_and_gear_tab(ui, ex, reg, cfg, st);
        break;
      case StudioTab::ModelEditor:
        changed |= draw_model_editor_tab(ui, ex, reg, cfg, st);
        break;
      case StudioTab::ImportAndLibrary:
        changed |= draw_import_and_library_tab(ui, ex, reg, cfg, st);
        break;
      case StudioTab::PresetsAndOptions:
        changed |= draw_presets_and_options_tab(ui, ex, reg, cfg, stats, st);
        break;
      }
    }
    ex->end_child(ui->user);
  } else {
    render_viewer_panel(ui, ex, reg, cfg, stats, st, avail_w);
    ui->separator(ui->user);
    changed |= draw_character_tab(ui, ex, reg, cfg, stats, st);
  }

  if (changed) {
    reg.set_config(cfg);
    reg.save_config();
    st.scene_dirty = true;
  }

  const ResolvedAppearance resolved = reg.resolve(cfg);
  char wire[160];
  std::snprintf(wire, sizeof(wire), "Online Wire: %s, Skin %u, Eye %u",
                (resolved.wire.model_type == 1u) ? "Inkling Boy"
                                                 : "Inkling Girl",
                resolved.wire.skin_color + 1u, resolved.wire.eye_color + 1u);
  ui->text_colored(ui->user, 0.62f, 0.65f, 0.72f, 1.0f, wire);
  if (!st.status_banner.empty()) {
    ui->same_line(ui->user);
    ui->text_colored(ui->user, st.status_is_warning ? 0.96f : 0.35f,
                     st.status_is_warning ? 0.45f : 0.95f, 0.45f, 1.0f,
                     (" | " + st.status_banner).c_str());
  }

  return SPLATMOD_MENU_STAY;
}

} // namespace char_customizer
