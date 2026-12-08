#include "studio_mesh.h"

#include "appearance_registry.h"
#include "bfres_customizer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace char_customizer {

namespace {

constexpr float kHeadBindY = 9.7208f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

uint16_t rd_be16(const uint8_t *p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) |
                               static_cast<uint16_t>(p[1]));
}

uint32_t rd_be32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24u) |
         (static_cast<uint32_t>(p[1]) << 16u) |
         (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

int32_t rd_bes32(const uint8_t *p) { return static_cast<int32_t>(rd_be32(p)); }

float rd_bef32(const uint8_t *p) {
  const uint32_t bits = rd_be32(p);
  float v = 0.0f;
  std::memcpy(&v, &bits, 4);
  return v;
}

uint16_t rd_le16(const uint8_t *p) {
  return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                               (static_cast<uint16_t>(p[1]) << 8u));
}

uint32_t rd_le32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
         (static_cast<uint32_t>(p[2]) << 16u) |
         (static_cast<uint32_t>(p[3]) << 24u);
}

float rd_lef32(const uint8_t *p) {
  const uint32_t bits = rd_le32(p);
  float v = 0.0f;
  std::memcpy(&v, &bits, 4);
  return v;
}

float half_to_float(uint16_t h) {
  const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16u;
  uint32_t exp = (h >> 10u) & 0x1Fu;
  uint32_t mant = h & 0x03FFu;
  uint32_t bits = 0u;
  if (exp == 0u) {
    if (mant == 0u) {
      bits = sign;
    } else {
      exp = 127u - 14u;
      while ((mant & 0x0400u) == 0u) {
        mant <<= 1u;
        --exp;
      }
      mant &= 0x03FFu;
      bits = sign | (exp << 23u) | (mant << 13u);
    }
  } else if (exp == 31u) {
    bits = sign | 0x7F800000u | (mant << 13u);
  } else {
    bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
  }
  float f = 0.0f;
  std::memcpy(&f, &bits, 4);
  return f;
}

float decode_snorm10(uint32_t bits10) {
  int32_t v = static_cast<int32_t>(bits10 & 0x3FFu);
  if (v & 0x200)
    v -= 0x400;
  return std::max(-1.0f, static_cast<float>(v) / 511.0f);
}

std::string to_lower_ascii(std::string s) {
  for (char &c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

std::string trim_ws(std::string s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.erase(s.begin());
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.pop_back();
  return s;
}

bool read_binary_file(const std::string &path, std::vector<uint8_t> &out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open())
    return false;
  const auto sz = in.tellg();
  if (sz <= 0 || sz > 256 * 1024 * 1024)
    return false;
  out.resize(static_cast<size_t>(sz));
  in.seekg(0, std::ios::beg);
  return static_cast<bool>(in.read(reinterpret_cast<char *>(out.data()), sz));
}

std::string rd_bfres_str(const std::vector<uint8_t> &buf, size_t rel_pos) {
  if (rel_pos + 4u > buf.size())
    return {};
  const int32_t rel = rd_bes32(buf.data() + rel_pos);
  if (rel == 0)
    return {};
  const int64_t p = static_cast<int64_t>(rel_pos) + rel;
  if (p < 0 || static_cast<size_t>(p) >= buf.size())
    return {};
  size_t end = static_cast<size_t>(p);
  while (end < buf.size() && buf[end] != 0u)
    ++end;
  return std::string(reinterpret_cast<const char *>(buf.data() + p),
                     end - static_cast<size_t>(p));
}

struct BfresDictEntry {
  std::string name;
  size_t data_off = 0;
};

std::vector<BfresDictEntry> parse_bfres_dict(const std::vector<uint8_t> &buf,
                                             size_t grp_off) {
  std::vector<BfresDictEntry> out;
  if (grp_off == 0 || grp_off + 8u > buf.size())
    return out;
  const uint32_t count = rd_be32(buf.data() + grp_off + 4u);
  if (count > 4096u ||
      grp_off + 8u + static_cast<size_t>(count + 1u) * 16u > buf.size())
    return out;
  for (uint32_t i = 1u; i <= count; ++i) {
    const size_t eoff = grp_off + 8u + static_cast<size_t>(i) * 16u;
    const int32_t drel = rd_bes32(buf.data() + eoff + 12u);
    BfresDictEntry e{};
    e.name = rd_bfres_str(buf, eoff + 8u);
    if (drel != 0) {
      const int64_t abs = static_cast<int64_t>(eoff + 12u) + drel;
      if (abs > 0 && static_cast<size_t>(abs) < buf.size())
        e.data_off = static_cast<size_t>(abs);
    }
    out.push_back(std::move(e));
  }
  return out;
}

bool is_hair_bone_name(const std::string &b) {
  return b == "head" || b.find("Hair") != std::string::npos ||
         b.find("hair") != std::string::npos || b.rfind("nape", 0) == 0;
}

void apply_sculpt_and_transform_to_vertex(StudioVertex &v,
                                          HairSculptPreset preset,
                                          const HairParamTransform &custom_tf) {
  float dx = v.x;
  float dy = v.y - kHeadBindY;
  float dz = v.z;

  switch (preset) {
  case HairSculptPreset::S2ShortBob:
    if (dy < 0.0f)
      dy *= 0.56f;
    dx *= 1.07f;
    dz = dz * 0.92f + 0.14f;
    break;
  case HairSculptPreset::S2TwinTails:
    if (dy < 0.2f && std::fabs(dx) > 0.7f) {
      dx += (dx > 0.0f ? 0.85f : -0.85f) * std::min(1.0f, (0.5f - dy) * 0.35f);
      dy += 0.55f * std::min(1.0f, std::fabs(dx) * 0.25f);
    }
    dz *= 0.96f;
    break;
  case HairSculptPreset::S2Spiky:
    if (dy > 0.4f) {
      dy *= 1.24f;
      dx *= 1.14f;
      dz *= 1.12f;
    }
    break;
  case HairSculptPreset::S2SideSwoop:
    if (dz > -0.2f || dx < 0.0f) {
      dx += 0.55f * std::max(0.0f, 1.0f - std::fabs(dy - 1.2f) * 0.25f);
    }
    if (dy < 0.0f)
      dy *= 0.65f;
    break;
  case HairSculptPreset::S2MushCut:
    if (dy < 0.0f)
      dy *= 0.48f;
    dx *= 1.14f;
    dz *= 1.10f;
    break;
  case HairSculptPreset::S3LongWave:
    if (dy < 0.3f) {
      dy *= 1.24f;
      dz -= 0.30f * std::sin(std::clamp(-dy * 0.45f, 0.0f, kPi));
    }
    dx *= 1.05f;
    break;
  case HairSculptPreset::S3Pompadour:
    if (dz > -0.2f) {
      dy += 0.85f * std::clamp((dz + 0.2f) * 0.35f, 0.0f, 1.0f);
      dz += 0.55f;
    }
    dx *= 0.92f;
    break;
  case HairSculptPreset::S3OctoCurl:
    dx *= 0.92f;
    if (dy < 0.0f)
      dy *= 0.72f;
    else
      dy *= 1.06f;
    dz += 0.12f;
    break;
  case HairSculptPreset::S3ShortCrop:
    dx *= 0.94f;
    if (dy > 0.3f)
      dy *= 0.78f;
    if (dy < -0.2f)
      dy = -0.2f + (dy + 0.2f) * 0.45f;
    dz *= 0.92f;
    break;
  case HairSculptPreset::CustomParametric: {
    dx *= custom_tf.scale_x;
    dy *= custom_tf.scale_y;
    dz *= custom_tf.scale_z;
    const StudioMat4 r = StudioMat4::rotation_xyz(
        custom_tf.rot_x + custom_tf.tilt_deg, custom_tf.rot_y, custom_tf.rot_z);
    const StudioVec3 rp = r.transform_dir({dx, dy, dz});
    dx = rp.x + custom_tf.offset_x;
    dy = rp.y + custom_tf.offset_y;
    dz = rp.z + custom_tf.offset_z;
    break;
  }
  case HairSculptPreset::None:
  default:
    break;
  }

  v.x = dx;
  v.y = kHeadBindY + dy;
  v.z = dz;
}

// Lightweight glTF JSON helpers (zero third-party dependencies).
size_t skip_ws(const std::string &s, size_t i) {
  while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
    ++i;
  return i;
}

size_t find_matching_delim(const std::string &s, size_t open_pos, char open_c,
                           char close_c) {
  int depth = 0;
  bool in_str = false;
  for (size_t i = open_pos; i < s.size(); ++i) {
    const char c = s[i];
    if (in_str) {
      if (c == '\\') {
        ++i;
      } else if (c == '"') {
        in_str = false;
      }
      continue;
    }
    if (c == '"') {
      in_str = true;
    } else if (c == open_c) {
      ++depth;
    } else if (c == close_c) {
      --depth;
      if (depth == 0)
        return i;
    }
  }
  return std::string::npos;
}

bool json_find_key_value_pos(const std::string &obj, const std::string &key,
                              size_t &out_val_pos) {
  const std::string pat = "\"" + key + "\"";
  int depth = 0;
  bool in_str = false;
  for (size_t i = 0; i < obj.size(); ++i) {
    const char c = obj[i];
    if (in_str) {
      if (c == '\\') {
        ++i;
      } else if (c == '"') {
        in_str = false;
      }
      continue;
    }
    if (c == '"') {
      if (depth == 1 && obj.compare(i, pat.size(), pat) == 0) {
        size_t p = skip_ws(obj, i + pat.size());
        if (p < obj.size() && obj[p] == ':') {
          out_val_pos = skip_ws(obj, p + 1);
          return true;
        }
      }
      in_str = true;
    } else if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      --depth;
    }
  }
  return false;
}

bool json_get_string(const std::string &obj, const std::string &key,
                     std::string &out) {
  size_t pos = 0;
  if (!json_find_key_value_pos(obj, key, pos))
    return false;
  if (pos >= obj.size() || obj[pos] != '"')
    return false;
  std::string val;
  for (size_t i = pos + 1; i < obj.size(); ++i) {
    const char c = obj[i];
    if (c == '\\' && i + 1 < obj.size()) {
      val.push_back(obj[++i]);
    } else if (c == '"') {
      out = std::move(val);
      return true;
    } else {
      val.push_back(c);
    }
  }
  return false;
}

