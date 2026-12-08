#include "bfres_customizer.h"

#include "appearance_registry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace char_customizer {

namespace {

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
  float f = 0.0f;
  std::memcpy(&f, &bits, 4);
  return f;
}

void wr_be16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8u);
  p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void wr_be32(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 24u);
  p[1] = static_cast<uint8_t>(v >> 16u);
  p[2] = static_cast<uint8_t>(v >> 8u);
  p[3] = static_cast<uint8_t>(v & 0xFFu);
}

void wr_bes32(uint8_t *p, int32_t v) { wr_be32(p, static_cast<uint32_t>(v)); }

void wr_bef32(uint8_t *p, float f) {
  uint32_t bits = 0;
  std::memcpy(&bits, &f, 4);
  wr_be32(p, bits);
}

size_t align_up(size_t v, size_t a) { return ((v + a - 1u) / a) * a; }

uint32_t sarc_name_hash(const std::string &s) {
  uint32_t h = 0;
  for (unsigned char c : s) {
    h = h * 0x00000065u + c;
  }
  return h;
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

bool read_file_bytes(const std::string &path, std::vector<uint8_t> &out) {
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

bool atomic_write_bytes(const std::string &path,
                        const std::vector<uint8_t> &bytes) {
  const std::filesystem::path p(path);
  const std::filesystem::path tmp(path + ".tmp");
  std::error_code ec;
  std::filesystem::create_directories(p.parent_path(), ec);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
      return false;
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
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

// Unified decoded vertex spanning all 8 Player BFRES streams (_p0, _n0, _t0,
// _w0, _i0, _u0, _u1, _u2).
struct TeamColorVertex {
  float x = 0.0f, y = 0.0f, z = 0.0f;
  float nx = 0.0f, ny = 1.0f, nz = 0.0f;
  std::array<uint8_t, 4> t0{127, 0, 0, 127};
  std::array<uint8_t, 4> w0{255, 0, 0, 0};
  std::array<uint8_t, 4> i0{20, 20, 20, 0};
  std::array<uint8_t, 4> u0{};
  std::array<uint8_t, 4> u1{};
  std::array<uint8_t, 4> u2{};
  bool is_hair = false;
};

struct TeamColorShapeData {
  std::vector<TeamColorVertex> verts;
  std::array<std::vector<uint16_t>, 3> lod_indices{};
  uint32_t lod_count = 0u;
  size_t fvtx_off = 0u;
  size_t fshp_off = 0u;
  uint32_t buf_count = 0u;
  uint32_t vtx_skin_count = 0u;
  bool has_w0 = true;
  int32_t w0_buf_idx = 3;
  int32_t i0_buf_idx = 4;
  int32_t u0_buf_idx = 5;
  int32_t u1_buf_idx = 6;
  int32_t u2_buf_idx = 7;
};

float decode_snorm10(uint32_t bits10) {
  int32_t v = static_cast<int32_t>(bits10 & 0x3FFu);
  if (v & 0x200)
    v -= 0x400;
  return std::max(-1.0f, static_cast<float>(v) / 511.0f);
}

uint32_t encode_snorm10_2(float nx, float ny, float nz) {
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (len > 1e-6f) {
    nx /= len;
    ny /= len;
    nz /= len;
  } else {
    nx = 0.0f;
    ny = 1.0f;
    nz = 0.0f;
  }
  auto q10 = [](float c) -> uint32_t {
    int32_t iv =
        static_cast<int32_t>(std::lround(std::clamp(c, -1.0f, 1.0f) * 511.0f));
    iv = std::clamp(iv, -511, 511);
    return static_cast<uint32_t>(iv) & 0x3FFu;
  };
  return q10(nx) | (q10(ny) << 10u) | (q10(nz) << 20u);
}

bool is_hair_bone_name(const std::string &b) {
  return b == "head" || b.find("Hair") != std::string::npos ||
         b.find("hair") != std::string::npos || b.rfind("nape", 0) == 0;
}

bool extract_teamcolor_shape(const std::vector<uint8_t> &bfres,
                             const std::string &shape_name, bool force_all_hair,
                             TeamColorShapeData &out) {
  out = TeamColorShapeData{};
  if (bfres.size() < 0x40u || std::memcmp(bfres.data(), "FRES", 4) != 0)
    return false;
  const int32_t fmdl_grp_rel = rd_bes32(bfres.data() + 0x20u);
  if (!fmdl_grp_rel)
    return false;
  const auto fmdls =
      parse_bfres_dict(bfres, 0x20u + static_cast<size_t>(fmdl_grp_rel));
  if (fmdls.empty())
    return false;
  const size_t moff = fmdls[0].data_off;

  const size_t skl =
      moff + 0x0Cu + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x0Cu));
  const size_t fvtx_arr =
      moff + 0x10u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x10u));
  const size_t fshp_grp =
      moff + 0x14u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x14u));

  const uint16_t bone_cnt = rd_be16(bfres.data() + skl + 0x08u);
  const uint16_t smooth_cnt = rd_be16(bfres.data() + skl + 0x0Au);
  const uint16_t rigid_cnt = rd_be16(bfres.data() + skl + 0x0Cu);
  const size_t barr =
      skl + 0x14u + static_cast<size_t>(rd_bes32(bfres.data() + skl + 0x14u));
  const size_t mtx_arr =
      skl + 0x18u + static_cast<size_t>(rd_bes32(bfres.data() + skl + 0x18u));

  std::vector<bool> bone_is_hair(bone_cnt, false);
  for (uint16_t bi = 0; bi < bone_cnt; ++bi) {
    bone_is_hair[bi] = is_hair_bone_name(
        rd_bfres_str(bfres, barr + static_cast<size_t>(bi) * 0x40u));
  }
  const uint32_t total_mtx =
      static_cast<uint32_t>(smooth_cnt) + static_cast<uint32_t>(rigid_cnt);
  std::vector<bool> mtx_is_hair(total_mtx, false);
  for (uint32_t mi = 0; mi < total_mtx; ++mi) {
    if (mtx_arr + static_cast<size_t>(mi) * 2u + 2u <= bfres.size()) {
      const uint16_t b =
          rd_be16(bfres.data() + mtx_arr + static_cast<size_t>(mi) * 2u);
      if (b < bone_cnt)
        mtx_is_hair[mi] = bone_is_hair[b];
    }
  }

  size_t fshp_off = 0;
  for (const auto &e : parse_bfres_dict(bfres, fshp_grp)) {
    if (e.name == shape_name) {
      fshp_off = e.data_off;
      break;
    }
  }
  if (fshp_off == 0)
    return false;

  const uint16_t vtx_idx = rd_be16(bfres.data() + fshp_off + 0x12u);
  const uint8_t vtx_skin_cnt = bfres[fshp_off + 0x16u];
  const uint8_t lod_cnt = bfres[fshp_off + 0x17u];
  const size_t voff = fvtx_arr + static_cast<size_t>(vtx_idx) * 0x20u;
  if (voff + 0x20u > bfres.size())
    return false;

  const uint8_t attr_cnt = bfres[voff + 0x04u];
  const uint8_t buf_cnt = bfres[voff + 0x05u];
  const uint32_t vtx_cnt = rd_be32(bfres.data() + voff + 0x08u);
  const size_t attr_arr =
      voff + 0x10u + static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x10u));
  const size_t buf_arr =
      voff + 0x18u + static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x18u));

  out.fvtx_off = voff;
  out.fshp_off = fshp_off;
  out.buf_count = buf_cnt;
  out.vtx_skin_count = vtx_skin_cnt;
  out.lod_count = std::min<uint32_t>(lod_cnt, 3u);

  std::unordered_map<std::string, int> attr_buf;
  for (uint8_t ai = 0; ai < attr_cnt; ++ai) {
    const size_t ao = attr_arr + static_cast<size_t>(ai) * 0x0Cu;
    attr_buf[rd_bfres_str(bfres, ao)] = bfres[ao + 4u];
  }

  auto read_buf_span = [&](int bi, const uint8_t *&ptr, uint16_t &stride,
                           uint32_t &sz) -> bool {
    if (bi < 0 || bi >= buf_cnt)
      return false;
    const size_t bo = buf_arr + static_cast<size_t>(bi) * 0x18u;
    sz = rd_be32(bfres.data() + bo + 4u);
    stride = rd_be16(bfres.data() + bo + 12u);
    const int32_t drel = rd_bes32(bfres.data() + bo + 20u);
    const size_t doff =
        static_cast<size_t>(static_cast<int64_t>(bo + 20u) + drel);
    if (doff + sz > bfres.size())
      return false;
    ptr = bfres.data() + doff;
    return true;
  };

  const uint8_t *p0 = nullptr;
  uint16_t p0_st = 0;
  uint32_t p0_sz = 0;
  const uint8_t *n0 = nullptr;
  uint16_t n0_st = 0;
  uint32_t n0_sz = 0;
  const uint8_t *t0 = nullptr;
  uint16_t t0_st = 0;
  uint32_t t0_sz = 0;
  const uint8_t *w0 = nullptr;
  uint16_t w0_st = 0;
  uint32_t w0_sz = 0;
  const uint8_t *i0 = nullptr;
  uint16_t i0_st = 0;
  uint32_t i0_sz = 0;
  const uint8_t *u0 = nullptr;
  uint16_t u0_st = 0;
  uint32_t u0_sz = 0;
  const uint8_t *u1 = nullptr;
  uint16_t u1_st = 0;
  uint32_t u1_sz = 0;
  const uint8_t *u2 = nullptr;
  uint16_t u2_st = 0;
  uint32_t u2_sz = 0;

  if (!read_buf_span(attr_buf.count("_p0") ? attr_buf["_p0"] : 0, p0, p0_st,
                     p0_sz))
    return false;
  read_buf_span(attr_buf.count("_n0") ? attr_buf["_n0"] : 1, n0, n0_st, n0_sz);
  read_buf_span(attr_buf.count("_t0") ? attr_buf["_t0"] : 2, t0, t0_st, t0_sz);
  out.w0_buf_idx = attr_buf.count("_w0") ? attr_buf["_w0"] : -1;
  out.has_w0 =
      (out.w0_buf_idx >= 0) && read_buf_span(out.w0_buf_idx, w0, w0_st, w0_sz);
  out.i0_buf_idx = attr_buf.count("_i0") ? attr_buf["_i0"] : -1;
  read_buf_span(out.i0_buf_idx, i0, i0_st, i0_sz);
  out.u0_buf_idx = attr_buf.count("_u0") ? attr_buf["_u0"] : -1;
  read_buf_span(out.u0_buf_idx, u0, u0_st, u0_sz);
  out.u1_buf_idx = attr_buf.count("_u1") ? attr_buf["_u1"] : -1;
  read_buf_span(out.u1_buf_idx, u1, u1_st, u1_sz);
  out.u2_buf_idx = attr_buf.count("_u2") ? attr_buf["_u2"] : -1;
  read_buf_span(out.u2_buf_idx, u2, u2_st, u2_sz);

  out.verts.resize(vtx_cnt);
  for (uint32_t vi = 0; vi < vtx_cnt; ++vi) {
    TeamColorVertex v{};
    if (vi * p0_st + 12u <= p0_sz) {
      v.x = rd_bef32(p0 + vi * p0_st + 0u);
      v.y = rd_bef32(p0 + vi * p0_st + 4u);
      v.z = rd_bef32(p0 + vi * p0_st + 8u);
    }
    if (n0 && vi * n0_st + 4u <= n0_sz) {
      const uint32_t np = rd_be32(n0 + vi * n0_st);
      v.nx = decode_snorm10(np);
      v.ny = decode_snorm10(np >> 10u);
      v.nz = decode_snorm10(np >> 20u);
    }
    if (t0 && vi * t0_st + 4u <= t0_sz)
      std::memcpy(v.t0.data(), t0 + vi * t0_st, 4u);
    if (w0 && vi * w0_st + 4u <= w0_sz)
      std::memcpy(v.w0.data(), w0 + vi * w0_st, 4u);
    if (i0 && vi * i0_st + 4u <= i0_sz) {
      std::memcpy(v.i0.data(), i0 + vi * i0_st, 4u);
    } else if (i0 && i0_st == 1u && vi < i0_sz) {
      v.i0 = {i0[vi], i0[vi], i0[vi], 0u};
      v.w0 = {255u, 0u, 0u, 0u};
    }
    if (u0 && vi * u0_st + 4u <= u0_sz)
      std::memcpy(v.u0.data(), u0 + vi * u0_st, 4u);
    if (u1 && vi * u1_st + 4u <= u1_sz)
      std::memcpy(v.u1.data(), u1 + vi * u1_st, 4u);
    if (u2 && vi * u2_st + 4u <= u2_sz)
      std::memcpy(v.u2.data(), u2 + vi * u2_st, 4u);

    if (force_all_hair) {
      v.is_hair = true;
    } else {
      const uint32_t chans =
          std::clamp<uint32_t>(vtx_skin_cnt ? vtx_skin_cnt : 1u, 1u, 4u);
      bool any_hair = false;
      for (uint32_t k = 0; k < chans; ++k) {
        if (!w0 || v.w0[k] > 0u) {
          const uint32_t mi = v.i0[k];
          if (mi < total_mtx && mtx_is_hair[mi])
            any_hair = true;
        }
      }
      v.is_hair = any_hair;
    }
    out.verts[vi] = v;
  }

  const size_t lod_arr =
      fshp_off + 0x24u +
      static_cast<size_t>(rd_bes32(bfres.data() + fshp_off + 0x24u));
  for (uint32_t li = 0; li < out.lod_count; ++li) {
    const size_t lo = lod_arr + static_cast<size_t>(li) * 0x1Cu;
    const uint32_t icnt = rd_be32(bfres.data() + lo + 8u);
    const int32_t ib_rel = rd_bes32(bfres.data() + lo + 20u);
    const size_t ibo =
        static_cast<size_t>(static_cast<int64_t>(lo + 20u) + ib_rel);
    const uint32_t isz = rd_be32(bfres.data() + ibo + 4u);
    const int32_t id_rel = rd_bes32(bfres.data() + ibo + 20u);
    const size_t id_off =
        static_cast<size_t>(static_cast<int64_t>(ibo + 20u) + id_rel);
    if (id_off + icnt * 2u > bfres.size() || icnt * 2u > isz)
      return false;
    out.lod_indices[li].resize(icnt);
    for (uint32_t k = 0; k < icnt; ++k) {
      out.lod_indices[li][k] =
          rd_be16(bfres.data() + id_off + static_cast<size_t>(k) * 2u);
    }
  }
  return true;
}

// Verified Girl/Boy/Octo bind-pose head origin (0.000, 9.7208, 0.000) in
// Player00/Player01/Rival00 FSKL.
constexpr float kHeadBindY = 9.7208f;

void apply_hair_param_transform(TeamColorVertex &v,
                                const HairParamTransform &tf) {
  if (tf.is_identity())
    return;
  float dx = v.x * tf.scale_x;
  float dy = (v.y - kHeadBindY) * tf.scale_y;
  float dz = v.z * tf.scale_z;

  const float rx = (tf.rot_x + tf.tilt_deg) * 0.0174532925f;
  const float ry = tf.rot_y * 0.0174532925f;
  const float rz = tf.rot_z * 0.0174532925f;

  auto rot_xyz = [&](float &x, float &y, float &z) {
    if (rx != 0.0f) {
      const float c = std::cos(rx), s = std::sin(rx);
      const float ny = y * c - z * s;
      const float nz = y * s + z * c;
      y = ny;
      z = nz;
    }
    if (ry != 0.0f) {
      const float c = std::cos(ry), s = std::sin(ry);
      const float nx = x * c + z * s;
      const float nz = -x * s + z * c;
      x = nx;
      z = nz;
    }
    if (rz != 0.0f) {
      const float c = std::cos(rz), s = std::sin(rz);
      const float nx = x * c - y * s;
      const float ny = x * s + y * c;
      x = nx;
      y = ny;
    }
  };

  rot_xyz(dx, dy, dz);
  v.x = dx + tf.offset_x;
  v.y = kHeadBindY + dy + tf.offset_y;
  v.z = dz + tf.offset_z;

  float nx = v.nx / std::max(0.05f, std::fabs(tf.scale_x));
  float ny = v.ny / std::max(0.05f, std::fabs(tf.scale_y));
  float nz = v.nz / std::max(0.05f, std::fabs(tf.scale_z));
  rot_xyz(nx, ny, nz);
  const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (nlen > 1e-6f) {
    v.nx = nx / nlen;
    v.ny = ny / nlen;
    v.nz = nz / nlen;
  }
}

void sculpt_hair_vertex(TeamColorVertex &v, HairSculptPreset preset,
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
      dz -= 0.30f * std::sin(std::clamp(-dy * 0.45f, 0.0f, 3.14159f));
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
    v.x = dx;
    v.y = kHeadBindY + dy;
    v.z = dz;
    apply_hair_param_transform(v, custom_tf);
    return;
  }
  case HairSculptPreset::None:
  default:
    break;
  }

  v.x = dx;
  v.y = kHeadBindY + dy;
  v.z = dz;
}

bool load_external_obj_hair(const std::string &obj_path,
                            const HairParamTransform &tf,
                            std::vector<TeamColorVertex> &out_verts,
                            std::vector<uint16_t> &out_indices) {
  std::ifstream in(obj_path);
  if (!in.is_open())
    return false;

  std::vector<std::array<float, 3>> pos;
  std::vector<std::array<float, 2>> uv;
  std::vector<std::array<float, 3>> nrm;
  out_verts.clear();
  out_indices.clear();

  auto to_u16 = [](float val) -> uint8_t {
    // Pack 0..1 float cleanly into snorm8/unorm8 UV channel (low byte
    // approximation keeps scale consistent)
    const int v =
        static_cast<int>(std::lround(std::clamp(val, -1.0f, 1.0f) * 127.0f));
    return static_cast<uint8_t>(static_cast<int8_t>(std::clamp(v, -127, 127)));
  };
  auto pack_uv_unorm16 = [&](float u, float v_coord,
                             std::array<uint8_t, 4> &dst) {
    // Player M_TeamColor UV streams use GX2 format 0x7 (UNORM_16_16 BE).
    const uint16_t qu = to_u16(u);
    const uint16_t qv = to_u16(v_coord);
    dst[0] = static_cast<uint8_t>(qu >> 8u);
    dst[1] = static_cast<uint8_t>(qu & 0xFFu);
    dst[2] = static_cast<uint8_t>(qv >> 8u);
    dst[3] = static_cast<uint8_t>(qv & 0xFFu);
  };

  std::string line;
  while (std::getline(in, line)) {
    std::istringstream iss(line);
    std::string tag;
    if (!(iss >> tag))
      continue;
    if (tag == "v") {
      float x = 0, y = 0, z = 0;
      if (iss >> x >> y >> z)
        pos.push_back({x, y, z});
    } else if (tag == "vt") {
      float u = 0, vc = 0;
      if (iss >> u >> vc)
        uv.push_back({u, vc});
    } else if (tag == "vn") {
      float nx = 0, ny = 1, nz = 0;
      if (iss >> nx >> ny >> nz)
        nrm.push_back({nx, ny, nz});
    } else if (tag == "f") {
      std::vector<uint16_t> face;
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
        if (p_idx < 0 || static_cast<size_t>(p_idx) >= pos.size())
          return false;

        TeamColorVertex tv{};
        tv.x = pos[p_idx][0];
        tv.y = pos[p_idx][1];
        tv.z = pos[p_idx][2];
        if (ni != 0) {
          const int n_idx =
              ni > 0 ? (ni - 1) : (static_cast<int>(nrm.size()) + ni);
          if (n_idx >= 0 && static_cast<size_t>(n_idx) < nrm.size()) {
            tv.nx = nrm[n_idx][0];
            tv.ny = nrm[n_idx][1];
            tv.nz = nrm[n_idx][2];
          }
        }
        float uu = 0.5f, vv = 0.5f;
        if (ti != 0) {
          const int t_idx =
              ti > 0 ? (ti - 1) : (static_cast<int>(uv.size()) + ti);
          if (t_idx >= 0 && static_cast<size_t>(t_idx) < uv.size()) {
            uu = uv[t_idx][0];
            vv = 1.0f - uv[t_idx][1];
          }
        }
        pack_uv_unorm16(uu, vv, tv.u0);
        tv.u1 = tv.u0;
        tv.u2 = tv.u0;
        tv.i0 = {20u, 20u, 20u, 0u};
        tv.w0 = {255u, 0u, 0u, 0u};
        tv.is_hair = true;
        sculpt_hair_vertex(tv, HairSculptPreset::CustomParametric, tf);

        if (out_verts.size() >= 60000u)
          return false;
        face.push_back(static_cast<uint16_t>(out_verts.size()));
        out_verts.push_back(tv);
      }
      for (size_t k = 1u; k + 1u < face.size(); ++k) {
        out_indices.push_back(face[0]);
        out_indices.push_back(face[k]);
        out_indices.push_back(face[k + 1u]);
      }
    }
  }
  return !out_verts.empty() && !out_indices.empty();
}

// Recompute smooth area-weighted vertex normals for sculpted hair vertices so
// shading stays clean.
void recompute_smooth_normals(std::vector<TeamColorVertex> &verts,
                              size_t start_v, size_t end_v,
                              const std::vector<uint16_t> &indices) {
  if (start_v >= end_v || end_v > verts.size())
    return;
  std::vector<float> acc_x(end_v - start_v, 0.0f);
  std::vector<float> acc_y(end_v - start_v, 0.0f);
  std::vector<float> acc_z(end_v - start_v, 0.0f);

  for (size_t k = 0; k + 2u < indices.size(); k += 3u) {
    const uint16_t i0 = indices[k];
    const uint16_t i1 = indices[k + 1u];
    const uint16_t i2 = indices[k + 2u];
    if (i0 < start_v || i0 >= end_v || i1 < start_v || i1 >= end_v ||
        i2 < start_v || i2 >= end_v)
      continue;
    const auto &v0 = verts[i0];
    const auto &v1 = verts[i1];
    const auto &v2 = verts[i2];
    const float ux = v1.x - v0.x, uy = v1.y - v0.y, uz = v1.z - v0.z;
    const float wx = v2.x - v0.x, wy = v2.y - v0.y, wz = v2.z - v0.z;
    const float fnx = uy * wz - uz * wy;
    const float fny = uz * wx - ux * wz;
    const float fnz = ux * wy - uy * wx;
    for (uint16_t vi : {i0, i1, i2}) {
      acc_x[vi - start_v] += fnx;
      acc_y[vi - start_v] += fny;
      acc_z[vi - start_v] += fnz;
    }
  }

  for (size_t vi = start_v; vi < end_v; ++vi) {
    const float sx = acc_x[vi - start_v];
    const float sy = acc_y[vi - start_v];
    const float sz = acc_z[vi - start_v];
    const float len = std::sqrt(sx * sx + sy * sy + sz * sz);
    if (len > 1e-6f) {
      verts[vi].nx = sx / len;
      verts[vi].ny = sy / len;
      verts[vi].nz = sz / len;
    }
  }
}

