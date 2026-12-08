#include "studio_library.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

namespace char_customizer {

namespace {

std::string json_escape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8u);
  for (char c : s) {
    if (c == '"')
      out += "\\\"";
    else if (c == '\\')
      out += "\\\\";
    else if (c == '\n')
      out += "\\n";
    else if (c == '\r')
      continue;
    else
      out.push_back(c);
  }
  return out;
}

bool extract_str(const std::string &json, const std::string &key,
                 std::string &out) {
  const std::string pat = "\"" + key + "\"";
  size_t pos = json.find(pat);
  if (pos == std::string::npos)
    return false;
  pos = json.find(':', pos + pat.size());
  if (pos == std::string::npos)
    return false;
  pos = json.find('"', pos + 1);
  if (pos == std::string::npos)
    return false;
  std::string val;
  for (size_t i = pos + 1; i < json.size(); ++i) {
    const char c = json[i];
    if (c == '\\' && i + 1 < json.size()) {
      const char e = json[++i];
      if (e == 'n')
        val.push_back('\n');
      else
        val.push_back(e);
    } else if (c == '"') {
      out = std::move(val);
      return true;
    } else {
      val.push_back(c);
    }
  }
  return false;
}

bool extract_float(const std::string &json, const std::string &key,
                   float &out) {
  const std::string pat = "\"" + key + "\"";
  size_t pos = json.find(pat);
  if (pos == std::string::npos)
    return false;
  pos = json.find(':', pos + pat.size());
  if (pos == std::string::npos)
    return false;
  ++pos;
  while (pos < json.size() &&
         std::isspace(static_cast<unsigned char>(json[pos])))
    ++pos;
  char *endp = nullptr;
  const float v = std::strtof(json.c_str() + pos, &endp);
  if (endp == json.c_str() + pos || !std::isfinite(v))
    return false;
  out = v;
  return true;
}

bool extract_int(const std::string &json, const std::string &key, int &out) {
  float f = 0.0f;
  if (!extract_float(json, key, f))
    return false;
  out = static_cast<int>(std::lround(f));
  return true;
}

bool extract_bool(const std::string &json, const std::string &key, bool &out) {
  const std::string pat = "\"" + key + "\"";
  size_t pos = json.find(pat);
  if (pos == std::string::npos)
    return false;
  pos = json.find(':', pos + pat.size());
  if (pos == std::string::npos)
    return false;
  ++pos;
  while (pos < json.size() &&
         std::isspace(static_cast<unsigned char>(json[pos])))
    ++pos;
  if (json.compare(pos, 4, "true") == 0) {
    out = true;
    return true;
  }
  if (json.compare(pos, 5, "false") == 0) {
    out = false;
    return true;
  }
  return false;
}

bool atomic_write_text(const std::string &path, const std::string &text) {
  const std::filesystem::path p(path);
  const std::filesystem::path tmp(path + ".tmp");
  std::error_code ec;
  if (!p.parent_path().empty())
    std::filesystem::create_directories(p.parent_path(), ec);
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out.is_open())
      return false;
    out << text;
    out.flush();
    if (!out.good())
      return false;
  }
  std::filesystem::rename(tmp, p, ec);
  if (ec) {
    std::filesystem::remove(p, ec);
    ec.clear();
    std::filesystem::rename(tmp, p, ec);
  }
  return !ec;
}