bool json_get_int(const std::string &obj, const std::string &key, int &out) {
  size_t pos = 0;
  if (!json_find_key_value_pos(obj, key, pos))
    return false;
  char *endp = nullptr;
  const long v = std::strtol(obj.c_str() + pos, &endp, 10);
  if (endp == obj.c_str() + pos)
    return false;
  out = static_cast<int>(v);
  return true;
}

bool json_get_object(const std::string &obj, const std::string &key,
                     std::string &out) {
  size_t pos = 0;
  if (!json_find_key_value_pos(obj, key, pos))
    return false;
  if (pos >= obj.size() || obj[pos] != '{')
    return false;
  const size_t end = find_matching_delim(obj, pos, '{', '}');
  if (end == std::string::npos)
    return false;
  out = obj.substr(pos, end - pos + 1);
  return true;
}

std::vector<std::string> json_get_array_objects(const std::string &obj,
                                                const std::string &key) {
  std::vector<std::string> items;
  size_t pos = 0;
  if (!json_find_key_value_pos(obj, key, pos))
    return items;
  if (pos >= obj.size() || obj[pos] != '[')
    return items;
  const size_t arr_end = find_matching_delim(obj, pos, '[', ']');
  if (arr_end == std::string::npos)
    return items;
  size_t cur = pos + 1;
  while (cur < arr_end) {
    cur = skip_ws(obj, cur);
    if (cur >= arr_end)
      break;
    if (obj[cur] == '{') {
      const size_t e = find_matching_delim(obj, cur, '{', '}');
      if (e == std::string::npos || e > arr_end)
        break;
      items.push_back(obj.substr(cur, e - cur + 1));
      cur = e + 1;
    } else if (obj[cur] == ',') {
      ++cur;
    } else {
      ++cur;
    }
  }
  return items;
}

bool decode_base64(const std::string &in, std::vector<uint8_t> &out) {
  static constexpr int kDec[256] = {
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
      -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
      -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
  out.clear();
  uint32_t val = 0u;
  int valb = -8;
  for (unsigned char c : in) {
    if (std::isspace(c) || c == '=')
      continue;
    const int d = kDec[c];
    if (d == -1)
      return false;
    val = (val << 6u) + static_cast<uint32_t>(d);
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<uint8_t>((val >> valb) & 0xFFu));
      valb -= 8;
    }
  }
  return true;
}

bool parse_gltf_json_and_buffers(
    const std::string &json,
    const std::vector<std::vector<uint8_t>> &buffers, StudioSubmesh &out_mesh,
    std::string *out_err) {
  const auto accessors = json_get_array_objects(json, "accessors");
  const auto buffer_views = json_get_array_objects(json, "bufferViews");
  const auto meshes = json_get_array_objects(json, "meshes");
  if (meshes.empty() || accessors.empty() || buffer_views.empty()) {
    if (out_err)
      *out_err = "glTF contains no meshes, accessors, or bufferViews";
    return false;
  }

  auto get_accessor_span = [&](int acc_idx, const uint8_t *&base_ptr,
                               size_t &stride, size_t &count,
                               int &comp_type, std::string &acc_type) -> bool {
    if (acc_idx < 0 || static_cast<size_t>(acc_idx) >= accessors.size())
      return false;
    const std::string &acc = accessors[acc_idx];
    int bv_idx = -1;
    int acc_off = 0;
    int cnt = 0;
    if (!json_get_int(acc, "bufferView", bv_idx) ||
        !json_get_int(acc, "count", cnt) ||
        !json_get_int(acc, "componentType", comp_type) ||
        !json_get_string(acc, "type", acc_type))
      return false;
    json_get_int(acc, "byteOffset", acc_off);
    if (bv_idx < 0 || static_cast<size_t>(bv_idx) >= buffer_views.size() ||
        cnt <= 0)
      return false;
    const std::string &bv = buffer_views[bv_idx];
    int buf_idx = 0;
    int bv_off = 0;
    int bv_len = 0;
    int bv_stride = 0;
    json_get_int(bv, "buffer", buf_idx);
    json_get_int(bv, "byteOffset", bv_off);
    json_get_int(bv, "byteLength", bv_len);
    json_get_int(bv, "byteStride", bv_stride);
    if (buf_idx < 0 || static_cast<size_t>(buf_idx) >= buffers.size())
      return false;
    const auto &buf = buffers[buf_idx];
    const size_t total_off =
        static_cast<size_t>(std::max(0, bv_off)) +
        static_cast<size_t>(std::max(0, acc_off));
    if (total_off >= buf.size())
      return false;

    size_t elem_size = 4u;
    if (comp_type == 5121 || comp_type == 5120)
      elem_size = 1u;
    else if (comp_type == 5123 || comp_type == 5122)
      elem_size = 2u;
    size_t comps = 1u;
    if (acc_type == "VEC2")
      comps = 2u;
    else if (acc_type == "VEC3")
      comps = 3u;
    else if (acc_type == "VEC4")
      comps = 4u;

    stride = (bv_stride > 0) ? static_cast<size_t>(bv_stride)
                             : (elem_size * comps);
    count = static_cast<size_t>(cnt);
    if (total_off + (count - 1u) * stride + elem_size * comps > buf.size())
      return false;
    base_ptr = buf.data() + total_off;
    return true;
  };

  out_mesh.verts.clear();
  out_mesh.indices.clear();
  bool any_normal = false;

  for (const std::string &mobj : meshes) {
    const auto prims = json_get_array_objects(mobj, "primitives");
    for (const std::string &prim : prims) {
      std::string attrs;
      if (!json_get_object(prim, "attributes", attrs))
        continue;
      int pos_acc = -1;
      if (!json_get_int(attrs, "POSITION", pos_acc))
        continue;

      const uint8_t *pos_ptr = nullptr;
      size_t pos_st = 0, pos_cnt = 0;
      int pos_ct = 0;
      std::string pos_tp;
      if (!get_accessor_span(pos_acc, pos_ptr, pos_st, pos_cnt, pos_ct,
                             pos_tp) ||
          pos_ct != 5126 || pos_tp != "VEC3")
        continue;

      int nrm_acc = -1;
      const uint8_t *nrm_ptr = nullptr;
      size_t nrm_st = 0, nrm_cnt = 0;
      int nrm_ct = 0;
      std::string nrm_tp;
      const bool has_nrm =
          json_get_int(attrs, "NORMAL", nrm_acc) &&
          get_accessor_span(nrm_acc, nrm_ptr, nrm_st, nrm_cnt, nrm_ct, nrm_tp) &&
          nrm_ct == 5126 && nrm_tp == "VEC3" && nrm_cnt == pos_cnt;
      if (has_nrm)
        any_normal = true;

      int uv_acc = -1;
      const uint8_t *uv_ptr = nullptr;
      size_t uv_st = 0, uv_cnt = 0;
      int uv_ct = 0;
      std::string uv_tp;
      const bool has_uv =
          json_get_int(attrs, "TEXCOORD_0", uv_acc) &&
          get_accessor_span(uv_acc, uv_ptr, uv_st, uv_cnt, uv_ct, uv_tp) &&
          uv_ct == 5126 && uv_tp == "VEC2" && uv_cnt == pos_cnt;

      const uint32_t base_v = static_cast<uint32_t>(out_mesh.verts.size());
      out_mesh.verts.resize(base_v + pos_cnt);
      for (size_t i = 0; i < pos_cnt; ++i) {
        StudioVertex v{};
        const uint8_t *pp = pos_ptr + i * pos_st;
        v.x = rd_lef32(pp + 0);
        v.y = rd_lef32(pp + 4);
        v.z = rd_lef32(pp + 8);
        if (has_nrm) {
          const uint8_t *np = nrm_ptr + i * nrm_st;
          v.nx = rd_lef32(np + 0);
          v.ny = rd_lef32(np + 4);
          v.nz = rd_lef32(np + 8);
        }
        if (has_uv) {
          const uint8_t *up = uv_ptr + i * uv_st;
          v.u = rd_lef32(up + 0);
          v.v = rd_lef32(up + 4);
        }
        out_mesh.verts[base_v + i] = v;
      }

      int idx_acc = -1;
      if (json_get_int(prim, "indices", idx_acc)) {
        const uint8_t *idx_ptr = nullptr;
        size_t idx_st = 0, idx_cnt = 0;
        int idx_ct = 0;
        std::string idx_tp;
        if (get_accessor_span(idx_acc, idx_ptr, idx_st, idx_cnt, idx_ct,
                              idx_tp)) {
          for (size_t k = 0; k + 2u < idx_cnt; k += 3u) {
            auto read_idx = [&](size_t j) -> uint32_t {
              const uint8_t *ip = idx_ptr + j * idx_st;
              if (idx_ct == 5121)
                return ip[0];
              if (idx_ct == 5123)
                return rd_le16(ip);
              if (idx_ct == 5125)
                return rd_le32(ip);
              return 0u;
            };
            const uint32_t i0 = read_idx(k);
            const uint32_t i1 = read_idx(k + 1u);
            const uint32_t i2 = read_idx(k + 2u);
            if (i0 < pos_cnt && i1 < pos_cnt && i2 < pos_cnt) {
              out_mesh.indices.push_back(base_v + i0);
              out_mesh.indices.push_back(base_v + i1);
              out_mesh.indices.push_back(base_v + i2);
            }
          }
        }
      } else {
        for (size_t k = 0; k + 2u < pos_cnt; k += 3u) {
          out_mesh.indices.push_back(base_v + static_cast<uint32_t>(k));
          out_mesh.indices.push_back(base_v + static_cast<uint32_t>(k + 1u));
          out_mesh.indices.push_back(base_v + static_cast<uint32_t>(k + 2u));
        }
      }
    }
  }

  if (out_mesh.verts.empty() || out_mesh.indices.empty()) {
    if (out_err)
      *out_err = "glTF contains no valid triangle geometry";
    return false;
  }
  if (!any_normal)
    recompute_submesh_normals(out_mesh);
  return true;
}