void filter_submesh(const std::vector<TeamColorVertex> &src_verts,
                    const std::vector<uint16_t> &src_indices, bool keep_hair,
                    uint16_t index_offset, std::vector<uint16_t> &out_indices) {
  out_indices.clear();
  out_indices.reserve(src_indices.size());
  for (size_t k = 0; k + 2u < src_indices.size(); k += 3u) {
    const uint16_t a = src_indices[k];
    const uint16_t b = src_indices[k + 1u];
    const uint16_t c = src_indices[k + 2u];
    if (a >= src_verts.size() || b >= src_verts.size() || c >= src_verts.size())
      continue;
    const bool tri_hair =
        src_verts[a].is_hair || src_verts[b].is_hair || src_verts[c].is_hair;
    if (tri_hair == keep_hair) {
      out_indices.push_back(static_cast<uint16_t>(a + index_offset));
      out_indices.push_back(static_cast<uint16_t>(b + index_offset));
      out_indices.push_back(static_cast<uint16_t>(c + index_offset));
    }
  }
}

uint16_t tint_rgb565(uint16_t c, float tr, float tg, float tb) {
  const float r = static_cast<float>((c >> 11u) & 31u) / 31.0f;
  const float g = static_cast<float>((c >> 5u) & 63u) / 63.0f;
  const float b = static_cast<float>(c & 31u) / 31.0f;
  const uint32_t nr = static_cast<uint32_t>(
      std::lround(std::clamp(r * tr, 0.0f, 1.0f) * 31.0f));
  const uint32_t ng = static_cast<uint32_t>(
      std::lround(std::clamp(g * tg, 0.0f, 1.0f) * 63.0f));
  const uint32_t nb = static_cast<uint32_t>(
      std::lround(std::clamp(b * tb, 0.0f, 1.0f) * 31.0f));
  return static_cast<uint16_t>((nr << 11u) | (ng << 5u) | nb);
}

// Tints BC1 (0x431, 8-byte blocks) or BC3 (0x433, 16-byte blocks with color
// endpoints at +8..+12) in-place in GX2 memory order, preserving 100% of GX2
// tiling, swizzling, and alpha channels!
void tint_gx2_dxt_blocks(uint8_t *data, uint32_t sz, uint32_t fmt, float tr,
                         float tg, float tb) {
  const bool is_bc1 = (fmt == 0x431u);
  const bool is_bc3 = (fmt == 0x433u);
  if (!is_bc1 && !is_bc3)
    return;
  const uint32_t blk_sz = is_bc1 ? 8u : 16u;
  const uint32_t col_off = is_bc1 ? 0u : 8u;
  for (uint32_t off = 0u; off + blk_sz <= sz; off += blk_sz) {
    uint8_t *cp = data + off + col_off;
    // Wii U BCn stores little-endian 16-bit RGB565 endpoints inside each GX2
    // block
    const uint16_t c0 =
        static_cast<uint16_t>(cp[0] | (static_cast<uint16_t>(cp[1]) << 8u));
    const uint16_t c1 =
        static_cast<uint16_t>(cp[2] | (static_cast<uint16_t>(cp[3]) << 8u));
    const uint16_t nc0 = tint_rgb565(c0, tr, tg, tb);
    const uint16_t nc1 = tint_rgb565(c1, tr, tg, tb);
    // Preserve c0 > c1 ordering flag for BC1 1-bit alpha semantics
    if (is_bc1 && (c0 <= c1) && (nc0 > nc1)) {
      cp[0] = static_cast<uint8_t>(nc1 & 0xFFu);
      cp[1] = static_cast<uint8_t>(nc1 >> 8u);
      cp[2] = static_cast<uint8_t>(nc0 & 0xFFu);
      cp[3] = static_cast<uint8_t>(nc0 >> 8u);
    } else {
      cp[0] = static_cast<uint8_t>(nc0 & 0xFFu);
      cp[1] = static_cast<uint8_t>(nc0 >> 8u);
      cp[2] = static_cast<uint8_t>(nc1 & 0xFFu);
      cp[3] = static_cast<uint8_t>(nc1 >> 8u);
    }
  }
}

bool apply_ftex_tint(std::vector<uint8_t> &bfres, const std::string &tex_name,
                     float tr, float tg, float tb) {
  const int32_t trel = rd_bes32(bfres.data() + 0x24u);
  if (!trel)
    return false;
  for (const auto &te :
       parse_bfres_dict(bfres, 0x24u + static_cast<size_t>(trel))) {
    if (te.name != tex_name)
      continue;
    const size_t to = te.data_off;
    if (to + 0xB8u > bfres.size())
      return false;
    const uint32_t fmt = rd_be32(bfres.data() + to + 24u);
    const uint32_t img_sz = rd_be32(bfres.data() + to + 36u);
    const uint32_t mip_sz = rd_be32(bfres.data() + to + 44u);
    const int32_t img_rel = rd_bes32(bfres.data() + to + 0xB0u);
    const int32_t mip_rel = rd_bes32(bfres.data() + to + 0xB4u);
    if (img_rel && img_sz) {
      const size_t ioff =
          static_cast<size_t>(static_cast<int64_t>(to + 0xB0u) + img_rel);
      if (ioff + img_sz <= bfres.size()) {
        tint_gx2_dxt_blocks(bfres.data() + ioff, img_sz, fmt, tr, tg, tb);
      }
    }
    if (mip_rel && mip_sz) {
      const size_t moff =
          static_cast<size_t>(static_cast<int64_t>(to + 0xB4u) + mip_rel);
      if (moff + mip_sz <= bfres.size()) {
        tint_gx2_dxt_blocks(bfres.data() + moff, mip_sz, fmt, tr, tg, tb);
      }
    }
    return true;
  }
  return false;
}

bool append_fmdl_teamcolor_buffers(
    std::vector<uint8_t> &bfres, const TeamColorShapeData &target_meta,
    const std::vector<TeamColorVertex> &verts,
    const std::array<std::vector<uint16_t>, 3> &lods, bool write_skin_weights) {
  if (verts.empty() || verts.size() > 65000u || lods[0].empty())
    return false;
  const uint32_t vtx_cnt = static_cast<uint32_t>(verts.size());
  const size_t voff = target_meta.fvtx_off;
  const size_t buf_arr =
      voff + 0x18u + static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x18u));

  auto append_aligned = [&](const uint8_t *src, size_t len,
                            size_t align) -> size_t {
    const size_t off = align_up(bfres.size(), align);
    bfres.resize(off + len, 0u);
    std::memcpy(bfres.data() + off, src, len);
    return off;
  };

  // Pack all 8 buffers matching original strides
  std::vector<uint8_t> b_p0(vtx_cnt * 16u, 0u);
  std::vector<uint8_t> b_n0(vtx_cnt * 4u, 0u);
  std::vector<uint8_t> b_t0(vtx_cnt * 4u, 0u);
  std::vector<uint8_t> b_w0(vtx_cnt * 4u, 0u);
  std::vector<uint8_t> b_i0(vtx_cnt * 4u, 0u);
  std::vector<uint8_t> b_i0_1b(vtx_cnt, 20u);
  std::vector<uint8_t> b_u0(vtx_cnt * 4u, 0u);
  std::vector<uint8_t> b_u1(vtx_cnt * 4u, 0u);
  std::vector<uint8_t> b_u2(vtx_cnt * 4u, 0u);

  float min_x = 1e9f, max_x = -1e9f;
  float min_y = 1e9f, max_y = -1e9f;
  float min_z = 1e9f, max_z = -1e9f;

  for (uint32_t i = 0; i < vtx_cnt; ++i) {
    const auto &v = verts[i];
    wr_bef32(b_p0.data() + i * 16u + 0u, v.x);
    wr_bef32(b_p0.data() + i * 16u + 4u, v.y);
    wr_bef32(b_p0.data() + i * 16u + 8u, v.z);
    wr_be32(b_n0.data() + i * 4u, encode_snorm10_2(v.nx, v.ny, v.nz));
    std::memcpy(b_t0.data() + i * 4u, v.t0.data(), 4u);
    std::memcpy(b_w0.data() + i * 4u, v.w0.data(), 4u);
    std::memcpy(b_i0.data() + i * 4u, v.i0.data(), 4u);
    b_i0_1b[i] = v.i0[0];
    std::memcpy(b_u0.data() + i * 4u, v.u0.data(), 4u);
    std::memcpy(b_u1.data() + i * 4u, v.u1.data(), 4u);
    std::memcpy(b_u2.data() + i * 4u, v.u2.data(), 4u);
    min_x = std::min(min_x, v.x);
    max_x = std::max(max_x, v.x);
    min_y = std::min(min_y, v.y);
    max_y = std::max(max_y, v.y);
    min_z = std::min(min_z, v.z);
    max_z = std::max(max_z, v.z);
  }

  auto patch_vbuf = [&](int bi, const std::vector<uint8_t> &data) {
    if (bi < 0 || static_cast<uint32_t>(bi) >= target_meta.buf_count)
      return;
    const size_t bo = buf_arr + static_cast<size_t>(bi) * 0x18u;
    const size_t new_off = append_aligned(data.data(), data.size(), 64u);
    wr_be32(bfres.data() + bo + 4u, static_cast<uint32_t>(data.size()));
    wr_bes32(bfres.data() + bo + 20u,
             static_cast<int32_t>(static_cast<int64_t>(new_off) -
                                  static_cast<int64_t>(bo + 20u)));
  };

  wr_be32(bfres.data() + voff + 8u, vtx_cnt);
  patch_vbuf(0, b_p0);
  patch_vbuf(1, b_n0);
  patch_vbuf(2, b_t0);
  if (write_skin_weights && target_meta.w0_buf_idx >= 0)
    patch_vbuf(target_meta.w0_buf_idx, b_w0);
  if (target_meta.i0_buf_idx >= 0) {
    patch_vbuf(target_meta.i0_buf_idx,
               (target_meta.w0_buf_idx >= 0) ? b_i0 : b_i0_1b);
  }
  patch_vbuf(target_meta.u0_buf_idx, b_u0);
  patch_vbuf(target_meta.u1_buf_idx, b_u1);
  patch_vbuf(target_meta.u2_buf_idx, b_u2);

  // Patch all LOD index buffers & submesh counts on FSHP
  const size_t fshp_off = target_meta.fshp_off;
  const size_t lod_arr =
      fshp_off + 0x24u +
      static_cast<size_t>(rd_bes32(bfres.data() + fshp_off + 0x24u));
  for (uint32_t li = 0; li < target_meta.lod_count; ++li) {
    const auto &idx_vec = lods[li].empty() ? lods[0] : lods[li];
    const size_t lo = lod_arr + static_cast<size_t>(li) * 0x1Cu;
    const uint32_t new_icnt = static_cast<uint32_t>(idx_vec.size());
    std::vector<uint8_t> ib_bytes(idx_vec.size() * 2u, 0u);
    for (size_t k = 0; k < idx_vec.size(); ++k) {
      wr_be16(ib_bytes.data() + k * 2u, idx_vec[k]);
    }
    const size_t new_ioff =
        append_aligned(ib_bytes.data(), ib_bytes.size(), 64u);
    wr_be32(bfres.data() + lo + 8u, new_icnt);
    wr_be16(bfres.data() + lo + 12u, 1u);
    const int32_t sub_rel = rd_bes32(bfres.data() + lo + 16u);
    if (sub_rel != 0) {
      const size_t sub =
          static_cast<size_t>(static_cast<int64_t>(lo + 16u) + sub_rel);
      wr_be32(bfres.data() + sub + 0u, 0u);
      wr_be32(bfres.data() + sub + 4u, new_icnt);
    }
    const int32_t ib_rel = rd_bes32(bfres.data() + lo + 20u);
    const size_t ibo =
        static_cast<size_t>(static_cast<int64_t>(lo + 20u) + ib_rel);
    wr_be32(bfres.data() + ibo + 4u, static_cast<uint32_t>(ib_bytes.size()));
    wr_bes32(bfres.data() + ibo + 20u,
             static_cast<int32_t>(static_cast<int64_t>(new_ioff) -
                                  static_cast<int64_t>(ibo + 20u)));
  }

  // Update bounding radius generously so culling never clips stylized S2/S3
  // silhouettes
  const float cx = 0.5f * (min_x + max_x);
  const float cy = 0.5f * (min_y + max_y);
  const float cz = 0.5f * (min_z + max_z);
  const float rx = max_x - cx, ry = max_y - cy, rz = max_z - cz;
  const float rad =
      std::max(6.0f, std::sqrt(rx * rx + ry * ry + rz * rz) + 2.0f);
  wr_bef32(bfres.data() + fshp_off + 0x1Cu, rad);
  return true;
}

void patch_fmdl_name(std::vector<uint8_t> &bfres,
                     const std::string &target_name) {
  if (target_name.empty())
    return;
  const int32_t fmdl_grp_rel = rd_bes32(bfres.data() + 0x20u);
  if (!fmdl_grp_rel)
    return;
  const size_t grp = 0x20u + static_cast<size_t>(fmdl_grp_rel);
  const auto fmdls = parse_bfres_dict(bfres, grp);
  if (fmdls.empty())
    return;
  const size_t moff = fmdls[0].data_off;
  const std::string cur = rd_bfres_str(bfres, moff + 4u);
  if (cur == target_name)
    return;

  // Update FMDL ResDic radix-tree ref_bit on the 1-entry dictionary so name
  // lookups match.
  uint32_t msb = 0u;
  uint8_t last_ch = static_cast<uint8_t>(target_name.back());
  while (last_ch >>= 1u)
    ++msb;
  const uint32_t ref_bit =
      (static_cast<uint32_t>(target_name.size() - 1u) << 3u) | msb;
  if (grp + 8u + 16u + 4u <= bfres.size()) {
    wr_be32(bfres.data() + grp + 8u + 16u + 0u, ref_bit);
  }

  // Append BFRES string-table-style entry (+4 length prefix before
  // null-terminated UTF-8)
  const size_t str_rec = align_up(bfres.size(), 4u);
  bfres.resize(str_rec + 4u + target_name.size() + 1u, 0u);
  wr_be32(bfres.data() + str_rec, static_cast<uint32_t>(target_name.size()));
  std::memcpy(bfres.data() + str_rec + 4u, target_name.data(),
              target_name.size());
  const size_t str_off = str_rec + 4u;

  wr_bes32(bfres.data() + moff + 4u,
           static_cast<int32_t>(static_cast<int64_t>(str_off) -
                                static_cast<int64_t>(moff + 4u)));
  const size_t e_name_rel = grp + 8u + 16u + 8u;
  wr_bes32(bfres.data() + e_name_rel,
           static_cast<int32_t>(static_cast<int64_t>(str_off) -
                                static_cast<int64_t>(e_name_rel)));
}

size_t append_bfres_string(std::vector<uint8_t> &bfres, const std::string &s) {
  const size_t str_rec = align_up(bfres.size(), 4u);
  bfres.resize(str_rec + 4u + s.size() + 1u, 0u);
  wr_be32(bfres.data() + str_rec, static_cast<uint32_t>(s.size()));
  if (!s.empty()) {
    std::memcpy(bfres.data() + str_rec + 4u, s.data(), s.size());
  }
  return str_rec + 4u;
}

bool resdic_get_bit(const std::string &s, uint32_t ref_bit) {
  const size_t byte_idx = static_cast<size_t>(ref_bit >> 3u);
  if (byte_idx >= s.size())
    return false;
  return ((static_cast<uint8_t>(s[byte_idx]) >> (ref_bit & 7u)) & 1u) != 0u;
}

uint32_t resdic_highest_diff_bit(const std::string &a, const std::string &b) {
  const size_t max_bytes = std::max(a.size(), b.size());
  for (size_t i = max_bytes; i > 0u; --i) {
    const size_t idx = i - 1u;
    const uint8_t xa =
        (idx < a.size()) ? static_cast<uint8_t>(a[idx]) : static_cast<uint8_t>(0u);
    const uint8_t xb =
        (idx < b.size()) ? static_cast<uint8_t>(b[idx]) : static_cast<uint8_t>(0u);
    const uint8_t diff = static_cast<uint8_t>(xa ^ xb);
    if (diff != 0u) {
      for (int bit = 7; bit >= 0; --bit) {
        if ((diff & (1u << bit)) != 0u) {
          return (static_cast<uint32_t>(idx) << 3u) |
                 static_cast<uint32_t>(bit);
        }
      }
    }
  }
  return 0u;
}

bool lookup_bfres_resdic(const std::vector<uint8_t> &bfres, size_t grp_off,
                         const std::string &name,
                         size_t *out_data_off = nullptr) {
  if (grp_off == 0u || grp_off + 8u > bfres.size() || name.empty())
    return false;
  const uint32_t cnt = rd_be32(bfres.data() + grp_off + 4u);
  if (cnt == 0u || cnt > 4096u ||
      grp_off + 8u + static_cast<size_t>(cnt + 1u) * 16u > bfres.size())
    return false;

  uint32_t prev_ref = 0xFFFFFFFFu;
  uint16_t cur = rd_be16(bfres.data() + grp_off + 8u + 4u);
  for (uint32_t step = 0u; step <= cnt + 2u; ++step) {
    if (cur == 0u || cur > cnt)
      return false;
    const size_t eoff = grp_off + 8u + static_cast<size_t>(cur) * 16u;
    const uint32_t cur_ref = rd_be32(bfres.data() + eoff);
    if (cur_ref >= prev_ref)
      break;
    prev_ref = cur_ref;
    const uint16_t left = rd_be16(bfres.data() + eoff + 4u);
    const uint16_t right = rd_be16(bfres.data() + eoff + 6u);
    cur = resdic_get_bit(name, cur_ref) ? right : left;
  }
  if (cur == 0u || cur > cnt)
    return false;
  const size_t eoff = grp_off + 8u + static_cast<size_t>(cur) * 16u;
  if (rd_bfres_str(bfres, eoff + 8u) != name)
    return false;
  if (out_data_off) {
    const int32_t drel = rd_bes32(bfres.data() + eoff + 12u);
    if (drel == 0)
      return false;
    const int64_t abs = static_cast<int64_t>(eoff + 12u) + drel;
    if (abs <= 0 || static_cast<size_t>(abs) >= bfres.size())
      return false;
    *out_data_off = static_cast<size_t>(abs);
  }
  return true;
}

size_t build_bfres_resdic(std::vector<uint8_t> &bfres,
                          const std::vector<BfresDictEntry> &entries) {
  struct TrieNode {
    uint32_t ref_bit = 0u;
    uint16_t left = 0u;
    uint16_t right = 0u;
    std::string name;
    size_t name_str_off = 0u;
    size_t data_off = 0u;
  };
  const uint32_t cnt = static_cast<uint32_t>(entries.size());
  std::vector<TrieNode> nodes(static_cast<size_t>(cnt) + 1u);
  nodes[0].ref_bit = 0xFFFFFFFFu;
  nodes[0].left = 0u;
  nodes[0].right = 0u;

  for (uint32_t i = 0u; i < cnt; ++i) {
    const uint16_t idx = static_cast<uint16_t>(i + 1u);
    const std::string &nm = entries[i].name;
    nodes[idx].name = nm;
    nodes[idx].name_str_off = append_bfres_string(bfres, nm);
    nodes[idx].data_off = entries[i].data_off;

    uint16_t prev = 0u;
    uint16_t cur = nodes[0].left;
    while (cur != 0u && nodes[cur].ref_bit < nodes[prev].ref_bit) {
      prev = cur;
      cur = resdic_get_bit(nm, nodes[cur].ref_bit) ? nodes[cur].right
                                                   : nodes[cur].left;
    }
    const uint32_t ref_bit = resdic_highest_diff_bit(nm, nodes[cur].name);
    nodes[idx].ref_bit = ref_bit;

    prev = 0u;
    cur = nodes[0].left;
    bool went_right = false;
    while (cur != 0u && nodes[cur].ref_bit < nodes[prev].ref_bit &&
           nodes[cur].ref_bit > ref_bit) {
      prev = cur;
      went_right = resdic_get_bit(nm, nodes[cur].ref_bit);
      cur = went_right ? nodes[cur].right : nodes[cur].left;
    }
    const bool new_bit = resdic_get_bit(nm, ref_bit);
    nodes[idx].left = new_bit ? cur : idx;
    nodes[idx].right = new_bit ? idx : cur;
    if (went_right)
      nodes[prev].right = idx;
    else
      nodes[prev].left = idx;
  }

  const size_t grp_off = align_up(bfres.size(), 4u);
  const uint32_t dict_size = 8u + (cnt + 1u) * 16u;
  bfres.resize(grp_off + dict_size, 0u);
  wr_be32(bfres.data() + grp_off + 0u, dict_size);
  wr_be32(bfres.data() + grp_off + 4u, cnt);
  for (uint32_t i = 0u; i <= cnt; ++i) {
    const size_t eoff = grp_off + 8u + static_cast<size_t>(i) * 16u;
    wr_be32(bfres.data() + eoff + 0u, nodes[i].ref_bit);
    wr_be16(bfres.data() + eoff + 4u, nodes[i].left);
    wr_be16(bfres.data() + eoff + 6u, nodes[i].right);
    if (i > 0u) {
      if (nodes[i].name_str_off != 0u) {
        wr_bes32(bfres.data() + eoff + 8u,
                 static_cast<int32_t>(static_cast<int64_t>(nodes[i].name_str_off) -
                                      static_cast<int64_t>(eoff + 8u)));
      }
      if (nodes[i].data_off != 0u) {
        wr_bes32(bfres.data() + eoff + 12u,
                 static_cast<int32_t>(static_cast<int64_t>(nodes[i].data_off) -
                                      static_cast<int64_t>(eoff + 12u)));
      }
    }
  }
  return grp_off;
}