std::string serialize_preset_json(const CharacterPreset &preset) {
  std::ostringstream ss;
  const auto &c = preset.config;
  ss << "{\n";
  ss << "  \"id\": \"" << json_escape(preset.id) << "\",\n";
  ss << "  \"name\": \"" << json_escape(preset.name) << "\",\n";
  ss << "  \"notes\": \"" << json_escape(preset.notes) << "\",\n";
  ss << "  \"body_model\": " << static_cast<int>(c.body_model) << ",\n";
  ss << "  \"run_style\": " << static_cast<int>(c.run_style) << ",\n";
  ss << "  \"hairstyle_id\": \"" << json_escape(c.hairstyle_id) << "\",\n";
  ss << "  \"skin_tone_id\": \"" << json_escape(c.skin_tone_id) << "\",\n";
  ss << "  \"eye_color_id\": \"" << json_escape(c.eye_color_id) << "\",\n";
  ss << "  \"hide_headgear\": " << (c.hide_headgear ? "true" : "false") << ",\n";
  ss << "  \"preserve_helmet_hide_hair\": "
     << (c.preserve_helmet_hide_hair ? "true" : "false") << ",\n";
  ss << "  \"show_hair\": " << (c.show_hair ? "true" : "false") << ",\n";
  ss << "  \"hair_tx\": " << c.hair_transform_override.offset_x << ",\n";
  ss << "  \"hair_ty\": " << c.hair_transform_override.offset_y << ",\n";
  ss << "  \"hair_tz\": " << c.hair_transform_override.offset_z << ",\n";
  ss << "  \"hair_rx\": " << c.hair_transform_override.rot_x << ",\n";
  ss << "  \"hair_ry\": " << c.hair_transform_override.rot_y << ",\n";
  ss << "  \"hair_rz\": " << c.hair_transform_override.rot_z << ",\n";
  ss << "  \"hair_sx\": " << c.hair_transform_override.scale_x << ",\n";
  ss << "  \"hair_sy\": " << c.hair_transform_override.scale_y << ",\n";
  ss << "  \"hair_sz\": " << c.hair_transform_override.scale_z << ",\n";
  ss << "  \"preview_headgear_szs\": \""
     << json_escape(c.preview_headgear_szs) << "\",\n";
  ss << "  \"preview_clothes_szs\": \""
     << json_escape(c.preview_clothes_szs) << "\",\n";
  ss << "  \"preview_shoes_szs\": \"" << json_escape(c.preview_shoes_szs)
     << "\",\n";
  std::string favs;
  for (size_t i = 0; i < c.favorite_ink_colors.size(); ++i) {
    if (i > 0u)
      favs += ",";
    favs += c.favorite_ink_colors[i];
  }
  ss << "  \"favorite_ink_colors_csv\": \"" << json_escape(favs) << "\",\n";
  ss << "  \"part_states\": [\n";
  for (size_t i = 0; i < preset.part_states.size(); ++i) {
    const auto &ps = preset.part_states[i];
    ss << "    {\"name\": \"" << json_escape(ps.name)
       << "\", \"slot\": " << static_cast<int>(ps.slot)
       << ", \"visible\": " << (ps.visible ? "true" : "false")
       << ", \"px\": " << ps.transform.pos_x
       << ", \"py\": " << ps.transform.pos_y
       << ", \"pz\": " << ps.transform.pos_z
       << ", \"rx\": " << ps.transform.rot_x
       << ", \"ry\": " << ps.transform.rot_y
       << ", \"rz\": " << ps.transform.rot_z
       << ", \"sx\": " << ps.transform.scale_x
       << ", \"sy\": " << ps.transform.scale_y
       << ", \"sz\": " << ps.transform.scale_z
       << ", \"cr\": " << ps.color_r << ", \"cg\": " << ps.color_g
       << ", \"cb\": " << ps.color_b
       << ", \"tint\": " << static_cast<int>(ps.tint_mode)
       << ", \"custom\": " << (ps.is_custom_added ? "true" : "false")
       << ", \"src\": \"" << json_escape(ps.source_path) << "\"}";
    if (i + 1u < preset.part_states.size())
      ss << ",";
    ss << "\n";
  }
  ss << "  ]\n";
  ss << "}\n";
  return ss.str();
}

} // namespace

