#include "appearance_registry.h"
#include "bfres_customizer.h"
#include "studio_library.h"
#include "studio_mesh.h"
#include "studio_renderer.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace char_customizer;

namespace {

int g_failures = 0;

#define EXPECT_TRUE(cond)                                                      \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
      ++g_failures;                                                            \
    }                                                                          \
  } while (0)

#define EXPECT_EQ(a, b)                                                        \
  do {                                                                         \
    if ((a) != (b)) {                                                          \
      std::fprintf(stderr, "[FAIL] %s:%d: %s != %s\n", __FILE__, __LINE__, #a, \
                   #b);                                                        \
      ++g_failures;                                                            \
    }                                                                          \
  } while (0)

void test_wire_protocol_and_scenarios() {
  const fs::path tmp_mods =
      fs::temp_directory_path() / "splatpc_cust_test_mods";
  std::error_code ec;
  fs::remove_all(tmp_mods, ec);
  fs::create_directories(tmp_mods, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp_mods.string());

  // Scenario A: Custom-mod client -> Vanilla Wii U / Cemu client wire safety
  // across ALL combos
  for (BodyModelId b :
       {BodyModelId::Girl, BodyModelId::Boy, BodyModelId::Octoling}) {
    for (const auto &h : reg.hairstyles()) {
      for (const auto &s : reg.skin_tones()) {
        for (const auto &e : reg.eye_colors()) {
          CustomizerConfig cfg{};
          cfg.body_model = b;
          cfg.hairstyle_id = h.id;
          cfg.skin_tone_id = s.id;
          cfg.eye_color_id = e.id;
          const ResolvedAppearance r = reg.resolve(cfg);
          // Strict vanilla protocol invariants: NEVER send Octoling(2),
          // out-of-range skin/eye, or custom hair
          EXPECT_TRUE(r.wire.model_type <= 1u);
          EXPECT_TRUE(r.wire.skin_color <= 6u);
          EXPECT_TRUE(r.wire.eye_color <= 7u);
        }
      }
    }
  }

  // Boy body + Girl hair is independent and activates custom synthesis!
  {
    CustomizerConfig cfg{};
    cfg.body_model = BodyModelId::Boy;
    cfg.hairstyle_id = "s1_girl_classic";
    const ResolvedAppearance r = reg.resolve(cfg);
    EXPECT_TRUE(r.local.use_custom_model);
    EXPECT_EQ(r.local.body_model, BodyModelId::Boy);
    EXPECT_EQ(r.local.hairstyle.id, std::string("s1_girl_classic"));
    EXPECT_EQ(r.wire.model_type, 1u);
  }

  // Girl body + Boy hair
  {
    CustomizerConfig cfg{};
    cfg.body_model = BodyModelId::Girl;
    cfg.hairstyle_id = "s1_boy_topknot";
    const ResolvedAppearance r = reg.resolve(cfg);
    EXPECT_TRUE(r.local.use_custom_model);
    EXPECT_EQ(r.local.body_model, BodyModelId::Girl);
    EXPECT_EQ(r.local.hairstyle.id, std::string("s1_boy_topknot"));
    EXPECT_EQ(r.wire.model_type, 0u);
  }

  // Opposite vanilla gender swap activates custom synthesis when live slot
  // differs! Matching live slot vanilla keeps use_custom_model == false.
  {
    CustomizerConfig boy_cfg{};
    boy_cfg.body_model = BodyModelId::Boy;
    boy_cfg.hairstyle_id = "s1_boy_topknot";
    boy_cfg.skin_tone_id = "skin_vanilla_2";
    boy_cfg.eye_color_id = "eye_vanilla_0";
    const ResolvedAppearance girl_save_to_boy = reg.resolve(boy_cfg, 0u, 2u, 0u);
    EXPECT_TRUE(girl_save_to_boy.local.use_custom_model);
    EXPECT_EQ(girl_save_to_boy.wire.model_type, 1u);

    const ResolvedAppearance boy_save_to_boy = reg.resolve(boy_cfg, 1u, 2u, 0u);
    EXPECT_TRUE(!boy_save_to_boy.local.use_custom_model);

    CustomizerConfig girl_cfg{};
    girl_cfg.body_model = BodyModelId::Girl;
    girl_cfg.hairstyle_id = "s1_girl_classic";
    girl_cfg.skin_tone_id = "skin_vanilla_2";
    girl_cfg.eye_color_id = "eye_vanilla_0";
    const ResolvedAppearance boy_save_to_girl =
        reg.resolve(girl_cfg, 1u, 2u, 0u);
    EXPECT_TRUE(boy_save_to_girl.local.use_custom_model);
    EXPECT_EQ(boy_save_to_girl.wire.model_type, 0u);

    const ResolvedAppearance girl_save_to_girl =
        reg.resolve(girl_cfg, 0u, 2u, 0u);
    EXPECT_TRUE(!girl_save_to_girl.local.use_custom_model);
  }

  // Scenario B: Untrusted/malformed inbound packets are safely clamped to
  // vanilla ranges
  {
    const auto s1 = clamp_vanilla_wire(2, 99, -5);
    EXPECT_EQ(s1.model_type, 0u);
    EXPECT_EQ(s1.skin_color, 2u);
    EXPECT_EQ(s1.eye_color, 0u);

    const auto s2 = clamp_vanilla_wire(1, 6, 7);
    EXPECT_EQ(s2.model_type, 1u);
    EXPECT_EQ(s2.skin_color, 6u);
    EXPECT_EQ(s2.eye_color, 7u);
  }

  // Vanilla Appearance Mode disables custom local rendering cleanly while
  // preserving saved choices
  {
    CustomizerConfig cfg{};
    cfg.body_model = BodyModelId::Octoling;
    cfg.hairstyle_id = "s3_pompadour";
    cfg.vanilla_appearance_mode = true;
    const ResolvedAppearance r = reg.resolve(cfg, 1u, 4u, 3u);
    EXPECT_TRUE(!r.local.use_custom_model);
    EXPECT_EQ(r.wire.model_type, 1u);
    EXPECT_EQ(r.wire.skin_color, 4u);
    EXPECT_EQ(r.wire.eye_color, 3u);
  }

  // Missing/unknown hairstyle, skin, eye IDs trigger automatic safe fallback
  // without crash
  {
    CustomizerConfig cfg{};
    cfg.hairstyle_id = "nonexistent_pack_hair_999";
    cfg.skin_tone_id = "bad_skin";
    cfg.eye_color_id = "bad_eye";
    const ResolvedAppearance r = reg.resolve(cfg);
    EXPECT_TRUE(r.used_fallback);
    EXPECT_TRUE(!r.fallback_reason.empty());
    EXPECT_TRUE(r.wire.model_type <= 1u);
    EXPECT_TRUE(r.wire.skin_color <= 6u);
    EXPECT_TRUE(r.wire.eye_color <= 7u);
  }

  // Scenario C: Modular external cosmetic pack + validation + round-trip INI
  // persistence
  const fs::path good_pack =
      tmp_mods / "character_customizer_packs" / "demo_spiky_obj";
  const fs::path bad_pack =
      tmp_mods / "character_customizer_packs" / "corrupt_obj";
  fs::create_directories(good_pack, ec);
  fs::create_directories(bad_pack, ec);

  {
    std::ofstream obj(good_pack / "hair.obj");
    obj << "v 0.0 11.5 0.0\n"
        << "v 1.5 9.8 0.5\n"
        << "v -1.5 9.8 0.5\n"
        << "vt 0.25 0.25\n"
        << "vt 0.75 0.25\n"
        << "vt 0.5 0.75\n"
        << "f 1/1 2/2 3/3\n";
    std::ofstream js(good_pack / "pack.json");
    js << "{\n"
       << "  \"id\": \"ext_demo_spike\",\n"
       << "  \"name\": \"Demo Spike Pack\",\n"
       << "  \"obj\": \"hair.obj\",\n"
       << "  \"scale_y\": 1.05\n"
       << "}\n";
  }
  {
    std::ofstream obj(bad_pack / "broken.obj");
    obj << "v NaN 999999.0 0.0\nf 1 2 99\n";
    std::ofstream js(bad_pack / "pack.json");
    js << "{ \"id\": \"bad_pack_skip\", \"name\": \"Corrupt\", \"obj\": "
          "\"broken.obj\" }\n";
  }

  reg.reload_packs();
  EXPECT_EQ(reg.external_pack_count(), size_t(1));
  EXPECT_TRUE(!reg.pack_warnings().empty());

  // Delete external OBJ at runtime -> resolve_current triggers automatic
  // fallback!
  fs::remove(good_pack / "hair.obj", ec);
  {
    CustomizerConfig cfg{};
    cfg.hairstyle_id = "ext_demo_spike";
    const ResolvedAppearance r = reg.resolve(cfg);
    EXPECT_TRUE(r.used_fallback);
    EXPECT_TRUE(r.local.hairstyle.id != "ext_demo_spike");
  }

  // INI config save & reload round-trip
  {
    CustomizerConfig cfg{};
    cfg.custom_appearances_enabled = true;
    cfg.multiplayer_compatibility = true;
    cfg.vanilla_appearance_mode = false;
    cfg.body_model = BodyModelId::Octoling;
    cfg.hairstyle_id = "s3_long_wave";
    cfg.skin_tone_id = "skin_ext_warm_peach";
    cfg.eye_color_id = "eye_ext_gold";
    reg.set_config(cfg);
    EXPECT_TRUE(reg.save_config());

    reg.set_config(CustomizerConfig{});
    EXPECT_TRUE(reg.load_config());
    const CustomizerConfig after = reg.config();
    EXPECT_EQ(after.body_model, BodyModelId::Octoling);
    EXPECT_EQ(after.hairstyle_id, std::string("s3_long_wave"));
    EXPECT_EQ(after.skin_tone_id, std::string("skin_ext_warm_peach"));
    EXPECT_EQ(after.eye_color_id, std::string("eye_ext_gold"));
  }

  fs::remove_all(tmp_mods, ec);
}

void test_yaz0_sarc_roundtrip() {
  std::vector<uint8_t> payload = {'F', 'R', 'E', 'S', 0, 0, 0, 0, 1,  2,  3, 4,
                                  0,   0,   0,   0,   0, 0, 0, 0, 99, 88, 77};
  const std::vector<SarcEntryOwned> in_entries = {
      {"Output.bfres", payload},
      {"Output/SealShadow.bsms", {0x42u, 0x53u, 0x4Du, 0x53u}},
  };
  const std::vector<uint8_t> sarc = build_sarc_be(in_entries);
  const std::vector<uint8_t> yaz0 =
      compress_yaz0_fast(sarc.data(), sarc.size());
  std::vector<uint8_t> decomp;
  EXPECT_TRUE(decompress_yaz0(yaz0.data(), yaz0.size(), decomp));
  EXPECT_EQ(decomp.size(), sarc.size());
  std::vector<SarcEntryOwned> parsed;
  EXPECT_TRUE(parse_sarc_owned(decomp.data(), decomp.size(), parsed));
  EXPECT_EQ(parsed.size(), size_t(2));
}

void test_bfres_integration_if_player_pack_present() {
  const std::vector<fs::path> candidates = {
      fs::path("c:/Users/sbenj/Desktop/Splatt/Game/content/Pack/Player.pack"),
      fs::path("../Game/content/Pack/Player.pack"),
      fs::path("Game/content/Pack/Player.pack"),
  };
  fs::path pack_path;
  std::error_code ec;
  for (const auto &c : candidates) {
    if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
      pack_path = c;
      break;
    }
  }
  if (pack_path.empty()) {
    std::printf("[INFO] Player.pack not mounted here; skipping live BFRES "
                "synthesis check.\n");
    return;
  }

  const fs::path tmp_out = fs::temp_directory_path() / "splatpc_cust_bfres_out";
  fs::remove_all(tmp_out, ec);
  fs::create_directories(tmp_out, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp_out.string());

  struct Combo {
    BodyModelId body;
    const char *hair;
    const char *skin;
    const char *eye;
    const char *fmdl;
    bool expect_rebind;
  };
  const std::vector<Combo> combos = {
      {BodyModelId::Boy, "s1_girl_classic", "skin_vanilla_2", "eye_vanilla_0",
       "Player01", false},
      {BodyModelId::Boy, "s1_girl_classic", "skin_vanilla_2", "eye_vanilla_0",
       "Player00",
       false}, // Cross-gender SaveData FMDL match (Girl save -> Boy body)
      {BodyModelId::Girl, "s1_boy_topknot", "skin_vanilla_3", "eye_ext_teal",
       "Player00", true},
      {BodyModelId::Girl, "s1_boy_topknot", "skin_vanilla_3", "eye_ext_teal",
       "Player01",
       true}, // Cross-gender SaveData FMDL match (Boy save -> Girl body)
      {BodyModelId::Girl, "s2_short_bob", "skin_ext_warm_peach", "eye_ext_gold",
       "Player00", false},
      {BodyModelId::Boy, "s3_pompadour", "skin_vanilla_1", "eye_vanilla_5",
       "Player01", false},
      {BodyModelId::Girl, "s1_octo_curls", "skin_vanilla_0", "eye_ext_crimson",
       "Player00", true},
      {BodyModelId::Octoling, "s1_girl_classic", "skin_vanilla_2",
       "eye_vanilla_0", "Player00", false},
      {BodyModelId::Octoling, "s2_spiky", "skin_vanilla_4", "eye_vanilla_6",
       "Player00", true},
      {BodyModelId::Octoling, "s2_short_bob", "skin_vanilla_3", "eye_vanilla_4",
       "Player00", true},
      {BodyModelId::Octoling, "s1_boy_topknot", "skin_vanilla_3", "eye_vanilla_1",
       "Player00", true},
      {BodyModelId::Octoling, "s1_octo_curls", "skin_vanilla_2", "eye_vanilla_0",
       "Player00", true},
      {BodyModelId::Boy, "s1_boy_topknot", "skin_vanilla_2", "eye_vanilla_0",
       "Player00", false}, // Opposite vanilla gender: Girl save -> Boy body
      {BodyModelId::Girl, "s1_girl_classic", "skin_vanilla_2", "eye_vanilla_0",
       "Player01", false}, // Opposite vanilla gender: Boy save -> Girl body
  };

  auto rd_u16_be = [](const uint8_t *p) -> uint16_t {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) |
                                 static_cast<uint16_t>(p[1]));
  };
  auto rd_u32_be = [](const uint8_t *p) -> uint32_t {
    return (static_cast<uint32_t>(p[0]) << 24u) |
           (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
  };
  auto rd_s32_be = [&](const uint8_t *p) -> int32_t {
    return static_cast<int32_t>(rd_u32_be(p));
  };
  auto rd_f32_be = [&](const uint8_t *p) -> float {
    const uint32_t bits = rd_u32_be(p);
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
  };
  auto rd_bfres_str = [&](const std::vector<uint8_t> &buf,
                          size_t rel_pos) -> std::string {
    const int32_t rel = rd_s32_be(buf.data() + rel_pos);
    if (rel == 0)
      return {};
    const size_t p = static_cast<size_t>(static_cast<int64_t>(rel_pos) + rel);
    size_t end = p;
    while (end < buf.size() && buf[end] != 0u)
      ++end;
    return std::string(reinterpret_cast<const char *>(buf.data() + p), end - p);
  };
  auto parse_dict = [&](const std::vector<uint8_t> &buf, size_t grp_off) {
    struct Entry {
      std::string name;
      size_t data_off = 0;
    };
    std::vector<Entry> out;
    const uint32_t cnt = rd_u32_be(buf.data() + grp_off + 4u);
    for (uint32_t i = 1u; i <= cnt; ++i) {
      const size_t eoff = grp_off + 8u + static_cast<size_t>(i) * 16u;
      const int32_t drel = rd_s32_be(buf.data() + eoff + 12u);
      Entry e{};
      e.name = rd_bfres_str(buf, eoff + 8u);
      e.data_off =
          drel != 0 ? static_cast<size_t>(static_cast<int64_t>(eoff + 12u) + drel)
                    : 0u;
      out.push_back(std::move(e));
    }
    return out;
  };

  for (const auto &c : combos) {
    CustomizerConfig cfg{};
    cfg.body_model = c.body;
    cfg.hairstyle_id = c.hair;
    cfg.skin_tone_id = c.skin;
    cfg.eye_color_id = c.eye;
    const uint32_t req_model = (std::string(c.fmdl) == "Player01") ? 1u : 0u;
    ResolvedAppearance resolved = reg.resolve(cfg, req_model, 2u, 0u);
    EXPECT_TRUE(resolved.local.use_custom_model);
    resolved.local.custom_archive_name += std::string("_") + c.fmdl;

    const BfresBuildReport rep = build_custom_player_szs(
        pack_path.string(), tmp_out.string(), resolved.local, c.fmdl);
    EXPECT_TRUE(rep.ok);
    if (resolved.local.hairstyle.source == HairSourceKind::GirlNative ||
        resolved.local.hairstyle.source == HairSourceKind::BoyNative) {
      EXPECT_TRUE(rep.hair_vtx_count > 1000u);
    } else {
      EXPECT_TRUE(rep.hair_vtx_count > 100u);
    }
    EXPECT_TRUE(rep.lod0_index_count > 300u);
    EXPECT_EQ(rep.cross_body_head_rebind, c.expect_rebind);
    if (resolved.local.eye_color.is_extended)
      EXPECT_TRUE(rep.eye_tinted);
    if (resolved.local.skin_tone.is_extended)
      EXPECT_TRUE(rep.skin_tinted);

    const bool expect_cross_mat =
        (c.body == BodyModelId::Girl &&
         resolved.local.hairstyle.source != HairSourceKind::GirlNative) ||
        (c.body == BodyModelId::Boy &&
         resolved.local.hairstyle.source != HairSourceKind::BoyNative) ||
        (c.body == BodyModelId::Octoling &&
         resolved.local.hairstyle.source != HairSourceKind::OctoNative);

    // Inspect serialized BFRES internals directly: ResDic ref_bit == 61,
    // cross-body M_TeamColor_Hair / HairSrc_Alb / hair__M_TeamColor binding,
    // and Octoling rigid _i0 == 45.
    std::ifstream in(rep.output_szs_path, std::ios::binary | std::ios::ate);
    EXPECT_TRUE(in.is_open());
    const auto sz = static_cast<size_t>(in.tellg());
    std::vector<uint8_t> szs_bytes(sz);
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char *>(szs_bytes.data()),
            static_cast<std::streamsize>(sz));
    std::vector<uint8_t> sarc;
    EXPECT_TRUE(decompress_yaz0(szs_bytes.data(), szs_bytes.size(), sarc));
    std::vector<SarcEntryOwned> entries;
    EXPECT_TRUE(parse_sarc_owned(sarc.data(), sarc.size(), entries));
    const std::vector<uint8_t> *bfres = nullptr;
    for (const auto &e : entries) {
      if (e.name == "Output.bfres") {
        bfres = &e.data;
        break;
      }
    }
    EXPECT_TRUE(bfres != nullptr);
    if (bfres) {
      const size_t grp =
          0x20u + static_cast<size_t>(rd_s32_be(bfres->data() + 0x20u));
      const uint32_t ref_bit = rd_u32_be(bfres->data() + grp + 8u + 16u + 0u);
      EXPECT_EQ(ref_bit,
                61u); // "Player00" and "Player01" both hash to radix ref_bit 61

      const int32_t fmdl_rel =
          rd_s32_be(bfres->data() + grp + 8u + 16u + 12u);
      const size_t moff =
          grp + 8u + 16u + 12u + static_cast<size_t>(fmdl_rel);
      const size_t fvtx_arr =
          moff + 0x10u +
          static_cast<size_t>(rd_s32_be(bfres->data() + moff + 0x10u));
      const size_t fshp_grp =
          moff + 0x14u +
          static_cast<size_t>(rd_s32_be(bfres->data() + moff + 0x14u));
      const size_t fmat_grp =
          moff + 0x18u +
          static_cast<size_t>(rd_s32_be(bfres->data() + moff + 0x18u));
      const size_t ftex_grp =
          0x24u + static_cast<size_t>(rd_s32_be(bfres->data() + 0x24u));

      const auto fmats = parse_dict(*bfres, fmat_grp);
      const auto ftexs = parse_dict(*bfres, ftex_grp);
      const auto fshps = parse_dict(*bfres, fshp_grp);

      int32_t hair_mat_idx = -1;
      for (size_t mi = 0; mi < fmats.size(); ++mi) {
        if (fmats[mi].name == "M_TeamColor_Hair") {
          hair_mat_idx = static_cast<int32_t>(mi);
          break;
        }
      }
      bool has_hair_src_alb = false;
      for (const auto &te : ftexs) {
        if (te.name == "HairSrc_Alb") {
          has_hair_src_alb = true;
          break;
        }
      }
      size_t hair_fshp_off = 0u;
      for (const auto &se : fshps) {
        if (se.name == "hair__M_TeamColor") {
          hair_fshp_off = se.data_off;
          break;
        }
      }

      if (expect_cross_mat) {
        EXPECT_TRUE(hair_mat_idx >= 0);
        EXPECT_TRUE(has_hair_src_alb);
        EXPECT_TRUE(hair_fshp_off != 0u);
        if (hair_fshp_off != 0u && hair_mat_idx >= 0) {
          EXPECT_EQ(static_cast<int32_t>(
                        rd_u16_be(bfres->data() + hair_fshp_off + 0x0Eu)),
                    hair_mat_idx);
        }
      } else {
        EXPECT_EQ(hair_mat_idx, -1);
        EXPECT_TRUE(!has_hair_src_alb);
        if (c.body != BodyModelId::Octoling) {
          EXPECT_EQ(hair_fshp_off, size_t(0));
        }
      }

      if (c.body == BodyModelId::Octoling) {
        const size_t skl_off =
            moff + 0x0Cu +
            static_cast<size_t>(rd_s32_be(bfres->data() + moff + 0x0Cu));
        const uint16_t skl_smooth_cnt =
            rd_u16_be(bfres->data() + skl_off + 0x0Au);

        auto has_ftex_name = [&](const std::string &nm) {
          for (const auto &te : ftexs) {
            if (te.name == nm)
              return true;
          }
          return false;
        };
        EXPECT_TRUE(has_ftex_name("M_Body_MltA"));
        EXPECT_TRUE(has_ftex_name("M_Eyelid_MltA"));

        // EXT Gambit_UBER.bfsha replaced with Player00's 142080B, 42-program archive
        const int32_t ext_rel = rd_s32_be(bfres->data() + 0x4Cu);
        EXPECT_TRUE(ext_rel != 0);
        const auto exts =
            parse_dict(*bfres, 0x4Cu + static_cast<size_t>(ext_rel));
        bool checked_bfsha = false;
        for (const auto &ee : exts) {
          if (ee.name == "Gambit_UBER.bfsha") {
            checked_bfsha = true;
            const size_t sha_off =
                ee.data_off +
                static_cast<size_t>(rd_s32_be(bfres->data() + ee.data_off));
            const uint32_t sha_sz =
                rd_u32_be(bfres->data() + ee.data_off + 4u);
            EXPECT_EQ(sha_sz, uint32_t(142080));
            EXPECT_EQ(sha_off & 0xFFFu, size_t(0));
            const size_t mdl_dict =
                sha_off + 0x2Cu +
                static_cast<size_t>(rd_s32_be(bfres->data() + sha_off + 0x2Cu));
            const auto smdls = parse_dict(*bfres, mdl_dict);
            EXPECT_EQ(smdls.size(), size_t(1));
            if (!smdls.empty()) {
              EXPECT_EQ(smdls[0].name, std::string("gambit_uber"));
              EXPECT_EQ(rd_u16_be(bfres->data() + smdls[0].data_off + 6u),
                        uint16_t(42));
            }
          }
        }
        EXPECT_TRUE(checked_bfsha);

        for (const auto &me : fmats) {
          if (me.name == "M_Body" || me.name == "M_Eye" ||
              me.name == "M_Eyelid" || me.name == "M_TeamColor") {
            const size_t mo = me.data_off;
            const size_t rs = static_cast<size_t>(
                static_cast<int64_t>(mo + 0x20u) +
                rd_s32_be(bfres->data() + mo + 0x20u));
            const size_t sa = static_cast<size_t>(
                static_cast<int64_t>(mo + 0x24u) +
                rd_s32_be(bfres->data() + mo + 0x24u));
            EXPECT_EQ(rd_bfres_str(*bfres, sa + 4u),
                      std::string("gambit_uber"));
            EXPECT_EQ(rd_u16_be(bfres->data() + sa + 0x0Eu), uint16_t(140));
            const uint32_t rs_flags = rd_u32_be(bfres->data() + rs);
            if (me.name == "M_Eye" || me.name == "M_Body" ||
                me.name == "M_TeamColor") {
              EXPECT_EQ(rs_flags, 0x1u);
            } else {
              EXPECT_EQ(rs_flags, 0x2u);
            }

            const uint8_t tcnt = (*bfres)[mo + 0x11u];
            const size_t tarr = static_cast<size_t>(
                static_cast<int64_t>(mo + 0x28u) +
                rd_s32_be(bfres->data() + mo + 0x28u));
            std::vector<std::string> tnames;
            for (uint8_t ti = 0u; ti < tcnt; ++ti) {
              const std::string tn =
                  rd_bfres_str(*bfres, tarr + static_cast<size_t>(ti) * 8u);
              EXPECT_TRUE(has_ftex_name(tn));
              tnames.push_back(tn);
            }
            auto has_tr = [&](const std::string &nm) {
              for (const auto &s : tnames) {
                if (s == nm)
                  return true;
              }
              return false;
            };
            if (me.name == "M_Eye") {
              EXPECT_TRUE(has_tr("M_Eye_Alb") && has_tr("M_Eye_Nrm"));
            } else if (me.name == "M_Eyelid") {
              EXPECT_TRUE(has_tr("M_Eyelid_Alb.0") && has_tr("M_Eyelid_MltA"));
            } else if (me.name == "M_TeamColor") {
              EXPECT_TRUE(has_tr("M_Stain_2cl"));
            }
          }
        }

        // body__M_Eye (fvtx_idx = 1) must sit behind body__M_Eyelid (1.902)
        {
          const size_t evoff = fvtx_arr + 1u * 0x20u;
          const uint32_t evcnt = rd_u32_be(bfres->data() + evoff + 8u);
          const size_t ebarr =
              evoff + 0x18u +
              static_cast<size_t>(rd_s32_be(bfres->data() + evoff + 0x18u));
          const uint16_t est0 = rd_u16_be(bfres->data() + ebarr + 12u);
          const size_t edoff0 =
              static_cast<size_t>(static_cast<int64_t>(ebarr + 20u) +
                                  rd_s32_be(bfres->data() + ebarr + 20u));
          float eye_max_z = -1e9f;
          for (uint32_t vi = 0; vi < evcnt; ++vi) {
            eye_max_z = std::max(
                eye_max_z, rd_f32_be(bfres->data() + edoff0 + vi * est0 + 8u));
          }
          EXPECT_TRUE(eye_max_z < 1.899f);
        }

        // Every Octoling FSHP must use a vtxSkinCount compiled in Player00 BFSHA ({0, 2, 3})
        for (const auto &se : fshps) {
          const uint8_t vsc = (*bfres)[se.data_off + 0x16u];
          EXPECT_TRUE(vsc == 0u || vsc == 2u || vsc == 3u);
          if (se.name == "body__M_TeamColor") {
            EXPECT_EQ(vsc, uint8_t(3));
          }
        }

        // hair__M_TeamColor uses vtx_idx 4 in Rival00.szs
        const size_t voff = fvtx_arr + 4u * 0x20u;
        const uint8_t buf_cnt = (*bfres)[voff + 5u];
        const uint32_t vtx_cnt = rd_u32_be(bfres->data() + voff + 8u);
        const size_t barr =
            voff + 0x18u +
            static_cast<size_t>(rd_s32_be(bfres->data() + voff + 0x18u));
        const size_t bo0 = barr + 0u * 0x18u; // _p0 position buffer
        const uint16_t st0 = rd_u16_be(bfres->data() + bo0 + 12u);
        const size_t doff0 =
            static_cast<size_t>(static_cast<int64_t>(bo0 + 20u) +
                                rd_s32_be(bfres->data() + bo0 + 20u));
        float min_y = 1e9f, max_y = -1e9f, back_band_min_z = 1e9f;
        for (uint32_t vi = 0; vi < vtx_cnt; ++vi) {
          const float x = rd_f32_be(bfres->data() + doff0 + vi * st0 + 0u);
          const float y = rd_f32_be(bfres->data() + doff0 + vi * st0 + 4u);
          const float z = rd_f32_be(bfres->data() + doff0 + vi * st0 + 8u);
          min_y = std::min(min_y, y);
          max_y = std::max(max_y, y);
          if (y >= 10.52f && y <= 11.72f && std::fabs(x) <= 1.2f && z < 0.0f) {
            back_band_min_z = std::min(back_band_min_z, z);
          }
        }
        EXPECT_EQ(buf_cnt, uint8_t(8));
        EXPECT_TRUE(hair_fshp_off != 0u);
        if (hair_fshp_off != 0u) {
          EXPECT_EQ((*bfres)[hair_fshp_off + 0x16u], uint8_t(3));
        }
        const size_t attr_arr =
            voff + 0x10u +
            static_cast<size_t>(rd_s32_be(bfres->data() + voff + 0x10u));
        uint8_t i0_buf = 255u;
        for (uint8_t ai = 0u; ai < (*bfres)[voff + 4u]; ++ai) {
          const size_t ao = attr_arr + static_cast<size_t>(ai) * 0x0Cu;
          if (rd_bfres_str(*bfres, ao) == "_i0") {
            i0_buf = (*bfres)[ao + 4u];
            break;
          }
        }
        EXPECT_TRUE(i0_buf < buf_cnt);

        if (std::string(c.hair) == "s1_girl_classic") {
          // Live smooth-skinned GirlNative tentacles in world model space
          EXPECT_EQ(skl_smooth_cnt, uint16_t(55));
          if (hair_fshp_off != 0u) {
            EXPECT_EQ(rd_u16_be(bfres->data() + hair_fshp_off + 0x14u),
                      uint16_t(11));
          }
          EXPECT_TRUE(max_y > 12.0f && max_y < 18.0f);
          if (i0_buf < buf_cnt) {
            const size_t ib = barr + static_cast<size_t>(i0_buf) * 0x18u;
            const uint16_t ist = rd_u16_be(bfres->data() + ib + 12u);
            const size_t idoff =
                static_cast<size_t>(static_cast<int64_t>(ib + 20u) +
                                    rd_s32_be(bfres->data() + ib + 20u));
            bool found_remapped = false;
            for (uint32_t vi = 0; vi < vtx_cnt && !found_remapped; ++vi) {
              for (uint16_t k = 0u; k < std::min<uint16_t>(ist, 3u); ++k) {
                const uint8_t idx = (*bfres)[idoff + vi * ist + k];
                if (idx >= 45u && idx <= 54u) {
                  found_remapped = true;
                  break;
                }
              }
            }
            EXPECT_TRUE(found_remapped);
          }
        } else {
          // Canonical model-space coordinates with 8-buffer vtxSkinCount=3 (head idx 20)
          EXPECT_TRUE(max_y > 12.0f && max_y < 18.0f);
          if (std::string(c.hair) == "s1_octo_curls") {
            EXPECT_TRUE(min_y > 7.2f && max_y < 15.8f);
          }
          if (std::string(c.hair) == "s1_boy_topknot") {
            EXPECT_TRUE(max_y < 15.8f);
            EXPECT_TRUE(back_band_min_z > -2.82f);
          }
          if (i0_buf < buf_cnt) {
            const size_t ib = barr + static_cast<size_t>(i0_buf) * 0x18u;
            const size_t idoff =
                static_cast<size_t>(static_cast<int64_t>(ib + 20u) +
                                    rd_s32_be(bfres->data() + ib + 20u));
            EXPECT_EQ((*bfres)[idoff], uint8_t(20));
          }
        }
      } else if (std::string(c.hair) == "s1_octo_curls" ||
                 (c.body == BodyModelId::Boy &&
                  std::string(c.hair) == "s1_girl_classic")) {
        // Cross-body hair on Girl/Boy lives in cloned hair__M_TeamColor
        EXPECT_TRUE(hair_fshp_off != 0u);
        if (hair_fshp_off != 0u) {
          const uint16_t hvtx_idx =
              rd_u16_be(bfres->data() + hair_fshp_off + 0x12u);
          const size_t voff = fvtx_arr + static_cast<size_t>(hvtx_idx) * 0x20u;
          const uint8_t buf_cnt = (*bfres)[voff + 5u];
          const uint32_t vtx_cnt = rd_u32_be(bfres->data() + voff + 8u);
          const size_t barr =
              voff + 0x18u +
              static_cast<size_t>(rd_s32_be(bfres->data() + voff + 0x18u));
          const size_t bo0 = barr + 0u * 0x18u;
          const uint16_t st0 = rd_u16_be(bfres->data() + bo0 + 12u);
          const size_t doff0 =
              static_cast<size_t>(static_cast<int64_t>(bo0 + 20u) +
                                  rd_s32_be(bfres->data() + bo0 + 20u));
          float max_y = -1e9f;
          for (uint32_t vi = 0; vi < vtx_cnt; ++vi) {
            const float y = rd_f32_be(bfres->data() + doff0 + vi * st0 + 4u);
            max_y = std::max(max_y, y);
          }
          // Smooth-skinned Inkling model-space head height (~9.72 + hair top)
          EXPECT_TRUE(max_y > 12.0f && max_y < 18.0f);

          if (c.body == BodyModelId::Boy &&
              std::string(c.hair) == "s1_girl_classic") {
            const size_t skl_off =
                moff + 0x0Cu +
                static_cast<size_t>(rd_s32_be(bfres->data() + moff + 0x0Cu));
            EXPECT_EQ(rd_u16_be(bfres->data() + skl_off + 0x08u), uint16_t(67));
            EXPECT_EQ(rd_u16_be(bfres->data() + skl_off + 0x0Au), uint16_t(55));
            const size_t bdict =
                skl_off + 0x10u +
                static_cast<size_t>(
                    rd_s32_be(bfres->data() + skl_off + 0x10u));
            const auto bones = parse_dict(*bfres, bdict);
            bool has_hair1_l = false, has_nape2 = false;
            for (const auto &be : bones) {
              if (be.name == "Hair1_L")
                has_hair1_l = true;
              if (be.name == "nape2")
                has_nape2 = true;
            }
            EXPECT_TRUE(has_hair1_l);
            EXPECT_TRUE(has_nape2);
            EXPECT_EQ(rd_u16_be(bfres->data() + hair_fshp_off + 0x14u),
                      uint16_t(11));
            const size_t attr_arr =
                voff + 0x10u +
                static_cast<size_t>(rd_s32_be(bfres->data() + voff + 0x10u));
            uint8_t i0_buf = 255u;
            for (uint8_t ai = 0u; ai < (*bfres)[voff + 4u]; ++ai) {
              const size_t ao = attr_arr + static_cast<size_t>(ai) * 0x0Cu;
              if (rd_bfres_str(*bfres, ao) == "_i0") {
                i0_buf = (*bfres)[ao + 4u];
                break;
              }
            }
            EXPECT_TRUE(i0_buf < buf_cnt);
            if (i0_buf < buf_cnt) {
              const size_t ib = barr + static_cast<size_t>(i0_buf) * 0x18u;
              const uint16_t ist = rd_u16_be(bfres->data() + ib + 12u);
              const size_t idoff =
                  static_cast<size_t>(static_cast<int64_t>(ib + 20u) +
                                      rd_s32_be(bfres->data() + ib + 20u));
              bool found_remapped = false;
              for (uint32_t vi = 0; vi < vtx_cnt && !found_remapped; ++vi) {
                for (uint16_t k = 0u; k < std::min<uint16_t>(ist, 3u); ++k) {
                  const uint8_t idx = (*bfres)[idoff + vi * ist + k];
                  if ((idx >= 21u && idx <= 27u) ||
                      (idx >= 52u && idx <= 54u)) {
                    found_remapped = true;
                    break;
                  }
                }
              }
              EXPECT_TRUE(found_remapped);
            }
          }
        }
      }
    }
  }

  fs::remove_all(tmp_out, ec);
}