bool copy_ftex_record(std::vector<uint8_t> &dst_bfres,
                      const std::vector<uint8_t> &src_bfres,
                      size_t src_ftex_off, const std::string &dst_name,
                      std::vector<BfresDictEntry> &ftex_entries,
                      size_t *out_name_off = nullptr,
                      size_t *out_ftex_off = nullptr) {
  if (src_ftex_off == 0u || src_ftex_off + 0xC0u > src_bfres.size())
    return false;

  const uint32_t img_sz = rd_be32(src_bfres.data() + src_ftex_off + 0x24u);
  const uint32_t mip_sz = rd_be32(src_bfres.data() + src_ftex_off + 0x2Cu);
  uint32_t raw_align = rd_be32(src_bfres.data() + src_ftex_off + 0x3Cu);
  if (raw_align < 0x1000u || raw_align > 0x10000u ||
      (raw_align & (raw_align - 1u)) != 0u) {
    raw_align = 0x1000u;
  }
  const int32_t src_img_rel =
      rd_bes32(src_bfres.data() + src_ftex_off + 0xB0u);
  const int64_t src_img_off =
      static_cast<int64_t>(src_ftex_off + 0xB0u) + src_img_rel;
  if (src_img_rel == 0 || src_img_off < 0 ||
      static_cast<size_t>(src_img_off) + img_sz > src_bfres.size())
    return false;

  size_t src_mip_off = 0u;
  if (mip_sz > 0u) {
    const int32_t src_mip_rel =
        rd_bes32(src_bfres.data() + src_ftex_off + 0xB4u);
    const int64_t abs_mip =
        static_cast<int64_t>(src_ftex_off + 0xB4u) + src_mip_rel;
    if (src_mip_rel == 0 || abs_mip < 0 ||
        static_cast<size_t>(abs_mip) + mip_sz > src_bfres.size())
      return false;
    src_mip_off = static_cast<size_t>(abs_mip);
  }

  const std::string path_str =
      rd_bfres_str(src_bfres, src_ftex_off + 0xACu);
  const size_t new_name_off = append_bfres_string(dst_bfres, dst_name);
  const size_t new_path_off =
      path_str.empty() ? 0u : append_bfres_string(dst_bfres, path_str);

  const size_t new_ftex_off = align_up(dst_bfres.size(), 4u);
  dst_bfres.resize(new_ftex_off + 0xC0u, 0u);
  std::memcpy(dst_bfres.data() + new_ftex_off,
              src_bfres.data() + src_ftex_off, 0xC0u);

  const size_t new_img_off = align_up(dst_bfres.size(), raw_align);
  dst_bfres.resize(new_img_off + img_sz, 0u);
  std::memcpy(dst_bfres.data() + new_img_off,
              src_bfres.data() + static_cast<size_t>(src_img_off), img_sz);

  size_t new_mip_off = 0u;
  if (mip_sz > 0u) {
    new_mip_off = align_up(dst_bfres.size(), raw_align);
    dst_bfres.resize(new_mip_off + mip_sz, 0u);
    std::memcpy(dst_bfres.data() + new_mip_off,
                src_bfres.data() + src_mip_off, mip_sz);
  }

  wr_bes32(dst_bfres.data() + new_ftex_off + 0xA8u,
           static_cast<int32_t>(static_cast<int64_t>(new_name_off) -
                                static_cast<int64_t>(new_ftex_off + 0xA8u)));
  wr_bes32(dst_bfres.data() + new_ftex_off + 0xACu,
           new_path_off == 0u
               ? 0
               : static_cast<int32_t>(
                     static_cast<int64_t>(new_path_off) -
                     static_cast<int64_t>(new_ftex_off + 0xACu)));
  wr_bes32(dst_bfres.data() + new_ftex_off + 0xB0u,
           static_cast<int32_t>(static_cast<int64_t>(new_img_off) -
                                static_cast<int64_t>(new_ftex_off + 0xB0u)));
  wr_bes32(dst_bfres.data() + new_ftex_off + 0xB4u,
           mip_sz == 0u
               ? 0
               : static_cast<int32_t>(
                     static_cast<int64_t>(new_mip_off) -
                     static_cast<int64_t>(new_ftex_off + 0xB4u)));
  wr_be32(dst_bfres.data() + new_ftex_off + 0xB8u, 0u);
  wr_be32(dst_bfres.data() + new_ftex_off + 0xBCu, 0u);

  ftex_entries.push_back({dst_name, new_ftex_off});
  if (out_name_off)
    *out_name_off = new_name_off;
  if (out_ftex_off)
    *out_ftex_off = new_ftex_off;
  return true;
}

bool clone_single_ftex(std::vector<uint8_t> &dst_bfres,
                       const std::vector<uint8_t> &src_bfres,
                       const std::string &src_name, const std::string &dst_name,
                       std::vector<BfresDictEntry> &ftex_entries) {
  const int32_t src_ftex_rel = rd_bes32(src_bfres.data() + 0x24u);
  if (src_ftex_rel == 0)
    return false;
  const size_t src_ftex_grp = 0x24u + static_cast<size_t>(src_ftex_rel);
  size_t src_ftex_off = 0u;
  if (!lookup_bfres_resdic(src_bfres, src_ftex_grp, src_name, &src_ftex_off)) {
    for (const auto &e : parse_bfres_dict(src_bfres, src_ftex_grp)) {
      if (e.name == src_name) {
        src_ftex_off = e.data_off;
        break;
      }
    }
  }
  return copy_ftex_record(dst_bfres, src_bfres, src_ftex_off, dst_name,
                          ftex_entries);
}

bool clone_source_teamcolor_material(std::vector<uint8_t> &base_bfres,
                                     const std::vector<uint8_t> &src_bfres,
                                     uint16_t &out_hair_mat_idx) {
  if (src_bfres.size() < 0x68u || base_bfres.size() < 0x68u)
    return false;

  const int32_t src_ftex_rel = rd_bes32(src_bfres.data() + 0x24u);
  const int32_t base_ftex_rel = rd_bes32(base_bfres.data() + 0x24u);
  if (src_ftex_rel == 0 || base_ftex_rel == 0)
    return false;

  std::vector<BfresDictEntry> ftex_entries =
      parse_bfres_dict(base_bfres, 0x24u + static_cast<size_t>(base_ftex_rel));
  std::unordered_map<std::string, std::string> suf_to_cloned_tex;
  std::unordered_map<std::string, size_t> cloned_tex_str_off;

  const auto src_ftex_entries =
      parse_bfres_dict(src_bfres, 0x24u + static_cast<size_t>(src_ftex_rel));
  for (const auto &se : src_ftex_entries) {
    static constexpr const char kTeamPrefix[] = "M_TeamColor_";
    static constexpr size_t kPrefixLen = sizeof(kTeamPrefix) - 1u;
    if (se.name.rfind(kTeamPrefix, 0) != 0 || se.data_off == 0u ||
        se.data_off + 0xC0u > src_bfres.size())
      continue;

    const std::string suf = se.name.substr(kPrefixLen);
    const std::string new_tex_name = std::string("HairSrc_") + suf;
    size_t new_name_off = 0u;
    if (!copy_ftex_record(base_bfres, src_bfres, se.data_off, new_tex_name,
                          ftex_entries, &new_name_off))
      return false;

    suf_to_cloned_tex[suf] = new_tex_name;
    cloned_tex_str_off[new_tex_name] = new_name_off;
  }

  if (suf_to_cloned_tex.empty())
    return false;

  const size_t new_ftex_grp = build_bfres_resdic(base_bfres, ftex_entries);
  wr_bes32(base_bfres.data() + 0x24u,
           static_cast<int32_t>(static_cast<int64_t>(new_ftex_grp) - 0x24));
  wr_be16(base_bfres.data() + 0x52u, static_cast<uint16_t>(ftex_entries.size()));

  const int32_t fmdl_grp_rel = rd_bes32(base_bfres.data() + 0x20u);
  const auto fmdls =
      parse_bfres_dict(base_bfres, 0x20u + static_cast<size_t>(fmdl_grp_rel));
  if (fmdls.empty())
    return false;
  const size_t moff = fmdls[0].data_off;
  const size_t old_fmat_grp =
      moff + 0x18u + static_cast<size_t>(rd_bes32(base_bfres.data() + moff + 0x18u));
  std::vector<BfresDictEntry> fmat_entries =
      parse_bfres_dict(base_bfres, old_fmat_grp);
  size_t old_fmat = 0u;
  for (const auto &me : fmat_entries) {
    if (me.name == "M_TeamColor") {
      old_fmat = me.data_off;
      break;
    }
  }
  if (old_fmat == 0u || old_fmat + 0x4Cu > base_bfres.size())
    return false;

  const size_t hair_fmat_name_off =
      append_bfres_string(base_bfres, "M_TeamColor_Hair");

  const uint8_t tex_ref_cnt = base_bfres[old_fmat + 0x11u];
  const int32_t old_tarr_rel = rd_bes32(base_bfres.data() + old_fmat + 0x28u);
  size_t new_tarr = 0u;
  if (tex_ref_cnt > 0u && old_tarr_rel != 0) {
    const size_t old_tarr = static_cast<size_t>(
        static_cast<int64_t>(old_fmat + 0x28u) + old_tarr_rel);
    new_tarr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_tarr + static_cast<size_t>(tex_ref_cnt) * 8u, 0u);
    for (uint8_t ti = 0u; ti < tex_ref_cnt; ++ti) {
      const size_t old_slot = old_tarr + static_cast<size_t>(ti) * 8u;
      const size_t new_slot = new_tarr + static_cast<size_t>(ti) * 8u;
      const int32_t old_srel = rd_bes32(base_bfres.data() + old_slot);
      size_t target_str_off = 0u;
      if (old_srel != 0) {
        const std::string orig_ref = rd_bfres_str(base_bfres, old_slot);
        target_str_off =
            static_cast<size_t>(static_cast<int64_t>(old_slot) + old_srel);
        static constexpr const char kTeamPrefix[] = "M_TeamColor_";
        if (orig_ref.rfind(kTeamPrefix, 0) == 0) {
          const auto it = suf_to_cloned_tex.find(orig_ref.substr(12));
          if (it != suf_to_cloned_tex.end()) {
            target_str_off = cloned_tex_str_off[it->second];
          }
        }
      }
      if (target_str_off != 0u) {
        wr_bes32(base_bfres.data() + new_slot,
                 static_cast<int32_t>(static_cast<int64_t>(target_str_off) -
                                      static_cast<int64_t>(new_slot)));
      }
      wr_be32(base_bfres.data() + new_slot + 4u, 0u);
    }
  }

  const size_t new_fmat = align_up(base_bfres.size(), 4u);
  base_bfres.resize(new_fmat + 0x4Cu, 0u);
  std::memcpy(base_bfres.data() + new_fmat, base_bfres.data() + old_fmat, 0x4Cu);
  wr_bes32(base_bfres.data() + new_fmat + 0x04u,
           static_cast<int32_t>(static_cast<int64_t>(hair_fmat_name_off) -
                                static_cast<int64_t>(new_fmat + 0x04u)));
  wr_be16(base_bfres.data() + new_fmat + 0x0Cu,
          static_cast<uint16_t>(fmat_entries.size()));
  wr_bes32(base_bfres.data() + new_fmat + 0x28u,
           new_tarr == 0u
               ? 0
               : static_cast<int32_t>(static_cast<int64_t>(new_tarr) -
                                      static_cast<int64_t>(new_fmat + 0x28u)));

  static constexpr size_t kFmatRelOffsets[] = {
      0x1Cu, 0x20u, 0x24u, 0x2Cu, 0x30u, 0x34u, 0x38u, 0x3Cu, 0x40u, 0x44u, 0x48u};
  const int64_t fmat_delta =
      static_cast<int64_t>(old_fmat) - static_cast<int64_t>(new_fmat);
  for (size_t off : kFmatRelOffsets) {
    const int32_t r = rd_bes32(base_bfres.data() + old_fmat + off);
    if (r != 0) {
      wr_bes32(base_bfres.data() + new_fmat + off,
               static_cast<int32_t>(static_cast<int64_t>(r) + fmat_delta));
    }
  }

  out_hair_mat_idx = static_cast<uint16_t>(fmat_entries.size());
  fmat_entries.push_back({"M_TeamColor_Hair", new_fmat});
  const size_t new_fmat_grp = build_bfres_resdic(base_bfres, fmat_entries);
  wr_bes32(base_bfres.data() + moff + 0x18u,
           static_cast<int32_t>(static_cast<int64_t>(new_fmat_grp) -
                                static_cast<int64_t>(moff + 0x18u)));
  wr_be16(base_bfres.data() + moff + 0x24u,
          static_cast<uint16_t>(fmat_entries.size()));
  return true;
}

// Deep-clones a source FMAT (including RenderInfo, RenderState, ShaderAssign,
// TexRef, Sampler, ShaderParam + data, UserData, and volatile flags) into
// dst_bfres, resolving every TexRef against dst_ftex_map.
bool deep_clone_fmat_from_bfres(
    std::vector<uint8_t> &dst_bfres, const std::vector<uint8_t> &src_bfres,
    size_t src_fmat_off, uint16_t dst_sec_idx,
    const std::unordered_map<std::string, size_t> &dst_ftex_map,
    size_t &out_new_fmat_off) {
  if (src_fmat_off == 0u || src_fmat_off + 0x4Cu > src_bfres.size())
    return false;

  auto wr_rel = [&](size_t field_off, size_t target_off) {
    wr_bes32(dst_bfres.data() + field_off,
             static_cast<int32_t>(static_cast<int64_t>(target_off) -
                                  static_cast<int64_t>(field_off)));
  };
  auto resolve_rel = [&](size_t field_off, size_t &out_off) -> bool {
    const int32_t rel = rd_bes32(src_bfres.data() + field_off);
    if (rel == 0)
      return false;
    const int64_t abs = static_cast<int64_t>(field_off) + rel;
    if (abs < 0 || static_cast<size_t>(abs) >= src_bfres.size())
      return false;
    out_off = static_cast<size_t>(abs);
    return true;
  };
  auto read_cstr = [&](size_t off) -> std::string {
    std::string out;
    for (size_t i = off; i < src_bfres.size() && src_bfres[i] != 0u; ++i)
      out.push_back(static_cast<char>(src_bfres[i]));
    return out;
  };

  const std::string fmat_name = rd_bfres_str(src_bfres, src_fmat_off + 0x04u);
  const uint8_t smp_cnt = src_bfres[src_fmat_off + 0x10u];
  const uint8_t tex_cnt = src_bfres[src_fmat_off + 0x11u];
  const uint16_t prm_cnt = rd_be16(src_bfres.data() + src_fmat_off + 0x12u);
  const uint16_t prm_sz = rd_be16(src_bfres.data() + src_fmat_off + 0x16u);

  const size_t new_fmat = align_up(dst_bfres.size(), 4u);
  dst_bfres.resize(new_fmat + 0x4Cu, 0u);
  std::memcpy(dst_bfres.data() + new_fmat, src_bfres.data() + src_fmat_off,
              0x4Cu);
  wr_be16(dst_bfres.data() + new_fmat + 0x0Cu, dst_sec_idx);
  const size_t fmat_name_off = append_bfres_string(dst_bfres, fmat_name);
  wr_rel(new_fmat + 0x04u, fmat_name_off);
  wr_be32(dst_bfres.data() + new_fmat + 0x48u, 0u);

  // 1. RenderInfo ResDic (+0x1C)
  size_t src_ri_grp = 0u;
  if (resolve_rel(src_fmat_off + 0x1Cu, src_ri_grp)) {
    std::vector<BfresDictEntry> dst_ri;
    for (const auto &re : parse_bfres_dict(src_bfres, src_ri_grp)) {
      if (re.data_off == 0u || re.data_off + 8u > src_bfres.size())
        return false;
      const uint16_t arr_cnt = rd_be16(src_bfres.data() + re.data_off + 0u);
      const uint8_t rtype = src_bfres[re.data_off + 2u];
      const size_t rec_sz = 8u + static_cast<size_t>(arr_cnt) * 4u;
      if (re.data_off + rec_sz > src_bfres.size())
        return false;
      const size_t dst_ro = align_up(dst_bfres.size(), 4u);
      dst_bfres.resize(dst_ro + rec_sz, 0u);
      std::memcpy(dst_bfres.data() + dst_ro,
                  src_bfres.data() + re.data_off, rec_sz);
      const size_t rname_off = append_bfres_string(dst_bfres, re.name);
      wr_rel(dst_ro + 4u, rname_off);
      if (rtype == 2u) {
        for (uint16_t k = 0u; k < arr_cnt; ++k) {
          const size_t sfield = re.data_off + 8u + static_cast<size_t>(k) * 4u;
          if (rd_bes32(src_bfres.data() + sfield) != 0) {
            const size_t voff =
                append_bfres_string(dst_bfres, rd_bfres_str(src_bfres, sfield));
            wr_rel(dst_ro + 8u + static_cast<size_t>(k) * 4u, voff);
          }
        }
      }
      dst_ri.push_back({re.name, dst_ro});
    }
    const size_t new_ri_grp = build_bfres_resdic(dst_bfres, dst_ri);
    wr_rel(new_fmat + 0x1Cu, new_ri_grp);
  }

  // 2. RenderState (+0x20, 0x2C bytes)
  size_t src_rs = 0u;
  if (resolve_rel(src_fmat_off + 0x20u, src_rs)) {
    if (src_rs + 0x2Cu > src_bfres.size())
      return false;
    const size_t dst_rs = align_up(dst_bfres.size(), 4u);
    dst_bfres.resize(dst_rs + 0x2Cu, 0u);
    std::memcpy(dst_bfres.data() + dst_rs, src_bfres.data() + src_rs, 0x2Cu);
    wr_rel(new_fmat + 0x20u, dst_rs);
  }

  // 3. ShaderAssign (+0x24, 0x1C bytes)
  size_t src_sa = 0u;
  if (resolve_rel(src_fmat_off + 0x24u, src_sa)) {
    if (src_sa + 0x1Cu > src_bfres.size())
      return false;
    const size_t dst_sa = align_up(dst_bfres.size(), 4u);
    dst_bfres.resize(dst_sa + 0x1Cu, 0u);
    std::memcpy(dst_bfres.data() + dst_sa, src_bfres.data() + src_sa, 0x1Cu);

    if (rd_bes32(src_bfres.data() + src_sa + 0x00u) != 0) {
      const size_t o =
          append_bfres_string(dst_bfres, rd_bfres_str(src_bfres, src_sa + 0x00u));
      wr_rel(dst_sa + 0x00u, o);
    }
    if (rd_bes32(src_bfres.data() + src_sa + 0x04u) != 0) {
      const size_t o =
          append_bfres_string(dst_bfres, rd_bfres_str(src_bfres, src_sa + 0x04u));
      wr_rel(dst_sa + 0x04u, o);
    }
    for (size_t doff : {size_t{0x10u}, size_t{0x14u}, size_t{0x18u}}) {
      size_t src_sub = 0u;
      if (!resolve_rel(src_sa + doff, src_sub))
        continue;
      std::vector<BfresDictEntry> sub_entries;
      for (const auto &e : parse_bfres_dict(src_bfres, src_sub)) {
        const size_t voff =
            append_bfres_string(dst_bfres, read_cstr(e.data_off));
        sub_entries.push_back({e.name, voff});
      }
      const size_t new_sub = build_bfres_resdic(dst_bfres, sub_entries);
      wr_rel(dst_sa + doff, new_sub);
    }
    wr_rel(new_fmat + 0x24u, dst_sa);
  }

  // 4. TexRef array (+0x28, tex_cnt * 8 bytes)
  size_t src_tarr = 0u;
  if (tex_cnt > 0u && resolve_rel(src_fmat_off + 0x28u, src_tarr)) {
    const size_t arr_sz = static_cast<size_t>(tex_cnt) * 8u;
    if (src_tarr + arr_sz > src_bfres.size())
      return false;
    const size_t dst_tarr = align_up(dst_bfres.size(), 4u);
    dst_bfres.resize(dst_tarr + arr_sz, 0u);
    for (uint8_t ti = 0u; ti < tex_cnt; ++ti) {
      const size_t sslot = src_tarr + static_cast<size_t>(ti) * 8u;
      const size_t dslot = dst_tarr + static_cast<size_t>(ti) * 8u;
      const std::string tnm = rd_bfres_str(src_bfres, sslot);
      const auto it = dst_ftex_map.find(tnm);
      if (it == dst_ftex_map.end())
        return false;
      const size_t tnm_off = append_bfres_string(dst_bfres, tnm);
      wr_rel(dslot + 0u, tnm_off);
      wr_rel(dslot + 4u, it->second);
    }
    wr_rel(new_fmat + 0x28u, dst_tarr);
  }

  // 5. Sampler array (+0x2C, smp_cnt * 0x18 bytes) + Sampler ResDic (+0x30)
  size_t src_sarr = 0u, dst_sarr = 0u;
  if (smp_cnt > 0u && resolve_rel(src_fmat_off + 0x2Cu, src_sarr)) {
    const size_t arr_sz = static_cast<size_t>(smp_cnt) * 0x18u;
    if (src_sarr + arr_sz > src_bfres.size())
      return false;
    dst_sarr = align_up(dst_bfres.size(), 4u);
    dst_bfres.resize(dst_sarr + arr_sz, 0u);
    std::memcpy(dst_bfres.data() + dst_sarr, src_bfres.data() + src_sarr, arr_sz);
    for (uint8_t si = 0u; si < smp_cnt; ++si) {
      const size_t sso = src_sarr + static_cast<size_t>(si) * 0x18u;
      const size_t dso = dst_sarr + static_cast<size_t>(si) * 0x18u;
      if (rd_bes32(src_bfres.data() + sso + 0x10u) != 0) {
        const size_t o =
            append_bfres_string(dst_bfres, rd_bfres_str(src_bfres, sso + 0x10u));
        wr_rel(dso + 0x10u, o);
      }
    }
    wr_rel(new_fmat + 0x2Cu, dst_sarr);

    size_t src_sdict = 0u;
    if (resolve_rel(src_fmat_off + 0x30u, src_sdict)) {
      std::vector<BfresDictEntry> sd_entries;
      for (const auto &se : parse_bfres_dict(src_bfres, src_sdict)) {
        const size_t idx = (se.data_off >= src_sarr)
                               ? ((se.data_off - src_sarr) / 0x18u)
                               : 0u;
        sd_entries.push_back({se.name, dst_sarr + idx * 0x18u});
      }
      const size_t new_sdict = build_bfres_resdic(dst_bfres, sd_entries);
      wr_rel(new_fmat + 0x30u, new_sdict);
    }
  }

  // 6. ShaderParam array (+0x34, prm_cnt * 0x14 bytes) + ResDic (+0x38) + data (+0x3C)
  size_t src_parr = 0u, dst_parr = 0u;
  if (prm_cnt > 0u && resolve_rel(src_fmat_off + 0x34u, src_parr)) {
    const size_t arr_sz = static_cast<size_t>(prm_cnt) * 0x14u;
    if (src_parr + arr_sz > src_bfres.size())
      return false;
    dst_parr = align_up(dst_bfres.size(), 4u);
    dst_bfres.resize(dst_parr + arr_sz, 0u);
    std::memcpy(dst_bfres.data() + dst_parr, src_bfres.data() + src_parr, arr_sz);
    for (uint16_t pi = 0u; pi < prm_cnt; ++pi) {
      const size_t spo = src_parr + static_cast<size_t>(pi) * 0x14u;
      const size_t dpo = dst_parr + static_cast<size_t>(pi) * 0x14u;
      if (rd_bes32(src_bfres.data() + spo + 0x10u) != 0) {
        const size_t o =
            append_bfres_string(dst_bfres, rd_bfres_str(src_bfres, spo + 0x10u));
        wr_rel(dpo + 0x10u, o);
      }
    }
    wr_rel(new_fmat + 0x34u, dst_parr);

    size_t src_pdict = 0u;
    if (resolve_rel(src_fmat_off + 0x38u, src_pdict)) {
      std::vector<BfresDictEntry> pd_entries;
      for (const auto &pe : parse_bfres_dict(src_bfres, src_pdict)) {
        const size_t idx = (pe.data_off >= src_parr)
                               ? ((pe.data_off - src_parr) / 0x14u)
                               : 0u;
        pd_entries.push_back({pe.name, dst_parr + idx * 0x14u});
      }
      const size_t new_pdict = build_bfres_resdic(dst_bfres, pd_entries);
      wr_rel(new_fmat + 0x38u, new_pdict);
    }

    size_t src_pdata = 0u;
    if (prm_sz > 0u && resolve_rel(src_fmat_off + 0x3Cu, src_pdata)) {
      if (src_pdata + prm_sz > src_bfres.size())
        return false;
      const size_t dst_pdata = align_up(dst_bfres.size(), 4u);
      dst_bfres.resize(dst_pdata + prm_sz, 0u);
      std::memcpy(dst_bfres.data() + dst_pdata, src_bfres.data() + src_pdata,
                  prm_sz);
      wr_rel(new_fmat + 0x3Cu, dst_pdata);
    }
  }

  // 7. UserData ResDic (+0x40)
  size_t src_ud_grp = 0u;
  if (resolve_rel(src_fmat_off + 0x40u, src_ud_grp)) {
    std::vector<BfresDictEntry> dst_ud;
    for (const auto &ue : parse_bfres_dict(src_bfres, src_ud_grp)) {
      if (ue.data_off == 0u || ue.data_off + 8u > src_bfres.size())
        return false;
      const uint16_t ucnt = rd_be16(src_bfres.data() + ue.data_off + 4u);
      const uint8_t utype = src_bfres[ue.data_off + 6u];
      const size_t rec_sz = 8u + static_cast<size_t>(ucnt) * 4u;
      if (ue.data_off + rec_sz > src_bfres.size())
        return false;
      const size_t dst_uo = align_up(dst_bfres.size(), 4u);
      dst_bfres.resize(dst_uo + rec_sz, 0u);
      std::memcpy(dst_bfres.data() + dst_uo, src_bfres.data() + ue.data_off,
                  rec_sz);
      const size_t uname_off = append_bfres_string(dst_bfres, ue.name);
      wr_rel(dst_uo + 0u, uname_off);
      if (utype == 2u || utype == 3u) {
        for (uint16_t k = 0u; k < ucnt; ++k) {
          const size_t sfield = ue.data_off + 8u + static_cast<size_t>(k) * 4u;
          if (rd_bes32(src_bfres.data() + sfield) != 0) {
            const size_t voff =
                append_bfres_string(dst_bfres, rd_bfres_str(src_bfres, sfield));
            wr_rel(dst_uo + 8u + static_cast<size_t>(k) * 4u, voff);
          }
        }
      }
      dst_ud.push_back({ue.name, dst_uo});
    }
    const size_t new_ud_grp = build_bfres_resdic(dst_bfres, dst_ud);
    wr_rel(new_fmat + 0x40u, new_ud_grp);
  }

  // 8. Volatile flags (+0x44)
  size_t src_vol = 0u;
  if (resolve_rel(src_fmat_off + 0x44u, src_vol)) {
    const size_t vbytes =
        std::max<size_t>(4u, align_up((static_cast<size_t>(prm_cnt) + 7u) / 8u, 4u));
    const size_t dst_vol = align_up(dst_bfres.size(), 4u);
    dst_bfres.resize(dst_vol + vbytes, 0u);
    if (src_vol + vbytes <= src_bfres.size()) {
      std::memcpy(dst_bfres.data() + dst_vol, src_bfres.data() + src_vol, vbytes);
    }
    wr_rel(new_fmat + 0x44u, dst_vol);
  }

  out_new_fmat_off = new_fmat;
  return true;
}

