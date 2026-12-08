#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace char_customizer {

enum class BodyModelId : uint32_t {
  Girl = 0u,
  Boy = 1u,
  Octoling = 2u,
};

enum class RunStyleId : uint32_t {
  MatchBody = 0u,
  Girl = 1u,
  Boy = 2u,
};

inline RunStyleId effective_run_style(BodyModelId body, RunStyleId style) {
  if (style == RunStyleId::Girl || style == RunStyleId::Boy)
    return style;
  return (body == BodyModelId::Boy) ? RunStyleId::Boy : RunStyleId::Girl;
}

inline const char *run_style_name(RunStyleId style) {
  switch (style) {
  case RunStyleId::Girl:
    return "Girl";
  case RunStyleId::Boy:
    return "Boy";
  default:
    return "Match Body";
  }
}

enum class HairSourceKind : uint8_t {
  GirlNative = 0u,
  BoyNative = 1u,
  OctoNative = 2u,
  ExternalObj = 3u,
};

enum class HairSculptPreset : uint8_t {
  None = 0u,
  S2ShortBob = 1u,
  S2TwinTails = 2u,
  S2Spiky = 3u,
  S2SideSwoop = 4u,
  S2MushCut = 5u,
  S3LongWave = 6u,
  S3Pompadour = 7u,
  S3OctoCurl = 8u,
  S3ShortCrop = 9u,
  CustomParametric = 10u,
};

struct HairParamTransform {
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  float scale_z = 1.0f;
  float offset_x = 0.0f;
  float offset_y = 0.0f;
  float offset_z = 0.0f;
  float tilt_deg = 0.0f;
  float rot_x = 0.0f;
  float rot_y = 0.0f;
  float rot_z = 0.0f;

  bool is_identity() const {
    return scale_x == 1.0f && scale_y == 1.0f && scale_z == 1.0f &&
           offset_x == 0.0f && offset_y == 0.0f && offset_z == 0.0f &&
           tilt_deg == 0.0f && rot_x == 0.0f && rot_y == 0.0f && rot_z == 0.0f;
  }
};

struct HairstyleDef {
  std::string id;
  std::string display_name;
  std::string
      category; // "Splatoon 1", "Splatoon 2", "Splatoon 3", "Custom Pack"
  HairSourceKind source = HairSourceKind::GirlNative;
  HairSculptPreset sculpt = HairSculptPreset::None;
  HairParamTransform custom_transform{};
  uint32_t fallback_vanilla_model = 0u; // 0 = Girl, 1 = Boy
  bool is_external = false;
  std::string pack_dir;
  std::string obj_path;
};

struct SkinToneDef {
  std::string id;
  std::string display_name;
  uint32_t vanilla_id = 0u; // Strictly 0..6
  bool is_extended = false;
  float tint_r = 1.0f;
  float tint_g = 1.0f;
  float tint_b = 1.0f;
  float preview_r = 0.96f;
  float preview_g = 0.80f;
  float preview_b = 0.70f;
};

struct EyeColorDef {
  std::string id;
  std::string display_name;
  uint32_t vanilla_id = 0u; // Strictly 0..7
  bool is_extended = false;
  float tint_r = 1.0f;
  float tint_g = 1.0f;
  float tint_b = 1.0f;
  float preview_r = 0.45f;
  float preview_g = 0.25f;
  float preview_b = 0.14f;
};

struct InkColorDef {
  std::string id;
  std::string display_name;
  float r = 0.812f;
  float g = 0.345f;
  float b = 0.110f;
};

struct CustomizerConfig {
  bool custom_appearances_enabled = true;
  bool multiplayer_compatibility =
      true; // Strictly vanilla wire + safe fallback
  bool vanilla_appearance_mode =
      false; // Always render vanilla locally and online
  bool preserve_helmet_hide_hair = true;
  bool hide_headgear = false;
  bool show_hair = true;

  BodyModelId body_model = BodyModelId::Girl;
  RunStyleId run_style = RunStyleId::MatchBody;
  std::string hairstyle_id = "s1_girl_classic";
  std::string skin_tone_id = "skin_vanilla_2";
  std::string eye_color_id = "eye_vanilla_0";
  std::vector<std::string> favorite_ink_colors;
  HairParamTransform hair_transform_override{};
  std::string active_preset_name;
  std::string preview_headgear_szs;
  std::string preview_clothes_szs;
  std::string preview_shoes_szs;
};

// Strictly vanilla representation allowed on Cmn::PlayerInfo / ENL wire
// packets.
struct NetworkSafeAppearance {
  uint32_t model_type = 0u; // Strictly 0 or 1
  uint32_t skin_color = 0u; // Strictly 0..6
  uint32_t eye_color = 0u;  // Strictly 0..7
};

// Complete local rendering resolution produced from CustomizerConfig +
// installed packs.
struct LocalRenderPlan {
  bool use_custom_model = false;
  BodyModelId body_model = BodyModelId::Girl;
  RunStyleId run_style = RunStyleId::MatchBody;
  HairstyleDef hairstyle{};
  SkinToneDef skin_tone{};
  EyeColorDef eye_color{};
  bool preserve_helmet_hide_hair = true;
  bool show_hair = true;
  HairParamTransform hair_transform_override{};
  uint32_t content_hash = 0u;
  std::string custom_archive_name; // e.g., "CustPl_1a2b3c4d"
  std::string custom_anim_name;    // "Player00_anim", "Player01_anim", or "CustAn_..."
};

inline bool plan_uses_live_girl_hair(const LocalRenderPlan &plan) {
  return plan.hairstyle.source == HairSourceKind::GirlNative &&
         plan.hairstyle.sculpt == HairSculptPreset::None;
}

inline std::string resolve_plan_anim_name(const LocalRenderPlan &plan) {
  const RunStyleId eff = effective_run_style(plan.body_model, plan.run_style);
  if (eff == RunStyleId::Boy) {
    if (plan_uses_live_girl_hair(plan))
      return "CustAn_BoyRun_GirlHair";
    return "Player01_anim";
  }
  if (plan.body_model == BodyModelId::Boy &&
      plan.hairstyle.source == HairSourceKind::BoyNative &&
      plan.hairstyle.sculpt == HairSculptPreset::None) {
    return "CustAn_GirlRun_BoyHair";
  }
  return "Player00_anim";
}

struct ResolvedAppearance {
  LocalRenderPlan local{};
  NetworkSafeAppearance wire{};
  bool used_fallback = false;
  std::string fallback_reason;
};

} // namespace char_customizer