void test_ink_color_favorites() {
  const fs::path tmp_mods =
      fs::temp_directory_path() / "splatpc_cust_ink_color_test";
  std::error_code ec;
  fs::remove_all(tmp_mods, ec);
  fs::create_directories(tmp_mods, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp_mods.string());

  const auto all_inks = reg.ink_colors();
  EXPECT_EQ(all_inks.size(), size_t(16));
  for (const auto &c : all_inks) {
    EXPECT_TRUE(!c.id.empty() && !c.display_name.empty());
    EXPECT_TRUE(c.r >= 0.0f && c.r <= 1.0f);
    EXPECT_TRUE(c.g >= 0.0f && c.g <= 1.0f);
    EXPECT_TRUE(c.b >= 0.0f && c.b <= 1.0f);
  }

  // Empty favorites -> returns false
  CustomizerConfig cfg = reg.config();
  cfg.favorite_ink_colors.clear();
  InkColorDef picked{};
  EXPECT_TRUE(!reg.pick_spawn_ink_color(cfg, "", 0u, picked));

  // Single favorite -> always picks that favorite
  cfg.favorite_ink_colors = {"ink_turquoise"};
  EXPECT_TRUE(reg.pick_spawn_ink_color(cfg, "ink_turquoise", 7u, picked));
  EXPECT_EQ(picked.id, std::string("ink_turquoise"));

  // Multi-favorite -> strictly from selected pool, hits all 3, never repeats last_id
  cfg.favorite_ink_colors = {"ink_pink", "ink_mint", "ink_navy"};
  int hit_pink = 0, hit_mint = 0, hit_navy = 0;
  std::string last_id;
  for (uint32_t step = 0u; step < 100u; ++step) {
    const uint32_t rng = step * 1103515245u + 12345u;
    EXPECT_TRUE(reg.pick_spawn_ink_color(cfg, last_id, rng, picked));
    EXPECT_TRUE(picked.id == "ink_pink" || picked.id == "ink_mint" ||
                picked.id == "ink_navy");
    if (!last_id.empty()) {
      EXPECT_TRUE(picked.id != last_id);
    }
    if (picked.id == "ink_pink")
      ++hit_pink;
    else if (picked.id == "ink_mint")
      ++hit_mint;
    else if (picked.id == "ink_navy")
      ++hit_navy;
    last_id = picked.id;
  }
  EXPECT_TRUE(hit_pink > 0 && hit_mint > 0 && hit_navy > 0);

  // INI round-trip & reset
  reg.set_config(cfg);
  EXPECT_TRUE(reg.save_config());
  cfg.favorite_ink_colors.clear();
  reg.set_config(cfg);
  EXPECT_TRUE(reg.load_config());
  const CustomizerConfig reloaded = reg.config();
  EXPECT_EQ(reloaded.favorite_ink_colors.size(), size_t(3));
  EXPECT_EQ(reloaded.favorite_ink_colors[0], std::string("ink_pink"));
  EXPECT_EQ(reloaded.favorite_ink_colors[1], std::string("ink_mint"));
  EXPECT_EQ(reloaded.favorite_ink_colors[2], std::string("ink_navy"));

  reg.reset_to_vanilla();
  EXPECT_TRUE(reg.config().favorite_ink_colors.empty());

  // Contrast check: keep contrasting opponent color, replace near-identical color
  InkColorDef pink{};
  EXPECT_TRUE(reg.find_ink_color("ink_pink", pink));
  InkColorDef keep =
      reg.pick_contrasting_opponent_color(pink, 0.055f, 0.631f, 0.510f);
  EXPECT_TRUE(keep.id.empty());
  EXPECT_TRUE(std::fabs(keep.r - 0.055f) < 1e-4f);

  InkColorDef rep_opp =
      reg.pick_contrasting_opponent_color(pink, pink.r, pink.g, pink.b);
  EXPECT_TRUE(!rep_opp.id.empty());
  const float dr = rep_opp.r - pink.r;
  const float dg = rep_opp.g - pink.g;
  const float db = rep_opp.b - pink.b;
  EXPECT_TRUE(std::sqrt(dr * dr + dg * dg + db * db) >= 0.45f);

  fs::remove_all(tmp_mods, ec);
}