// Upgrades Rival00 (Octoling) EXT Gambit_UBER.bfsha, missing *_MltA FTEXs,
// FMATs (M_Body, M_Eye, M_Eyelid, M_TeamColor), and body__M_Eye Z offset to
// match Player00's Gambit_UBER shader archive so opaque eye + masked eyelid
// rendering works identically to Inkling Girl.
bool upgrade_rival_materials_to_player00_uber(
    std::vector<uint8_t> &base_bfres, const std::vector<uint8_t> &p00_bfres) {
  if (base_bfres.size() < 0x54u || p00_bfres.size() < 0x54u ||
      std::memcmp(base_bfres.data(), "FRES", 4) != 0 ||
      std::memcmp(p00_bfres.data(), "FRES", 4) != 0) {
    return false;
  }

  // 1. Replace EXT Gambit_UBER.bfsha with Player00's Gambit_UBER.bfsha
  const int32_t dst_ext_rel = rd_bes32(base_bfres.data() + 0x4Cu);
  const int32_t src_ext_rel = rd_bes32(p00_bfres.data() + 0x4Cu);
  if (dst_ext_rel == 0 || src_ext_rel == 0)
    return false;
  size_t dst_eo = 0u, src_eo = 0u;
  if (!lookup_bfres_resdic(base_bfres, 0x4Cu + static_cast<size_t>(dst_ext_rel),
                           "Gambit_UBER.bfsha", &dst_eo) ||
      !lookup_bfres_resdic(p00_bfres, 0x4Cu + static_cast<size_t>(src_ext_rel),
                           "Gambit_UBER.bfsha", &src_eo)) {
    return false;
  }
  if (dst_eo + 8u > base_bfres.size() || src_eo + 8u > p00_bfres.size())
    return false;
  const int32_t src_dr = rd_bes32(p00_bfres.data() + src_eo);
  const uint32_t src_sz = rd_be32(p00_bfres.data() + src_eo + 4u);
  const int64_t src_data_abs = static_cast<int64_t>(src_eo) + src_dr;
  if (src_dr == 0 || src_sz == 0u || src_data_abs < 0 ||
      static_cast<size_t>(src_data_abs) + src_sz > p00_bfres.size()) {
    return false;
  }
  const int32_t dst_dr = rd_bes32(base_bfres.data() + dst_eo);
  const uint32_t dst_sz = rd_be32(base_bfres.data() + dst_eo + 4u);
  const int64_t dst_data_abs = static_cast<int64_t>(dst_eo) + dst_dr;
  if (dst_dr != 0 && dst_data_abs > 0 && src_sz <= dst_sz &&
      (static_cast<size_t>(dst_data_abs) & 0xFFFu) == 0u &&
      static_cast<size_t>(dst_data_abs) + dst_sz <= base_bfres.size()) {
    const size_t dst_data_off = static_cast<size_t>(dst_data_abs);
    std::memcpy(base_bfres.data() + dst_data_off,
                p00_bfres.data() + static_cast<size_t>(src_data_abs), src_sz);
    if (dst_sz > src_sz) {
      std::memset(base_bfres.data() + dst_data_off + src_sz, 0, dst_sz - src_sz);
    }
    wr_be32(base_bfres.data() + dst_eo + 4u, src_sz);
  } else {
    const size_t new_sha_off = align_up(base_bfres.size(), 0x1000u);
    base_bfres.resize(new_sha_off + src_sz, 0u);
    std::memcpy(base_bfres.data() + new_sha_off,
                p00_bfres.data() + static_cast<size_t>(src_data_abs), src_sz);
    wr_bes32(base_bfres.data() + dst_eo,
             static_cast<int32_t>(static_cast<int64_t>(new_sha_off) -
                                  static_cast<int64_t>(dst_eo)));
    wr_be32(base_bfres.data() + dst_eo + 4u, src_sz);
  }

  // 2. Clone M_Body_MltA and M_Eyelid_MltA from Player00 into Rival00 FTEX dict
  const int32_t dst_ftex_rel = rd_bes32(base_bfres.data() + 0x24u);
  if (dst_ftex_rel == 0)
    return false;
  std::vector<BfresDictEntry> ftex_entries =
      parse_bfres_dict(base_bfres, 0x24u + static_cast<size_t>(dst_ftex_rel));
  auto has_ftex = [&](const std::string &nm) {
    for (const auto &te : ftex_entries) {
      if (te.name == nm)
        return true;
    }
    return false;
  };
  for (const char *mlta_name : {"M_Body_MltA", "M_Eyelid_MltA"}) {
    if (!has_ftex(mlta_name) &&
        !clone_single_ftex(base_bfres, p00_bfres, mlta_name, mlta_name,
                           ftex_entries)) {
      return false;
    }
  }
  const size_t new_ftex_grp = build_bfres_resdic(base_bfres, ftex_entries);
  wr_bes32(base_bfres.data() + 0x24u,
           static_cast<int32_t>(static_cast<int64_t>(new_ftex_grp) - 0x24));
  wr_be16(base_bfres.data() + 0x52u,
          static_cast<uint16_t>(ftex_entries.size()));

  std::unordered_map<std::string, size_t> dst_ftex_map;
  dst_ftex_map.reserve(ftex_entries.size());
  for (const auto &te : ftex_entries)
    dst_ftex_map[te.name] = te.data_off;

  // 3. Replace Rival00's M_Body, M_Eye, M_Eyelid, M_TeamColor with Player00's
  const int32_t dst_fg = rd_bes32(base_bfres.data() + 0x20u);
  const int32_t src_fg = rd_bes32(p00_bfres.data() + 0x20u);
  if (dst_fg == 0 || src_fg == 0)
    return false;
  const auto dst_fmdls =
      parse_bfres_dict(base_bfres, 0x20u + static_cast<size_t>(dst_fg));
  const auto src_fmdls =
      parse_bfres_dict(p00_bfres, 0x20u + static_cast<size_t>(src_fg));
  if (dst_fmdls.empty() || src_fmdls.empty())
    return false;
  const size_t dst_moff = dst_fmdls[0].data_off;
  const size_t src_moff = src_fmdls[0].data_off;
  const int32_t dst_mg_rel = rd_bes32(base_bfres.data() + dst_moff + 0x18u);
  const int32_t src_mg_rel = rd_bes32(p00_bfres.data() + src_moff + 0x18u);
  if (dst_mg_rel == 0 || src_mg_rel == 0)
    return false;
  const size_t src_mg = src_moff + 0x18u + static_cast<size_t>(src_mg_rel);
  std::unordered_map<std::string, size_t> p00_fmat_map;
  for (const auto &me : parse_bfres_dict(p00_bfres, src_mg))
    p00_fmat_map[me.name] = me.data_off;

  std::vector<BfresDictEntry> fmat_entries = parse_bfres_dict(
      base_bfres, dst_moff + 0x18u + static_cast<size_t>(dst_mg_rel));
  for (auto &me : fmat_entries) {
    const auto it = p00_fmat_map.find(me.name);
    if (it == p00_fmat_map.end() || me.data_off + 0x0Eu > base_bfres.size())
      return false;
    const uint16_t orig_sec_idx =
        rd_be16(base_bfres.data() + me.data_off + 0x0Cu);
    size_t cloned_fmat = 0u;
    if (!deep_clone_fmat_from_bfres(base_bfres, p00_bfres, it->second,
                                    orig_sec_idx, dst_ftex_map, cloned_fmat)) {
      return false;
    }
    me.data_off = cloned_fmat;
  }
  const size_t new_fmat_grp = build_bfres_resdic(base_bfres, fmat_entries);
  wr_bes32(base_bfres.data() + dst_moff + 0x18u,
           static_cast<int32_t>(static_cast<int64_t>(new_fmat_grp) -
                                static_cast<int64_t>(dst_moff + 0x18u)));
  wr_be16(base_bfres.data() + dst_moff + 0x24u,
          static_cast<uint16_t>(fmat_entries.size()));

  // 4. Recede Rival00 body__M_Eye slightly (z -= 0.005) behind body__M_Eyelid
  // to match Player00__M_Eye [0.842, 1.897] vs Player00__M_Eyelid [0.847, 1.902].
  const int32_t dst_sg_rel = rd_bes32(base_bfres.data() + dst_moff + 0x14u);
  const int32_t dst_fv_rel = rd_bes32(base_bfres.data() + dst_moff + 0x10u);
  if (dst_sg_rel != 0 && dst_fv_rel != 0) {
    size_t eye_so = 0u;
    if (lookup_bfres_resdic(
            base_bfres, dst_moff + 0x14u + static_cast<size_t>(dst_sg_rel),
            "body__M_Eye", &eye_so) &&
        eye_so + 0x14u <= base_bfres.size()) {
      const uint16_t vtx_idx = rd_be16(base_bfres.data() + eye_so + 0x12u);
      const size_t fvtx_arr = dst_moff + 0x10u + static_cast<size_t>(dst_fv_rel);
      const size_t voff = fvtx_arr + static_cast<size_t>(vtx_idx) * 0x20u;
      if (voff + 0x20u <= base_bfres.size()) {
        const uint32_t vcnt = rd_be32(base_bfres.data() + voff + 8u);
        const int32_t barr_rel = rd_bes32(base_bfres.data() + voff + 0x18u);
        const size_t barr = voff + 0x18u + static_cast<size_t>(barr_rel);
        if (barr_rel != 0 && barr + 0x18u <= base_bfres.size()) {
          const uint16_t st0 = rd_be16(base_bfres.data() + barr + 12u);
          const int32_t drel0 = rd_bes32(base_bfres.data() + barr + 20u);
          const int64_t doff0 = static_cast<int64_t>(barr + 20u) + drel0;
          if (st0 >= 12u && drel0 != 0 && doff0 > 0 &&
              static_cast<size_t>(doff0) + static_cast<size_t>(vcnt) * st0 <=
                  base_bfres.size()) {
            for (uint32_t vi = 0u; vi < vcnt; ++vi) {
              const size_t zoff =
                  static_cast<size_t>(doff0) + static_cast<size_t>(vi) * st0 + 8u;
              const float z = rd_bef32(base_bfres.data() + zoff);
              wr_bef32(base_bfres.data() + zoff, z - 0.005f);
            }
          }
        }
      }
    }

    // 5. Player00 Gambit_UBER.bfsha only compiles M_TeamColor for
    // vtxSkinCount = 0 or 3; reduce Rival00 body__M_TeamColor from 4 -> 3.
    size_t body_tc_so = 0u;
    if (lookup_bfres_resdic(
            base_bfres, dst_moff + 0x14u + static_cast<size_t>(dst_sg_rel),
            "body__M_TeamColor", &body_tc_so) &&
        body_tc_so + 0x18u <= base_bfres.size()) {
      base_bfres[body_tc_so + 0x16u] = 3u;
      const uint16_t bvidx = rd_be16(base_bfres.data() + body_tc_so + 0x12u);
      const size_t fvtx_arr = dst_moff + 0x10u + static_cast<size_t>(dst_fv_rel);
      const size_t bvoff = fvtx_arr + static_cast<size_t>(bvidx) * 0x20u;
      if (bvoff + 0x20u <= base_bfres.size()) {
        const uint8_t acnt = base_bfres[bvoff + 4u];
        const uint8_t bcnt = base_bfres[bvoff + 5u];
        const uint32_t bvcnt = rd_be32(base_bfres.data() + bvoff + 8u);
        const int32_t aarr_rel = rd_bes32(base_bfres.data() + bvoff + 0x10u);
        const int32_t barr_rel = rd_bes32(base_bfres.data() + bvoff + 0x18u);
        const size_t aarr = bvoff + 0x10u + static_cast<size_t>(aarr_rel);
        const size_t barr = bvoff + 0x18u + static_cast<size_t>(barr_rel);
        uint8_t w0_buf = 255u;
        for (uint8_t ai = 0u; ai < acnt; ++ai) {
          const size_t ao = aarr + static_cast<size_t>(ai) * 0x0Cu;
          if (rd_bfres_str(base_bfres, ao) == "_w0") {
            w0_buf = base_bfres[ao + 4u];
            break;
          }
        }
        if (w0_buf < bcnt && barr + (static_cast<size_t>(w0_buf) + 1u) * 0x18u <= base_bfres.size()) {
          const size_t wbo = barr + static_cast<size_t>(w0_buf) * 0x18u;
          const uint16_t wst = rd_be16(base_bfres.data() + wbo + 12u);
          const int32_t wdrel = rd_bes32(base_bfres.data() + wbo + 20u);
          const int64_t wdoff = static_cast<int64_t>(wbo + 20u) + wdrel;
          if (wst >= 4u && wdrel != 0 && wdoff > 0 &&
              static_cast<size_t>(wdoff) + static_cast<size_t>(bvcnt) * wst <=
                  base_bfres.size()) {
            for (uint32_t vi = 0u; vi < bvcnt; ++vi) {
              uint8_t *w =
                  base_bfres.data() + static_cast<size_t>(wdoff) + static_cast<size_t>(vi) * wst;
              if (w[3] > 0u) {
                uint8_t best = 0u;
                if (w[1] > w[best])
                  best = 1u;
                if (w[2] > w[best])
                  best = 2u;
                w[best] = static_cast<uint8_t>(
                    std::min<uint32_t>(255u, static_cast<uint32_t>(w[best]) + w[3]));
                w[3] = 0u;
              }
            }
          }
        }
      }
    }
  }
  return true;
}