bool decode_bfres_bytes(const std::vector<uint8_t> &bfres,
                        const std::string &archive_tag,
                        StudioPartSlot default_slot,
                        std::vector<StudioSubmesh> &out_meshes) {
  if (bfres.size() < 0x40u || std::memcmp(bfres.data(), "FRES", 4) != 0)
    return false;
  const int32_t fmdl_grp_rel = rd_bes32(bfres.data() + 0x20u);
  if (!fmdl_grp_rel)
    return false;
  const auto fmdls =
      parse_bfres_dict(bfres, 0x20u + static_cast<size_t>(fmdl_grp_rel));
  if (fmdls.empty())
    return false;

  const std::string low_tag = to_lower_ascii(archive_tag);
  StudioPartSlot archive_slot = default_slot;
  if (low_tag.rfind("hed_", 0) == 0)
    archive_slot = StudioPartSlot::Headgear;
  else if (low_tag.rfind("clt_", 0) == 0)
    archive_slot = StudioPartSlot::Clothes;
  else if (low_tag.rfind("shs_", 0) == 0)
    archive_slot = StudioPartSlot::Shoes;

  for (const auto &fmdl : fmdls) {
    const size_t moff = fmdl.data_off;
    if (moff + 0x28u > bfres.size())
      continue;
    const size_t fvtx_arr =
        moff + 0x10u +
        static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x10u));
    const size_t fshp_grp =
        moff + 0x14u +
        static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x14u));
    const uint16_t fvtx_cnt = rd_be16(bfres.data() + moff + 0x20u);

    for (const auto &fshp : parse_bfres_dict(bfres, fshp_grp)) {
      const size_t fshp_off = fshp.data_off;
      if (fshp_off + 0x28u > bfres.size())
        continue;
      const uint16_t vtx_idx = rd_be16(bfres.data() + fshp_off + 0x12u);
      const uint8_t lod_cnt = bfres[fshp_off + 0x17u];
      if (vtx_idx >= fvtx_cnt || lod_cnt == 0u)
        continue;

      const size_t voff = fvtx_arr + static_cast<size_t>(vtx_idx) * 0x20u;
      if (voff + 0x20u > bfres.size())
        continue;
      const uint8_t attr_cnt = bfres[voff + 0x04u];
      const uint8_t buf_cnt = bfres[voff + 0x05u];
      const uint32_t vtx_cnt = rd_be32(bfres.data() + voff + 0x08u);
      const size_t attr_arr =
          voff + 0x10u +
          static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x10u));
      const size_t buf_arr =
          voff + 0x18u +
          static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x18u));

      struct AttrDesc {
        int buf = -1;
        uint16_t off = 0;
        uint32_t fmt = 0;
      };
      AttrDesc p0{}, n0{}, u0{};
      for (uint8_t ai = 0; ai < attr_cnt; ++ai) {
        const size_t ao = attr_arr + static_cast<size_t>(ai) * 0x0Cu;
        if (ao + 0x0Cu > bfres.size())
          break;
        const std::string aname = rd_bfres_str(bfres, ao);
        AttrDesc ad{bfres[ao + 4u], rd_be16(bfres.data() + ao + 6u),
                    rd_be32(bfres.data() + ao + 8u)};
        if (aname == "_p0")
          p0 = ad;
        else if (aname == "_n0")
          n0 = ad;
        else if (aname == "_u0")
          u0 = ad;
      }
      if (p0.buf < 0 || p0.buf >= buf_cnt)
        continue;

      auto get_buf = [&](int bi, const uint8_t *&ptr, uint16_t &stride,
                         uint32_t &sz) -> bool {
        if (bi < 0 || bi >= buf_cnt)
          return false;
        const size_t bo = buf_arr + static_cast<size_t>(bi) * 0x18u;
        if (bo + 0x18u > bfres.size())
          return false;
        sz = rd_be32(bfres.data() + bo + 4u);
        stride = rd_be16(bfres.data() + bo + 12u);
        const int32_t drel = rd_bes32(bfres.data() + bo + 20u);
        const int64_t doff = static_cast<int64_t>(bo + 20u) + drel;
        if (doff < 0 || static_cast<size_t>(doff) + sz > bfres.size())
          return false;
        ptr = bfres.data() + doff;
        return true;
      };

      const uint8_t *p_ptr = nullptr;
      uint16_t p_st = 0;
      uint32_t p_sz = 0;
      if (!get_buf(p0.buf, p_ptr, p_st, p_sz) || p_st == 0)
        continue;
      const uint8_t *n_ptr = nullptr;
      uint16_t n_st = 0;
      uint32_t n_sz = 0;
      get_buf(n0.buf, n_ptr, n_st, n_sz);

      const size_t lod_arr =
          fshp_off + 0x24u +
          static_cast<size_t>(rd_bes32(bfres.data() + fshp_off + 0x24u));
      if (lod_arr + 0x1Cu > bfres.size())
        continue;
      const uint32_t icnt = rd_be32(bfres.data() + lod_arr + 8u);
      const int32_t ib_rel = rd_bes32(bfres.data() + lod_arr + 20u);
      const size_t ibo =
          static_cast<size_t>(static_cast<int64_t>(lod_arr + 20u) + ib_rel);
      if (ibo + 0x18u > bfres.size())
        continue;
      const uint32_t isz = rd_be32(bfres.data() + ibo + 4u);
      const int32_t id_rel = rd_bes32(bfres.data() + ibo + 20u);
      const size_t id_off =
          static_cast<size_t>(static_cast<int64_t>(ibo + 20u) + id_rel);
      const bool idx_is_32 = (icnt > 0u && isz >= icnt * 4u);
      const size_t idx_bytes = icnt * (idx_is_32 ? 4u : 2u);
      if (icnt < 3u || id_off + idx_bytes > bfres.size())
        continue;

      StudioSubmesh sub{};
      sub.name = fshp.name.empty() ? archive_tag : fshp.name;
      sub.source_format = "BFRES";
      sub.slot = archive_slot;

      const std::string low_name = to_lower_ascii(sub.name);
      if (low_name.find("eye") != std::string::npos) {
        sub.slot = StudioPartSlot::Eyes;
        sub.tint_mode = StudioTintMode::EyeColor;
      } else if (low_name.find("hair") != std::string::npos) {
        sub.slot = StudioPartSlot::Hair;
        sub.tint_mode = StudioTintMode::InkColor;
      } else if (low_name.find("skin") != std::string::npos ||
                 low_name.find("body") != std::string::npos) {
        sub.slot = StudioPartSlot::Body;
        sub.tint_mode = StudioTintMode::SkinColor;
      } else if (archive_slot == StudioPartSlot::Headgear) {
        sub.color_r = 0.25f;
        sub.color_g = 0.65f;
        sub.color_b = 0.92f;
      } else if (archive_slot == StudioPartSlot::Clothes) {
        sub.color_r = 0.92f;
        sub.color_g = 0.88f;
        sub.color_b = 0.28f;
      } else if (archive_slot == StudioPartSlot::Shoes) {
        sub.color_r = 0.92f;
        sub.color_g = 0.92f;
        sub.color_b = 0.95f;
      }

      sub.verts.resize(vtx_cnt);
      float min_y = 1e9f, max_y = -1e9f;
      for (uint32_t vi = 0; vi < vtx_cnt; ++vi) {
        StudioVertex v{};
        const size_t off = static_cast<size_t>(vi) * p_st + p0.off;
        if ((p0.fmt == 0x80Fu || p0.fmt == 0x80Eu) && off + 6u <= p_sz) {
          v.x = half_to_float(rd_be16(p_ptr + off + 0u));
          v.y = half_to_float(rd_be16(p_ptr + off + 2u));
          v.z = half_to_float(rd_be16(p_ptr + off + 4u));
        } else if (off + 12u <= p_sz) {
          v.x = rd_bef32(p_ptr + off + 0u);
          v.y = rd_bef32(p_ptr + off + 4u);
          v.z = rd_bef32(p_ptr + off + 8u);
        }
        if (n_ptr && n_st > 0) {
          const size_t noff = static_cast<size_t>(vi) * n_st + n0.off;
          if (n0.fmt == 0x811u && noff + 12u <= n_sz) {
            v.nx = rd_bef32(n_ptr + noff + 0u);
            v.ny = rd_bef32(n_ptr + noff + 4u);
            v.nz = rd_bef32(n_ptr + noff + 8u);
          } else if (noff + 4u <= n_sz) {
            const uint32_t np = rd_be32(n_ptr + noff);
            v.nx = decode_snorm10(np);
            v.ny = decode_snorm10(np >> 10u);
            v.nz = decode_snorm10(np >> 20u);
          }
        }
        min_y = std::min(min_y, v.y);
        max_y = std::max(max_y, v.y);
        sub.verts[vi] = v;
      }

      // Splatoon gear .szs files are authored in attach-bone local space:
      // align Headgear/Clothes/Shoes to canonical character body height.
      float y_shift = 0.0f;
      if (sub.slot == StudioPartSlot::Headgear && max_y < 7.0f) {
        y_shift = kHeadBindY;
      } else if (sub.slot == StudioPartSlot::Clothes && max_y < 6.0f) {
        y_shift = 5.45f;
      } else if (sub.slot == StudioPartSlot::Shoes && min_y < -0.2f) {
        y_shift = -min_y;
      }
      if (y_shift != 0.0f) {
        for (auto &v : sub.verts)
          v.y += y_shift;
      }

      sub.indices.resize(icnt);
      for (uint32_t k = 0; k < icnt; ++k) {
        uint32_t idx = idx_is_32
                           ? rd_be32(bfres.data() + id_off +
                                     static_cast<size_t>(k) * 4u)
                           : rd_be16(bfres.data() + id_off +
                                     static_cast<size_t>(k) * 2u);
        if (idx >= vtx_cnt)
          idx = 0u;
        sub.indices[k] = idx;
      }
      if (!n_ptr)
        recompute_submesh_normals(sub);
      out_meshes.push_back(std::move(sub));
    }
  }
  for (auto &m : out_meshes) {
    if (m.uid == 0u)
      m.uid = next_studio_part_uid();
    if (m.slot != StudioPartSlot::Hair && m.slot != StudioPartSlot::Headgear)
      center_submesh_pivot(m);
  }
  return !out_meshes.empty();
}

} // namespace

