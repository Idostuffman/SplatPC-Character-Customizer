#pragma once

#include "appearance_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace char_customizer {

struct StudioVec2 {
  float x = 0.0f;
  float y = 0.0f;
};

struct StudioVec3 {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;

  StudioVec3 operator+(const StudioVec3 &o) const {
    return {x + o.x, y + o.y, z + o.z};
  }
  StudioVec3 operator-(const StudioVec3 &o) const {
    return {x - o.x, y - o.y, z - o.z};
  }
  StudioVec3 operator*(float s) const { return {x * s, y * s, z * s}; }
};

StudioVec3 vec3_cross(const StudioVec3 &a, const StudioVec3 &b);
float vec3_dot(const StudioVec3 &a, const StudioVec3 &b);
float vec3_length(const StudioVec3 &v);
StudioVec3 vec3_normalize(const StudioVec3 &v);

struct StudioMat4 {
  float m[16]{}; // Column-major 4x4 matrix

  static StudioMat4 identity();
  static StudioMat4 perspective(float fov_deg, float aspect, float znear,
                                float zfar);
  static StudioMat4 look_at(const StudioVec3 &eye, const StudioVec3 &target,
                            const StudioVec3 &up);
  static StudioMat4 translation(float x, float y, float z);
  static StudioMat4 scale(float x, float y, float z);
  static StudioMat4 rotation_xyz(float rx_deg, float ry_deg, float rz_deg);

  StudioMat4 operator*(const StudioMat4 &rhs) const;
  StudioVec3 transform_point(const StudioVec3 &p) const;
  StudioVec3 transform_dir(const StudioVec3 &d) const;
  void project_point(const StudioVec3 &p, float &out_x, float &out_y,
                     float &out_z, float &out_w) const;
};

enum class StudioPartSlot : uint8_t {
  Body = 0u,
  Hair = 1u,
  Eyes = 2u,
  Headgear = 3u,
  Clothes = 4u,
  Shoes = 5u,
  Accessory = 6u,
  CustomPreview = 7u,
};

inline const char *studio_part_slot_name(StudioPartSlot slot) {
  switch (slot) {
  case StudioPartSlot::Body:
    return "Body";
  case StudioPartSlot::Hair:
    return "Hair";
  case StudioPartSlot::Eyes:
    return "Eyes";
  case StudioPartSlot::Headgear:
    return "Headgear";
  case StudioPartSlot::Clothes:
    return "Clothes";
  case StudioPartSlot::Shoes:
    return "Shoes";
  case StudioPartSlot::Accessory:
    return "Accessory";
  case StudioPartSlot::CustomPreview:
    return "Custom Preview";
  }
  return "Part";
}

enum class StudioTintMode : uint8_t {
  Fixed = 0u,
  InkColor = 1u,
  SkinColor = 2u,
  EyeColor = 3u,
};

struct StudioTransform {
  float pos_x = 0.0f;
  float pos_y = 0.0f;
  float pos_z = 0.0f;
  float rot_x = 0.0f;
  float rot_y = 0.0f;
  float rot_z = 0.0f;
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  float scale_z = 1.0f;

  bool is_identity() const {
    return pos_x == 0.0f && pos_y == 0.0f && pos_z == 0.0f &&
           rot_x == 0.0f && rot_y == 0.0f && rot_z == 0.0f &&
           scale_x == 1.0f && scale_y == 1.0f && scale_z == 1.0f;
  }
};

StudioMat4 studio_transform_matrix(const StudioTransform &tf,
                                   const StudioVec3 &pivot = {0.0f, 0.0f,
                                                              0.0f});

inline StudioTransform hair_param_to_studio_transform(
    const HairParamTransform &hp) {
  StudioTransform tf{};
  tf.pos_x = hp.offset_x;
  tf.pos_y = hp.offset_y;
  tf.pos_z = hp.offset_z;
  tf.rot_x = hp.rot_x + hp.tilt_deg;
  tf.rot_y = hp.rot_y;
  tf.rot_z = hp.rot_z;
  tf.scale_x = hp.scale_x;
  tf.scale_y = hp.scale_y;
  tf.scale_z = hp.scale_z;
  return tf;
}

inline HairParamTransform studio_to_hair_param_transform(
    const StudioTransform &tf) {
  HairParamTransform hp{};
  hp.offset_x = tf.pos_x;
  hp.offset_y = tf.pos_y;
  hp.offset_z = tf.pos_z;
  hp.rot_x = tf.rot_x;
  hp.rot_y = tf.rot_y;
  hp.rot_z = tf.rot_z;
  hp.scale_x = tf.scale_x;
  hp.scale_y = tf.scale_y;
  hp.scale_z = tf.scale_z;
  return hp;
}