bool add_cloned_hair_fshp_and_fvtx(std::vector<uint8_t> &bfres,
                                   TeamColorShapeData &base_shape,
                                   uint16_t hair_mat_idx,
                                   TeamColorShapeData &out_hair_meta) {
  const int32_t fmdl_grp_rel = rd_bes32(bfres.data() + 0x20u);
  const auto fmdls =
      parse_bfres_dict(bfres, 0x20u + static_cast<size_t>(fmdl_grp_rel));
  if (fmdls.empty())
    return false;
  const size_t moff = fmdls[0].data_off;
  const uint16_t old_fvtx_cnt = rd_be16(bfres.data() + moff + 0x20u);
  const uint16_t old_fshp_cnt = rd_be16(bfres.data() + moff + 0x22u);
  const size_t old_fvtx_arr =
      moff + 0x10u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x10u));
  const size_t old_fshp_grp =
      moff + 0x14u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x14u));

  const size_t new_fvtx_arr = align_up(bfres.size(), 4u);
  bfres.resize(new_fvtx_arr + static_cast<size_t>(old_fvtx_cnt + 1u) * 0x20u,
               0u);
  std::memcpy(bfres.data() + new_fvtx_arr, bfres.data() + old_fvtx_arr,
              static_cast<size_t>(old_fvtx_cnt) * 0x20u);

  const int64_t fvtx_arr_delta =
      static_cast<int64_t>(old_fvtx_arr) - static_cast<int64_t>(new_fvtx_arr);
  for (uint16_t vi = 0u; vi < old_fvtx_cnt; ++vi) {
    const size_t vo = new_fvtx_arr + static_cast<size_t>(vi) * 0x20u;
    for (size_t off : {size_t{0x10u}, size_t{0x14u}, size_t{0x18u}}) {
      const int32_t r = rd_bes32(bfres.data() + vo + off);
      if (r != 0) {
        wr_bes32(bfres.data() + vo + off,
                 static_cast<int32_t>(static_cast<int64_t>(r) + fvtx_arr_delta));
      }
    }
  }

  // Clone base_shape FVTX metadata into new slot old_fvtx_cnt with its own buf_arr
  const size_t src_voff = base_shape.fvtx_off;
  const size_t new_voff =
      new_fvtx_arr + static_cast<size_t>(old_fvtx_cnt) * 0x20u;
  std::memcpy(bfres.data() + new_voff, bfres.data() + src_voff, 0x20u);
  wr_be16(bfres.data() + new_voff + 0x06u, old_fvtx_cnt);

  const int64_t src_to_new_vtx_delta =
      static_cast<int64_t>(src_voff) - static_cast<int64_t>(new_voff);
  for (size_t off : {size_t{0x10u}, size_t{0x14u}}) {
    const int32_t r = rd_bes32(bfres.data() + src_voff + off);
    if (r != 0) {
      wr_bes32(bfres.data() + new_voff + off,
               static_cast<int32_t>(static_cast<int64_t>(r) +
                                    src_to_new_vtx_delta));
    }
  }

  const size_t old_buf_arr = static_cast<size_t>(
      static_cast<int64_t>(src_voff + 0x18u) +
      rd_bes32(bfres.data() + src_voff + 0x18u));
  const size_t new_buf_arr = align_up(bfres.size(), 4u);
  bfres.resize(new_buf_arr +
                   static_cast<size_t>(base_shape.buf_count) * 0x18u,
               0u);
  std::memcpy(bfres.data() + new_buf_arr, bfres.data() + old_buf_arr,
              static_cast<size_t>(base_shape.buf_count) * 0x18u);
  const int64_t buf_arr_delta =
      static_cast<int64_t>(old_buf_arr) - static_cast<int64_t>(new_buf_arr);
  for (uint32_t bi = 0u; bi < base_shape.buf_count; ++bi) {
    const size_t bo = new_buf_arr + static_cast<size_t>(bi) * 0x18u;
    const int32_t r = rd_bes32(bfres.data() + bo + 20u);
    if (r != 0) {
      wr_bes32(bfres.data() + bo + 20u,
               static_cast<int32_t>(static_cast<int64_t>(r) + buf_arr_delta));
    }
  }
  wr_bes32(bfres.data() + new_voff + 0x18u,
           static_cast<int32_t>(static_cast<int64_t>(new_buf_arr) -
                                static_cast<int64_t>(new_voff + 0x18u)));

  // Update FMDL FVTX array pointer & count, plus base_shape.fvtx_off & existing FSHP links
  wr_bes32(bfres.data() + moff + 0x10u,
           static_cast<int32_t>(static_cast<int64_t>(new_fvtx_arr) -
                                static_cast<int64_t>(moff + 0x10u)));
  wr_be16(bfres.data() + moff + 0x20u, static_cast<uint16_t>(old_fvtx_cnt + 1u));
  const uint16_t base_vtx_idx = rd_be16(bfres.data() + base_shape.fshp_off + 0x12u);
  base_shape.fvtx_off =
      new_fvtx_arr + static_cast<size_t>(base_vtx_idx) * 0x20u;

  std::vector<BfresDictEntry> fshp_entries =
      parse_bfres_dict(bfres, old_fshp_grp);
  for (const auto &se : fshp_entries) {
    const uint16_t vidx = rd_be16(bfres.data() + se.data_off + 0x12u);
    const size_t target_vo = new_fvtx_arr + static_cast<size_t>(vidx) * 0x20u;
    wr_bes32(bfres.data() + se.data_off + 0x20u,
             static_cast<int32_t>(static_cast<int64_t>(target_vo) -
                                  static_cast<int64_t>(se.data_off + 0x20u)));
  }

  // Clone base_shape FSHP into hair__M_TeamColor with its own LOD / submesh / index buffers
  const size_t hair_fshp_name_off =
      append_bfres_string(bfres, "hair__M_TeamColor");
  const size_t src_so = base_shape.fshp_off;
  const uint8_t lod_cnt = bfres[src_so + 0x17u];
  const size_t old_lod_arr = static_cast<size_t>(
      static_cast<int64_t>(src_so + 0x24u) +
      rd_bes32(bfres.data() + src_so + 0x24u));
  const size_t new_lod_arr = align_up(bfres.size(), 4u);
  bfres.resize(new_lod_arr + static_cast<size_t>(lod_cnt) * 0x1Cu, 0u);
  std::memcpy(bfres.data() + new_lod_arr, bfres.data() + old_lod_arr,
              static_cast<size_t>(lod_cnt) * 0x1Cu);

  for (uint8_t li = 0u; li < lod_cnt; ++li) {
    const size_t old_lo = old_lod_arr + static_cast<size_t>(li) * 0x1Cu;
    const size_t new_lo = new_lod_arr + static_cast<size_t>(li) * 0x1Cu;

    const int32_t sub_rel = rd_bes32(bfres.data() + old_lo + 16u);
    if (sub_rel != 0) {
      const uint16_t sub_cnt = std::max<uint16_t>(1u, rd_be16(bfres.data() + old_lo + 12u));
      const size_t old_sub =
          static_cast<size_t>(static_cast<int64_t>(old_lo + 16u) + sub_rel);
      const size_t new_sub = align_up(bfres.size(), 4u);
      bfres.resize(new_sub + static_cast<size_t>(sub_cnt) * 8u, 0u);
      std::memcpy(bfres.data() + new_sub, bfres.data() + old_sub,
                  static_cast<size_t>(sub_cnt) * 8u);
      wr_bes32(bfres.data() + new_lo + 16u,
               static_cast<int32_t>(static_cast<int64_t>(new_sub) -
                                    static_cast<int64_t>(new_lo + 16u)));
    }

    const int32_t ib_rel = rd_bes32(bfres.data() + old_lo + 20u);
    if (ib_rel != 0) {
      const size_t old_ibo =
          static_cast<size_t>(static_cast<int64_t>(old_lo + 20u) + ib_rel);
      const size_t new_ibo = align_up(bfres.size(), 4u);
      bfres.resize(new_ibo + 0x18u, 0u);
      std::memcpy(bfres.data() + new_ibo, bfres.data() + old_ibo, 0x18u);
      const int32_t id_rel = rd_bes32(bfres.data() + old_ibo + 20u);
      if (id_rel != 0) {
        wr_bes32(bfres.data() + new_ibo + 20u,
                 static_cast<int32_t>(static_cast<int64_t>(id_rel) +
                                      (static_cast<int64_t>(old_ibo) -
                                       static_cast<int64_t>(new_ibo))));
      }
      wr_bes32(bfres.data() + new_lo + 20u,
               static_cast<int32_t>(static_cast<int64_t>(new_ibo) -
                                    static_cast<int64_t>(new_lo + 20u)));
    }
  }

  const size_t new_so = align_up(bfres.size(), 4u);
  bfres.resize(new_so + 0x38u, 0u);
  std::memcpy(bfres.data() + new_so, bfres.data() + src_so, 0x38u);
  wr_bes32(bfres.data() + new_so + 0x04u,
           static_cast<int32_t>(static_cast<int64_t>(hair_fshp_name_off) -
                                static_cast<int64_t>(new_so + 0x04u)));
  wr_be16(bfres.data() + new_so + 0x0Cu, old_fshp_cnt);
  wr_be16(bfres.data() + new_so + 0x0Eu, hair_mat_idx);
  wr_be16(bfres.data() + new_so + 0x12u, old_fvtx_cnt);
  wr_bes32(bfres.data() + new_so + 0x20u,
           static_cast<int32_t>(static_cast<int64_t>(new_voff) -
                                static_cast<int64_t>(new_so + 0x20u)));
  wr_bes32(bfres.data() + new_so + 0x24u,
           static_cast<int32_t>(static_cast<int64_t>(new_lod_arr) -
                                static_cast<int64_t>(new_so + 0x24u)));

  const int64_t fshp_delta =
      static_cast<int64_t>(src_so) - static_cast<int64_t>(new_so);
  for (size_t off : {size_t{0x28u}, size_t{0x2Cu}, size_t{0x30u}}) {
    const int32_t r = rd_bes32(bfres.data() + src_so + off);
    if (r != 0) {
      wr_bes32(bfres.data() + new_so + off,
               static_cast<int32_t>(static_cast<int64_t>(r) + fshp_delta));
    }
  }

  fshp_entries.push_back({"hair__M_TeamColor", new_so});
  const size_t new_fshp_grp = build_bfres_resdic(bfres, fshp_entries);
  wr_bes32(bfres.data() + moff + 0x14u,
           static_cast<int32_t>(static_cast<int64_t>(new_fshp_grp) -
                                static_cast<int64_t>(moff + 0x14u)));
  wr_be16(bfres.data() + moff + 0x22u,
          static_cast<uint16_t>(fshp_entries.size()));

  out_hair_meta = base_shape;
  out_hair_meta.fvtx_off = new_voff;
  out_hair_meta.fshp_off = new_so;
  return true;
}

void bake_hair_wait_pose(const std::vector<uint8_t> &src_bfres,
                         HairSourceKind src_kind, TeamColorShapeData &shape) {
  if (src_kind != HairSourceKind::BoyNative &&
      src_kind != HairSourceKind::GirlNative) {
    return;
  }
  if (src_bfres.size() < 0x40u || std::memcmp(src_bfres.data(), "FRES", 4) != 0)
    return;
  const int32_t fmdl_grp_rel = rd_bes32(src_bfres.data() + 0x20u);
  if (fmdl_grp_rel == 0)
    return;
  const auto fmdls =
      parse_bfres_dict(src_bfres, 0x20u + static_cast<size_t>(fmdl_grp_rel));
  if (fmdls.empty())
    return;

  const size_t moff = fmdls[0].data_off;
  const int32_t skl_rel = rd_bes32(src_bfres.data() + moff + 0x0Cu);
  if (skl_rel == 0)
    return;
  const size_t skl = moff + 0x0Cu + static_cast<size_t>(skl_rel);
  if (skl + 0x20u > src_bfres.size())
    return;

  const uint16_t bone_cnt = rd_be16(src_bfres.data() + skl + 0x08u);
  const uint16_t smooth_cnt = rd_be16(src_bfres.data() + skl + 0x0Au);
  const size_t barr =
      skl + 0x14u + static_cast<size_t>(rd_bes32(src_bfres.data() + skl + 0x14u));
  const size_t mtx_arr =
      skl + 0x18u + static_cast<size_t>(rd_bes32(src_bfres.data() + skl + 0x18u));
  const size_t inv_arr =
      skl + 0x1Cu + static_cast<size_t>(rd_bes32(src_bfres.data() + skl + 0x1Cu));
  if (barr + static_cast<size_t>(bone_cnt) * 0x40u > src_bfres.size() ||
      mtx_arr + static_cast<size_t>(smooth_cnt) * 2u > src_bfres.size() ||
      inv_arr + static_cast<size_t>(smooth_cnt) * 48u > src_bfres.size()) {
    return;
  }

  struct Mat4 {
    float m[4][4]{};
  };
  auto mul_mat4 = [](const Mat4 &a, const Mat4 &b) -> Mat4 {
    Mat4 out{};
    for (int i = 0; i < 4; ++i) {
      for (int k = 0; k < 4; ++k) {
        const float aik = a.m[i][k];
        for (int j = 0; j < 4; ++j)
          out.m[i][j] += aik * b.m[k][j];
      }
    }
    return out;
  };
  auto override_wait_rot = [&](const std::string &bn, float &rx, float &ry,
                               float &rz) {
    struct RotEntry {
      const char *name;
      float rx, ry, rz;
    };
    static constexpr RotEntry kBoyWait[] = {
        {"Hair2_L", -1.7105f, 0.0971f, 0.0f},
        {"Hair3_L", -0.0281f, 0.0f, 0.2092f},
        {"Hair4_L", -0.0281f, 0.0f, 0.1017f},
        {"Hair2_R", -1.0984f, -0.1070f, 0.0f},
        {"Hair3_R", -0.0912f, 0.0f, 0.2088f},
        {"Hair4_R", -0.0912f, 0.0f, 0.1218f},
    };
    static constexpr RotEntry kGirlWait[] = {
        {"Hair1_L", -0.1075f, 0.0f, 0.0338f},
        {"Hair2_L", 0.0496f, 0.0f, 0.0387f},
        {"Hair3_L", -0.0479f, -0.1114f, -0.0213f},
        {"Hair4_L", -0.0271f, -0.1700f, 0.2133f},
        {"Hair1_R", -3.2680f, 0.0f, -0.1185f},
        {"Hair2_R", -0.0563f, 0.0f, 0.2563f},
        {"Hair3_R", -0.0361f, 0.1558f, 0.2453f},
        {"Hair4_R", -0.0525f, 0.0561f, -0.0377f},
        {"nape1", 0.4113f, 0.0f, -0.0220f},
        {"nape2", 0.0630f, 0.0f, -0.0477f},
    };
    const RotEntry *tbl =
        (src_kind == HairSourceKind::BoyNative) ? kBoyWait : kGirlWait;
    const size_t cnt = (src_kind == HairSourceKind::BoyNative)
                           ? (sizeof(kBoyWait) / sizeof(kBoyWait[0]))
                           : (sizeof(kGirlWait) / sizeof(kGirlWait[0]));
    for (size_t i = 0; i < cnt; ++i) {
      if (bn == tbl[i].name) {
        rx = tbl[i].rx;
        ry = tbl[i].ry;
        rz = tbl[i].rz;
        return;
      }
    }
  };

  std::vector<Mat4> worlds(bone_cnt);
  for (uint16_t bi = 0; bi < bone_cnt; ++bi) {
    const size_t bo = barr + static_cast<size_t>(bi) * 0x40u;
    const std::string bname = rd_bfres_str(src_bfres, bo);
    const int16_t parent = static_cast<int16_t>(rd_be16(src_bfres.data() + bo + 6u));
    const float sx = rd_bef32(src_bfres.data() + bo + 20u);
    const float sy = rd_bef32(src_bfres.data() + bo + 24u);
    const float sz = rd_bef32(src_bfres.data() + bo + 28u);
    float rx = rd_bef32(src_bfres.data() + bo + 32u);
    float ry = rd_bef32(src_bfres.data() + bo + 36u);
    float rz = rd_bef32(src_bfres.data() + bo + 40u);
    const float tx = rd_bef32(src_bfres.data() + bo + 48u);
    const float ty = rd_bef32(src_bfres.data() + bo + 52u);
    const float tz = rd_bef32(src_bfres.data() + bo + 56u);
    override_wait_rot(bname, rx, ry, rz);

    const float cx = std::cos(rx), sx_ = std::sin(rx);
    const float cy = std::cos(ry), sy_ = std::sin(ry);
    const float cz = std::cos(rz), sz_ = std::sin(rz);
    Mat4 local{};
    local.m[0][0] = (cz * cy) * sx;
    local.m[0][1] = (cz * sy_ * sx_ - sz_ * cx) * sy;
    local.m[0][2] = (cz * sy_ * cx + sz_ * sx_) * sz;
    local.m[0][3] = tx;
    local.m[1][0] = (sz_ * cy) * sx;
    local.m[1][1] = (sz_ * sy_ * sx_ + cz * cx) * sy;
    local.m[1][2] = (sz_ * sy_ * cx - cz * sx_) * sz;
    local.m[1][3] = ty;
    local.m[2][0] = (-sy_) * sx;
    local.m[2][1] = (cy * sx_) * sy;
    local.m[2][2] = (cy * cx) * sz;
    local.m[2][3] = tz;
    local.m[3][3] = 1.0f;

    worlds[bi] = (parent >= 0 && parent < static_cast<int16_t>(bi))
                     ? mul_mat4(worlds[static_cast<size_t>(parent)], local)
                     : local;
  }

  std::vector<Mat4> skin_mats(smooth_cnt);
  for (uint16_t mi = 0; mi < smooth_cnt; ++mi) {
    const uint16_t bidx =
        rd_be16(src_bfres.data() + mtx_arr + static_cast<size_t>(mi) * 2u);
    if (bidx >= bone_cnt)
      return;
    const size_t ioff = inv_arr + static_cast<size_t>(mi) * 48u;
    Mat4 inv{};
    for (int row = 0; row < 3; ++row) {
      for (int col = 0; col < 4; ++col) {
        inv.m[row][col] = rd_bef32(
            src_bfres.data() + ioff + static_cast<size_t>(row * 4 + col) * 4u);
      }
    }
    inv.m[3][3] = 1.0f;
    skin_mats[mi] = mul_mat4(worlds[bidx], inv);
  }

  const uint32_t chans =
      std::clamp<uint32_t>(shape.vtx_skin_count ? shape.vtx_skin_count : 1u,
                           1u, 4u);
  for (auto &v : shape.verts) {
    if (!v.is_hair)
      continue;
    Mat4 blend{};
    if (shape.has_w0) {
      uint32_t wsum = 0u;
      for (uint32_t k = 0; k < chans; ++k) {
        if (v.w0[k] > 0u && v.i0[k] < smooth_cnt)
          wsum += v.w0[k];
      }
      if (wsum == 0u)
        continue;
      const float inv_w = 1.0f / static_cast<float>(wsum);
      for (uint32_t k = 0; k < chans; ++k) {
        if (v.w0[k] == 0u || v.i0[k] >= smooth_cnt)
          continue;
        const float w = static_cast<float>(v.w0[k]) * inv_w;
        const Mat4 &sm = skin_mats[v.i0[k]];
        for (int r = 0; r < 4; ++r) {
          for (int c = 0; c < 4; ++c)
            blend.m[r][c] += w * sm.m[r][c];
        }
      }
    } else if (v.i0[0] < smooth_cnt) {
      blend = skin_mats[v.i0[0]];
    } else {
      continue;
    }

    const float px = blend.m[0][0] * v.x + blend.m[0][1] * v.y +
                     blend.m[0][2] * v.z + blend.m[0][3];
    const float py = blend.m[1][0] * v.x + blend.m[1][1] * v.y +
                     blend.m[1][2] * v.z + blend.m[1][3];
    const float pz = blend.m[2][0] * v.x + blend.m[2][1] * v.y +
                     blend.m[2][2] * v.z + blend.m[2][3];
    float nrx =
        blend.m[0][0] * v.nx + blend.m[0][1] * v.ny + blend.m[0][2] * v.nz;
    float nry =
        blend.m[1][0] * v.nx + blend.m[1][1] * v.ny + blend.m[1][2] * v.nz;
    float nrz =
        blend.m[2][0] * v.nx + blend.m[2][1] * v.ny + blend.m[2][2] * v.nz;
    const float nlen = std::sqrt(nrx * nrx + nry * nry + nrz * nrz);
    if (nlen > 1e-6f) {
      nrx /= nlen;
      nry /= nlen;
      nrz /= nlen;
    }
    if (std::isfinite(px) && std::isfinite(py) && std::isfinite(pz)) {
      v.x = px;
      v.y = py;
      v.z = pz;
    }
    if (std::isfinite(nrx) && std::isfinite(nry) && std::isfinite(nrz) &&
        nlen > 1e-6f) {
      v.nx = nrx;
      v.ny = nry;
      v.nz = nrz;
    }
  }
}

void extract_hair_vertices_only(
    const TeamColorShapeData &src, bool rebind_to_head, HairSculptPreset sculpt,
    const HairParamTransform &tf, std::vector<TeamColorVertex> &out_hair_verts,
    std::array<std::vector<uint16_t>, 3> &out_hair_lods) {
  out_hair_verts.clear();
  for (auto &l : out_hair_lods)
    l.clear();

  std::vector<int32_t> remap(src.verts.size(), -1);
  for (size_t i = 0; i < src.verts.size(); ++i) {
    if (!src.verts[i].is_hair)
      continue;
    remap[i] = static_cast<int32_t>(out_hair_verts.size());
    TeamColorVertex tv = src.verts[i];
    sculpt_hair_vertex(tv, sculpt, tf);
    if (rebind_to_head) {
      // Smooth matrix index 20 == bone 21 ('head') across Player00, Player01,
      // and Rival00!
      tv.i0 = {20u, 20u, 20u, 0u};
      tv.w0 = {255u, 0u, 0u, 0u};
    }
    out_hair_verts.push_back(tv);
  }

  for (uint32_t li = 0; li < 3u; ++li) {
    const auto &src_l = (li < src.lod_count && !src.lod_indices[li].empty())
                            ? src.lod_indices[li]
                            : src.lod_indices[0];
    for (size_t k = 0; k + 2u < src_l.size(); k += 3u) {
      const uint16_t a = src_l[k], b = src_l[k + 1u], c = src_l[k + 2u];
      if (a >= remap.size() || b >= remap.size() || c >= remap.size())
        continue;
      if (remap[a] >= 0 && remap[b] >= 0 && remap[c] >= 0) {
        out_hair_lods[li].push_back(static_cast<uint16_t>(remap[a]));
        out_hair_lods[li].push_back(static_cast<uint16_t>(remap[b]));
        out_hair_lods[li].push_back(static_cast<uint16_t>(remap[c]));
      }
    }
  }

  if (sculpt != HairSculptPreset::None && !out_hair_lods[0].empty()) {
    recompute_smooth_normals(out_hair_verts, 0u, out_hair_verts.size(),
                             out_hair_lods[0]);
  }
}