StudioVec3 vec3_cross(const StudioVec3 &a, const StudioVec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

float vec3_dot(const StudioVec3 &a, const StudioVec3 &b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

float vec3_length(const StudioVec3 &v) {
  return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

StudioVec3 vec3_normalize(const StudioVec3 &v) {
  const float len = vec3_length(v);
  if (len <= 1e-6f)
    return {0.0f, 1.0f, 0.0f};
  return {v.x / len, v.y / len, v.z / len};
}

StudioMat4 StudioMat4::identity() {
  StudioMat4 r{};
  r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
  return r;
}

StudioMat4 StudioMat4::perspective(float fov_deg, float aspect, float znear,
                                   float zfar) {
  StudioMat4 r{};
  const float f = 1.0f / std::tan(fov_deg * 0.5f * kDegToRad);
  r.m[0] = f / std::max(0.01f, aspect);
  r.m[5] = f;
  r.m[10] = (zfar + znear) / (znear - zfar);
  r.m[11] = -1.0f;
  r.m[14] = (2.0f * zfar * znear) / (znear - zfar);
  return r;
}

StudioMat4 StudioMat4::look_at(const StudioVec3 &eye, const StudioVec3 &target,
                               const StudioVec3 &up) {
  const StudioVec3 f = vec3_normalize(target - eye);
  const StudioVec3 s = vec3_normalize(vec3_cross(f, up));
  const StudioVec3 u = vec3_cross(s, f);
  StudioMat4 r = identity();
  r.m[0] = s.x;
  r.m[4] = s.y;
  r.m[8] = s.z;
  r.m[1] = u.x;
  r.m[5] = u.y;
  r.m[9] = u.z;
  r.m[2] = -f.x;
  r.m[6] = -f.y;
  r.m[10] = -f.z;
  r.m[12] = -vec3_dot(s, eye);
  r.m[13] = -vec3_dot(u, eye);
  r.m[14] = vec3_dot(f, eye);
  return r;
}

StudioMat4 StudioMat4::translation(float x, float y, float z) {
  StudioMat4 r = identity();
  r.m[12] = x;
  r.m[13] = y;
  r.m[14] = z;
  return r;
}

StudioMat4 StudioMat4::scale(float x, float y, float z) {
  StudioMat4 r{};
  r.m[0] = x;
  r.m[5] = y;
  r.m[10] = z;
  r.m[15] = 1.0f;
  return r;
}

StudioMat4 StudioMat4::rotation_xyz(float rx_deg, float ry_deg, float rz_deg) {
  const float rx = rx_deg * kDegToRad;
  const float ry = ry_deg * kDegToRad;
  const float rz = rz_deg * kDegToRad;
  const float cx = std::cos(rx), sx = std::sin(rx);
  const float cy = std::cos(ry), sy = std::sin(ry);
  const float cz = std::cos(rz), sz = std::sin(rz);

  StudioMat4 mx = identity();
  mx.m[5] = cx;
  mx.m[6] = sx;
  mx.m[9] = -sx;
  mx.m[10] = cx;

  StudioMat4 my = identity();
  my.m[0] = cy;
  my.m[2] = -sy;
  my.m[8] = sy;
  my.m[10] = cy;

  StudioMat4 mz = identity();
  mz.m[0] = cz;
  mz.m[1] = sz;
  mz.m[4] = -sz;
  mz.m[5] = cz;

  return mz * my * mx;
}

StudioMat4 StudioMat4::operator*(const StudioMat4 &rhs) const {
  StudioMat4 r{};
  for (int c = 0; c < 4; ++c) {
    for (int row = 0; row < 4; ++row) {
      float sum = 0.0f;
      for (int k = 0; k < 4; ++k) {
        sum += m[k * 4 + row] * rhs.m[c * 4 + k];
      }
      r.m[c * 4 + row] = sum;
    }
  }
  return r;
}

StudioVec3 StudioMat4::transform_point(const StudioVec3 &p) const {
  return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
          m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
          m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
}

StudioVec3 StudioMat4::transform_dir(const StudioVec3 &d) const {
  return {m[0] * d.x + m[4] * d.y + m[8] * d.z,
          m[1] * d.x + m[5] * d.y + m[9] * d.z,
          m[2] * d.x + m[6] * d.y + m[10] * d.z};
}

void StudioMat4::project_point(const StudioVec3 &p, float &out_x, float &out_y,
                               float &out_z, float &out_w) const {
  out_x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12];
  out_y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13];
  out_z = m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14];
  out_w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
}

StudioMat4 studio_transform_matrix(const StudioTransform &tf,
                                   const StudioVec3 &pivot) {
  return StudioMat4::translation(pivot.x + tf.pos_x, pivot.y + tf.pos_y,
                                 pivot.z + tf.pos_z) *
         StudioMat4::rotation_xyz(tf.rot_x, tf.rot_y, tf.rot_z) *
         StudioMat4::scale(tf.scale_x, tf.scale_y, tf.scale_z) *
         StudioMat4::translation(-pivot.x, -pivot.y, -pivot.z);
}

size_t StudioScene::total_vertices() const {
  size_t sum = 0u;
  for (const auto &p : parts) {
    if (p.visible)
      sum += p.verts.size();
  }
  return sum;
}

size_t StudioScene::total_triangles() const {
  size_t sum = 0u;
  for (const auto &p : parts) {
    if (p.visible)
      sum += p.indices.size() / 3u;
  }
  return sum;
}

void compute_submesh_bounds(const StudioSubmesh &mesh, StudioVec3 &out_min,
                            StudioVec3 &out_max) {
  out_min = {1e9f, 1e9f, 1e9f};
  out_max = {-1e9f, -1e9f, -1e9f};
  if (mesh.verts.empty()) {
    out_min = {0.0f, 0.0f, 0.0f};
    out_max = {0.0f, 0.0f, 0.0f};
    return;
  }
  const StudioMat4 mat = studio_transform_matrix(mesh.transform, mesh.pivot);
  for (const auto &v : mesh.verts) {
    const StudioVec3 p = mat.transform_point({v.x, v.y, v.z});
    out_min.x = std::min(out_min.x, p.x);
    out_min.y = std::min(out_min.y, p.y);
    out_min.z = std::min(out_min.z, p.z);
    out_max.x = std::max(out_max.x, p.x);
    out_max.y = std::max(out_max.y, p.y);
    out_max.z = std::max(out_max.z, p.z);
  }
}

void recompute_submesh_normals(StudioSubmesh &mesh) {
  if (mesh.verts.empty())
    return;
  std::vector<StudioVec3> acc(mesh.verts.size(), {0.0f, 0.0f, 0.0f});
  for (size_t k = 0; k + 2u < mesh.indices.size(); k += 3u) {
    const uint32_t i0 = mesh.indices[k];
    const uint32_t i1 = mesh.indices[k + 1u];
    const uint32_t i2 = mesh.indices[k + 2u];
    if (i0 >= mesh.verts.size() || i1 >= mesh.verts.size() ||
        i2 >= mesh.verts.size())
      continue;
    const StudioVec3 p0{mesh.verts[i0].x, mesh.verts[i0].y, mesh.verts[i0].z};
    const StudioVec3 p1{mesh.verts[i1].x, mesh.verts[i1].y, mesh.verts[i1].z};
    const StudioVec3 p2{mesh.verts[i2].x, mesh.verts[i2].y, mesh.verts[i2].z};
    const StudioVec3 n = vec3_cross(p1 - p0, p2 - p0);
    acc[i0] = acc[i0] + n;
    acc[i1] = acc[i1] + n;
    acc[i2] = acc[i2] + n;
  }
  for (size_t i = 0; i < mesh.verts.size(); ++i) {
    const StudioVec3 n = vec3_normalize(acc[i]);
    mesh.verts[i].nx = n.x;
    mesh.verts[i].ny = n.y;
    mesh.verts[i].nz = n.z;
  }
}

void apply_transform_to_submesh_inplace(StudioSubmesh &mesh,
                                        const StudioTransform &tf) {
  const StudioMat4 mat = studio_transform_matrix(tf, mesh.pivot);
  for (auto &v : mesh.verts) {
    const StudioVec3 p = mat.transform_point({v.x, v.y, v.z});
    const StudioVec3 n = vec3_normalize(mat.transform_dir({v.nx, v.ny, v.nz}));
    v.x = p.x;
    v.y = p.y;
    v.z = p.z;
    v.nx = n.x;
    v.ny = n.y;
    v.nz = n.z;
  }
  mesh.transform = StudioTransform{};
}