void test_run_style_and_hybrid_anims() {
  const fs::path tmp_mods =
      fs::temp_directory_path() / "splatpc_cust_run_anim_test";
  std::error_code ec;
  fs::remove_all(tmp_mods, ec);
  fs::create_directories(tmp_mods, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp_mods.string());

  // RunStyleId INI persistence & reset
  CustomizerConfig cfg = reg.config();
  cfg.body_model = BodyModelId::Boy;
  cfg.hairstyle_id = "s1_girl_classic";
  cfg.run_style = RunStyleId::Girl;
  reg.set_config(cfg);
  EXPECT_TRUE(reg.save_config());

  cfg.run_style = RunStyleId::MatchBody;
  reg.set_config(cfg);
  EXPECT_TRUE(reg.load_config());
  EXPECT_EQ(reg.config().run_style, RunStyleId::Girl);

  // resolve_plan_anim_name across body / hair / run style combinations
  {
    LocalRenderPlan p{};
    p.body_model = BodyModelId::Boy;
    p.hairstyle.source = HairSourceKind::BoyNative;
    p.run_style = RunStyleId::MatchBody;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("Player01_anim"));

    p.run_style = RunStyleId::Girl;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("CustAn_GirlRun_BoyHair"));

    p.hairstyle.source = HairSourceKind::GirlNative;
    p.run_style = RunStyleId::MatchBody;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("CustAn_BoyRun_GirlHair"));

    p.run_style = RunStyleId::Girl;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("Player00_anim"));

    p.body_model = BodyModelId::Octoling;
    p.run_style = RunStyleId::MatchBody;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("Player00_anim"));

    p.run_style = RunStyleId::Boy;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("CustAn_BoyRun_GirlHair"));

    p.body_model = BodyModelId::Girl;
    p.hairstyle.source = HairSourceKind::GirlNative;
    p.hairstyle.sculpt = HairSculptPreset::S2ShortBob;
    p.run_style = RunStyleId::Boy;
    EXPECT_EQ(resolve_plan_anim_name(p), std::string("Player01_anim"));
  }

  reg.reset_to_vanilla();
  EXPECT_EQ(reg.config().run_style, RunStyleId::MatchBody);

  // If Player.pack is mounted, build and inspect both hybrid FSKA archives
  const std::vector<fs::path> candidates = {
      fs::path("c:/Users/sbenj/Desktop/Splatt/Game/content/Pack/Player.pack"),
      fs::path("../Game/content/Pack/Player.pack"),
      fs::path("Game/content/Pack/Player.pack"),
  };
  fs::path pack_path;
  for (const auto &c : candidates) {
    if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
      pack_path = c;
      break;
    }
  }
  if (!pack_path.empty()) {
    auto rd_u16_be = [](const uint8_t *p) -> uint16_t {
      return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) |
                                   static_cast<uint16_t>(p[1]));
    };
    auto rd_u32_be = [](const uint8_t *p) -> uint32_t {
      return (static_cast<uint32_t>(p[0]) << 24u) |
             (static_cast<uint32_t>(p[1]) << 16u) |
             (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
    };
    auto rd_s32_be = [&](const uint8_t *p) -> int32_t {
      return static_cast<int32_t>(rd_u32_be(p));
    };
    auto rd_bfres_str = [&](const std::vector<uint8_t> &buf,
                            size_t ptr_off) -> std::string {
      const int32_t rel = rd_s32_be(buf.data() + ptr_off);
      if (rel == 0)
        return {};
      const size_t soff =
          static_cast<size_t>(static_cast<int64_t>(ptr_off) + rel);
      std::string s;
      for (size_t i = soff; i < buf.size() && buf[i] != 0u; ++i)
        s.push_back(static_cast<char>(buf[i]));
      return s;
    };
    struct DictEntry {
      std::string name;
      size_t data_off = 0u;
    };
    auto parse_dict = [&](const std::vector<uint8_t> &buf,
                          size_t grp_off) -> std::vector<DictEntry> {
      std::vector<DictEntry> out;
      const uint32_t cnt = rd_u32_be(buf.data() + grp_off + 4u);
      for (uint32_t i = 1u; i <= cnt; ++i) {
        const size_t eoff = grp_off + 8u + static_cast<size_t>(i) * 16u;
        const int32_t drel = rd_s32_be(buf.data() + eoff + 12u);
        DictEntry e{};
        e.name = rd_bfres_str(buf, eoff + 8u);
        e.data_off =
            drel != 0
                ? static_cast<size_t>(static_cast<int64_t>(eoff + 12u) + drel)
                : 0u;
        out.push_back(std::move(e));
      }
      return out;
    };

    const fs::path anim_out = tmp_mods / "anim_out";
    fs::create_directories(anim_out, ec);

    struct HybridSpec {
      const char *name;
      bool base_is_boy;
      bool hair_is_boy;
    };
    for (const HybridSpec &hs :
         {HybridSpec{"CustAn_BoyRun_GirlHair", true, true},
          HybridSpec{"CustAn_GirlRun_BoyHair", false, false}}) {
      std::string out_szs, err;
      const bool built = build_hybrid_anim_szs(
          pack_path.string(), anim_out.string(), hs.name, hs.base_is_boy,
          hs.hair_is_boy, &out_szs, &err);
      EXPECT_TRUE(built);
      if (!built)
        continue;

      std::ifstream in(out_szs, std::ios::binary | std::ios::ate);
      EXPECT_TRUE(in.is_open());
      const auto sz = static_cast<size_t>(in.tellg());
      std::vector<uint8_t> szs_bytes(sz);
      in.seekg(0, std::ios::beg);
      in.read(reinterpret_cast<char *>(szs_bytes.data()),
              static_cast<std::streamsize>(sz));
      std::vector<uint8_t> sarc;
      EXPECT_TRUE(decompress_yaz0(szs_bytes.data(), szs_bytes.size(), sarc));
      std::vector<SarcEntryOwned> entries;
      EXPECT_TRUE(parse_sarc_owned(sarc.data(), sarc.size(), entries));
      const std::vector<uint8_t> *bfres = nullptr;
      for (const auto &e : entries) {
        if (e.name == "Output.bfres") {
          bfres = &e.data;
          break;
        }
      }
      EXPECT_TRUE(bfres != nullptr);
      if (!bfres)
        continue;

      EXPECT_EQ(rd_u32_be(bfres->data() + 0x10u),
                static_cast<uint32_t>(bfres->size()));
      const int32_t fska_rel = rd_s32_be(bfres->data() + 0x28u);
      EXPECT_TRUE(fska_rel != 0);
      const size_t fska_grp = 0x28u + static_cast<size_t>(fska_rel);
      const auto clips = parse_dict(*bfres, fska_grp);
      EXPECT_TRUE(clips.size() > 100u);

      bool checked_run = false, checked_run_plaza = false, checked_wait = false;
      for (const auto &cl : clips) {
        const size_t ao = cl.data_off;
        const int32_t frames = rd_s32_be(bfres->data() + ao + 0x10u);
        const uint16_t bacnt = rd_u16_be(bfres->data() + ao + 0x14u);
        const uint32_t num_curve = rd_u32_be(bfres->data() + ao + 0x18u);
        const uint32_t baked_sz = rd_u32_be(bfres->data() + ao + 0x1Cu);
        const uint32_t expected_baked =
            (frames >= 0 && num_curve > 0u)
                ? num_curve * (static_cast<uint32_t>(frames) + 6u) * 4u
                : 0u;
        EXPECT_EQ(baked_sz, expected_baked);

        if (cl.name == "Run" || cl.name == "Run_Plaza" ||
            cl.name == "Wait_Nrml") {
          const size_t ba_arr =
              ao + 0x20u +
              static_cast<size_t>(rd_s32_be(bfres->data() + ao + 0x20u));
          bool has_hair_bone = false;
          uint32_t hair_curves = 0u;
          for (uint16_t i = 0u; i < bacnt; ++i) {
            const size_t bo = ba_arr + static_cast<size_t>(i) * 0x18u;
            const std::string bn = rd_bfres_str(*bfres, bo + 4u);
            if (bn.rfind("Hair", 0) == 0 || bn.rfind("nape", 0) == 0) {
              has_hair_bone = true;
              hair_curves += (*bfres)[bo + 10u];
            }
          }
          EXPECT_TRUE(has_hair_bone);
          if (cl.name == "Run") {
            checked_run = true;
            EXPECT_TRUE(hair_curves > 0u);
          } else if (cl.name == "Run_Plaza") {
            checked_run_plaza = true;
            EXPECT_TRUE(hair_curves > 0u);
          } else if (cl.name == "Wait_Nrml") {
            checked_wait = true;
            // Wait_Nrml has different frameCount between Player00 & Player01
            EXPECT_EQ(hair_curves, 0u);
          }
        }
      }
      EXPECT_TRUE(checked_run && checked_run_plaza && checked_wait);
    }
  }

  fs::remove_all(tmp_mods, ec);
}