// Upgrades Rival00 (Octoling) or Player01 (Boy) FSKL so GirlNative classic
// tentacles (Hair1_L..4_L, Hair1_R..4_R, nape1..2) retain live skeletal
// animation weights instead of being frozen statically onto the head bone.
// Populates out_smooth_remap[src_smooth_idx] = dst_smooth_idx.
bool upgrade_fskl_for_girl_hair(std::vector<uint8_t> &base_bfres,
                                 const std::vector<uint8_t> &girl_bfres,
                                 BodyModelId target_body,
                                 std::array<uint8_t, 64> &out_smooth_remap) {
  for (size_t i = 0; i < out_smooth_remap.size(); ++i)
    out_smooth_remap[i] = static_cast<uint8_t>(i);
  if (target_body == BodyModelId::Girl)
    return true;

  auto parse_fskl = [](const std::vector<uint8_t> &b, size_t &skl,
                       uint16_t &bcnt, uint16_t &smcnt, uint16_t &rgcnt,
                       size_t &bdict, size_t &barr, size_t &marr,
                       size_t &iarr) -> bool {
    const int32_t fg = rd_bes32(b.data() + 0x20u);
    if (!fg)
      return false;
    const auto fmdls = parse_bfres_dict(b, 0x20u + static_cast<size_t>(fg));
    if (fmdls.empty())
      return false;
    const size_t mo = fmdls[0].data_off;
    const int32_t sr = rd_bes32(b.data() + mo + 0x0Cu);
    if (!sr)
      return false;
    skl = mo + 0x0Cu + static_cast<size_t>(sr);
    if (skl + 0x20u > b.size())
      return false;
    bcnt = rd_be16(b.data() + skl + 0x08u);
    smcnt = rd_be16(b.data() + skl + 0x0Au);
    rgcnt = rd_be16(b.data() + skl + 0x0Cu);
    bdict = skl + 0x10u + static_cast<size_t>(rd_bes32(b.data() + skl + 0x10u));
    barr = skl + 0x14u + static_cast<size_t>(rd_bes32(b.data() + skl + 0x14u));
    marr = skl + 0x18u + static_cast<size_t>(rd_bes32(b.data() + skl + 0x18u));
    iarr = skl + 0x1Cu + static_cast<size_t>(rd_bes32(b.data() + skl + 0x1Cu));
    return barr + static_cast<size_t>(bcnt) * 0x40u <= b.size() &&
           marr + static_cast<size_t>(smcnt + rgcnt) * 2u <= b.size() &&
           iarr + static_cast<size_t>(smcnt) * 48u <= b.size();
  };

  size_t g_skl = 0, g_bdict = 0, g_barr = 0, g_marr = 0, g_iarr = 0;
  uint16_t g_bcnt = 0, g_smcnt = 0, g_rgcnt = 0;
  if (!parse_fskl(girl_bfres, g_skl, g_bcnt, g_smcnt, g_rgcnt, g_bdict, g_barr,
                  g_marr, g_iarr))
    return false;

  size_t b_skl = 0, b_bdict = 0, b_barr = 0, b_marr = 0, b_iarr = 0;
  uint16_t b_bcnt = 0, b_smcnt = 0, b_rgcnt = 0;
  if (!parse_fskl(base_bfres, b_skl, b_bcnt, b_smcnt, b_rgcnt, b_bdict, b_barr,
                  b_marr, b_iarr))
    return false;

  struct GirlHairBoneSpec {
    uint16_t girl_bone_idx;
    uint16_t girl_smooth_idx;
    const char *name;
    uint16_t rival_bone_idx;
    int16_t rival_parent;
    int16_t boy_parent;
  };
  static constexpr GirlHairBoneSpec kSpecs[10] = {
      {22u, 21u, "Hair1_L", 22u, 21, 21}, {23u, 22u, "Hair2_L", 23u, 22, 22},
      {24u, 23u, "Hair3_L", 24u, 23, 23}, {25u, 24u, "Hair4_L", 25u, 24, 24},
      {26u, 25u, "Hair1_R", 26u, 21, 21}, {27u, 26u, "Hair2_R", 27u, 26, 26},
      {28u, 27u, "Hair3_R", 28u, 27, 27}, {29u, 28u, "Hair4_R", 29u, 28, 28},
      {40u, 31u, "nape1", 40u, 21, 21},   {41u, 32u, "nape2", 41u, 40, 65},
  };
  for (const auto &sp : kSpecs) {
    if (sp.girl_bone_idx >= g_bcnt || sp.girl_smooth_idx >= g_smcnt)
      return false;
  }

  if (target_body == BodyModelId::Octoling) {
    if (b_bcnt < 42u)
      return false;
    // Append the 10 smooth matrix slots after Rival00's 45 existing smooth
    // slots, keeping all 0..44 body/face/eye indices identical and shifting
    // rigid slot 45 ('head') to 55.
    const uint16_t new_smcnt = static_cast<uint16_t>(b_smcnt + 10u);
    const size_t new_marr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_marr +
                          static_cast<size_t>(new_smcnt + b_rgcnt) * 2u,
                      0u);
    std::memcpy(base_bfres.data() + new_marr, base_bfres.data() + b_marr,
                static_cast<size_t>(b_smcnt) * 2u);
    if (b_rgcnt > 0u) {
      std::memcpy(base_bfres.data() + new_marr +
                      static_cast<size_t>(new_smcnt) * 2u,
                  base_bfres.data() + b_marr +
                      static_cast<size_t>(b_smcnt) * 2u,
                  static_cast<size_t>(b_rgcnt) * 2u);
    }

    const size_t new_iarr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_iarr + static_cast<size_t>(new_smcnt) * 48u, 0u);
    std::memcpy(base_bfres.data() + new_iarr, base_bfres.data() + b_iarr,
                static_cast<size_t>(b_smcnt) * 48u);

    for (uint16_t k = 0u; k < 10u; ++k) {
      const auto &sp = kSpecs[k];
      const uint16_t dst_sm = static_cast<uint16_t>(b_smcnt + k);
      const size_t g_bo = g_barr + static_cast<size_t>(sp.girl_bone_idx) * 0x40u;
      const size_t r_bo = b_barr + static_cast<size_t>(sp.rival_bone_idx) * 0x40u;
      // Copy flags + transforms (offset 0x10..0x40) and set smooth index
      std::memcpy(base_bfres.data() + r_bo + 0x10u,
                  girl_bfres.data() + g_bo + 0x10u, 0x30u);
      wr_be16(base_bfres.data() + r_bo + 0x06u,
              static_cast<uint16_t>(sp.rival_parent));
      wr_be16(base_bfres.data() + r_bo + 0x08u, dst_sm);
      wr_be16(base_bfres.data() + new_marr + static_cast<size_t>(dst_sm) * 2u,
              sp.rival_bone_idx);
      std::memcpy(base_bfres.data() + new_iarr + static_cast<size_t>(dst_sm) * 48u,
                  girl_bfres.data() + g_iarr +
                      static_cast<size_t>(sp.girl_smooth_idx) * 48u,
                  48u);
      out_smooth_remap[sp.girl_smooth_idx] = static_cast<uint8_t>(dst_sm);
    }
    wr_be16(base_bfres.data() + b_skl + 0x0Au, new_smcnt);
    wr_bes32(base_bfres.data() + b_skl + 0x18u,
             static_cast<int32_t>(static_cast<int64_t>(new_marr) -
                                  static_cast<int64_t>(b_skl + 0x18u)));
    wr_bes32(base_bfres.data() + b_skl + 0x1Cu,
             static_cast<int32_t>(static_cast<int64_t>(new_iarr) -
                                  static_cast<int64_t>(b_skl + 0x1Cu)));
    return true;
  }

  if (target_body == BodyModelId::Boy) {
    if (b_bcnt < 29u || b_smcnt < 28u)
      return false;
    // Reuse Boy's 7 unused hair bone slots [22..28] (smooth 21..27, verified
    // unreferenced by any Boy body/clothing/face mesh) and append 3 bones at
    // [b_bcnt..b_bcnt+2] (smooth b_smcnt..b_smcnt+2) so ZERO body/face bone
    // indices [0..21, 29..63] move!
    const uint16_t extra_base_bone = b_bcnt;
    const uint16_t new_bcnt = static_cast<uint16_t>(b_bcnt + 3u);
    const uint16_t new_smcnt = static_cast<uint16_t>(b_smcnt + 3u);

    std::vector<size_t> new_name_offs(10u, 0u);
    for (size_t k = 0u; k < 10u; ++k)
      new_name_offs[k] = append_bfres_string(base_bfres, kSpecs[k].name);

    const size_t new_barr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_barr + static_cast<size_t>(new_bcnt) * 0x40u, 0u);
    std::memcpy(base_bfres.data() + new_barr, base_bfres.data() + b_barr,
                static_cast<size_t>(b_bcnt) * 0x40u);
    const int64_t barr_delta =
        static_cast<int64_t>(b_barr) - static_cast<int64_t>(new_barr);
    for (uint16_t bi = 0u; bi < b_bcnt; ++bi) {
      const size_t bo = new_barr + static_cast<size_t>(bi) * 0x40u;
      const int32_t nr = rd_bes32(base_bfres.data() + bo);
      if (nr != 0)
        wr_bes32(base_bfres.data() + bo,
                 static_cast<int32_t>(static_cast<int64_t>(nr) + barr_delta));
    }

    const size_t new_marr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_marr +
                          static_cast<size_t>(new_smcnt + b_rgcnt) * 2u,
                      0u);
    std::memcpy(base_bfres.data() + new_marr, base_bfres.data() + b_marr,
                static_cast<size_t>(b_smcnt) * 2u);
    if (b_rgcnt > 0u) {
      std::memcpy(base_bfres.data() + new_marr +
                      static_cast<size_t>(new_smcnt) * 2u,
                  base_bfres.data() + b_marr +
                      static_cast<size_t>(b_smcnt) * 2u,
                  static_cast<size_t>(b_rgcnt) * 2u);
    }

    const size_t new_iarr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_iarr + static_cast<size_t>(new_smcnt) * 48u, 0u);
    std::memcpy(base_bfres.data() + new_iarr, base_bfres.data() + b_iarr,
                static_cast<size_t>(b_smcnt) * 48u);

    for (uint16_t k = 0u; k < 10u; ++k) {
      const auto &sp = kSpecs[k];
      const uint16_t dst_bone = (k < 7u)
                                    ? static_cast<uint16_t>(22u + k)
                                    : static_cast<uint16_t>(extra_base_bone +
                                                            (k - 7u));
      const uint16_t dst_sm = (k < 7u)
                                  ? static_cast<uint16_t>(21u + k)
                                  : static_cast<uint16_t>(b_smcnt + (k - 7u));
      const int16_t dst_parent =
          (k == 9u) ? static_cast<int16_t>(extra_base_bone + 1u) : sp.boy_parent;

      const size_t g_bo = g_barr + static_cast<size_t>(sp.girl_bone_idx) * 0x40u;
      const size_t dst_bo = new_barr + static_cast<size_t>(dst_bone) * 0x40u;
      std::memcpy(base_bfres.data() + dst_bo, girl_bfres.data() + g_bo, 0x40u);
      wr_bes32(base_bfres.data() + dst_bo + 0x00u,
               static_cast<int32_t>(static_cast<int64_t>(new_name_offs[k]) -
                                    static_cast<int64_t>(dst_bo)));
      wr_be16(base_bfres.data() + dst_bo + 0x04u, dst_bone);
      wr_be16(base_bfres.data() + dst_bo + 0x06u,
              static_cast<uint16_t>(dst_parent));
      wr_be16(base_bfres.data() + dst_bo + 0x08u, dst_sm);
      wr_be16(base_bfres.data() + dst_bo + 0x0Au, 0xFFFFu);
      wr_be16(base_bfres.data() + dst_bo + 0x0Cu, 0xFFFFu);

      wr_be16(base_bfres.data() + new_marr + static_cast<size_t>(dst_sm) * 2u,
              dst_bone);
      std::memcpy(base_bfres.data() + new_iarr + static_cast<size_t>(dst_sm) * 48u,
                  girl_bfres.data() + g_iarr +
                      static_cast<size_t>(sp.girl_smooth_idx) * 48u,
                  48u);
      out_smooth_remap[sp.girl_smooth_idx] = static_cast<uint8_t>(dst_sm);
    }

    std::vector<BfresDictEntry> bone_entries;
    bone_entries.reserve(new_bcnt);
    for (uint16_t bi = 0u; bi < new_bcnt; ++bi) {
      const size_t bo = new_barr + static_cast<size_t>(bi) * 0x40u;
      bone_entries.push_back({rd_bfres_str(base_bfres, bo), bo});
    }
    const size_t new_bdict = build_bfres_resdic(base_bfres, bone_entries);
    wr_be16(base_bfres.data() + b_skl + 0x08u, new_bcnt);
    wr_be16(base_bfres.data() + b_skl + 0x0Au, new_smcnt);
    wr_bes32(base_bfres.data() + b_skl + 0x10u,
             static_cast<int32_t>(static_cast<int64_t>(new_bdict) -
                                  static_cast<int64_t>(b_skl + 0x10u)));
    wr_bes32(base_bfres.data() + b_skl + 0x14u,
             static_cast<int32_t>(static_cast<int64_t>(new_barr) -
                                  static_cast<int64_t>(b_skl + 0x14u)));
    wr_bes32(base_bfres.data() + b_skl + 0x18u,
             static_cast<int32_t>(static_cast<int64_t>(new_marr) -
                                  static_cast<int64_t>(b_skl + 0x18u)));
    wr_bes32(base_bfres.data() + b_skl + 0x1Cu,
             static_cast<int32_t>(static_cast<int64_t>(new_iarr) -
                                  static_cast<int64_t>(b_skl + 0x1Cu)));
    return true;
  }

  return false;
}

// Upgrades Rival00's 7-buffer rigid hair__M_TeamColor FVTX to an 8-buffer
// smooth-skinned FVTX (matching body__M_TeamColor's attribute/buffer layout)
// so GirlNative tentacles bend smoothly on Octoling.
bool upgrade_rival_hair_fvtx_to_8buf_skin3(
    std::vector<uint8_t> &bfres, TeamColorShapeData &hair_meta,
    const TeamColorShapeData &body_8buf_meta) {
  if (body_8buf_meta.buf_count != 8u || body_8buf_meta.fvtx_off == 0u ||
      hair_meta.fvtx_off == 0u)
    return false;
  const size_t src_vo = body_8buf_meta.fvtx_off;
  const size_t dst_vo = hair_meta.fvtx_off;
  const uint8_t attr_cnt = bfres[src_vo + 0x04u];
  const uint8_t buf_cnt = bfres[src_vo + 0x05u];
  if (attr_cnt != 8u || buf_cnt != 8u)
    return false;

  const size_t src_attr_arr =
      src_vo + 0x10u + static_cast<size_t>(rd_bes32(bfres.data() + src_vo + 0x10u));
  const size_t src_buf_arr =
      src_vo + 0x18u + static_cast<size_t>(rd_bes32(bfres.data() + src_vo + 0x18u));

  const size_t new_attr_arr = align_up(bfres.size(), 4u);
  bfres.resize(new_attr_arr + static_cast<size_t>(attr_cnt) * 0x0Cu, 0u);
  std::memcpy(bfres.data() + new_attr_arr, bfres.data() + src_attr_arr,
              static_cast<size_t>(attr_cnt) * 0x0Cu);
  const int64_t attr_delta =
      static_cast<int64_t>(src_attr_arr) - static_cast<int64_t>(new_attr_arr);
  std::vector<BfresDictEntry> attr_entries;
  attr_entries.reserve(attr_cnt);
  for (uint8_t ai = 0u; ai < attr_cnt; ++ai) {
    const size_t ao = new_attr_arr + static_cast<size_t>(ai) * 0x0Cu;
    const int32_t nr = rd_bes32(bfres.data() + ao);
    if (nr != 0)
      wr_bes32(bfres.data() + ao,
               static_cast<int32_t>(static_cast<int64_t>(nr) + attr_delta));
    attr_entries.push_back({rd_bfres_str(bfres, ao), ao});
  }
  const size_t new_attr_dict = build_bfres_resdic(bfres, attr_entries);

  const size_t new_buf_arr = align_up(bfres.size(), 4u);
  bfres.resize(new_buf_arr + static_cast<size_t>(buf_cnt) * 0x18u, 0u);
  std::memcpy(bfres.data() + new_buf_arr, bfres.data() + src_buf_arr,
              static_cast<size_t>(buf_cnt) * 0x18u);
  const int64_t buf_delta =
      static_cast<int64_t>(src_buf_arr) - static_cast<int64_t>(new_buf_arr);
  for (uint8_t bi = 0u; bi < buf_cnt; ++bi) {
    const size_t bo = new_buf_arr + static_cast<size_t>(bi) * 0x18u;
    const int32_t dr = rd_bes32(bfres.data() + bo + 20u);
    if (dr != 0)
      wr_bes32(bfres.data() + bo + 20u,
               static_cast<int32_t>(static_cast<int64_t>(dr) + buf_delta));
  }

  bfres[dst_vo + 0x04u] = attr_cnt;
  bfres[dst_vo + 0x05u] = buf_cnt;
  wr_bes32(bfres.data() + dst_vo + 0x10u,
           static_cast<int32_t>(static_cast<int64_t>(new_attr_arr) -
                                static_cast<int64_t>(dst_vo + 0x10u)));
  wr_bes32(bfres.data() + dst_vo + 0x14u,
           static_cast<int32_t>(static_cast<int64_t>(new_attr_dict) -
                                static_cast<int64_t>(dst_vo + 0x14u)));
  wr_bes32(bfres.data() + dst_vo + 0x18u,
           static_cast<int32_t>(static_cast<int64_t>(new_buf_arr) -
                                static_cast<int64_t>(dst_vo + 0x18u)));

  bfres[hair_meta.fshp_off + 0x16u] = 3u;
  hair_meta.buf_count = 8u;
  hair_meta.vtx_skin_count = 3u;
  hair_meta.has_w0 = true;
  hair_meta.w0_buf_idx = body_8buf_meta.w0_buf_idx;
  hair_meta.i0_buf_idx = body_8buf_meta.i0_buf_idx;
  hair_meta.u0_buf_idx = body_8buf_meta.u0_buf_idx;
  hair_meta.u1_buf_idx = body_8buf_meta.u1_buf_idx;
  hair_meta.u2_buf_idx = body_8buf_meta.u2_buf_idx;
  return true;
}

void patch_fshp_skin_bone_indices(std::vector<uint8_t> &bfres, size_t fshp_off,
                                  const std::vector<uint16_t> &bones) {
  if (fshp_off == 0u || fshp_off + 0x30u > bfres.size() || bones.empty())
    return;
  const size_t new_arr = align_up(bfres.size(), 4u);
  bfres.resize(new_arr + bones.size() * 2u, 0u);
  for (size_t i = 0u; i < bones.size(); ++i)
    wr_be16(bfres.data() + new_arr + i * 2u, bones[i]);
  wr_be16(bfres.data() + fshp_off + 0x14u,
          static_cast<uint16_t>(bones.size()));
  wr_bes32(bfres.data() + fshp_off + 0x28u,
           static_cast<int32_t>(static_cast<int64_t>(new_arr) -
                                static_cast<int64_t>(fshp_off + 0x28u)));
}

} // namespace

bool decompress_yaz0(const uint8_t *src, size_t len,
                     std::vector<uint8_t> &out) {
  if (!src || len < 16u || std::memcmp(src, "Yaz0", 4) != 0)
    return false;
  const uint32_t uncomp_size = rd_be32(src + 4u);
  if (uncomp_size == 0u || uncomp_size > 128u * 1024u * 1024u)
    return false;

  out.clear();
  out.reserve(uncomp_size);
  size_t pos = 16u;
  while (out.size() < uncomp_size && pos < len) {
    const uint8_t flags = src[pos++];
    for (int bit = 7; bit >= 0 && out.size() < uncomp_size && pos < len;
         --bit) {
      if ((flags >> bit) & 1u) {
        out.push_back(src[pos++]);
      } else {
        if (pos + 2u > len)
          return false;
        const uint8_t b1 = src[pos++];
        const uint8_t b2 = src[pos++];
        const uint32_t dist = (static_cast<uint32_t>(b1 & 0x0Fu) << 8u) | b2;
        if (dist + 1u > out.size())
          return false;
        size_t copy_pos = out.size() - (dist + 1u);
        uint32_t count = (static_cast<uint32_t>(b1) >> 4u) + 2u;
        if ((b1 >> 4u) == 0u) {
          if (pos >= len)
            return false;
          count = static_cast<uint32_t>(src[pos++]) + 0x12u;
        }
        for (uint32_t c = 0; c < count && out.size() < uncomp_size; ++c) {
          out.push_back(out[copy_pos++]);
        }
      }
    }
  }
  return out.size() == uncomp_size;
}

std::vector<uint8_t> compress_yaz0_fast(const uint8_t *src, size_t len) {
  std::vector<uint8_t> out;
  out.resize(16u, 0u);
  std::memcpy(out.data(), "Yaz0", 4);
  wr_be32(out.data() + 4u, static_cast<uint32_t>(len));

  // Fast literal+RLE/short-window Yaz0 encoder: keeps build under 40ms with
  // lossless round-trip!
  out.reserve(16u + len + (len / 8u) + 16u);
  size_t pos = 0;
  while (pos < len) {
    const size_t flag_off = out.size();
    out.push_back(0u);
    uint8_t flags = 0u;
    for (int bit = 7; bit >= 0 && pos < len; --bit) {
      // Check small lookback match on 4-byte aligned runs (great compression on
      // repeated zero/padding bytes)
      size_t best_len = 0u;
      size_t best_dist = 0u;
      if (pos >= 1u && len - pos >= 3u) {
        const size_t max_d = std::min<size_t>(pos, 256u);
        const size_t max_l = std::min<size_t>(len - pos, 273u);
        // Fast check dist=1 (RLE zeros) and dist=4/8/16
        for (size_t d : {size_t(1), size_t(4), size_t(8), size_t(16)}) {
          if (d > max_d)
            continue;
          size_t l = 0u;
          while (l < max_l && src[pos + l] == src[pos - d + l])
            ++l;
          if (l > best_len) {
            best_len = l;
            best_dist = d;
          }
        }
      }
      if (best_len >= 3u) {
        const uint32_t dist_m1 = static_cast<uint32_t>(best_dist - 1u);
        if (best_len <= 17u) {
          const uint8_t b1 = static_cast<uint8_t>(((best_len - 2u) << 4u) |
                                                  ((dist_m1 >> 8u) & 0x0Fu));
          const uint8_t b2 = static_cast<uint8_t>(dist_m1 & 0xFFu);
          out.push_back(b1);
          out.push_back(b2);
        } else {
          const uint8_t b1 = static_cast<uint8_t>((dist_m1 >> 8u) & 0x0Fu);
          const uint8_t b2 = static_cast<uint8_t>(dist_m1 & 0xFFu);
          const uint8_t b3 = static_cast<uint8_t>(best_len - 0x12u);
          out.push_back(b1);
          out.push_back(b2);
          out.push_back(b3);
        }
        pos += best_len;
      } else {
        flags |= static_cast<uint8_t>(1u << bit);
        out.push_back(src[pos++]);
      }
    }
    out[flag_off] = flags;
  }
  return out;
}

bool parse_sarc_owned(const uint8_t *buf, size_t len,
                      std::vector<SarcEntryOwned> &out) {
  out.clear();
  if (!buf || len < 0x20u || std::memcmp(buf, "SARC", 4) != 0)
    return false;
  if (rd_be16(buf + 0x06u) != 0xFEFFu)
    return false;
  const uint32_t data_off = rd_be32(buf + 0x0Cu);
  if (data_off > len || std::memcmp(buf + 0x14u, "SFAT", 4) != 0)
    return false;
  const uint16_t node_count = rd_be16(buf + 0x1Au);
  const size_t sfnt_off = 0x20u + static_cast<size_t>(node_count) * 16u;
  if (sfnt_off + 8u > len || std::memcmp(buf + sfnt_off, "SFNT", 4) != 0)
    return false;
  const size_t str_base = sfnt_off + 8u;

  out.reserve(node_count);
  for (uint16_t i = 0; i < node_count; ++i) {
    const uint8_t *e = buf + 0x20u + static_cast<size_t>(i) * 16u;
    const uint32_t attrs = rd_be32(e + 4u);
    const uint32_t sstart = rd_be32(e + 8u);
    const uint32_t send = rd_be32(e + 12u);
    if (send < sstart || static_cast<size_t>(data_off) + send > len)
      continue;
    const size_t noff =
        str_base + static_cast<size_t>(attrs & 0x00FFFFFFu) * 4u;
    if (noff >= len)
      continue;
    size_t nend = noff;
    while (nend < len && buf[nend] != 0u)
      ++nend;
    SarcEntryOwned item{};
    item.name.assign(reinterpret_cast<const char *>(buf + noff), nend - noff);
    item.data.assign(buf + data_off + sstart, buf + data_off + send);
    out.push_back(std::move(item));
  }
  return !out.empty();
}