bool load_mesh_obj(const std::string &path, StudioSubmesh &out_mesh,
                   std::string *out_err) {
  std::ifstream in(path);
  if (!in.is_open()) {
    if (out_err)
      *out_err = "Cannot open OBJ file: " + path;
    return false;
  }

  std::vector<StudioVec3> pos;
  std::vector<StudioVec2> uv;
  std::vector<StudioVec3> nrm;
  out_mesh = StudioSubmesh{};
  out_mesh.name = std::filesystem::path(path).stem().string();
  out_mesh.source_path = path;
  out_mesh.source_format = "OBJ";

  bool any_normal = false;
  std::string line;
  while (std::getline(in, line)) {
    const std::string t = trim_ws(line);
    if (t.empty() || t[0] == '#')
      continue;
    std::istringstream iss(t);
    std::string tag;
    if (!(iss >> tag))
      continue;
    if (tag == "v") {
      float x = 0, y = 0, z = 0;
      if (!(iss >> x >> y >> z) || !std::isfinite(x) || !std::isfinite(y) ||
          !std::isfinite(z)) {
        if (out_err)
          *out_err = "Invalid vertex in OBJ";
        return false;
      }
      pos.push_back({x, y, z});
    } else if (tag == "vt") {
      float u = 0, v = 0;
      if (iss >> u >> v)
        uv.push_back({u, v});
    } else if (tag == "vn") {
      float nx = 0, ny = 1, nz = 0;
      if (iss >> nx >> ny >> nz) {
        nrm.push_back(vec3_normalize({nx, ny, nz}));
        any_normal = true;
      }
    } else if (tag == "f") {
      std::vector<uint32_t> face;
      std::string tok;
      while (iss >> tok) {
        int vi = 0, ti = 0, ni = 0;
        const size_t s1 = tok.find('/');
        vi = std::atoi(tok.substr(0, s1).c_str());
        if (s1 != std::string::npos) {
          const size_t s2 = tok.find('/', s1 + 1);
          if (s2 != s1 + 1)
            ti = std::atoi(tok.substr(s1 + 1, s2 - s1 - 1).c_str());
          if (s2 != std::string::npos)
            ni = std::atoi(tok.substr(s2 + 1).c_str());
        }
        const int p_idx =
            vi > 0 ? (vi - 1) : (static_cast<int>(pos.size()) + vi);
        if (p_idx < 0 || static_cast<size_t>(p_idx) >= pos.size()) {
          if (out_err)
            *out_err = "Out-of-range face index in OBJ";
          return false;
        }
        StudioVertex sv{};
        sv.x = pos[p_idx].x;
        sv.y = pos[p_idx].y;
        sv.z = pos[p_idx].z;
        if (ti != 0) {
          const int t_idx =
              ti > 0 ? (ti - 1) : (static_cast<int>(uv.size()) + ti);
          if (t_idx >= 0 && static_cast<size_t>(t_idx) < uv.size()) {
            sv.u = uv[t_idx].x;
            sv.v = uv[t_idx].y;
          }
        }
        if (ni != 0) {
          const int n_idx =
              ni > 0 ? (ni - 1) : (static_cast<int>(nrm.size()) + ni);
          if (n_idx >= 0 && static_cast<size_t>(n_idx) < nrm.size()) {
            sv.nx = nrm[n_idx].x;
            sv.ny = nrm[n_idx].y;
            sv.nz = nrm[n_idx].z;
          }
        }
        face.push_back(static_cast<uint32_t>(out_mesh.verts.size()));
        out_mesh.verts.push_back(sv);
      }
      for (size_t k = 1u; k + 1u < face.size(); ++k) {
        out_mesh.indices.push_back(face[0]);
        out_mesh.indices.push_back(face[k]);
        out_mesh.indices.push_back(face[k + 1u]);
      }
    }
  }

  if (out_mesh.verts.empty() || out_mesh.indices.empty()) {
    if (out_err)
      *out_err = "OBJ has no triangle geometry";
    return false;
  }
  if (!any_normal)
    recompute_submesh_normals(out_mesh);
  return true;
}

bool load_mesh_glb(const std::string &path, StudioSubmesh &out_mesh,
                   std::string *out_err) {
  std::vector<uint8_t> data;
  if (!read_binary_file(path, data)) {
    if (out_err)
      *out_err = "Cannot read GLB file: " + path;
    return false;
  }
  if (data.size() < 12u || std::memcmp(data.data(), "glTF", 4) != 0) {
    if (out_err)
      *out_err = "Invalid GLB header";
    return false;
  }

  std::string json_str;
  std::vector<uint8_t> bin_chunk;
  size_t off = 12u;
  while (off + 8u <= data.size()) {
    const uint32_t chunk_len = rd_le32(data.data() + off);
    const uint32_t chunk_type = rd_le32(data.data() + off + 4u);
    off += 8u;
    if (off + chunk_len > data.size())
      break;
    if (chunk_type == 0x4E4F534Au) {
      json_str.assign(reinterpret_cast<const char *>(data.data() + off),
                      chunk_len);
    } else if (chunk_type == 0x004E4942u) {
      bin_chunk.assign(data.begin() + static_cast<ptrdiff_t>(off),
                       data.begin() + static_cast<ptrdiff_t>(off + chunk_len));
    }
    off += chunk_len;
  }
  if (json_str.empty() || bin_chunk.empty()) {
    if (out_err)
      *out_err = "GLB missing JSON or BIN chunk";
    return false;
  }

  out_mesh = StudioSubmesh{};
  out_mesh.name = std::filesystem::path(path).stem().string();
  out_mesh.source_path = path;
  out_mesh.source_format = "GLB";
  return parse_gltf_json_and_buffers(json_str, {std::move(bin_chunk)}, out_mesh,
                                     out_err);
}

bool load_mesh_gltf(const std::string &path, StudioSubmesh &out_mesh,
                    std::string *out_err) {
  std::vector<uint8_t> raw;
  if (!read_binary_file(path, raw)) {
    if (out_err)
      *out_err = "Cannot read glTF file: " + path;
    return false;
  }
  const std::string json_str(raw.begin(), raw.end());
  const auto buf_objs = json_get_array_objects(json_str, "buffers");
  if (buf_objs.empty()) {
    if (out_err)
      *out_err = "glTF missing buffers array";
    return false;
  }

  const std::filesystem::path base_dir =
      std::filesystem::path(path).parent_path();
  std::vector<std::vector<uint8_t>> buffers;
  buffers.reserve(buf_objs.size());
  for (const auto &bo : buf_objs) {
    std::string uri;
    if (!json_get_string(bo, "uri", uri) || uri.empty()) {
      if (out_err)
        *out_err = "glTF buffer missing URI";
      return false;
    }
    std::vector<uint8_t> bytes;
    const std::string b64_marker = "base64,";
    const size_t bpos = uri.find(b64_marker);
    if (uri.rfind("data:", 0) == 0 && bpos != std::string::npos) {
      if (!decode_base64(uri.substr(bpos + b64_marker.size()), bytes)) {
        if (out_err)
          *out_err = "Failed decoding base64 buffer in glTF";
        return false;
      }
    } else {
      if (!read_binary_file((base_dir / uri).string(), bytes)) {
        if (out_err)
          *out_err = "Missing external glTF buffer: " + uri;
        return false;
      }
    }
    buffers.push_back(std::move(bytes));
  }

  out_mesh = StudioSubmesh{};
  out_mesh.name = std::filesystem::path(path).stem().string();
  out_mesh.source_path = path;
  out_mesh.source_format = "glTF";
  return parse_gltf_json_and_buffers(json_str, buffers, out_mesh, out_err);
}

bool load_mesh_stl(const std::string &path, StudioSubmesh &out_mesh,
                   std::string *out_err) {
  std::vector<uint8_t> data;
  if (!read_binary_file(path, data)) {
    if (out_err)
      *out_err = "Cannot read STL file: " + path;
    return false;
  }

  out_mesh = StudioSubmesh{};
  out_mesh.name = std::filesystem::path(path).stem().string();
  out_mesh.source_path = path;
  out_mesh.source_format = "STL";

  bool is_binary = false;
  if (data.size() >= 84u) {
    const uint32_t tri_cnt = rd_le32(data.data() + 80u);
    if (84ull + static_cast<uint64_t>(tri_cnt) * 50ull == data.size()) {
      is_binary = true;
    }
  }

  if (is_binary) {
    const uint32_t tri_cnt = rd_le32(data.data() + 80u);
    out_mesh.verts.reserve(static_cast<size_t>(tri_cnt) * 3u);
    out_mesh.indices.reserve(static_cast<size_t>(tri_cnt) * 3u);
    for (uint32_t t = 0; t < tri_cnt; ++t) {
      const uint8_t *rec = data.data() + 84u + static_cast<size_t>(t) * 50u;
      const float nx = rd_lef32(rec + 0u);
      const float ny = rd_lef32(rec + 4u);
      const float nz = rd_lef32(rec + 8u);
      for (int k = 0; k < 3; ++k) {
        const uint8_t *vp = rec + 12u + k * 12u;
        StudioVertex v{};
        v.x = rd_lef32(vp + 0u);
        v.y = rd_lef32(vp + 4u);
        v.z = rd_lef32(vp + 8u);
        v.nx = nx;
        v.ny = ny;
        v.nz = nz;
        out_mesh.indices.push_back(static_cast<uint32_t>(out_mesh.verts.size()));
        out_mesh.verts.push_back(v);
      }
    }
  } else {
    const std::string txt(data.begin(), data.end());
    std::istringstream iss(txt);
    std::string tok;
    StudioVec3 cur_n{0.0f, 1.0f, 0.0f};
    while (iss >> tok) {
      if (tok == "normal") {
        iss >> cur_n.x >> cur_n.y >> cur_n.z;
      } else if (tok == "vertex") {
        StudioVertex v{};
        if (iss >> v.x >> v.y >> v.z) {
          v.nx = cur_n.x;
          v.ny = cur_n.y;
          v.nz = cur_n.z;
          out_mesh.indices.push_back(
              static_cast<uint32_t>(out_mesh.verts.size()));
          out_mesh.verts.push_back(v);
        }
      }
    }
  }

  if (out_mesh.verts.empty() || out_mesh.indices.size() < 3u) {
    if (out_err)
      *out_err = "STL has no triangle geometry";
    return false;
  }
  return true;
}