void test_invisible_headgear_option() {
  const fs::path tmp_mods =
      fs::temp_directory_path() / "splatpc_cust_invis_headgear_test";
  std::error_code ec;
  fs::remove_all(tmp_mods, ec);
  fs::create_directories(tmp_mods, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp_mods.string());

  // Default should be false
  CustomizerConfig cfg = reg.config();
  EXPECT_TRUE(!cfg.hide_headgear);

  // Content hash & wire appearance invariance when toggling hide_headgear
  cfg.body_model = BodyModelId::Octoling;
  cfg.hairstyle_id = "s1_octo_curls";
  cfg.skin_tone_id = "skin_vanilla_3";
  cfg.eye_color_id = "eye_vanilla_1";
  const ResolvedAppearance res_visible = reg.resolve(cfg, 0u, 2u, 0u);
  cfg.hide_headgear = true;
  const ResolvedAppearance res_hidden = reg.resolve(cfg, 0u, 2u, 0u);
  EXPECT_EQ(res_visible.local.content_hash, res_hidden.local.content_hash);
  EXPECT_TRUE(res_hidden.wire.model_type <= 1u);
  EXPECT_TRUE(res_hidden.wire.skin_color <= 6u);
  EXPECT_TRUE(res_hidden.wire.eye_color <= 7u);

  // INI save/load round-trip
  reg.set_config(cfg);
  EXPECT_TRUE(reg.save_config());
  cfg.hide_headgear = false;
  reg.set_config(cfg);
  EXPECT_TRUE(reg.load_config());
  EXPECT_TRUE(reg.config().hide_headgear);

  // Reset to vanilla resets hide_headgear to false
  reg.reset_to_vanilla();
  EXPECT_TRUE(!reg.config().hide_headgear);

  fs::remove_all(tmp_mods, ec);
}