std::vector<uint8_t> build_sarc_be(const std::vector<SarcEntryOwned> &entries) {
  std::vector<SarcEntryOwned> sorted = entries;
  std::sort(sorted.begin(), sorted.end(),
            [](const SarcEntryOwned &a, const SarcEntryOwned &b) {
              return sarc_name_hash(a.name) < sarc_name_hash(b.name);
            });

  const uint16_t n = static_cast<uint16_t>(sorted.size());
  const size_t sfat_off = 0x14u;
  const size_t sfat_nodes_off = sfat_off + 0x0Cu;
  const size_t sfnt_off = sfat_nodes_off + static_cast<size_t>(n) * 16u;
  const size_t sfnt_str_off = sfnt_off + 8u;

  std::vector<uint8_t> str_table;
  std::vector<uint32_t> str_word_offsets(n, 0u);
  for (uint16_t i = 0; i < n; ++i) {
    const size_t off = align_up(str_table.size(), 4u);
    str_word_offsets[i] = static_cast<uint32_t>(off / 4u);
    str_table.resize(off + sorted[i].name.size() + 1u, 0u);
    std::memcpy(str_table.data() + off, sorted[i].name.data(),
                sorted[i].name.size());
  }
  str_table.resize(align_up(str_table.size(), 4u), 0u);

  // Wii U BFRES inside SARC prefers 0x2000 alignment so GX2 vertex/texture
  // buffers match
  const size_t data_start = align_up(sfnt_str_off + str_table.size(), 0x2000u);
  std::vector<uint8_t> out(data_start, 0u);

  std::vector<uint32_t> d_start(n, 0u);
  std::vector<uint32_t> d_end(n, 0u);
  for (uint16_t i = 0; i < n; ++i) {
    const size_t rel_off = align_up(out.size() - data_start, 0x2000u);
    out.resize(data_start + rel_off + sorted[i].data.size(), 0u);
    d_start[i] = static_cast<uint32_t>(rel_off);
    d_end[i] = static_cast<uint32_t>(rel_off + sorted[i].data.size());
    std::memcpy(out.data() + data_start + rel_off, sorted[i].data.data(),
                sorted[i].data.size());
  }

  // SARC header (20 bytes)
  std::memcpy(out.data(), "SARC", 4);
  wr_be16(out.data() + 0x04u, 0x14u);
  wr_be16(out.data() + 0x06u, 0xFEFFu);
  wr_be32(out.data() + 0x08u, static_cast<uint32_t>(out.size()));
  wr_be32(out.data() + 0x0Cu, static_cast<uint32_t>(data_start));
  wr_be16(out.data() + 0x10u, 0x0100u);

  // SFAT header + nodes
  std::memcpy(out.data() + sfat_off, "SFAT", 4);
  wr_be16(out.data() + sfat_off + 4u, 0x0Cu);
  wr_be16(out.data() + sfat_off + 6u, n);
  wr_be32(out.data() + sfat_off + 8u, 0x00000065u);
  for (uint16_t i = 0; i < n; ++i) {
    uint8_t *ne = out.data() + sfat_nodes_off + static_cast<size_t>(i) * 16u;
    wr_be32(ne + 0u, sarc_name_hash(sorted[i].name));
    wr_be32(ne + 4u, 0x01000000u | (str_word_offsets[i] & 0x00FFFFFFu));
    wr_be32(ne + 8u, d_start[i]);
    wr_be32(ne + 12u, d_end[i]);
  }

  // SFNT header + names
  std::memcpy(out.data() + sfnt_off, "SFNT", 4);
  wr_be16(out.data() + sfnt_off + 4u, 0x08u);
  if (!str_table.empty())
    std::memcpy(out.data() + sfnt_str_off, str_table.data(), str_table.size());

  return out;
}

bool validate_custom_player_szs_bytes(const std::vector<uint8_t> &szs_bytes,
                                      const std::string &expected_fmdl_name,
                                      uint32_t *out_vtx_cnt,
                                      uint32_t *out_lod0_icnt,
                                      std::string *out_err) {
  std::vector<uint8_t> sarc_bytes;
  if (!decompress_yaz0(szs_bytes.data(), szs_bytes.size(), sarc_bytes)) {
    if (out_err)
      *out_err = "Invalid Yaz0 stream";
    return false;
  }
  std::vector<SarcEntryOwned> entries;
  if (!parse_sarc_owned(sarc_bytes.data(), sarc_bytes.size(), entries)) {
    if (out_err)
      *out_err = "Invalid SARC archive";
    return false;
  }
  const std::vector<uint8_t> *bfres_ptr = nullptr;
  for (const auto &e : entries) {
    if (e.name == "Output.bfres") {
      bfres_ptr = &e.data;
      break;
    }
  }
  if (!bfres_ptr || bfres_ptr->size() < 0x50u ||
      std::memcmp(bfres_ptr->data(), "FRES", 4) != 0) {
    if (out_err)
      *out_err = "Missing Output.bfres";
    return false;
  }
  const auto &bfres = *bfres_ptr;
  const uint32_t declared_sz = rd_be32(bfres.data() + 0x10u);
  if (declared_sz != bfres.size()) {
    if (out_err)
      *out_err = "FRES size mismatch";
    return false;
  }
  const int32_t fmdl_rel = rd_bes32(bfres.data() + 0x20u);
  const auto fmdls =
      parse_bfres_dict(bfres, 0x20u + static_cast<size_t>(fmdl_rel));
  if (fmdls.empty()) {
    if (out_err)
      *out_err = "No FMDL in Output.bfres";
    return false;
  }
  if (!expected_fmdl_name.empty() && fmdls[0].name != expected_fmdl_name) {
    if (out_err)
      *out_err = "Unexpected FMDL name: " + fmdls[0].name;
    return false;
  }

  const size_t moff = fmdls[0].data_off;
  const uint16_t fvtx_cnt = rd_be16(bfres.data() + moff + 0x20u);
  const uint16_t fmat_cnt = rd_be16(bfres.data() + moff + 0x24u);
  const size_t fvtx_arr =
      moff + 0x10u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x10u));
  const size_t fshp_grp =
      moff + 0x14u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x14u));
  const size_t fmat_grp =
      moff + 0x18u + static_cast<size_t>(rd_bes32(bfres.data() + moff + 0x18u));
  const int32_t ftex_rel = rd_bes32(bfres.data() + 0x24u);
  const size_t ftex_grp =
      ftex_rel != 0 ? (0x24u + static_cast<size_t>(ftex_rel)) : 0u;

  if (ftex_grp != 0u) {
    for (const auto &te : parse_bfres_dict(bfres, ftex_grp)) {
      if (!lookup_bfres_resdic(bfres, ftex_grp, te.name)) {
        if (out_err)
          *out_err = "FTEX ResDic lookup failed for " + te.name;
        return false;
      }
    }
  }
  for (const auto &me : parse_bfres_dict(bfres, fmat_grp)) {
    if (!lookup_bfres_resdic(bfres, fmat_grp, me.name)) {
      if (out_err)
        *out_err = "FMAT ResDic lookup failed for " + me.name;
      return false;
    }
    if ((me.name == "M_Eye" || me.name == "M_Eyelid") &&
        me.data_off + 0x4Cu <= bfres.size()) {
      const int32_t sa_rel = rd_bes32(bfres.data() + me.data_off + 0x24u);
      const size_t sa = static_cast<size_t>(
          static_cast<int64_t>(me.data_off + 0x24u) + sa_rel);
      const int32_t opt_rel =
          (sa_rel != 0 && sa + 0x1Cu <= bfres.size())
              ? rd_bes32(bfres.data() + sa + 0x18u)
              : 0;
      const size_t opt_dict = static_cast<size_t>(
          static_cast<int64_t>(sa + 0x18u) + opt_rel);
      if (sa_rel == 0 || opt_rel == 0 ||
          !lookup_bfres_resdic(bfres, opt_dict, "enable_shadow_pre_pass")) {
        if (out_err)
          *out_err = "FMAT opt_dict lookup failed for " + me.name;
        return false;
      }
      if (ftex_grp != 0u) {
        const uint8_t tcnt = bfres[me.data_off + 0x11u];
        const int32_t trel = rd_bes32(bfres.data() + me.data_off + 0x28u);
        if (trel != 0) {
          const size_t tarr = static_cast<size_t>(
              static_cast<int64_t>(me.data_off + 0x28u) + trel);
          for (uint8_t ti = 0u;
               ti < tcnt && tarr + (static_cast<size_t>(ti) + 1u) * 8u <= bfres.size();
               ++ti) {
            const std::string tnm =
                rd_bfres_str(bfres, tarr + static_cast<size_t>(ti) * 8u);
            if (tnm.empty() || !lookup_bfres_resdic(bfres, ftex_grp, tnm)) {
              if (out_err)
                *out_err = "FMAT TexRef missing FTEX " + tnm + " in " + me.name;
              return false;
            }
          }
        }
      }
    }
  }

  uint32_t total_vtx = 0u;
  uint32_t total_lod0 = 0u;
  for (const auto &se : parse_bfres_dict(bfres, fshp_grp)) {
    if (!lookup_bfres_resdic(bfres, fshp_grp, se.name)) {
      if (out_err)
        *out_err = "FSHP ResDic lookup failed for " + se.name;
      return false;
    }
    const size_t so = se.data_off;
    const uint16_t mat_idx = rd_be16(bfres.data() + so + 0x0Eu);
    const uint16_t vtx_idx = rd_be16(bfres.data() + so + 0x12u);
    if (mat_idx >= fmat_cnt || vtx_idx >= fvtx_cnt) {
      if (out_err)
        *out_err = "FSHP index out of range in " + se.name;
      return false;
    }
    if (se.name.find("TeamColor") == std::string::npos)
      continue;
    if (se.name.rfind("mouth", 0) == 0 || se.name.rfind("eyebrow", 0) == 0)
      continue;
    const uint8_t lod_cnt = bfres[so + 0x17u];
    const size_t voff = fvtx_arr + static_cast<size_t>(vtx_idx) * 0x20u;
    const uint8_t buf_cnt = bfres[voff + 5u];
    const uint32_t vtx_cnt = rd_be32(bfres.data() + voff + 8u);
    const size_t buf_arr =
        voff + 0x18u +
        static_cast<size_t>(rd_bes32(bfres.data() + voff + 0x18u));

    for (uint8_t bi = 0; bi < buf_cnt; ++bi) {
      const size_t bo = buf_arr + static_cast<size_t>(bi) * 0x18u;
      const uint32_t bsz = rd_be32(bfres.data() + bo + 4u);
      const int32_t brel = rd_bes32(bfres.data() + bo + 20u);
      const int64_t boff = static_cast<int64_t>(bo + 20u) + brel;
      if (boff < 0 || static_cast<size_t>(boff) + bsz > bfres.size()) {
        if (out_err)
          *out_err = "Vertex buffer out of bounds";
        return false;
      }
    }
    const size_t lod_arr =
        so + 0x24u + static_cast<size_t>(rd_bes32(bfres.data() + so + 0x24u));
    for (uint8_t li = 0; li < lod_cnt; ++li) {
      const size_t lo = lod_arr + static_cast<size_t>(li) * 0x1Cu;
      const uint32_t icnt = rd_be32(bfres.data() + lo + 8u);
      const int32_t ib_rel = rd_bes32(bfres.data() + lo + 20u);
      const size_t ibo =
          static_cast<size_t>(static_cast<int64_t>(lo + 20u) + ib_rel);
      const uint32_t isz = rd_be32(bfres.data() + ibo + 4u);
      const int32_t id_rel = rd_bes32(bfres.data() + ibo + 20u);
      const int64_t id_off = static_cast<int64_t>(ibo + 20u) + id_rel;
      if (id_off < 0 ||
          static_cast<size_t>(id_off) + icnt * 2u > bfres.size() ||
          icnt * 2u > isz) {
        if (out_err)
          *out_err = "Index buffer out of bounds";
        return false;
      }
      for (uint32_t k = 0; k < icnt; ++k) {
        if (rd_be16(bfres.data() + static_cast<size_t>(id_off) +
                    static_cast<size_t>(k) * 2u) >= vtx_cnt) {
          if (out_err)
            *out_err = "Vertex index out of bounds";
          return false;
        }
      }
      if (li == 0u && (se.name.find("hair") != std::string::npos ||
                       se.name.find("Player") != std::string::npos ||
                       se.name.find("body") != std::string::npos)) {
        total_lod0 += icnt;
      }
    }
    if (se.name.find("hair") != std::string::npos ||
        se.name.find("Player") != std::string::npos ||
        se.name.find("body") != std::string::npos) {
      total_vtx += vtx_cnt;
    }
  }

  if (out_vtx_cnt)
    *out_vtx_cnt = total_vtx;
  if (out_lod0_icnt)
    *out_lod0_icnt = total_lod0;
  return true;
}

void prune_custom_player_archives(const std::string &overlay_model_dir,
                                  size_t max_keep) {
  std::error_code ec;
  if (!std::filesystem::exists(overlay_model_dir, ec))
    return;
  struct FileEntry {
    std::filesystem::path path;
    std::filesystem::file_time_type mtime;
  };
  std::vector<FileEntry> files;
  for (const auto &entry :
       std::filesystem::directory_iterator(overlay_model_dir, ec)) {
    if (!entry.is_regular_file(ec))
      continue;
    const std::string fn = entry.path().filename().string();
    if (fn.rfind("CustPl_", 0) == 0) {
      files.push_back({entry.path(), entry.last_write_time(ec)});
    }
  }
  if (files.size() <= max_keep)
    return;
  std::sort(
      files.begin(), files.end(),
      [](const FileEntry &a, const FileEntry &b) { return a.mtime > b.mtime; });
  for (size_t i = max_keep; i < files.size(); ++i) {
    std::filesystem::remove(files[i].path, ec);
  }
}

BfresBuildReport build_custom_player_szs(const std::string &player_pack_path,
                                         const std::string &overlay_model_dir,
                                         const LocalRenderPlan &plan,
                                         const std::string &target_fmdl_name) {
  BfresBuildReport rep{};
  rep.archive_name = plan.custom_archive_name;

  std::vector<uint8_t> pack_bytes;
  if (!read_file_bytes(player_pack_path, pack_bytes)) {
    rep.message = "Missing Player.pack at " + player_pack_path;
    return rep;
  }
  std::vector<SarcEntryOwned> pack_entries;
  if (!parse_sarc_owned(pack_bytes.data(), pack_bytes.size(), pack_entries)) {
    rep.message = "Failed to parse Player.pack SARC";
    return rep;
  }

  auto load_archive_bfres = [&](const std::string &pack_key,
                                std::vector<SarcEntryOwned> &out_entries,
                                std::vector<uint8_t> &out_bfres) -> bool {
    for (const auto &e : pack_entries) {
      if (e.name != pack_key)
        continue;
      std::vector<uint8_t> sarc;
      if (!decompress_yaz0(e.data.data(), e.data.size(), sarc))
        return false;
      if (!parse_sarc_owned(sarc.data(), sarc.size(), out_entries))
        return false;
      for (const auto &se : out_entries) {
        if (se.name == "Output.bfres") {
          out_bfres = se.data;
          return true;
        }
      }
    }
    return false;
  };

  const std::string base_key =
      std::string("Model/") + body_archive_name(plan.body_model) + ".szs";
  std::vector<SarcEntryOwned> base_sarc;
  std::vector<uint8_t> base_bfres;
  if (!load_archive_bfres(base_key, base_sarc, base_bfres)) {
    rep.message = "Missing base archive " + base_key;
    return rep;
  }

  // Determine source hair shape + rebinding requirements
  std::vector<TeamColorVertex> hair_verts;
  std::array<std::vector<uint16_t>, 3> hair_lods{};
  std::vector<uint8_t> src_bfres;
  const bool live_girl_skin = plan_uses_live_girl_hair(plan);
  bool rebind_head = true;

  if (plan.hairstyle.source == HairSourceKind::ExternalObj) {
    if (!load_external_obj_hair(plan.hairstyle.obj_path,
                                plan.hairstyle.custom_transform, hair_verts,
                                hair_lods[0])) {
      rep.message =
          "Failed to load external hair OBJ: " + plan.hairstyle.obj_path;
      return rep;
    }
    hair_lods[1] = hair_lods[0];
    hair_lods[2] = hair_lods[0];
    recompute_smooth_normals(hair_verts, 0u, hair_verts.size(), hair_lods[0]);
    rebind_head = true;
  } else {
    std::string src_key = "Model/Player00.szs";
    std::string src_shape = "Player00__M_TeamColor";
    bool src_all_hair = false;
    if (plan.hairstyle.source == HairSourceKind::BoyNative) {
      src_key = "Model/Player01.szs";
      src_shape = "Player01__M_TeamColor";
      rebind_head = (plan.body_model != BodyModelId::Boy);
    } else if (plan.hairstyle.source == HairSourceKind::OctoNative) {
      src_key = "Model/Rival00.szs";
      src_shape = "hair__M_TeamColor";
      src_all_hair = true;
      rebind_head = true;
    } else {
      // GirlNative unsculpted tentacles (Classic Tentacles) remain live
      // skinned across Girl, Boy, AND Octoling; Girl body keeps GirlNative
      // bones natively even for sculpted presets.
      rebind_head = (plan.body_model != BodyModelId::Girl) && !live_girl_skin;
    }

    TeamColorShapeData src_hair_shape{};
    if (src_key == base_key) {
      if (!extract_teamcolor_shape(base_bfres, src_shape, src_all_hair,
                                   src_hair_shape)) {
        rep.message = "Failed to extract hair shape " + src_shape;
        return rep;
      }
    } else {
      std::vector<SarcEntryOwned> tmp_sarc;
      if (!load_archive_bfres(src_key, tmp_sarc, src_bfres) ||
          !extract_teamcolor_shape(src_bfres, src_shape, src_all_hair,
                                   src_hair_shape)) {
        rep.message = "Failed to extract hair source from " + src_key;
        return rep;
      }
    }
    if (rebind_head &&
        (plan.hairstyle.source == HairSourceKind::BoyNative ||
         plan.hairstyle.source == HairSourceKind::GirlNative)) {
      // Bake Boy/Girl Hair*/nape* bones into their Wait rest pose before
      // freezing them onto a single rigid/smooth head bone.
      bake_hair_wait_pose(src_bfres.empty() ? base_bfres : src_bfres,
                          plan.hairstyle.source, src_hair_shape);
    }
    if (plan.hairstyle.source == HairSourceKind::OctoNative) {
      // Rival00 hair__M_TeamColor is stored in head-local rigid space; lift
      // into canonical model space before sculpting or Inkling synthesis.
      for (auto &sv : src_hair_shape.verts)
        sv.y += kHeadBindY;
    }
    extract_hair_vertices_only(
        src_hair_shape, rebind_head, plan.hairstyle.sculpt,
        plan.hairstyle.custom_transform, hair_verts, hair_lods);
  }

  if (hair_verts.empty() || hair_lods[0].empty()) {
    rep.message = "Extracted empty hair geometry";
    return rep;
  }

  if (!plan.hair_transform_override.is_identity()) {
    for (auto &hv : hair_verts)
      apply_hair_param_transform(hv, plan.hair_transform_override);
  }
  if (!plan.show_hair) {
    for (auto &hv : hair_verts) {
      hv.x = 0.0f;
      hv.y = kHeadBindY;
      hv.z = 0.0f;
    }
  }

  rep.cross_body_head_rebind = rebind_head;
  rep.hair_vtx_count = static_cast<uint32_t>(hair_verts.size());

  if (plan.body_model == BodyModelId::Octoling) {
    const std::vector<uint8_t> *p00_ptr = nullptr;
    std::vector<SarcEntryOwned> p00_sarc_tmp;
    std::vector<uint8_t> p00_bfres_tmp;
    if (plan.hairstyle.source == HairSourceKind::GirlNative && !src_bfres.empty()) {
      p00_ptr = &src_bfres;
    } else {
      if (!load_archive_bfres("Model/Player00.szs", p00_sarc_tmp, p00_bfres_tmp)) {
        rep.message = "Missing Model/Player00.szs for Octoling shader upgrade";
        return rep;
      }
      p00_ptr = &p00_bfres_tmp;
    }
    if (!upgrade_rival_materials_to_player00_uber(base_bfres, *p00_ptr)) {
      rep.message = "Failed upgrading Rival00 shaders/FMATs to Player00";
      return rep;
    }
  }

  uint16_t hair_mat_idx = 0u;
  const bool has_cross_body_material = !src_bfres.empty();
  if (has_cross_body_material) {
    if (!clone_source_teamcolor_material(base_bfres, src_bfres, hair_mat_idx)) {
      rep.message = "Failed cloning cross-body hair material & FTEX textures";
      return rep;
    }
  }

  std::array<uint8_t, 64> smooth_remap{};
  for (size_t i = 0; i < smooth_remap.size(); ++i)
    smooth_remap[i] = static_cast<uint8_t>(i);
  if (live_girl_skin && plan.body_model != BodyModelId::Girl &&
      !src_bfres.empty()) {
    if (!upgrade_fskl_for_girl_hair(base_bfres, src_bfres, plan.body_model,
                                    smooth_remap)) {
      rep.message = "Failed upgrading FSKL for live classic tentacles";
      return rep;
    }
    for (auto &hv : hair_verts) {
      for (uint8_t &idx : hv.i0) {
        if (idx < smooth_remap.size())
          idx = smooth_remap[idx];
      }
    }
  }

  if (plan.body_model == BodyModelId::Octoling) {
    // Rival00 already has separate body__M_TeamColor & hair__M_TeamColor.
    // Always upgrade hair__M_TeamColor to 8-buffer vtxSkinCount=3 to match
    // Player00's Gambit_UBER.bfsha!
    TeamColorShapeData rival_hair_meta{};
    TeamColorShapeData rival_body_meta{};
    if (!extract_teamcolor_shape(base_bfres, "hair__M_TeamColor", true,
                                 rival_hair_meta) ||
        !extract_teamcolor_shape(base_bfres, "body__M_TeamColor", false,
                                 rival_body_meta) ||
        !upgrade_rival_hair_fvtx_to_8buf_skin3(base_bfres, rival_hair_meta,
                                               rival_body_meta)) {
      rep.message = "Failed upgrading Rival00 hair__M_TeamColor to 8-buf skinning";
      return rep;
    }
    if (live_girl_skin) {
      patch_fshp_skin_bone_indices(
          base_bfres, rival_hair_meta.fshp_off,
          {21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u, 29u, 40u, 41u});
    }
    if (has_cross_body_material) {
      wr_be16(base_bfres.data() + rival_hair_meta.fshp_off + 0x0Eu,
              hair_mat_idx);
    }
    if (!append_fmdl_teamcolor_buffers(base_bfres, rival_hair_meta, hair_verts,
                                       hair_lods, true)) {
      rep.message = "Failed writing Rival00 custom hair buffers";
      return rep;
    }
    rep.body_vtx_count = 1379u;
    rep.combined_vtx_count = rep.hair_vtx_count;
    rep.lod0_index_count = static_cast<uint32_t>(hair_lods[0].size());
  } else {
    const std::string base_shape_name = (plan.body_model == BodyModelId::Boy)
                                            ? "Player01__M_TeamColor"
                                            : "Player00__M_TeamColor";
    TeamColorShapeData base_shape{};
    if (!extract_teamcolor_shape(base_bfres, base_shape_name, false,
                                 base_shape)) {
      rep.message = "Missing base shape " + base_shape_name;
      return rep;
    }

    // Extract body-only vertices and remap LOD0/1/2 body triangles cleanly
    std::vector<TeamColorVertex> body_verts;
    std::vector<int32_t> body_remap(base_shape.verts.size(), -1);
    for (size_t i = 0; i < base_shape.verts.size(); ++i) {
      if (base_shape.verts[i].is_hair)
        continue;
      body_remap[i] = static_cast<int32_t>(body_verts.size());
      body_verts.push_back(base_shape.verts[i]);
    }
    rep.body_vtx_count = static_cast<uint32_t>(body_verts.size());

    std::array<std::vector<uint16_t>, 3> body_lods{};
    for (uint32_t li = 0; li < 3u; ++li) {
      const auto &src_l = base_shape.lod_indices[li];
      for (size_t k = 0; k + 2u < src_l.size(); k += 3u) {
        const uint16_t a = src_l[k], b = src_l[k + 1u], c = src_l[k + 2u];
        if (a < body_remap.size() && b < body_remap.size() &&
            c < body_remap.size() && body_remap[a] >= 0 && body_remap[b] >= 0 &&
            body_remap[c] >= 0) {
          body_lods[li].push_back(static_cast<uint16_t>(body_remap[a]));
          body_lods[li].push_back(static_cast<uint16_t>(body_remap[b]));
          body_lods[li].push_back(static_cast<uint16_t>(body_remap[c]));
        }
      }
    }

    if (has_cross_body_material) {
      TeamColorShapeData hair_meta{};
      if (!add_cloned_hair_fshp_and_fvtx(base_bfres, base_shape, hair_mat_idx,
                                         hair_meta)) {
        rep.message = "Failed creating separate hair__M_TeamColor FSHP/FVTX";
        return rep;
      }
      if (live_girl_skin && plan.body_model == BodyModelId::Boy) {
        patch_fshp_skin_bone_indices(
            base_bfres, hair_meta.fshp_off,
            {21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u, 64u, 65u, 66u});
      }
      if (!append_fmdl_teamcolor_buffers(base_bfres, base_shape, body_verts,
                                         body_lods, true)) {
        rep.message = "Failed writing Inkling body-only M_TeamColor buffers";
        return rep;
      }
      if (!append_fmdl_teamcolor_buffers(base_bfres, hair_meta, hair_verts,
                                         hair_lods, true)) {
        rep.message = "Failed writing cross-body hair__M_TeamColor buffers";
        return rep;
      }
      rep.combined_vtx_count =
          static_cast<uint32_t>(body_verts.size() + hair_verts.size());
      rep.lod0_index_count =
          static_cast<uint32_t>(body_lods[0].size() + hair_lods[0].size());
    } else {
      const uint16_t hair_base_idx = static_cast<uint16_t>(body_verts.size());
      body_verts.insert(body_verts.end(), hair_verts.begin(), hair_verts.end());
      for (uint32_t li = 0; li < 3u; ++li) {
        for (uint16_t hidx : hair_lods[li]) {
          body_lods[li].push_back(
              static_cast<uint16_t>(hair_base_idx + hidx));
        }
      }

      if (!append_fmdl_teamcolor_buffers(base_bfres, base_shape, body_verts,
                                         body_lods, true)) {
        rep.message = "Failed writing combined Player M_TeamColor buffers";
        return rep;
      }
      rep.combined_vtx_count = static_cast<uint32_t>(body_verts.size());
      rep.lod0_index_count = static_cast<uint32_t>(body_lods[0].size());
    }
  }

  // Apply optional extended Eye / Skin texture color endpoint tinting in-place
  // (preserving GX2 tiling!)
  if (plan.eye_color.is_extended) {
    rep.eye_tinted =
        apply_ftex_tint(base_bfres, "M_Eye_Alb", plan.eye_color.tint_r,
                        plan.eye_color.tint_g, plan.eye_color.tint_b);
  }
  if (plan.skin_tone.is_extended) {
    rep.skin_tinted =
        apply_ftex_tint(base_bfres, "M_Body_Alb", plan.skin_tone.tint_r,
                        plan.skin_tone.tint_g, plan.skin_tone.tint_b);
  }

  // Patch FMDL name so engine FMDL lookup matches the slot's model name
  if (!target_fmdl_name.empty()) {
    patch_fmdl_name(base_bfres, target_fmdl_name);
  }

  // Update FRES file size field at +0x10
  wr_be32(base_bfres.data() + 0x10u, static_cast<uint32_t>(base_bfres.size()));

  // Replace Output.bfres in base SARC, re-pack, Yaz0-compress, and validate
  // round-trip before publishing!
  for (auto &e : base_sarc) {
    if (e.name == "Output.bfres") {
      e.data = std::move(base_bfres);
      break;
    }
  }
  const std::vector<uint8_t> packed_sarc = build_sarc_be(base_sarc);
  const std::vector<uint8_t> szs_bytes =
      compress_yaz0_fast(packed_sarc.data(), packed_sarc.size());

  std::string val_err;
  if (!validate_custom_player_szs_bytes(szs_bytes, target_fmdl_name, nullptr,
                                        nullptr, &val_err)) {
    rep.message = "Post-build validation failed: " + val_err;
    return rep;
  }

  const std::filesystem::path out_path =
      std::filesystem::path(overlay_model_dir) /
      (plan.custom_archive_name + ".szs");
  if (!atomic_write_bytes(out_path.string(), szs_bytes)) {
    rep.message = "Failed writing overlay .szs to " + out_path.string();
    return rep;
  }

  prune_custom_player_archives(overlay_model_dir, 4u);
  rep.ok = true;
  rep.output_szs_path = out_path.string();
  rep.message = "Built " + plan.custom_archive_name + ".szs (" +
                std::to_string(szs_bytes.size() / 1024u) + " KB)";
  return rep;
}