struct StudioVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float nx = 0.0f;
  float ny = 1.0f;
  float nz = 0.0f;
  float u = 0.5f;
  float v = 0.5f;
};

struct StudioSubmesh {
  uint32_t uid = 0u;
  std::string name;
  StudioPartSlot slot = StudioPartSlot::CustomPreview;
  bool visible = true;
  bool is_custom_added = false;
  bool marked_for_combine = false;
  float color_r = 0.85f;
  float color_g = 0.85f;
  float color_b = 0.88f;
  StudioTintMode tint_mode = StudioTintMode::Fixed;
  std::vector<StudioVertex> verts;
  std::vector<uint32_t> indices;
  StudioTransform transform{};
  StudioVec3 pivot{0.0f, 0.0f, 0.0f};
  std::string source_path;
  std::string source_format;
};

struct StudioScene {
  std::vector<StudioSubmesh> parts;

  size_t total_vertices() const;
  size_t total_triangles() const;
};

struct ModelCompatibilityReport {
  bool compatible = false;
  bool needs_adjustment = false;
  size_t vertex_count = 0u;
  size_t triangle_count = 0u;
  StudioVec3 bounds_min{0.0f, 0.0f, 0.0f};
  StudioVec3 bounds_max{0.0f, 0.0f, 0.0f};
  float max_extent = 0.0f;
  bool has_normals = false;
  bool has_uvs = false;
  std::vector<std::string> errors;
  std::vector<std::string> warnings;
  std::vector<std::string> instructions;
  StudioTransform suggested_transform{};
};

void compute_submesh_bounds(const StudioSubmesh &mesh, StudioVec3 &out_min,
                            StudioVec3 &out_max);
void recompute_submesh_normals(StudioSubmesh &mesh);
void apply_transform_to_submesh_inplace(StudioSubmesh &mesh,
                                        const StudioTransform &tf);

// Interactive 3D part identity & mesh editing operations
uint32_t next_studio_part_uid();
void center_submesh_pivot(StudioSubmesh &mesh);
StudioSubmesh duplicate_submesh(const StudioSubmesh &src);
void replace_submesh_geometry(StudioSubmesh &dst, const StudioSubmesh &src,
                              bool keep_transform = true);
bool combine_submeshes(const std::vector<StudioSubmesh> &parts,
                       const std::vector<size_t> &indices,
                       const std::string &merged_name,
                       StudioPartSlot merged_slot, StudioSubmesh &out_merged);

// Importers (pure C++20, zero external dependencies)
bool load_mesh_obj(const std::string &path, StudioSubmesh &out_mesh,
                   std::string *out_err = nullptr);
bool load_mesh_glb(const std::string &path, StudioSubmesh &out_mesh,
                   std::string *out_err = nullptr);
bool load_mesh_gltf(const std::string &path, StudioSubmesh &out_mesh,
                    std::string *out_err = nullptr);
bool load_mesh_stl(const std::string &path, StudioSubmesh &out_mesh,
                   std::string *out_err = nullptr);
bool load_mesh_bfres_szs(const std::string &szs_path,
                         StudioPartSlot default_slot,
                         std::vector<StudioSubmesh> &out_meshes,
                         std::string *out_err = nullptr);
bool load_custom_mesh_any(const std::string &path, StudioPartSlot default_slot,
                          StudioSubmesh &out_mesh,
                          std::string *out_err = nullptr);

// Loads the live character preview scene directly from Game/content/Pack/Player.pack
bool load_player_pack_character_meshes(
    const std::string &player_pack_path, BodyModelId body_model,
    const HairstyleDef &hairstyle, const HairParamTransform &hair_override,
    bool show_hair, std::vector<StudioSubmesh> &out_meshes,
    std::string *out_err = nullptr);

// Compatibility validation & auto-fit tools
ModelCompatibilityReport check_model_compatibility(const StudioSubmesh &mesh,
                                                   StudioPartSlot target_slot);
StudioTransform compute_auto_fit_transform(const StudioSubmesh &mesh,
                                           StudioPartSlot target_slot);

// Exporters
bool export_submesh_to_obj(const StudioSubmesh &mesh, const std::string &out_path,
                           bool bake_transform = true,
                           std::string *out_err = nullptr);
bool export_scene_to_obj(const StudioScene &scene, const std::string &out_path,
                         std::string *out_err = nullptr);

} // namespace char_customizer