bool load_mesh_bfres_szs(const std::string &szs_path,
                         StudioPartSlot default_slot,
                         std::vector<StudioSubmesh> &out_meshes,
                         std::string *out_err) {
  out_meshes.clear();
  std::vector<uint8_t> raw;
  if (!read_binary_file(szs_path, raw)) {
    if (out_err)
      *out_err = "Cannot read SZS/BFRES file: " + szs_path;
    return false;
  }
  std::vector<uint8_t> decomp;
  if (raw.size() >= 4u && std::memcmp(raw.data(), "Yaz0", 4) == 0) {
    if (!decompress_yaz0(raw.data(), raw.size(), decomp)) {
      if (out_err)
        *out_err = "Yaz0 decompression failed";
      return false;
    }
  } else {
    decomp = std::move(raw);
  }

  const std::string tag = std::filesystem::path(szs_path).stem().string();
  if (decomp.size() >= 4u && std::memcmp(decomp.data(), "SARC", 4) == 0) {
    std::vector<SarcEntryOwned> entries;
    if (!parse_sarc_owned(decomp.data(), decomp.size(), entries)) {
      if (out_err)
        *out_err = "SARC parse failed";
      return false;
    }
    for (const auto &e : entries) {
      if (e.data.size() >= 4u && std::memcmp(e.data.data(), "FRES", 4) == 0) {
        decode_bfres_bytes(e.data, tag, default_slot, out_meshes);
      }
    }
  } else if (decomp.size() >= 4u &&
             std::memcmp(decomp.data(), "FRES", 4) == 0) {
    decode_bfres_bytes(decomp, tag, default_slot, out_meshes);
  }

  if (out_meshes.empty()) {
    if (out_err)
      *out_err = "No BFRES mesh shapes found in " + szs_path;
    return false;
  }
  for (auto &m : out_meshes) {
    m.source_path = szs_path;
    if (m.uid == 0u)
      m.uid = next_studio_part_uid();
    if (m.slot == StudioPartSlot::Headgear || m.slot == StudioPartSlot::Hair)
      m.pivot = {0.0f, kHeadBindY, 0.0f};
    else
      center_submesh_pivot(m);
  }
  return true;
}

bool load_custom_mesh_any(const std::string &path, StudioPartSlot default_slot,
                          StudioSubmesh &out_mesh, std::string *out_err) {
  const std::string ext =
      to_lower_ascii(std::filesystem::path(path).extension().string());
  bool ok = false;
  if (ext == ".obj") {
    ok = load_mesh_obj(path, out_mesh, out_err);
  } else if (ext == ".glb") {
    ok = load_mesh_glb(path, out_mesh, out_err);
  } else if (ext == ".gltf") {
    ok = load_mesh_gltf(path, out_mesh, out_err);
  } else if (ext == ".stl") {
    ok = load_mesh_stl(path, out_mesh, out_err);
  } else if (ext == ".szs" || ext == ".bfres") {
    std::vector<StudioSubmesh> parts;
    if (!load_mesh_bfres_szs(path, default_slot, parts, out_err))
      return false;
    out_mesh = std::move(parts[0]);
    for (size_t i = 1; i < parts.size(); ++i) {
      const uint32_t base_v = static_cast<uint32_t>(out_mesh.verts.size());
      out_mesh.verts.insert(out_mesh.verts.end(), parts[i].verts.begin(),
                            parts[i].verts.end());
      for (uint32_t idx : parts[i].indices)
        out_mesh.indices.push_back(base_v + idx);
    }
    ok = true;
  } else {
    if (out_err)
      *out_err = "Unsupported format '" + ext +
                 "' (supported: .obj, .glb, .gltf, .stl, .szs, .bfres)";
    return false;
  }
  if (!ok)
    return false;
  out_mesh.slot = default_slot;
  out_mesh.uid = next_studio_part_uid();
  center_submesh_pivot(out_mesh);
  return true;
}

