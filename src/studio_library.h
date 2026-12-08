#pragma once

#include "appearance_types.h"
#include "studio_mesh.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace char_customizer {

struct StudioPartState {
  std::string name;
  StudioPartSlot slot = StudioPartSlot::CustomPreview;
  bool visible = true;
  StudioTransform transform{};
  float color_r = 0.85f;
  float color_g = 0.85f;
  float color_b = 0.88f;
  StudioTintMode tint_mode = StudioTintMode::Fixed;
  std::string source_path;
  bool is_custom_added = false;
};

struct CharacterPreset {
  std::string id;
  std::string name;
  std::string notes;
  CustomizerConfig config{};
  std::vector<StudioPartState> part_states;
};

struct StudioSnapshot {
  CustomizerConfig config{};
  std::vector<StudioSubmesh> parts;
  int selected_part_index = -1;
  std::string label;
};

class StudioHistory {
public:
  void push(StudioSnapshot snap);
  bool undo(const StudioSnapshot &current, StudioSnapshot &out_prev);
  bool redo(const StudioSnapshot &current, StudioSnapshot &out_next);
  bool can_undo() const { return !undo_stack_.empty(); }
  bool can_redo() const { return !redo_stack_.empty(); }
  size_t undo_count() const { return undo_stack_.size(); }
  size_t redo_count() const { return redo_stack_.size(); }
  std::string undo_label() const {
    return undo_stack_.empty() ? "" : undo_stack_.back().label;
  }
  std::string redo_label() const {
    return redo_stack_.empty() ? "" : redo_stack_.back().label;
  }
  void clear() {
    undo_stack_.clear();
    redo_stack_.clear();
  }

private:
  std::vector<StudioSnapshot> undo_stack_;
  std::vector<StudioSnapshot> redo_stack_;
};

struct LibraryAsset {
  std::string id;
  std::string display_name;
  StudioPartSlot slot = StudioPartSlot::Hair;
  std::string game_tag = "Custom";
  std::string mesh_path;
  std::string compiled_obj_path;
  std::string pack_id;
  StudioTransform default_transform{};
  size_t vertex_count = 0u;
  size_t triangle_count = 0u;
  bool compatible = true;
};

struct GearCatalogEntry {
  std::string id;
  std::string display_name;
  StudioPartSlot slot = StudioPartSlot::Headgear;
  std::string szs_path;
};

// Preset management
std::string sanitize_slug(const std::string &raw);
std::vector<CharacterPreset> list_presets(const std::string &presets_dir);
bool save_preset(const std::string &presets_dir, const CharacterPreset &preset,
                 std::string *out_err = nullptr);
bool load_preset(const std::string &path, CharacterPreset &out_preset,
                 std::string *out_err = nullptr);
bool delete_preset(const std::string &presets_dir, const std::string &id);
bool export_preset_to_path(const CharacterPreset &preset,
                           const std::string &out_path,
                           std::string *out_err = nullptr);
bool import_preset_from_path(const std::string &in_path,
                             const std::string &presets_dir,
                             CharacterPreset &out_preset,
                             std::string *out_err = nullptr);

// Custom Asset Library management
std::vector<LibraryAsset> list_library_assets(const std::string &library_dir);
bool import_asset_to_library(const std::string &library_dir,
                             const std::string &packs_dir,
                             const std::string &source_path,
                             const std::string &display_name,
                             StudioPartSlot slot, const std::string &game_tag,
                             const StudioTransform &transform,
                             LibraryAsset &out_asset,
                             std::string *out_err = nullptr);
bool delete_library_asset(const std::string &library_dir,
                          const std::string &packs_dir, const std::string &id);

// Game gear catalog scanner (Hed_*, Clt_*, Shs_* in Game/content/Model)
std::vector<GearCatalogEntry>
scan_game_gear_catalog(const std::string &game_dir);

// Non-blocking native file dialog helper (Win32 comdlg32)
class AsyncFileDialog {
public:
  enum class Mode { OpenModel = 0, SaveObj = 1, SaveJson = 2, OpenJson = 3 };

  void start(Mode mode, const std::string &default_name = "");
  bool is_running() const { return running_.load(std::memory_order_acquire); }
  bool poll_result(std::string &out_path, bool &out_cancelled);

private:
  std::atomic<bool> running_{false};
  std::atomic<bool> has_result_{false};
  std::mutex mutex_;
  std::string result_path_;
  bool cancelled_ = false;
};

} // namespace char_customizer