void write_synthetic_glb(const std::string &path) {
  // Simple triangle in binary glTF 2.0 (.glb)
  const float pos[9] = {-1.0f, 10.0f, 0.0f, 1.0f, 10.0f, 0.0f, 0.0f, 12.5f, 0.5f};
  const uint16_t idx[4] = {0u, 1u, 2u, 0u}; // padded to 4-byte multiple
  std::vector<uint8_t> bin(sizeof(pos) + sizeof(idx));
  std::memcpy(bin.data(), pos, sizeof(pos));
  std::memcpy(bin.data() + sizeof(pos), idx, sizeof(idx));

  const std::string json_raw =
      "{\"asset\":{\"version\":\"2.0\"},"
      "\"buffers\":[{\"byteLength\":44}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
      "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}]}";
  std::string json = json_raw;
  while (json.size() % 4u != 0u)
    json.push_back(' ');

  const uint32_t total_len =
      12u + 8u + static_cast<uint32_t>(json.size()) + 8u +
      static_cast<uint32_t>(bin.size());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  auto wr32 = [&](uint32_t v) {
    uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
                    static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
    out.write(reinterpret_cast<const char *>(b), 4);
  };
  out.write("glTF", 4);
  wr32(2u);
  wr32(total_len);
  wr32(static_cast<uint32_t>(json.size()));
  wr32(0x4E4F534Au);
  out.write(json.data(), static_cast<std::streamsize>(json.size()));
  wr32(static_cast<uint32_t>(bin.size()));
  wr32(0x004E4942u);
  out.write(reinterpret_cast<const char *>(bin.data()),
            static_cast<std::streamsize>(bin.size()));
}