bool load_player_pack_character_meshes(
    const std::string &player_pack_path, BodyModelId body_model,
    const HairstyleDef &hairstyle, const HairParamTransform &hair_override,
    bool show_hair, std::vector<StudioSubmesh> &out_meshes,
    std::string *out_err) {
  out_meshes.clear();
  std::vector<uint8_t> pack_raw;
  if (!read_binary_file(player_pack_path, pack_raw)) {
    if (out_err)
      *out_err = "Missing Player.pack at " + player_pack_path;
    return false;
  }
  std::vector<SarcEntryOwned> pack_entries;
  if (!parse_sarc_owned(pack_raw.data(), pack_raw.size(), pack_entries)) {
    if (out_err)
      *out_err = "Invalid Player.pack SARC";
    return false;
  }

  auto extract_archive_bfres = [&](const std::string &key,
                                   std::vector<uint8_t> &out_bfres) -> bool {
    for (const auto &pe : pack_entries) {
      if (pe.name != key)
        continue;
      std::vector<uint8_t> sarc_raw;
      if (!decompress_yaz0(pe.data.data(), pe.data.size(), sarc_raw))
        return false;
      std::vector<SarcEntryOwned> inner;
      if (!parse_sarc_owned(sarc_raw.data(), sarc_raw.size(), inner))
        return false;
      for (const auto &ie : inner) {
        if (ie.data.size() >= 4u &&
            std::memcmp(ie.data.data(), "FRES", 4) == 0) {
          out_bfres = ie.data;
          return true;
        }
      }
    }
    return false;
  };

  const std::string body_key =
      std::string("Model/") + body_archive_name(body_model) + ".szs";
  std::vector<uint8_t> body_bfres;
  if (!extract_archive_bfres(body_key, body_bfres)) {
    if (out_err)
      *out_err = "Missing " + body_key + " inside Player.pack";
    return false;
  }

  std::vector<StudioSubmesh> body_parts;
  decode_bfres_bytes(body_bfres, body_archive_name(body_model),
                     StudioPartSlot::Body, body_parts);

  // Split Player00/01 TeamColor shape into Body (non-hair) vs Hair using bone
  // membership when available, or keep Rival00 separate hair__M_TeamColor.
  auto split_body_teamcolor = [&](const std::vector<uint8_t> &bfres,
                                  StudioSubmesh &tc_mesh,
                                  bool &has_body_out, StudioSubmesh &body_out,
                                  bool &has_hair_out,
                                  StudioSubmesh &hair_out) {
    has_body_out = false;
    has_hair_out = false;
    const int32_t fmdl_grp_rel = rd_bes32(bfres.data() + 0x20u);
    const auto fmdls =
        parse_bfres_dict(bfres, 0x20u + static_cast<size_t>(fmdl_grp_rel));
    if (fmdls.empty())
      return;
    const size_t moff = fmdls[0].data_off;
    const size_t skl =
        moff + 0x0Cu +
        static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x0Cu));
    const size_t fvtx_arr =
        moff + 0x10u +
        static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x10u));
    const size_t fshp_grp =
        moff + 0x14u +
        static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x14u));

    const uint16_t bone_cnt = rd_be16(bfres.data() + skl + 0x08u);
    const uint16_t smooth_cnt = rd_be16(bfres.data() + skl + 0x0Au);
    const uint16_t rigid_cnt = rd_be16(bfres.data() + skl + 0x0Cu);
    const size_t barr =
        skl + 0x14u + static_cast<size_t>(rd_bes32(bfres.data() + skl + 0x14u));
    const size_t mtx_arr =
        skl + 0x18u + static_cast<size_t>(rd_bes32(bfres.data() + skl + 0x18u));

    std::vector<bool> bone_hair(bone_cnt, false);
    for (uint16_t bi = 0; bi < bone_cnt; ++bi) {
      bone_hair[bi] = is_hair_bone_name(
          rd_bfres_str(bfres, barr + static_cast<size_t>(bi) * 0x40u));
    }
    const uint32_t total_mtx =
        static_cast<uint32_t>(smooth_cnt) + static_cast<uint32_t>(rigid_cnt);
    std::vector<bool> mtx_hair(total_mtx, false);
    for (uint32_t mi = 0; mi < total_mtx; ++mi) {
      if (mtx_arr + static_cast<size_t>(mi) * 2u + 2u <= bfres.size()) {
        const uint16_t b =
            rd_be16(bfres.data() + mtx_arr + static_cast<size_t>(mi) * 2u);
        if (b < bone_cnt)
          mtx_hair[mi] = bone_hair[b];
      }
    }

    size_t fshp_off = 0u;
    for (const auto &e : parse_bfres_dict(bfres, fshp_grp)) {
      if (e.name == tc_mesh.name) {
        fshp_off = e.data_off;
        break;
      }
    }
    if (!fshp_off)
      return;

    const uint16_t vtx_idx = rd_be16(bfres.data() + fshp_off + 0x12u);
    const uint8_t skin_cnt = bfres[fshp_off + 0x16u];
    const size_t voff = fvtx_arr + static_cast<size_t>(vtx_idx) * 0x20u;
    const uint8_t attr_cnt = bfres[voff + 0x04u];
    const uint8_t buf_cnt = bfres[voff + 0x05u];
    const size_t attr_arr =
        voff + 0x10u +
        static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x10u));
    const size_t buf_arr =
        voff + 0x18u +
        static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x18u));

    int w0_bi = -1, i0_bi = -1;
    for (uint8_t ai = 0; ai < attr_cnt; ++ai) {
      const size_t ao = attr_arr + static_cast<size_t>(ai) * 0x0Cu;
      const std::string an = rd_bfres_str(bfres, ao);
      if (an == "_w0")
        w0_bi = bfres[ao + 4u];
      else if (an == "_i0")
        i0_bi = bfres[ao + 4u];
    }

    auto get_buf = [&](int bi, const uint8_t *&ptr, uint16_t &st,
                       uint32_t &sz) -> bool {
      if (bi < 0 || bi >= buf_cnt)
        return false;
      const size_t bo = buf_arr + static_cast<size_t>(bi) * 0x18u;
      sz = rd_be32(bfres.data() + bo + 4u);
      st = rd_be16(bfres.data() + bo + 12u);
      const size_t doff =
          static_cast<size_t>(static_cast<int64_t>(bo + 20u) +
                              rd_bes32(bfres.data() + bo + 20u));
      if (doff + sz > bfres.size())
        return false;
      ptr = bfres.data() + doff;
      return true;
    };

    const uint8_t *w0 = nullptr, *i0 = nullptr;
    uint16_t w0_st = 0, i0_st = 0;
    uint32_t w0_sz = 0, i0_sz = 0;
    get_buf(w0_bi, w0, w0_st, w0_sz);
    get_buf(i0_bi, i0, i0_st, i0_sz);

    std::vector<bool> v_is_hair(tc_mesh.verts.size(), false);
    const uint32_t chans =
        std::clamp<uint32_t>(skin_cnt ? skin_cnt : 1u, 1u, 4u);
    for (size_t vi = 0; vi < tc_mesh.verts.size(); ++vi) {
      bool any_h = false;
      if (i0 && vi * i0_st + 4u <= i0_sz) {
        for (uint32_t k = 0; k < chans; ++k) {
          const uint8_t w = (w0 && vi * w0_st + 4u <= w0_sz) ? w0[vi * w0_st + k] : 255u;
          const uint32_t mi = i0[vi * i0_st + k];
          if (w > 0u && mi < total_mtx && mtx_hair[mi])
            any_h = true;
        }
      }
      v_is_hair[vi] = any_h;
    }

    body_out = tc_mesh;
    body_out.name = "Body Mesh";
    body_out.slot = StudioPartSlot::Body;
    body_out.tint_mode = StudioTintMode::SkinColor;
    body_out.verts.clear();
    body_out.indices.clear();

    hair_out = tc_mesh;
    hair_out.name = "Hair";
    hair_out.slot = StudioPartSlot::Hair;
    hair_out.tint_mode = StudioTintMode::InkColor;
    hair_out.verts.clear();
    hair_out.indices.clear();

    std::vector<int32_t> body_map(tc_mesh.verts.size(), -1);
    std::vector<int32_t> hair_map(tc_mesh.verts.size(), -1);
    for (size_t i = 0; i < tc_mesh.verts.size(); ++i) {
      if (v_is_hair[i]) {
        hair_map[i] = static_cast<int32_t>(hair_out.verts.size());
        hair_out.verts.push_back(tc_mesh.verts[i]);
      } else {
        body_map[i] = static_cast<int32_t>(body_out.verts.size());
        body_out.verts.push_back(tc_mesh.verts[i]);
      }
    }
    for (size_t k = 0; k + 2u < tc_mesh.indices.size(); k += 3u) {
      const uint32_t a = tc_mesh.indices[k];
      const uint32_t b = tc_mesh.indices[k + 1u];
      const uint32_t c = tc_mesh.indices[k + 2u];
      if (a >= v_is_hair.size() || b >= v_is_hair.size() || c >= v_is_hair.size())
        continue;
      if (hair_map[a] >= 0 && hair_map[b] >= 0 && hair_map[c] >= 0) {
        hair_out.indices.push_back(static_cast<uint32_t>(hair_map[a]));
        hair_out.indices.push_back(static_cast<uint32_t>(hair_map[b]));
        hair_out.indices.push_back(static_cast<uint32_t>(hair_map[c]));
      } else if (body_map[a] >= 0 && body_map[b] >= 0 && body_map[c] >= 0) {
        body_out.indices.push_back(static_cast<uint32_t>(body_map[a]));
        body_out.indices.push_back(static_cast<uint32_t>(body_map[b]));
        body_out.indices.push_back(static_cast<uint32_t>(body_map[c]));
      }
    }
    has_body_out = !body_out.verts.empty() && !body_out.indices.empty();
    has_hair_out = !hair_out.verts.empty() && !hair_out.indices.empty();
  };

  for (auto &part : body_parts) {
    const std::string low = to_lower_ascii(part.name);
    if (body_model == BodyModelId::Octoling &&
        low.find("hair") != std::string::npos) {
      continue; // We load the selected hairstyle cleanly below
    }
    if (low.find("teamcolor") != std::string::npos) {
      bool hb = false, hh = false;
      StudioSubmesh bsub, hsub;
      split_body_teamcolor(body_bfres, part, hb, bsub, hh, hsub);
      if (hb)
        out_meshes.push_back(std::move(bsub));
      continue;
    }
    if (low.find("eye") != std::string::npos) {
      part.slot = StudioPartSlot::Eyes;
      part.tint_mode = StudioTintMode::EyeColor;
    } else {
      part.slot = StudioPartSlot::Body;
      part.tint_mode = StudioTintMode::SkinColor;
    }
    out_meshes.push_back(std::move(part));
  }

  // Load selected hairstyle mesh
  StudioSubmesh hair_mesh{};
  hair_mesh.name = hairstyle.display_name.empty() ? "Hair" : hairstyle.display_name;
  hair_mesh.slot = StudioPartSlot::Hair;
  hair_mesh.tint_mode = StudioTintMode::InkColor;
  hair_mesh.visible = show_hair;
  hair_mesh.pivot = {0.0f, kHeadBindY, 0.0f};
  hair_mesh.transform = hair_param_to_studio_transform(hair_override);

  if (hairstyle.source == HairSourceKind::ExternalObj &&
      !hairstyle.obj_path.empty()) {
    if (load_mesh_obj(hairstyle.obj_path, hair_mesh, nullptr)) {
      hair_mesh.name = hairstyle.display_name;
      hair_mesh.slot = StudioPartSlot::Hair;
      hair_mesh.tint_mode = StudioTintMode::InkColor;
      hair_mesh.visible = show_hair;
      hair_mesh.pivot = {0.0f, kHeadBindY, 0.0f};
      for (auto &v : hair_mesh.verts) {
        apply_sculpt_and_transform_to_vertex(v, HairSculptPreset::CustomParametric,
                                             hairstyle.custom_transform);
      }
      hair_mesh.transform = hair_param_to_studio_transform(hair_override);
      recompute_submesh_normals(hair_mesh);
      out_meshes.push_back(std::move(hair_mesh));
    }
  } else {
    std::string src_key = "Model/Player00.szs";
    std::string src_shape = "Player00__M_TeamColor";
    if (hairstyle.source == HairSourceKind::BoyNative) {
      src_key = "Model/Player01.szs";
      src_shape = "Player01__M_TeamColor";
    } else if (hairstyle.source == HairSourceKind::OctoNative) {
      src_key = "Model/Rival00.szs";
      src_shape = "hair__M_TeamColor";
    }
    std::vector<uint8_t> src_bfres;
    if (extract_archive_bfres(src_key, src_bfres)) {
      std::vector<StudioSubmesh> src_parts;
      decode_bfres_bytes(src_bfres, src_key, StudioPartSlot::Hair, src_parts);
      bool found = false;
      for (auto &sp : src_parts) {
        if (sp.name != src_shape)
          continue;
        if (hairstyle.source == HairSourceKind::OctoNative) {
          hair_mesh = std::move(sp);
          for (auto &v : hair_mesh.verts)
            v.y += kHeadBindY;
          found = true;
        } else {
          bool hb = false, hh = false;
          StudioSubmesh bsub, hsub;
          split_body_teamcolor(src_bfres, sp, hb, bsub, hh, hsub);
          if (hh) {
            hair_mesh = std::move(hsub);
            found = true;
          }
        }
        break;
      }
      if (found) {
        hair_mesh.name = hairstyle.display_name;
        hair_mesh.slot = StudioPartSlot::Hair;
        hair_mesh.tint_mode = StudioTintMode::InkColor;
        hair_mesh.visible = show_hair;
        hair_mesh.pivot = {0.0f, kHeadBindY, 0.0f};
        if (hairstyle.sculpt != HairSculptPreset::None) {
          for (auto &v : hair_mesh.verts) {
            apply_sculpt_and_transform_to_vertex(v, hairstyle.sculpt,
                                                 hairstyle.custom_transform);
          }
          recompute_submesh_normals(hair_mesh);
        }
        hair_mesh.transform = hair_param_to_studio_transform(hair_override);
        out_meshes.push_back(std::move(hair_mesh));
      }
    }
  }

  for (auto &m : out_meshes) {
    if (m.uid == 0u)
      m.uid = next_studio_part_uid();
    if (m.slot != StudioPartSlot::Hair && m.slot != StudioPartSlot::Headgear)
      center_submesh_pivot(m);
  }
  return !out_meshes.empty();
}

ModelCompatibilityReport check_model_compatibility(const StudioSubmesh &mesh,
                                                   StudioPartSlot target_slot) {
  ModelCompatibilityReport rep{};
  rep.vertex_count = mesh.verts.size();
  rep.triangle_count = mesh.indices.size() / 3u;
  compute_submesh_bounds(mesh, rep.bounds_min, rep.bounds_max);
  const float dx = rep.bounds_max.x - rep.bounds_min.x;
  const float dy = rep.bounds_max.y - rep.bounds_min.y;
  const float dz = rep.bounds_max.z - rep.bounds_min.z;
  rep.max_extent = std::max({dx, dy, dz});

  for (const auto &v : mesh.verts) {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
      rep.errors.push_back("Contains NaN or infinite vertex coordinates.");
      break;
    }
    if (std::fabs(v.nx) + std::fabs(v.ny) + std::fabs(v.nz) > 0.01f)
      rep.has_normals = true;
    if (std::fabs(v.u - 0.5f) > 1e-4f || std::fabs(v.v - 0.5f) > 1e-4f)
      rep.has_uvs = true;
  }

  if (rep.vertex_count < 3u || rep.triangle_count < 1u) {
    rep.errors.push_back("Model has no valid triangles.");
  }
  if (rep.vertex_count > 60000u) {
    rep.errors.push_back(
        "Vertex count (" + std::to_string(rep.vertex_count) +
        ") exceeds Wii U uint16 GX2 vertex budget (60,000 max).");
    rep.instructions.push_back(
        "Decimate the mesh in Blender (< 60,000 vertices) before importing.");
  }
  if (rep.max_extent <= 0.001f) {
    rep.errors.push_back("Model bounding box is near zero.");
  }

  rep.suggested_transform = compute_auto_fit_transform(mesh, target_slot);

  if (rep.errors.empty()) {
    const float cy = 0.5f * (rep.bounds_min.y + rep.bounds_max.y);
    if (target_slot == StudioPartSlot::Hair ||
        target_slot == StudioPartSlot::Headgear) {
      if (rep.max_extent < 1.0f || rep.max_extent > 12.0f) {
        rep.needs_adjustment = true;
        rep.warnings.push_back(
            "Model scale differs from Splatoon head scale (expected ~3-6 units).");
        rep.instructions.push_back(
            "Click 'Auto-Fit to Head' to rescale and align onto the Inkling head.");
      }
      if (cy < 6.5f || cy > 15.5f) {
        rep.needs_adjustment = true;
        rep.warnings.push_back(
            "Model is not centered at head height (Y ~ 11.2 in Splatoon).");
        rep.instructions.push_back(
            "Click 'Auto-Fit to Head' or adjust Position Y in Model Editor.");
      }
    } else if (rep.max_extent < 1.5f || rep.max_extent > 25.0f) {
      rep.needs_adjustment = true;
      rep.warnings.push_back(
          "Model scale differs from Splatoon character scale (~13.5 units tall).");
      rep.instructions.push_back(
          "Click 'Auto-Fit to Body' or adjust Scale in Model Editor.");
    }
    if (!rep.has_uvs) {
      rep.warnings.push_back(
          "No UV coordinates detected (default flat UVs will be generated).");
    }
  }

  rep.compatible = rep.errors.empty();
  return rep;
}

