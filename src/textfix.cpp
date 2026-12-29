// textfix.cpp - sharp text.
//
// FLTK 1.4 draws text with Pango and Cairo, but gives Pango no font options,
// and puts the baseline at a fraction of a pixel. Letters then fall between
// pixels and look blurry next to GTK programs. FLTK has no setting for this,
// so two Pango functions it calls are wrapped here: definitions in the program
// win over those in shared libraries. If FLTK was built without Pango, nothing
// calls them.
#include <dlfcn.h>
#include <pango/pangocairo.h>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

static std::string slurp(const std::string &path) {
  std::ifstream f(path);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

// The desktop's font smoothing: Xfce's settings, else GTK's settings.ini,
// else "" (Cairo's defaults).
static void desktop_font_options(cairo_font_options_t *o) {
  const char *c = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
  std::string cfg = c && *c ? c : std::string(h ? h : "") + "/.config";
  std::string xfce = slurp(cfg + "/xfce4/xfconf/xfce-perchannel-xml/xsettings.xml");
  std::string gtk = slurp(cfg + "/gtk-3.0/settings.ini");
  auto find = [&](const char *xml, const char *key) {
    std::smatch m;
    if (std::regex_search(xfce, m, std::regex(std::string("name=\"") + xml + "\"[^>]*value=\"([^\"]+)\""))) return m[1].str();
    if (std::regex_search(gtk, m, std::regex(std::string(key) + "\\s*=\\s*([^\\s]+)"))) return m[1].str();
    return std::string();
  };
  std::string style = find("HintStyle", "gtk-xft-hintstyle");
  if (find("Antialias", "gtk-xft-antialias") == "0") cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_NONE);
  else if (find("RGBA", "gtk-xft-rgba") == "none") cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
  if (find("Hinting", "gtk-xft-hinting") == "0" || style == "hintnone") cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_NONE);
  else if (style == "hintslight") cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_SLIGHT);
  else if (style == "hintmedium") cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_MEDIUM);
  else if (style == "hintfull") cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_FULL);
}

extern "C" PangoContext *pango_font_map_create_context(PangoFontMap *map) {
  static auto real = (PangoContext * (*)(PangoFontMap *)) dlsym(RTLD_NEXT, "pango_font_map_create_context");
  PangoContext *c = real(map);
  cairo_font_options_t *o = cairo_font_options_create();
  cairo_font_options_set_hint_metrics(o, CAIRO_HINT_METRICS_ON);  // whole-pixel letter widths
  desktop_font_options(o);
  pango_cairo_context_set_font_options(c, o);
  cairo_font_options_destroy(o);
  pango_context_set_round_glyph_positions(c, TRUE);
  return c;
}

extern "C" void pango_cairo_show_layout(cairo_t *cr, PangoLayout *layout) {
  static auto real = (void (*)(cairo_t *, PangoLayout *))dlsym(RTLD_NEXT, "pango_cairo_show_layout");
  cairo_matrix_t m;
  cairo_get_matrix(cr, &m);
  if (m.xy != 0 || m.yx != 0) { real(cr, layout); return; }  // rotated text
  // Move the start of the baseline to a whole pixel.
  double x = 0, y = pango_layout_get_baseline(layout) / (double)PANGO_SCALE, dx, dy;
  cairo_user_to_device(cr, &x, &y);
  dx = std::round(x) - x;
  dy = std::round(y) - y;
  cairo_save(cr);
  cairo_device_to_user_distance(cr, &dx, &dy);
  cairo_translate(cr, dx, dy);
  real(cr, layout);
  cairo_restore(cr);
}