void write_synthetic_binary_stl(const std::string &path) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  uint8_t hdr[80]{};
  out.write(reinterpret_cast<const char *>(hdr), 80);
  uint32_t cnt = 1u;
  out.write(reinterpret_cast<const char *>(&cnt), 4);
  const float rec[12] = {0.0f, 0.0f, 1.0f,  -0.2f, 0.0f, 0.0f,
                         0.2f, 0.0f, 0.0f,  0.0f,  0.4f, 0.0f};
  out.write(reinterpret_cast<const char *>(rec), sizeof(rec));
  uint16_t attr = 0u;
  out.write(reinterpret_cast<const char *>(&attr), 2);
}

void test_studio_importers_and_compatibility() {
  const fs::path tmp = fs::temp_directory_path() / "splat_studio_imp_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);

  // 1. OBJ import & export round-trip
  const fs::path obj_p = tmp / "hair.obj";
  {
    std::ofstream f(obj_p);
    f << "v -1.2 10.2 -1.0\n"
      << "v 1.2 10.2 -1.0\n"
      << "v 0.0 13.0 1.2\n"
      << "v 0.0 10.0 1.2\n"
      << "f 1 2 3\n"
      << "f 1 3 4\n";
  }
  StudioSubmesh obj_mesh{};
  std::string err;
  EXPECT_TRUE(load_custom_mesh_any(obj_p.string(), StudioPartSlot::Hair,
                                   obj_mesh, &err));
  EXPECT_EQ(obj_mesh.verts.size(), 6u);
  EXPECT_EQ(obj_mesh.indices.size(), 6u);
  const auto rep_obj = check_model_compatibility(obj_mesh, StudioPartSlot::Hair);
  EXPECT_TRUE(rep_obj.compatible);

  const fs::path exp_p = tmp / "exported.obj";
  EXPECT_TRUE(export_submesh_to_obj(obj_mesh, exp_p.string(), true, &err));
  StudioSubmesh reimp{};
  EXPECT_TRUE(load_mesh_obj(exp_p.string(), reimp, &err));
  EXPECT_EQ(reimp.indices.size(), obj_mesh.indices.size());

  // 2. Binary GLB import
  const fs::path glb_p = tmp / "crown.glb";
  write_synthetic_glb(glb_p.string());
  StudioSubmesh glb_mesh{};
  EXPECT_TRUE(load_custom_mesh_any(glb_p.string(), StudioPartSlot::Hair,
                                   glb_mesh, &err));
  EXPECT_EQ(glb_mesh.verts.size(), 3u);
  EXPECT_EQ(glb_mesh.indices.size(), 3u);

  // 3. Binary STL import + Auto-Fit check on tiny model
  const fs::path stl_p = tmp / "tiny.stl";
  write_synthetic_binary_stl(stl_p.string());
  StudioSubmesh stl_mesh{};
  EXPECT_TRUE(load_custom_mesh_any(stl_p.string(), StudioPartSlot::Hair,
                                   stl_mesh, &err));
  auto rep_stl = check_model_compatibility(stl_mesh, StudioPartSlot::Hair);
  EXPECT_TRUE(rep_stl.compatible);
  EXPECT_TRUE(rep_stl.needs_adjustment);
  stl_mesh.transform = compute_auto_fit_transform(stl_mesh, StudioPartSlot::Hair);
  StudioVec3 bmin{}, bmax{};
  compute_submesh_bounds(stl_mesh, bmin, bmax);
  EXPECT_TRUE(bmax.y - bmin.y > 2.0f);
  EXPECT_TRUE(0.5f * (bmin.y + bmax.y) > 9.0f);

  // 4. Real Player.pack & gear .szs loading if present
  const fs::path pack_p = "Game/content/Pack/Player.pack";
  if (fs::exists(pack_p, ec)) {
    std::vector<StudioSubmesh> cm;
    HairstyleDef hs{};
    hs.id = "s1_girl_classic";
    hs.display_name = "Classic Tentacles";
    hs.source = HairSourceKind::GirlNative;
    EXPECT_TRUE(load_player_pack_character_meshes(
        pack_p.string(), BodyModelId::Girl, hs, HairParamTransform{}, true, cm,
        &err));
    EXPECT_TRUE(cm.size() >= 2u);
  }
  const fs::path hed_p = "Game/content/Model/Hed_CAP000.szs";
  if (fs::exists(hed_p, ec)) {
    std::vector<StudioSubmesh> gm;
    EXPECT_TRUE(load_mesh_bfres_szs(hed_p.string(), StudioPartSlot::Headgear,
                                    gm, &err));
    EXPECT_TRUE(!gm.empty());
  }

  fs::remove_all(tmp, ec);
}