std::string sanitize_slug(const std::string &raw) {
  std::string out;
  for (unsigned char c : raw) {
    if (std::isalnum(c))
      out.push_back(static_cast<char>(std::tolower(c)));
    else if ((c == ' ' || c == '-' || c == '_') &&
             (out.empty() || out.back() != '_')) {
      out.push_back('_');
    }
  }
  while (!out.empty() && out.back() == '_')
    out.pop_back();
  if (out.empty())
    out = "custom";
  if (out.size() > 48u)
    out.resize(48u);
  return out;
}

std::vector<CharacterPreset> list_presets(const std::string &presets_dir) {
  std::vector<CharacterPreset> out;
  std::error_code ec;
  if (presets_dir.empty() || !std::filesystem::exists(presets_dir, ec))
    return out;
  for (const auto &e : std::filesystem::directory_iterator(presets_dir, ec)) {
    if (!e.is_regular_file())
      continue;
    if (e.path().extension() != ".json")
      continue;
    CharacterPreset p{};
    if (load_preset(e.path().string(), p, nullptr))
      out.push_back(std::move(p));
  }
  std::sort(out.begin(), out.end(),
            [](const CharacterPreset &a, const CharacterPreset &b) {
              return a.name < b.name;
            });
  return out;
}

bool save_preset(const std::string &presets_dir, const CharacterPreset &preset,
                 std::string *out_err) {
  if (presets_dir.empty()) {
    if (out_err)
      *out_err = "Presets directory is not initialized";
    return false;
  }
  CharacterPreset p = preset;
  if (p.id.empty())
    p.id = sanitize_slug(p.name);
  if (p.name.empty())
    p.name = p.id;
  const std::filesystem::path target =
      std::filesystem::path(presets_dir) / (p.id + ".json");
  if (!atomic_write_text(target.string(), serialize_preset_json(p))) {
    if (out_err)
      *out_err = "Failed writing preset file";
    return false;
  }
  return true;
}