StudioTransform compute_auto_fit_transform(const StudioSubmesh &mesh,
                                           StudioPartSlot target_slot) {
  StudioSubmesh raw = mesh;
  raw.transform = StudioTransform{};
  StudioVec3 bmin{}, bmax{};
  compute_submesh_bounds(raw, bmin, bmax);

  const float dx = std::max(0.001f, bmax.x - bmin.x);
  const float dy = std::max(0.001f, bmax.y - bmin.y);
  const float dz = std::max(0.001f, bmax.z - bmin.z);
  const float max_ext = std::max({dx, dy, dz});
  const float cx = 0.5f * (bmin.x + bmax.x);
  const float cy = 0.5f * (bmin.y + bmax.y);
  const float cz = 0.5f * (bmin.z + bmax.z);

  float desired_ext = 4.2f;
  float target_y = 11.2f;
  if (target_slot == StudioPartSlot::Body) {
    desired_ext = 13.5f;
    target_y = 6.75f;
  } else if (target_slot == StudioPartSlot::Clothes) {
    desired_ext = 5.4f;
    target_y = 6.9f;
  } else if (target_slot == StudioPartSlot::Shoes) {
    desired_ext = 3.2f;
    target_y = 1.3f;
  } else if (target_slot == StudioPartSlot::Accessory) {
    desired_ext = 3.5f;
    target_y = 9.5f;
  }

  const float sc = std::clamp(desired_ext / max_ext, 0.05f, 20.0f);
  StudioTransform tf{};
  tf.scale_x = sc;
  tf.scale_y = sc;
  tf.scale_z = sc;
  tf.pos_x = -cx * sc;
  tf.pos_y = target_y - cy * sc;
  tf.pos_z = -cz * sc;
  return tf;
}

bool export_submesh_to_obj(const StudioSubmesh &mesh, const std::string &out_path,
                           bool bake_transform, std::string *out_err) {
  std::filesystem::path p(out_path);
  std::error_code ec;
  if (!p.parent_path().empty())
    std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream out(out_path, std::ios::trunc);
  if (!out.is_open()) {
    if (out_err)
      *out_err = "Failed to open OBJ for writing: " + out_path;
    return false;
  }
  out << "# Exported by Splatoon Character Studio\n";
  out << "o " << (mesh.name.empty() ? "CustomPart" : mesh.name) << "\n";
  const StudioMat4 mat = bake_transform
                             ? studio_transform_matrix(mesh.transform, mesh.pivot)
                             : StudioMat4::identity();
  for (const auto &v : mesh.verts) {
    const StudioVec3 pt = mat.transform_point({v.x, v.y, v.z});
    out << "v " << pt.x << " " << pt.y << " " << pt.z << "\n";
  }
  for (const auto &v : mesh.verts) {
    out << "vt " << v.u << " " << v.v << "\n";
  }
  for (const auto &v : mesh.verts) {
    const StudioVec3 n = vec3_normalize(mat.transform_dir({v.nx, v.ny, v.nz}));
    out << "vn " << n.x << " " << n.y << " " << n.z << "\n";
  }
  for (size_t k = 0; k + 2u < mesh.indices.size(); k += 3u) {
    const uint32_t a = mesh.indices[k] + 1u;
    const uint32_t b = mesh.indices[k + 1u] + 1u;
    const uint32_t c = mesh.indices[k + 2u] + 1u;
    out << "f " << a << "/" << a << "/" << a << " " << b << "/" << b << "/"
        << b << " " << c << "/" << c << "/" << c << "\n";
  }
  return out.good();
}

bool export_scene_to_obj(const StudioScene &scene, const std::string &out_path,
                         std::string *out_err) {
  std::filesystem::path p(out_path);
  std::error_code ec;
  if (!p.parent_path().empty())
    std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream out(out_path, std::ios::trunc);
  if (!out.is_open()) {
    if (out_err)
      *out_err = "Failed to open OBJ for writing: " + out_path;
    return false;
  }
  out << "# Splatoon Character Studio Export\n";
  uint32_t base_v = 1u;
  for (const auto &part : scene.parts) {
    if (!part.visible || part.verts.empty() || part.indices.empty())
      continue;
    out << "o " << (part.name.empty() ? "Part" : part.name) << "\n";
    const StudioMat4 mat = studio_transform_matrix(part.transform, part.pivot);
    for (const auto &v : part.verts) {
      const StudioVec3 pt = mat.transform_point({v.x, v.y, v.z});
      out << "v " << pt.x << " " << pt.y << " " << pt.z << "\n";
    }
    for (const auto &v : part.verts) {
      out << "vt " << v.u << " " << v.v << "\n";
    }
    for (const auto &v : part.verts) {
      const StudioVec3 n =
          vec3_normalize(mat.transform_dir({v.nx, v.ny, v.nz}));
      out << "vn " << n.x << " " << n.y << " " << n.z << "\n";
    }
    for (size_t k = 0; k + 2u < part.indices.size(); k += 3u) {
      const uint32_t a = base_v + part.indices[k];
      const uint32_t b = base_v + part.indices[k + 1u];
      const uint32_t c = base_v + part.indices[k + 2u];
      out << "f " << a << "/" << a << "/" << a << " " << b << "/" << b << "/"
          << b << " " << c << "/" << c << "/" << c << "\n";
    }
    base_v += static_cast<uint32_t>(part.verts.size());
  }
  return out.good();
}

uint32_t next_studio_part_uid() {
  static std::atomic<uint32_t> s_next_uid{1u};
  return s_next_uid.fetch_add(1u, std::memory_order_relaxed);
}

void center_submesh_pivot(StudioSubmesh &mesh) {
  if (mesh.verts.empty()) {
    mesh.pivot = {0.0f, 0.0f, 0.0f};
    return;
  }
  StudioVec3 mn{1e9f, 1e9f, 1e9f};
  StudioVec3 mx{-1e9f, -1e9f, -1e9f};
  for (const auto &v : mesh.verts) {
    mn.x = std::min(mn.x, v.x);
    mn.y = std::min(mn.y, v.y);
    mn.z = std::min(mn.z, v.z);
    mx.x = std::max(mx.x, v.x);
    mx.y = std::max(mx.y, v.y);
    mx.z = std::max(mx.z, v.z);
  }
  mesh.pivot = {0.5f * (mn.x + mx.x), 0.5f * (mn.y + mx.y),
                0.5f * (mn.z + mx.z)};
}

StudioSubmesh duplicate_submesh(const StudioSubmesh &src) {
  StudioSubmesh copy = src;
  copy.uid = next_studio_part_uid();
  copy.name = (src.name.empty() ? "Part" : src.name) + " Copy";
  copy.is_custom_added = true;
  copy.marked_for_combine = false;
  return copy;
}

void replace_submesh_geometry(StudioSubmesh &dst, const StudioSubmesh &src,
                              bool keep_transform) {
  dst.verts = src.verts;
  dst.indices = src.indices;
  dst.source_path = src.source_path;
  dst.source_format = src.source_format;
  if (!keep_transform)
    dst.transform = src.transform;
  if (dst.slot == StudioPartSlot::Hair || dst.slot == StudioPartSlot::Headgear)
    dst.pivot = {0.0f, kHeadBindY, 0.0f};
  else
    center_submesh_pivot(dst);
}

bool combine_submeshes(const std::vector<StudioSubmesh> &parts,
                       const std::vector<size_t> &indices,
                       const std::string &merged_name,
                       StudioPartSlot merged_slot, StudioSubmesh &out_merged) {
  if (indices.size() < 2u)
    return false;
  out_merged = StudioSubmesh{};
  out_merged.uid = next_studio_part_uid();
  out_merged.name = merged_name.empty() ? "Combined Part" : merged_name;
  out_merged.slot = merged_slot;
  out_merged.visible = true;
  out_merged.is_custom_added = true;
  out_merged.source_format = "Combined";
  if (merged_slot == StudioPartSlot::Hair)
    out_merged.tint_mode = StudioTintMode::InkColor;

  for (size_t idx : indices) {
    if (idx >= parts.size())
      continue;
    const StudioSubmesh &p = parts[idx];
    if (p.verts.empty() || p.indices.empty())
      continue;
    const uint32_t base_v = static_cast<uint32_t>(out_merged.verts.size());
    const StudioMat4 mat = studio_transform_matrix(p.transform, p.pivot);
    for (const auto &v : p.verts) {
      StudioVertex nv = v;
      const StudioVec3 wp = mat.transform_point({v.x, v.y, v.z});
      const StudioVec3 wn =
          vec3_normalize(mat.transform_dir({v.nx, v.ny, v.nz}));
      nv.x = wp.x;
      nv.y = wp.y;
      nv.z = wp.z;
      nv.nx = wn.x;
      nv.ny = wn.y;
      nv.nz = wn.z;
      out_merged.verts.push_back(nv);
    }
    for (uint32_t tri_idx : p.indices)
      out_merged.indices.push_back(base_v + tri_idx);
  }
  if (out_merged.verts.empty() || out_merged.indices.empty())
    return false;
  center_submesh_pivot(out_merged);
  return true;
}

} // namespace char_customizer