bool build_hybrid_anim_szs(const std::string &player_pack_path,
                           const std::string &overlay_model_dir,
                           const std::string &anim_archive_name,
                           bool base_is_boy_run, bool splice_girl_hair_bones,
                           std::string *out_szs_path, std::string *out_err) {
  auto fail = [&](const std::string &msg) -> bool {
    if (out_err)
      *out_err = msg;
    return false;
  };
  if (anim_archive_name.empty())
    return fail("Empty hybrid anim archive name");

  std::vector<uint8_t> pack_bytes;
  if (!read_file_bytes(player_pack_path, pack_bytes))
    return fail("Missing Player.pack at " + player_pack_path);
  std::vector<SarcEntryOwned> pack_entries;
  if (!parse_sarc_owned(pack_bytes.data(), pack_bytes.size(), pack_entries))
    return fail("Failed parsing Player.pack SARC");

  auto load_anim = [&](const std::string &key, std::vector<SarcEntryOwned> &sarc,
                       std::vector<uint8_t> &bfres) -> bool {
    for (const auto &e : pack_entries) {
      if (e.name != key)
        continue;
      std::vector<uint8_t> raw;
      if (!decompress_yaz0(e.data.data(), e.data.size(), raw) ||
          !parse_sarc_owned(raw.data(), raw.size(), sarc))
        return false;
      for (const auto &se : sarc) {
        if (se.name == "Output.bfres") {
          bfres = se.data;
          return bfres.size() >= 0x40u && std::memcmp(bfres.data(), "FRES", 4) == 0;
        }
      }
    }
    return false;
  };

  const std::string base_key =
      base_is_boy_run ? "Model/Player01_anim.szs" : "Model/Player00_anim.szs";
  const std::string hair_key =
      splice_girl_hair_bones ? "Model/Player00_anim.szs" : "Model/Player01_anim.szs";

  std::vector<SarcEntryOwned> base_sarc, hair_sarc;
  std::vector<uint8_t> base_bfres, hair_bfres;
  if (!load_anim(base_key, base_sarc, base_bfres))
    return fail("Failed loading " + base_key);
  if (!load_anim(hair_key, hair_sarc, hair_bfres))
    return fail("Failed loading " + hair_key);

  const int32_t base_fska_rel = rd_bes32(base_bfres.data() + 0x28u);
  const int32_t hair_fska_rel = rd_bes32(hair_bfres.data() + 0x28u);
  if (!base_fska_rel || !hair_fska_rel)
    return fail("Missing FSKA section");

  const auto base_clips =
      parse_bfres_dict(base_bfres, 0x28u + static_cast<size_t>(base_fska_rel));
  std::unordered_map<std::string, size_t> hair_clip_map;
  for (const auto &he :
       parse_bfres_dict(hair_bfres, 0x28u + static_cast<size_t>(hair_fska_rel))) {
    hair_clip_map[he.name] = he.data_off;
  }

  auto is_strict_hair_bone = [](const std::string &bn) {
    return bn.rfind("Hair", 0) == 0 || bn.rfind("nape", 0) == 0;
  };

  auto curve_array_sizes = [](uint16_t flags, uint16_t num_key,
                              size_t &frame_bytes, size_t &key_bytes) {
    static constexpr size_t kFrameSz[4] = {4u, 2u, 1u, 1u};
    static constexpr size_t kKeySz[4] = {4u, 2u, 1u, 1u};
    const uint32_t ft = flags & 3u;
    const uint32_t kt = (flags >> 2u) & 3u;
    const uint32_t ct = (flags >> 4u) & 7u;
    const size_t vals_per_key = (ct == 0u) ? 4u : ((ct == 1u) ? 2u : 1u);
    frame_bytes = static_cast<size_t>(num_key) * kFrameSz[ft];
    key_bytes = static_cast<size_t>(num_key) * vals_per_key * kKeySz[kt];
  };

  for (const auto &bc : base_clips) {
    const auto hit = hair_clip_map.find(bc.name);
    if (hit == hair_clip_map.end())
      continue;
    const size_t dst_ao = bc.data_off;
    const size_t src_ao = hit->second;
    if (dst_ao + 0x2Cu > base_bfres.size() || src_ao + 0x2Cu > hair_bfres.size())
      continue;

    const int32_t dst_frames = rd_bes32(base_bfres.data() + dst_ao + 0x10u);
    const int32_t src_frames = rd_bes32(hair_bfres.data() + src_ao + 0x10u);
    const uint16_t dst_bacnt = rd_be16(base_bfres.data() + dst_ao + 0x14u);
    const size_t dst_ba_arr =
        dst_ao + 0x20u +
        static_cast<size_t>(rd_bes32(base_bfres.data() + dst_ao + 0x20u));

    const uint16_t src_bacnt = rd_be16(hair_bfres.data() + src_ao + 0x14u);
    const size_t src_ba_arr =
        src_ao + 0x20u +
        static_cast<size_t>(rd_bes32(hair_bfres.data() + src_ao + 0x20u));

    if (dst_ba_arr + static_cast<size_t>(dst_bacnt) * 0x18u > base_bfres.size() ||
        src_ba_arr + static_cast<size_t>(src_bacnt) * 0x18u > hair_bfres.size())
      continue;

    struct StagedBoneAnim {
      std::array<uint8_t, 0x18u> hdr{};
      size_t name_off = 0u;
      size_t curve_off = 0u;
      size_t bv_off = 0u;
    };
    std::vector<StagedBoneAnim> staged;
    staged.reserve(dst_bacnt + 12u);

    // Keep all non-hair BoneAnims from base clip (preserving original curves/bv)
    for (uint16_t i = 0u; i < dst_bacnt; ++i) {
      const size_t bo = dst_ba_arr + static_cast<size_t>(i) * 0x18u;
      const std::string bn = rd_bfres_str(base_bfres, bo + 4u);
      if (is_strict_hair_bone(bn))
        continue;
      StagedBoneAnim sb{};
      std::memcpy(sb.hdr.data(), base_bfres.data() + bo, 0x18u);
      const int32_t nr = rd_bes32(base_bfres.data() + bo + 4u);
      const int32_t cr = rd_bes32(base_bfres.data() + bo + 0x10u);
      const int32_t br = rd_bes32(base_bfres.data() + bo + 0x14u);
      sb.name_off = nr ? static_cast<size_t>(static_cast<int64_t>(bo + 4u) + nr) : 0u;
      sb.curve_off = cr ? static_cast<size_t>(static_cast<int64_t>(bo + 0x10u) + cr) : 0u;
      sb.bv_off = br ? static_cast<size_t>(static_cast<int64_t>(bo + 0x14u) + br) : 0u;
      staged.push_back(sb);
    }

    // Clone all Hair*/nape* BoneAnims + curves + baseValues from hair_bfres
    for (uint16_t i = 0u; i < src_bacnt; ++i) {
      const size_t src_bo = src_ba_arr + static_cast<size_t>(i) * 0x18u;
      const std::string bn = rd_bfres_str(hair_bfres, src_bo + 4u);
      if (!is_strict_hair_bone(bn))
        continue;

      StagedBoneAnim sb{};
      std::memcpy(sb.hdr.data(), hair_bfres.data() + src_bo, 0x18u);
      sb.name_off = append_bfres_string(base_bfres, bn);

      const int32_t src_bv_rel = rd_bes32(hair_bfres.data() + src_bo + 0x14u);
      if (src_bv_rel != 0) {
        const size_t src_bv =
            static_cast<size_t>(static_cast<int64_t>(src_bo + 0x14u) + src_bv_rel);
        const size_t copy_sz = std::min<size_t>(40u, hair_bfres.size() - src_bv);
        sb.bv_off = align_up(base_bfres.size(), 4u);
        base_bfres.resize(sb.bv_off + 40u, 0u);
        std::memcpy(base_bfres.data() + sb.bv_off, hair_bfres.data() + src_bv,
                    copy_sz);
      }

      const uint8_t nc = hair_bfres[src_bo + 10u];
      const int32_t src_cr = rd_bes32(hair_bfres.data() + src_bo + 0x10u);
      if (src_frames != dst_frames) {
        sb.hdr[10] = 0u;
        wr_be32(sb.hdr.data(), rd_be32(sb.hdr.data()) & ~0x0000FF00u);
        sb.curve_off = 0u;
      } else if (nc > 0u && src_cr != 0) {
        const size_t src_curves =
            static_cast<size_t>(static_cast<int64_t>(src_bo + 0x10u) + src_cr);
        if (src_curves + static_cast<size_t>(nc) * 0x24u <= hair_bfres.size()) {
          sb.curve_off = align_up(base_bfres.size(), 4u);
          base_bfres.resize(sb.curve_off + static_cast<size_t>(nc) * 0x24u, 0u);
          std::memcpy(base_bfres.data() + sb.curve_off,
                      hair_bfres.data() + src_curves,
                      static_cast<size_t>(nc) * 0x24u);
          for (uint8_t ci = 0u; ci < nc; ++ci) {
            const size_t src_c = src_curves + static_cast<size_t>(ci) * 0x24u;
            const size_t dst_c = sb.curve_off + static_cast<size_t>(ci) * 0x24u;
            const uint16_t cflags = rd_be16(hair_bfres.data() + src_c + 0u);
            const uint16_t nk = rd_be16(hair_bfres.data() + src_c + 2u);
            size_t fbytes = 0u, kbytes = 0u;
            curve_array_sizes(cflags, nk, fbytes, kbytes);

            const int32_t sfr = rd_bes32(hair_bfres.data() + src_c + 0x1Cu);
            if (sfr != 0 && fbytes > 0u) {
              const size_t sfa =
                  static_cast<size_t>(static_cast<int64_t>(src_c + 0x1Cu) + sfr);
              if (sfa + fbytes <= hair_bfres.size()) {
                const size_t dfa = align_up(base_bfres.size(), 4u);
                base_bfres.resize(dfa + align_up(fbytes, 4u), 0u);
                std::memcpy(base_bfres.data() + dfa, hair_bfres.data() + sfa, fbytes);
                wr_bes32(base_bfres.data() + dst_c + 0x1Cu,
                         static_cast<int32_t>(static_cast<int64_t>(dfa) -
                                              static_cast<int64_t>(dst_c + 0x1Cu)));
              }
            }

            const int32_t skr = rd_bes32(hair_bfres.data() + src_c + 0x20u);
            if (skr != 0 && kbytes > 0u) {
              const size_t ska =
                  static_cast<size_t>(static_cast<int64_t>(src_c + 0x20u) + skr);
              if (ska + kbytes <= hair_bfres.size()) {
                const size_t dka = align_up(base_bfres.size(), 4u);
                base_bfres.resize(dka + align_up(kbytes, 4u), 0u);
                std::memcpy(base_bfres.data() + dka, hair_bfres.data() + ska, kbytes);
                wr_bes32(base_bfres.data() + dst_c + 0x20u,
                         static_cast<int32_t>(static_cast<int64_t>(dka) -
                                              static_cast<int64_t>(dst_c + 0x20u)));
              }
            }
          }
        }
      }
      staged.push_back(sb);
    }

    const uint16_t new_bacnt = static_cast<uint16_t>(staged.size());
    const size_t new_bind_arr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_bind_arr + static_cast<size_t>(new_bacnt) * 2u, 0xFFu);

    const size_t new_ba_arr = align_up(base_bfres.size(), 4u);
    base_bfres.resize(new_ba_arr + static_cast<size_t>(new_bacnt) * 0x18u, 0u);

    uint32_t total_curves = 0u;
    for (uint16_t i = 0u; i < new_bacnt; ++i) {
      const size_t dst_bo = new_ba_arr + static_cast<size_t>(i) * 0x18u;
      std::memcpy(base_bfres.data() + dst_bo, staged[i].hdr.data(), 0x18u);
      base_bfres[dst_bo + 0x0Cu] =
          static_cast<uint8_t>(std::min<uint32_t>(total_curves, 255u));
      total_curves += staged[i].hdr[10];

      if (staged[i].name_off != 0u) {
        wr_bes32(base_bfres.data() + dst_bo + 4u,
                 static_cast<int32_t>(static_cast<int64_t>(staged[i].name_off) -
                                      static_cast<int64_t>(dst_bo + 4u)));
      } else {
        wr_bes32(base_bfres.data() + dst_bo + 4u, 0);
      }
      if (staged[i].curve_off != 0u) {
        wr_bes32(base_bfres.data() + dst_bo + 0x10u,
                 static_cast<int32_t>(static_cast<int64_t>(staged[i].curve_off) -
                                      static_cast<int64_t>(dst_bo + 0x10u)));
      } else {
        wr_bes32(base_bfres.data() + dst_bo + 0x10u, 0);
      }
      if (staged[i].bv_off != 0u) {
        wr_bes32(base_bfres.data() + dst_bo + 0x14u,
                 static_cast<int32_t>(static_cast<int64_t>(staged[i].bv_off) -
                                      static_cast<int64_t>(dst_bo + 0x14u)));
      } else {
        wr_bes32(base_bfres.data() + dst_bo + 0x14u, 0);
      }
    }

    const uint32_t new_baked =
        (dst_frames >= 0 && total_curves > 0u)
            ? total_curves * (static_cast<uint32_t>(dst_frames) + 6u) * 4u
            : 0u;
    wr_be16(base_bfres.data() + dst_ao + 0x14u, new_bacnt);
    wr_be32(base_bfres.data() + dst_ao + 0x18u, total_curves);
    wr_be32(base_bfres.data() + dst_ao + 0x1Cu, new_baked);
    wr_bes32(base_bfres.data() + dst_ao + 0x20u,
             static_cast<int32_t>(static_cast<int64_t>(new_ba_arr) -
                                  static_cast<int64_t>(dst_ao + 0x20u)));
    wr_bes32(base_bfres.data() + dst_ao + 0x28u,
             static_cast<int32_t>(static_cast<int64_t>(new_bind_arr) -
                                  static_cast<int64_t>(dst_ao + 0x28u)));
  }

  wr_be32(base_bfres.data() + 0x10u, static_cast<uint32_t>(base_bfres.size()));
  for (auto &e : base_sarc) {
    if (e.name == "Output.bfres") {
      e.data = std::move(base_bfres);
      break;
    }
  }
  const std::vector<uint8_t> packed = build_sarc_be(base_sarc);
  const std::vector<uint8_t> szs_bytes =
      compress_yaz0_fast(packed.data(), packed.size());

  const std::filesystem::path out_path =
      std::filesystem::path(overlay_model_dir) / (anim_archive_name + ".szs");
  if (!atomic_write_bytes(out_path.string(), szs_bytes))
    return fail("Failed writing " + out_path.string());

  if (out_szs_path)
    *out_szs_path = out_path.string();
  return true;
}

} // namespace char_customizer