bool load_preset(const std::string &path, CharacterPreset &out_preset,
                 std::string *out_err) {
  std::ifstream in(path);
  if (!in.is_open()) {
    if (out_err)
      *out_err = "Cannot open preset file";
    return false;
  }
  const std::string json((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  out_preset = CharacterPreset{};
  out_preset.id = std::filesystem::path(path).stem().string();
  extract_str(json, "id", out_preset.id);
  extract_str(json, "name", out_preset.name);
  if (out_preset.name.empty())
    out_preset.name = out_preset.id;
  extract_str(json, "notes", out_preset.notes);

  int b = 0, r = 0;
  if (extract_int(json, "body_model", b)) {
    out_preset.config.body_model = (b == 1)
                                       ? BodyModelId::Boy
                                       : ((b == 2) ? BodyModelId::Octoling
                                                   : BodyModelId::Girl);
  }
  if (extract_int(json, "run_style", r)) {
    out_preset.config.run_style = (r == 1)
                                      ? RunStyleId::Girl
                                      : ((r == 2) ? RunStyleId::Boy
                                                  : RunStyleId::MatchBody);
  }
  extract_str(json, "hairstyle_id", out_preset.config.hairstyle_id);
  extract_str(json, "skin_tone_id", out_preset.config.skin_tone_id);
  extract_str(json, "eye_color_id", out_preset.config.eye_color_id);
  extract_bool(json, "hide_headgear", out_preset.config.hide_headgear);
  extract_bool(json, "preserve_helmet_hide_hair",
               out_preset.config.preserve_helmet_hide_hair);
  extract_bool(json, "show_hair", out_preset.config.show_hair);
  extract_float(json, "hair_tx",
                out_preset.config.hair_transform_override.offset_x);
  extract_float(json, "hair_ty",
                out_preset.config.hair_transform_override.offset_y);
  extract_float(json, "hair_tz",
                out_preset.config.hair_transform_override.offset_z);
  extract_float(json, "hair_rx",
                out_preset.config.hair_transform_override.rot_x);
  extract_float(json, "hair_ry",
                out_preset.config.hair_transform_override.rot_y);
  extract_float(json, "hair_rz",
                out_preset.config.hair_transform_override.rot_z);
  extract_float(json, "hair_sx",
                out_preset.config.hair_transform_override.scale_x);
  extract_float(json, "hair_sy",
                out_preset.config.hair_transform_override.scale_y);
  extract_float(json, "hair_sz",
                out_preset.config.hair_transform_override.scale_z);
  extract_str(json, "preview_headgear_szs",
              out_preset.config.preview_headgear_szs);
  extract_str(json, "preview_clothes_szs",
              out_preset.config.preview_clothes_szs);
  extract_str(json, "preview_shoes_szs", out_preset.config.preview_shoes_szs);
  out_preset.config.active_preset_name = out_preset.name;

  std::string csv;
  if (extract_str(json, "favorite_ink_colors_csv", csv)) {
    std::istringstream iss(csv);
    std::string tok;
    while (std::getline(iss, tok, ',')) {
      if (!tok.empty())
        out_preset.config.favorite_ink_colors.push_back(tok);
    }
  }

  const size_t ps_pos = json.find("\"part_states\"");
  if (ps_pos != std::string::npos) {
    const size_t arr_start = json.find('[', ps_pos);
    const size_t arr_end =
        (arr_start != std::string::npos) ? json.find(']', arr_start) : std::string::npos;
    if (arr_start != std::string::npos && arr_end != std::string::npos) {
      size_t cur = arr_start + 1u;
      while (cur < arr_end) {
        const size_t ob = json.find('{', cur);
        if (ob == std::string::npos || ob >= arr_end)
          break;
        const size_t oe = json.find('}', ob);
        if (oe == std::string::npos || oe >= arr_end)
          break;
        const std::string item = json.substr(ob, oe - ob + 1u);
        StudioPartState ps{};
        extract_str(item, "name", ps.name);
        int sl = 7, tm = 0;
        if (extract_int(item, "slot", sl))
          ps.slot = static_cast<StudioPartSlot>(std::clamp(sl, 0, 7));
        extract_bool(item, "visible", ps.visible);
        extract_float(item, "px", ps.transform.pos_x);
        extract_float(item, "py", ps.transform.pos_y);
        extract_float(item, "pz", ps.transform.pos_z);
        extract_float(item, "rx", ps.transform.rot_x);
        extract_float(item, "ry", ps.transform.rot_y);
        extract_float(item, "rz", ps.transform.rot_z);
        extract_float(item, "sx", ps.transform.scale_x);
        extract_float(item, "sy", ps.transform.scale_y);
        extract_float(item, "sz", ps.transform.scale_z);
        extract_float(item, "cr", ps.color_r);
        extract_float(item, "cg", ps.color_g);
        extract_float(item, "cb", ps.color_b);
        if (extract_int(item, "tint", tm))
          ps.tint_mode = static_cast<StudioTintMode>(std::clamp(tm, 0, 3));
        extract_bool(item, "custom", ps.is_custom_added);
        extract_str(item, "src", ps.source_path);
        out_preset.part_states.push_back(std::move(ps));
        cur = oe + 1u;
      }
    }
  }
  return true;
}

bool delete_preset(const std::string &presets_dir, const std::string &id) {
  std::error_code ec;
  return std::filesystem::remove(
      std::filesystem::path(presets_dir) / (id + ".json"), ec);
}

bool export_preset_to_path(const CharacterPreset &preset,
                           const std::string &out_path, std::string *out_err) {
  if (!atomic_write_text(out_path, serialize_preset_json(preset))) {
    if (out_err)
      *out_err = "Failed exporting preset JSON";
    return false;
  }
  return true;
}

bool import_preset_from_path(const std::string &in_path,
                             const std::string &presets_dir,
                             CharacterPreset &out_preset,
                             std::string *out_err) {
  if (!load_preset(in_path, out_preset, out_err))
    return false;
  return save_preset(presets_dir, out_preset, out_err);
}

std::vector<LibraryAsset> list_library_assets(const std::string &library_dir) {
  std::vector<LibraryAsset> out;
  std::error_code ec;
  if (library_dir.empty() || !std::filesystem::exists(library_dir, ec))
    return out;
  for (const auto &dir : std::filesystem::directory_iterator(library_dir, ec)) {
    if (!dir.is_directory())
      continue;
    const std::filesystem::path meta = dir.path() / "asset.json";
    std::ifstream in(meta);
    if (!in.is_open())
      continue;
    const std::string json((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    LibraryAsset a{};
    a.id = dir.path().filename().string();
    extract_str(json, "id", a.id);
    extract_str(json, "display_name", a.display_name);
    if (a.display_name.empty())
      a.display_name = a.id;
    int sl = 1;
    if (extract_int(json, "slot", sl))
      a.slot = static_cast<StudioPartSlot>(std::clamp(sl, 0, 7));
    extract_str(json, "game_tag", a.game_tag);
    extract_str(json, "mesh_path", a.mesh_path);
    extract_str(json, "compiled_obj_path", a.compiled_obj_path);
    extract_str(json, "pack_id", a.pack_id);
    int vc = 0, tc = 0;
    extract_int(json, "vertex_count", vc);
    extract_int(json, "triangle_count", tc);
    a.vertex_count = static_cast<size_t>(std::max(0, vc));
    a.triangle_count = static_cast<size_t>(std::max(0, tc));
    extract_bool(json, "compatible", a.compatible);
    out.push_back(std::move(a));
  }
  std::sort(out.begin(), out.end(),
            [](const LibraryAsset &a, const LibraryAsset &b) {
              return a.display_name < b.display_name;
            });
  return out;
}

bool import_asset_to_library(const std::string &library_dir,
                             const std::string &packs_dir,
                             const std::string &source_path,
                             const std::string &display_name,
                             StudioPartSlot slot, const std::string &game_tag,
                             const StudioTransform &transform,
                             LibraryAsset &out_asset, std::string *out_err) {
  StudioSubmesh mesh{};
  if (!load_custom_mesh_any(source_path, slot, mesh, out_err))
    return false;
  mesh.transform = transform;
  const ModelCompatibilityReport rep = check_model_compatibility(mesh, slot);
  if (!rep.compatible) {
    if (out_err) {
      *out_err = rep.errors.empty() ? "Incompatible model" : rep.errors[0];
    }
    return false;
  }

  const std::string clean_name =
      display_name.empty()
          ? std::filesystem::path(source_path).stem().string()
          : display_name;
  const std::string id = sanitize_slug(clean_name);
  const std::filesystem::path asset_dir =
      std::filesystem::path(library_dir) / id;
  std::error_code ec;
  std::filesystem::create_directories(asset_dir, ec);

  const std::string ext = std::filesystem::path(source_path).extension().string();
  const std::filesystem::path copied_mesh = asset_dir / ("source" + ext);
  std::filesystem::copy_file(source_path, copied_mesh,
                             std::filesystem::copy_options::overwrite_existing,
                             ec);
  if (ec) {
    if (out_err)
      *out_err = "Failed copying source mesh into library";
    return false;
  }

  out_asset = LibraryAsset{};
  out_asset.id = id;
  out_asset.display_name = clean_name;
  out_asset.slot = slot;
  out_asset.game_tag = game_tag.empty() ? "Custom" : game_tag;
  out_asset.mesh_path = copied_mesh.string();
  out_asset.default_transform = transform;
  out_asset.vertex_count = rep.vertex_count;
  out_asset.triangle_count = rep.triangle_count;
  out_asset.compatible = true;

  // Export an OBJ copy for Hair assets so they register immediately as live
  // in-game hairstyles inside character_customizer_packs/.
  if (slot == StudioPartSlot::Hair && !packs_dir.empty()) {
    out_asset.pack_id = "lib_" + id;
    const std::filesystem::path pack_dir =
        std::filesystem::path(packs_dir) / out_asset.pack_id;
    std::filesystem::create_directories(pack_dir, ec);
    const std::filesystem::path obj_out = pack_dir / "hair.obj";
    if (!export_submesh_to_obj(mesh, obj_out.string(), true, out_err))
      return false;
    out_asset.compiled_obj_path = obj_out.string();

    std::ostringstream pjson;
    pjson << "{\n"
          << "  \"id\": \"" << json_escape(out_asset.pack_id) << "\",\n"
          << "  \"display_name\": \"" << json_escape(clean_name) << " ("
          << json_escape(out_asset.game_tag) << ")\",\n"
          << "  \"obj\": \"hair.obj\",\n"
          << "  \"vanilla_fallback_model\": 0\n"
          << "}\n";
    if (!atomic_write_text((pack_dir / "pack.json").string(), pjson.str())) {
      if (out_err)
        *out_err = "Failed writing pack.json";
      return false;
    }
  }

  std::ostringstream mjson;
  mjson << "{\n"
        << "  \"id\": \"" << json_escape(out_asset.id) << "\",\n"
        << "  \"display_name\": \"" << json_escape(out_asset.display_name)
        << "\",\n"
        << "  \"slot\": " << static_cast<int>(out_asset.slot) << ",\n"
        << "  \"game_tag\": \"" << json_escape(out_asset.game_tag) << "\",\n"
        << "  \"mesh_path\": \"" << json_escape(out_asset.mesh_path) << "\",\n"
        << "  \"compiled_obj_path\": \""
        << json_escape(out_asset.compiled_obj_path) << "\",\n"
        << "  \"pack_id\": \"" << json_escape(out_asset.pack_id) << "\",\n"
        << "  \"vertex_count\": " << out_asset.vertex_count << ",\n"
        << "  \"triangle_count\": " << out_asset.triangle_count << ",\n"
        << "  \"compatible\": true\n"
        << "}\n";
  return atomic_write_text((asset_dir / "asset.json").string(), mjson.str());
}

bool delete_library_asset(const std::string &library_dir,
                          const std::string &packs_dir, const std::string &id) {
  std::error_code ec;
  bool ok = false;
  if (!library_dir.empty()) {
    ok = std::filesystem::remove_all(std::filesystem::path(library_dir) / id,
                                     ec) > 0u;
  }
  if (!packs_dir.empty()) {
    std::filesystem::remove_all(
        std::filesystem::path(packs_dir) / ("lib_" + id), ec);
  }
  return ok;
}

std::vector<GearCatalogEntry>
scan_game_gear_catalog(const std::string &game_dir) {
  std::vector<GearCatalogEntry> out;
  if (game_dir.empty())
    return out;
  const std::filesystem::path model_dir =
      std::filesystem::path(game_dir) / "content" / "Model";
  std::error_code ec;
  if (!std::filesystem::exists(model_dir, ec))
    return out;
  for (const auto &e : std::filesystem::directory_iterator(model_dir, ec)) {
    if (!e.is_regular_file() || e.path().extension() != ".szs")
      continue;
    const std::string stem = e.path().stem().string();
    StudioPartSlot sl{};
    if (stem.rfind("Hed_", 0) == 0)
      sl = StudioPartSlot::Headgear;
    else if (stem.rfind("Clt_", 0) == 0)
      sl = StudioPartSlot::Clothes;
    else if (stem.rfind("Shs_", 0) == 0)
      sl = StudioPartSlot::Shoes;
    else
      continue;
    GearCatalogEntry g{};
    g.id = stem;
    g.display_name = stem;
    g.slot = sl;
    g.szs_path = e.path().string();
    out.push_back(std::move(g));
  }
  std::sort(out.begin(), out.end(),
            [](const GearCatalogEntry &a, const GearCatalogEntry &b) {
              if (a.slot != b.slot)
                return static_cast<int>(a.slot) < static_cast<int>(b.slot);
              return a.id < b.id;
            });
  return out;
}

void AsyncFileDialog::start(Mode mode, const std::string &default_name) {
  if (running_.exchange(true, std::memory_order_acq_rel))
    return;
  has_result_.store(false, std::memory_order_release);

  std::thread([this, mode, default_name]() {
    std::string chosen;
    bool cancelled = true;
#ifdef _WIN32
    wchar_t buf[1024]{};
    if (!default_name.empty()) {
      MultiByteToWideChar(CP_UTF8, 0, default_name.c_str(), -1, buf, 1023);
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 1024;
    ofn.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    BOOL ok = FALSE;
    if (mode == Mode::OpenModel) {
      ofn.lpstrFilter =
          L"3D Models (*.obj;*.glb;*.gltf;*.stl;*.szs;*.bfres)\0*.obj;*.glb;*.gltf;*.stl;*.szs;*.bfres\0All Files (*.*)\0*.*\0";
      ofn.lpstrTitle = L"Import Custom 3D Model";
      ofn.Flags |= OFN_FILEMUSTEXIST;
      ok = GetOpenFileNameW(&ofn);
    } else if (mode == Mode::SaveObj) {
      ofn.lpstrFilter = L"Wavefront OBJ (*.obj)\0*.obj\0All Files (*.*)\0*.*\0";
      ofn.lpstrDefExt = L"obj";
      ofn.lpstrTitle = L"Export Character Model (.obj)";
      ofn.Flags |= OFN_OVERWRITEPROMPT;
      ok = GetSaveFileNameW(&ofn);
    } else if (mode == Mode::SaveJson) {
      ofn.lpstrFilter = L"Preset JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
      ofn.lpstrDefExt = L"json";
      ofn.lpstrTitle = L"Export Character Preset (.json)";
      ofn.Flags |= OFN_OVERWRITEPROMPT;
      ok = GetSaveFileNameW(&ofn);
    } else {
      ofn.lpstrFilter = L"Preset JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
      ofn.lpstrTitle = L"Import Character Preset (.json)";
      ofn.Flags |= OFN_FILEMUSTEXIST;
      ok = GetOpenFileNameW(&ofn);
    }
    if (ok) {
      int len = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr,
                                    nullptr);
      if (len > 1) {
        chosen.resize(static_cast<size_t>(len - 1));
        WideCharToMultiByte(CP_UTF8, 0, buf, -1, chosen.data(), len, nullptr,
                            nullptr);
      }
      cancelled = false;
    }
#endif
    {
      std::lock_guard<std::mutex> lock(mutex_);
      result_path_ = std::move(chosen);
      cancelled_ = cancelled;
    }
    has_result_.store(true, std::memory_order_release);
    running_.store(false, std::memory_order_release);
  }).detach();
}

bool AsyncFileDialog::poll_result(std::string &out_path, bool &out_cancelled) {
  if (!has_result_.exchange(false, std::memory_order_acq_rel))
    return false;
  std::lock_guard<std::mutex> lock(mutex_);
  out_path = result_path_;
  out_cancelled = cancelled_;
  return true;
}

void StudioHistory::push(StudioSnapshot snap) {
  if (undo_stack_.size() >= 50u)
    undo_stack_.erase(undo_stack_.begin());
  undo_stack_.push_back(std::move(snap));
  redo_stack_.clear();
}

bool StudioHistory::undo(const StudioSnapshot &current,
                         StudioSnapshot &out_prev) {
  if (undo_stack_.empty())
    return false;
  redo_stack_.push_back(current);
  out_prev = std::move(undo_stack_.back());
  undo_stack_.pop_back();
  return true;
}

bool StudioHistory::redo(const StudioSnapshot &current,
                         StudioSnapshot &out_next) {
  if (redo_stack_.empty())
    return false;
  undo_stack_.push_back(current);
  out_next = std::move(redo_stack_.back());
  redo_stack_.pop_back();
  return true;
}

} // namespace char_customizer
