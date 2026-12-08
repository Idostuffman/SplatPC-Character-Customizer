#include "customizer_ui.h"

#include "appearance_registry.h"
#include "studio_ui.h"

#include <string>

namespace char_customizer {

const char *customizer_menu_status(void *) {
  static std::string s_line;
  const auto &reg = AppearanceRegistry::instance();
  const CustomizerConfig cfg = reg.config();
  if (!cfg.custom_appearances_enabled || cfg.vanilla_appearance_mode) {
    s_line = "Vanilla Mode";
  } else {
    const auto resolved = reg.resolve(cfg);
    s_line = std::string(body_model_name(resolved.local.body_model)) + " / " +
             resolved.local.hairstyle.display_name;
    const auto favs = reg.resolve_favorite_ink_colors(cfg);
    if (favs.size() == 1u) {
      s_line += " | " + favs[0].display_name;
    } else if (favs.size() > 1u) {
      s_line += " | " + std::to_string(favs.size()) + " Ink Colors";
    }
  }
  return s_line.c_str();
}

int draw_customizer_menu_page(const SplatModUi *ui, void *) {
  return draw_studio_menu_page(ui);
}

} // namespace char_customizer