void test_studio_renderer() {
  StudioScene scene{};
  StudioSubmesh tri{};
  tri.name = "TestHair";
  tri.slot = StudioPartSlot::Hair;
  tri.tint_mode = StudioTintMode::InkColor;
  tri.verts = {
      {-2.5f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
      {2.5f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
      {0.0f, 10.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f},
  };
  tri.indices = {0u, 1u, 2u};
  scene.parts.push_back(tri);

  StudioRenderer r;
  StudioCamera cam{};
  cam.set_front();
  StudioRenderOptions opts{};
  opts.width = 160u;
  opts.height = 160u;
  opts.shading = StudioShadingMode::Toon;
  const uint8_t *px_toon = r.render(scene, cam, opts);
  EXPECT_TRUE(px_toon != nullptr);
  std::vector<uint8_t> snap_toon(px_toon, px_toon + 160u * 160u * 4u);

  opts.shading = StudioShadingMode::Wireframe;
  const uint8_t *px_wire = r.render(scene, cam, opts);
  std::vector<uint8_t> snap_wire(px_wire, px_wire + 160u * 160u * 4u);
  EXPECT_TRUE(snap_toon != snap_wire);

  scene.parts[0].visible = false;
  opts.shading = StudioShadingMode::Toon;
  const uint8_t *px_hid = r.render(scene, cam, opts);
  std::vector<uint8_t> snap_hid(px_hid, px_hid + 160u * 160u * 4u);
  EXPECT_TRUE(snap_toon != snap_hid);
}

void test_studio_presets_and_library() {
  const fs::path tmp = fs::temp_directory_path() / "splat_studio_lib_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp.string());

  // Preset save/load/delete round-trip
  CharacterPreset p{};
  p.name = "Neon Octo Studio";
  p.id = sanitize_slug(p.name);
  p.config.body_model = BodyModelId::Octoling;
  p.config.hairstyle_id = "s3_octo_curl";
  p.config.hide_headgear = true;
  p.config.show_hair = false;
  p.config.hair_transform_override.offset_y = 0.5f;
  p.config.hair_transform_override.rot_y = 25.0f;
  p.config.favorite_ink_colors = {"ink_pink", "ink_mint"};
  std::string err;
  EXPECT_TRUE(save_preset(reg.presets_dir(), p, &err));
  const auto presets = list_presets(reg.presets_dir());
  EXPECT_EQ(presets.size(), 1u);
  EXPECT_EQ(presets[0].name, "Neon Octo Studio");
  EXPECT_TRUE(presets[0].config.hide_headgear);
  EXPECT_TRUE(!presets[0].config.show_hair);
  EXPECT_TRUE(std::fabs(presets[0].config.hair_transform_override.rot_y -
                        25.0f) < 0.01f);
  EXPECT_TRUE(delete_preset(reg.presets_dir(), p.id));

  // GLB hair -> Library import -> auto OBJ pack -> AppearanceRegistry
  const fs::path glb_p = tmp / "imported_hair.glb";
  write_synthetic_glb(glb_p.string());
  LibraryAsset asset{};
  EXPECT_TRUE(import_asset_to_library(
      reg.library_dir(), reg.packs_dir(), glb_p.string(), "Studio GLB Hair",
      StudioPartSlot::Hair, "Splatoon 3", StudioTransform{}, asset, &err));
  reg.reload_packs();
  CustomizerConfig cfg = reg.config();
  cfg.hairstyle_id = asset.pack_id;
  const ResolvedAppearance res = reg.resolve(cfg, 0u, 2u, 0u);
  EXPECT_TRUE(!res.used_fallback);
  EXPECT_EQ(res.local.hairstyle.id, asset.pack_id);
  EXPECT_TRUE(res.wire.model_type <= 1u);

  EXPECT_TRUE(
      delete_library_asset(reg.library_dir(), reg.packs_dir(), asset.id));
  fs::remove_all(tmp, ec);
}

void test_hair_transform_override_build() {
  const fs::path tmp = fs::temp_directory_path() / "splat_studio_tf_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);

  auto &reg = AppearanceRegistry::instance();
  reg.initialize(tmp.string());
  CustomizerConfig cfg = reg.config();
  cfg.body_model = BodyModelId::Girl;
  cfg.hairstyle_id = "s1_girl_classic";
  const auto res_base = reg.resolve(cfg, 0u, 2u, 0u);
  EXPECT_TRUE(!res_base.local.use_custom_model);

  cfg.hair_transform_override.offset_y = 0.4f;
  cfg.hair_transform_override.rot_y = 15.0f;
  const auto res_tf = reg.resolve(cfg, 0u, 2u, 0u);
  EXPECT_TRUE(res_tf.local.use_custom_model);

  reg.set_config(cfg);
  EXPECT_TRUE(reg.save_config());
  cfg.hair_transform_override = HairParamTransform{};
  reg.set_config(cfg);
  EXPECT_TRUE(reg.load_config());
  EXPECT_TRUE(
      std::fabs(reg.config().hair_transform_override.rot_y - 15.0f) < 0.01f);

  const fs::path pack_p = "Game/content/Pack/Player.pack";
  if (fs::exists(pack_p, ec)) {
    const auto rep = build_custom_player_szs(
        pack_p.string(), (tmp / "overlay").string(), res_tf.local, "Player00");
    EXPECT_TRUE(rep.ok);
    EXPECT_TRUE(rep.combined_vtx_count > 100u);
  }

  fs::remove_all(tmp, ec);
}

void test_studio_3d_picking_and_gizmos() {
  StudioScene scene{};
  StudioSubmesh p0{};
  p0.uid = next_studio_part_uid();
  p0.name = "LeftPart";
  p0.slot = StudioPartSlot::Body;
  p0.verts = {
      {-4.0f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
      {-1.0f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
      {-2.5f, 9.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f},
  };
  p0.indices = {0u, 1u, 2u};
  center_submesh_pivot(p0);

  StudioSubmesh p1{};
  p1.uid = next_studio_part_uid();
  p1.name = "RightPart";
  p1.slot = StudioPartSlot::Hair;
  p1.verts = {
      {1.0f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
      {4.0f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
      {2.5f, 9.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f},
  };
  p1.indices = {0u, 1u, 2u};
  center_submesh_pivot(p1);

  scene.parts.push_back(p0);
  scene.parts.push_back(p1);

  StudioRenderer r;
  StudioCamera cam{};
  cam.set_front();
  StudioRenderOptions opts{};
  opts.width = 240u;
  opts.height = 240u;
  opts.selected_part_index = 1;
  opts.show_gizmo = true;

  for (auto mode : {StudioGizmoMode::Translate, StudioGizmoMode::Rotate,
                    StudioGizmoMode::Scale}) {
    opts.gizmo_mode = mode;
    r.render(scene, cam, opts);
    EXPECT_TRUE(r.gizmo_info().visible);
    if (mode != StudioGizmoMode::Rotate) {
      EXPECT_EQ(r.hit_test_gizmo(r.gizmo_info().axis_end_sx[0],
                                 r.gizmo_info().axis_end_sy[0], 14.0f),
                StudioGizmoAxis::X);
      EXPECT_EQ(r.hit_test_gizmo(r.gizmo_info().axis_end_sx[1],
                                 r.gizmo_info().axis_end_sy[1], 14.0f),
                StudioGizmoAxis::Y);
    } else {
      EXPECT_TRUE(!r.gizmo_info().ring_pts[0].empty());
      const auto &pt = r.gizmo_info().ring_pts[0][3];
      EXPECT_TRUE(r.hit_test_gizmo(pt.x, pt.y, 14.0f) !=
                  StudioGizmoAxis::None);
    }
  }

  // Pick left part (x < 120), right part (x > 120), and background (top-left)
  EXPECT_EQ(r.pick_part_at(5, 5), -1);
  int found_left = -1, found_right = -1;
  for (int y = 40; y < 200; ++y) {
    for (int x = 20; x < 115; ++x) {
      if (r.pick_part_at(x, y) == 0) {
        found_left = 0;
        break;
      }
    }
    for (int x = 125; x < 220; ++x) {
      if (r.pick_part_at(x, y) == 1) {
        found_right = 1;
        break;
      }
    }
  }
  EXPECT_EQ(found_left, 0);
  EXPECT_EQ(found_right, 1);
}

void test_studio_part_ops_and_undo_redo() {
  StudioSubmesh a{};
  a.uid = next_studio_part_uid();
  a.name = "PartA";
  a.slot = StudioPartSlot::Hair;
  a.verts = {{0.0f, 10.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
             {1.0f, 10.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
             {0.5f, 11.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.5f, 1.0f}};
  a.indices = {0u, 1u, 2u};
  center_submesh_pivot(a);

  StudioSubmesh b = duplicate_submesh(a);
  EXPECT_TRUE(b.uid != a.uid);
  EXPECT_TRUE(b.is_custom_added);
  b.transform.pos_x = 2.0f;

  StudioSubmesh merged{};
  EXPECT_TRUE(combine_submeshes({a, b}, {0u, 1u}, "Combined",
                                StudioPartSlot::Hair, merged));
  EXPECT_EQ(merged.verts.size(), 6u);
  EXPECT_EQ(merged.indices.size(), 6u);
  EXPECT_TRUE(merged.is_custom_added);

  StudioSubmesh rep_dst = a;
  rep_dst.transform.pos_y = 1.5f;
  replace_submesh_geometry(rep_dst, merged, true);
  EXPECT_EQ(rep_dst.verts.size(), 6u);
  EXPECT_TRUE(std::fabs(rep_dst.transform.pos_y - 1.5f) < 0.01f);

  // Undo / Redo history
  StudioHistory hist;
  StudioSnapshot s0{};
  s0.parts = {a};
  s0.selected_part_index = 0;
  s0.label = "Initial";
  hist.push(s0);

  StudioSnapshot cur{};
  cur.parts = {a, b};
  cur.selected_part_index = 1;
  cur.label = "After Dup";

  StudioSnapshot out{};
  EXPECT_TRUE(hist.can_undo());
  EXPECT_TRUE(hist.undo(cur, out));
  EXPECT_EQ(out.parts.size(), 1u);
  EXPECT_TRUE(hist.can_redo());
  EXPECT_TRUE(hist.redo(out, cur));
  EXPECT_EQ(cur.parts.size(), 2u);
}

void test_complete_preset_with_parts() {
  const fs::path tmp = fs::temp_directory_path() / "splat_studio_preset_parts";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);

  CharacterPreset p{};
  p.name = "Full Studio Outfit";
  p.id = sanitize_slug(p.name);
  p.config.body_model = BodyModelId::Octoling;
  p.config.hairstyle_id = "s3_octo_curl";
  StudioPartState ps1{};
  ps1.name = "Custom Crown";
  ps1.slot = StudioPartSlot::Headgear;
  ps1.visible = true;
  ps1.transform.pos_y = 0.75f;
  ps1.transform.rot_y = 45.0f;
  ps1.transform.scale_x = 1.25f;
  ps1.color_r = 0.9f;
  ps1.color_g = 0.2f;
  ps1.color_b = 0.4f;
  ps1.is_custom_added = true;
  ps1.source_path = "C:/models/crown.obj";
  p.part_states.push_back(ps1);

  std::string err;
  EXPECT_TRUE(save_preset(tmp.string(), p, &err));
  const auto list = list_presets(tmp.string());
  EXPECT_EQ(list.size(), 1u);
  EXPECT_EQ(list[0].part_states.size(), 1u);
  EXPECT_EQ(list[0].part_states[0].name, "Custom Crown");
  EXPECT_TRUE(std::fabs(list[0].part_states[0].transform.rot_y - 45.0f) <
              0.01f);
  EXPECT_TRUE(list[0].part_states[0].is_custom_added);
  EXPECT_EQ(list[0].part_states[0].source_path, "C:/models/crown.obj");

  fs::remove_all(tmp, ec);
}

} // namespace

int main() {
  test_wire_protocol_and_scenarios();
  test_yaz0_sarc_roundtrip();
  test_bfres_integration_if_player_pack_present();
  test_ink_color_favorites();
  test_run_style_and_hybrid_anims();
  test_invisible_headgear_option();
  test_studio_importers_and_compatibility();
  test_studio_renderer();
  test_studio_presets_and_library();
  test_hair_transform_override_build();
  test_studio_3d_picking_and_gizmos();
  test_studio_part_ops_and_undo_redo();
  test_complete_preset_with_parts();
  if (g_failures > 0) {
    std::fprintf(stderr, "FAILED %d assertions\n", g_failures);
    return 1;
  }
  std::printf("ALL CHARACTER CUSTOMIZER TESTS PASSED\n");
  return 0;
}
