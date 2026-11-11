// ui.cpp - see ui.h

#include "ui.h"

#include "mime.h"
#include "util.h"

#include <FL/Fl.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Double_Window.H>
#include <FL/fl_draw.H>
#include <FL/fl_utf8.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace ui {

std::function<int(const std::string &, const std::string &, std::string *)> dialog_hook;
int theme_index = 0;
int font_size = 14;
Fl_Boxtype BORDER_BOX = FL_FREE_BOXTYPE;
Fl_Boxtype ROUND_BOX = (Fl_Boxtype)(FL_FREE_BOXTYPE + 1);

const Theme &theme() { return kThemes[theme_index]; }
Fl_Color col(unsigned c) { return fl_rgb_color((c >> 16) & 255, (c >> 8) & 255, c & 255); }

unsigned mix(unsigned a, unsigned b, float f) {
  auto ch = [&](int s) {
    int x = (a >> s) & 255, y = (b >> s) & 255;
    return (unsigned)(x + (y - x) * f + 0.5f) << s;
  };
  return ch(16) | ch(8) | ch(0);
}

int row_h() { return (int)std::lround(font_size * 1.9); }
int bar_h() { return (int)std::lround(font_size * 2.3); }

static void draw_border_box(int x, int y, int w, int h, Fl_Color c) {
  fl_color(c);
  fl_rectf(x, y, w, h);
  fl_color(col(theme().line));
  fl_rect(x, y, w, h);
}

static void draw_round_box(int x, int y, int w, int h, Fl_Color c) {
  fl_color(c);
  fl_rounded_rectf(x, y, w, h, 4);
}

void register_boxtypes() {
  Fl::set_boxtype(BORDER_BOX, draw_border_box, 1, 1, 2, 2);
  Fl::set_boxtype(ROUND_BOX, draw_round_box, 2, 2, 4, 4);
}

void copy_text(const std::string &s) {
  Fl::copy(s.c_str(), (int)s.size(), 1);
  Fl::copy(s.c_str(), (int)s.size(), 0);
}

// Cut a UTF-8 string to fit `w` pixels, ending with "…".
static std::string ellipsize(const std::string &s, int w) {
  if (w <= 0) return "";
  if (fl_width(s.c_str()) <= w) return s;
  const char *ell = "\xE2\x80\xA6";
  int ew = (int)fl_width(ell);
  // Binary search over character boundaries.
  std::vector<int> cuts;
  for (int i = 0; i < (int)s.size();) {
    cuts.push_back(i);
    int l = fl_utf8len1(s[i]);
    i += l > 0 ? l : 1;
  }
  int lo = 0, hi = (int)cuts.size() - 1, best = 0;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (fl_width(s.c_str(), cuts[mid]) + ew <= w) { best = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  return s.substr(0, cuts[best]) + ell;
}

// ---------------------------------------------------------------- icons

namespace {
struct Pen {
  double x0, y0, s;
  Pen(int x, int y, int size) : x0(x), y0(y), s(size) {}
  double X(double u) const { return x0 + u * s; }
  double Y(double v) const { return y0 + v * s; }
  void line(std::initializer_list<double> pts) const {
    fl_begin_line();
    auto it = pts.begin();
    while (it != pts.end()) {
      double a = *it++;
      double b = *it++;
      fl_vertex(X(a), Y(b));
    }
    fl_end_line();
  }
  void poly(std::initializer_list<double> pts) const {
    fl_begin_complex_polygon();
    auto it = pts.begin();
    while (it != pts.end()) {
      double a = *it++;
      double b = *it++;
      fl_vertex(X(a), Y(b));
    }
    fl_end_complex_polygon();
  }
  void loop(std::initializer_list<double> pts) const {
    fl_begin_loop();
    auto it = pts.begin();
    while (it != pts.end()) {
      double a = *it++;
      double b = *it++;
      fl_vertex(X(a), Y(b));
    }
    fl_end_loop();
  }
  void circle(double cx, double cy, double r, bool fill) const {
    if (fill) fl_begin_polygon(); else fl_begin_loop();
    fl_arc(X(cx), Y(cy), r * s, 0, 360);
    if (fill) fl_end_polygon(); else fl_end_loop();
  }
  void arc(double cx, double cy, double r, double a1, double a2) const {
    fl_begin_line();
    fl_arc(X(cx), Y(cy), r * s, a1, a2);
    fl_end_line();
  }
};
}  // namespace

void draw_icon(Icon ic, int x, int y, int size, Fl_Color c) {
  Pen p(x, y, size);
  int lw = std::max(1, (int)std::lround(size / 10.0));
  fl_color(c);
  fl_line_style(FL_SOLID | FL_CAP_ROUND | FL_JOIN_ROUND, lw);
  switch (ic) {
    case I_NONE: break;
    case I_FOLDER: {
      Fl_Color back = fl_color_average(c, FL_BLACK, 0.78f);
      fl_color(back);
      p.poly({0.06, 0.20, 0.40, 0.20, 0.50, 0.31, 0.94, 0.31, 0.94, 0.84, 0.06, 0.84});
      fl_color(c);
      p.poly({0.06, 0.40, 0.94, 0.40, 0.94, 0.84, 0.06, 0.84});
      break;
    }
    case I_FILE: {
      p.loop({0.22, 0.08, 0.60, 0.08, 0.80, 0.28, 0.80, 0.92, 0.22, 0.92});
      p.line({0.60, 0.08, 0.60, 0.28, 0.80, 0.28});
      break;
    }
    case I_BUCKET: {
      Fl_Color dark = fl_color_average(c, FL_BLACK, 0.75f);
      fl_color(dark);
      p.poly({0.16, 0.26, 0.84, 0.26, 0.76, 0.86, 0.24, 0.86});
      fl_color(c);
      fl_begin_polygon();
      fl_arc(p.X(0.5), p.Y(0.26), size * 0.34, 0, 360);  // approximated rim
      fl_end_polygon();
      fl_color(dark);
      fl_begin_polygon();
      fl_arc(p.X(0.5), p.Y(0.26), size * 0.22, 0, 360);
      fl_end_polygon();
      break;
    }
    case I_UP: p.line({0.5, 0.82, 0.5, 0.2}); p.line({0.24, 0.46, 0.5, 0.2, 0.76, 0.46}); break;
    case I_BACK: p.line({0.62, 0.22, 0.34, 0.5, 0.62, 0.78}); break;
    case I_FORWARD: p.line({0.38, 0.22, 0.66, 0.5, 0.38, 0.78}); break;
    case I_CHEVRON: p.line({0.4, 0.28, 0.62, 0.5, 0.4, 0.72}); break;
    case I_REFRESH:
    case I_RETRY:
      p.arc(0.5, 0.52, 0.30, 40, 330);
      p.line({0.62, 0.12, 0.76, 0.30, 0.56, 0.36});
      break;
    case I_HOME:
      p.line({0.14, 0.50, 0.5, 0.16, 0.86, 0.50});
      p.line({0.26, 0.40, 0.26, 0.84, 0.74, 0.84, 0.74, 0.40});
      p.line({0.44, 0.84, 0.44, 0.62, 0.56, 0.62, 0.56, 0.84});
      break;
    case I_CLOUD:
      p.circle(0.36, 0.56, 0.17, true);
      p.circle(0.56, 0.44, 0.22, true);
      p.circle(0.74, 0.60, 0.14, true);
      fl_rectf((int)p.X(0.2), (int)p.Y(0.58), (int)(size * 0.6), (int)(size * 0.16) + 1);
      break;
    case I_COMPUTER:
      p.loop({0.12, 0.18, 0.88, 0.18, 0.88, 0.66, 0.12, 0.66});
      p.line({0.5, 0.66, 0.5, 0.82});
      p.line({0.32, 0.84, 0.68, 0.84});
      break;
    case I_GEAR: {
      p.circle(0.5, 0.5, 0.15, false);
      p.circle(0.5, 0.5, 0.29, false);
      for (int i = 0; i < 8; i++) {
        double a = i * M_PI / 4;
        p.line({0.5 + cos(a) * 0.30, 0.5 + sin(a) * 0.30, 0.5 + cos(a) * 0.42, 0.5 + sin(a) * 0.42});
      }
      break;
    }
    case I_PLUS: p.line({0.5, 0.2, 0.5, 0.8}); p.line({0.2, 0.5, 0.8, 0.5}); break;
    case I_CLOSE: p.line({0.26, 0.26, 0.74, 0.74}); p.line({0.74, 0.26, 0.26, 0.74}); break;
    case I_UPLOAD:
      p.line({0.5, 0.66, 0.5, 0.16}); p.line({0.28, 0.38, 0.5, 0.16, 0.72, 0.38});
      p.line({0.18, 0.66, 0.18, 0.84, 0.82, 0.84, 0.82, 0.66});
      break;
    case I_DOWNLOAD:
      p.line({0.5, 0.16, 0.5, 0.64}); p.line({0.28, 0.42, 0.5, 0.64, 0.72, 0.42});
      p.line({0.18, 0.66, 0.18, 0.84, 0.82, 0.84, 0.82, 0.66});
      break;
    case I_SEARCH: p.circle(0.44, 0.44, 0.24, false); p.line({0.62, 0.62, 0.82, 0.82}); break;
    case I_LINK:
      p.arc(0.36, 0.5, 0.16, 90, 270); p.arc(0.64, 0.5, 0.16, -90, 90);
      p.line({0.36, 0.34, 0.46, 0.34}); p.line({0.36, 0.66, 0.46, 0.66});
      p.line({0.54, 0.34, 0.64, 0.34}); p.line({0.54, 0.66, 0.64, 0.66});
      p.line({0.4, 0.5, 0.6, 0.5});
      break;
    case I_TRASH:
      p.line({0.16, 0.26, 0.84, 0.26}); p.line({0.40, 0.26, 0.42, 0.14, 0.58, 0.14, 0.60, 0.26});
      p.line({0.24, 0.26, 0.30, 0.86, 0.70, 0.86, 0.76, 0.26});
      p.line({0.44, 0.40, 0.44, 0.72}); p.line({0.56, 0.40, 0.56, 0.72});
      break;
    case I_CHECK: p.line({0.2, 0.52, 0.42, 0.74, 0.8, 0.28}); break;
    case I_ALERT:
      p.loop({0.5, 0.14, 0.88, 0.84, 0.12, 0.84});
      p.line({0.5, 0.40, 0.5, 0.60}); p.line({0.5, 0.72, 0.5, 0.73});
      break;
    case I_PLUG:
      p.line({0.38, 0.12, 0.38, 0.30}); p.line({0.62, 0.12, 0.62, 0.30});
      p.line({0.24, 0.30, 0.76, 0.30, 0.76, 0.48, 0.5, 0.70, 0.24, 0.48, 0.24, 0.30});
      p.line({0.5, 0.70, 0.5, 0.88});
      break;
    case I_EYE:
      p.arc(0.5, 0.86, 0.48, 50, 130); p.arc(0.5, 0.14, 0.48, 230, 310);
      p.circle(0.5, 0.5, 0.11, true);
      break;
    case I_PARENT:
      p.line({0.70, 0.84, 0.70, 0.36, 0.30, 0.36});
      p.line({0.46, 0.20, 0.30, 0.36, 0.46, 0.52});
      break;
  }
  fl_line_style(0);
}

void draw_file_icon(const Entry &e, int x, int y, int s) {
  const Theme &t = theme();
  if (e.kind == Entry::DIR) { draw_icon(I_FOLDER, x, y, s, col(t.folder)); return; }
  if (e.kind == Entry::BUCKET) { draw_icon(I_BUCKET, x, y, s, col(t.folder)); return; }
  unsigned tint = t.muted;
  switch (file_kind(e.name)) {
    case K_IMAGE: tint = t.image; break;
    case K_VIDEO: tint = t.video; break;
    case K_AUDIO: tint = t.audio; break;
    case K_ARCHIVE: tint = t.archive; break;
    case K_CODE: tint = t.code; break;
    case K_DOC: tint = t.doc; break;
    default: break;
  }
  // Soft fill + outline.
  Pen p(x, y, s);
  fl_color(col(mix(t.bg, tint, 0.22f)));
  p.poly({0.22, 0.08, 0.60, 0.08, 0.80, 0.28, 0.80, 0.92, 0.22, 0.92});
  draw_icon(I_FILE, x, y, s, col(tint));
}

// ---------------------------------------------------------------- Button

Button::Button(int x, int y, int w, int h, const char *l, Icon ic) : Fl_Button(x, y, w, h), icon(ic) {
  if (l) copy_label(l);
  box(FL_NO_BOX);
  visible_focus(0);
}

int Button::natural_w() const {
  fl_font(FL_HELVETICA, font_size);
  int w = 0;
  int pad = (int)std::lround(font_size * 0.8);
  if (icon != I_NONE) w += font_size + 4;
  if (label() && *label()) w += (icon != I_NONE ? font_size / 2 : 0) + (int)fl_width(label());
  return w + 2 * pad;
}

void Button::draw() {
  const Theme &t = theme();
  bool on = active_r();
  bool down = value() != 0;
  Fl_Color bgc = parent() ? parent()->color() : col(t.panel);
  if (primary) {
    unsigned a = danger ? t.err : t.accent;
    if (hover_ && on) a = mix(a, t.fg, 0.12f);
    fl_color(col(on ? a : mix(t.panel, a, 0.4f)));
    fl_rounded_rectf(x(), y(), w(), h(), 5);
  } else if ((hover_ || down) && on) {
    fl_color(col(down ? mix(t.hover, t.fg, 0.08f) : t.hover));
    fl_rounded_rectf(x(), y(), w(), h(), 5);
  } else if (!quiet) {
    fl_color(col(mix(t.panel, t.fg, 0.07f)));
    fl_rounded_rectf(x(), y(), w(), h(), 5);
  } else {
    fl_color(bgc);
    fl_rectf(x(), y(), w(), h());
  }
  Fl_Color fg = primary ? col(t.bg) : col(on ? t.fg : t.muted);
  if (!on) fg = col(mix(t.panel, t.muted, 0.6f));
  bool has_label = label() && *label();
  fl_font(FL_HELVETICA, font_size);
  int is = font_size + 2;
  int cw = (icon != I_NONE ? is : 0) + (has_label ? (int)fl_width(label()) : 0) +
           (icon != I_NONE && has_label ? font_size / 2 : 0);
  int cx = x() + (w() - cw) / 2;
  if (icon != I_NONE) {
    draw_icon(icon, cx, y() + (h() - is) / 2, is, fg);
    cx += is + font_size / 2;
  }
  if (has_label) {
    fl_color(fg);
    fl_draw(label(), cx, y() + (h() + fl_height()) / 2 - fl_descent());
  }
}

int Button::handle(int e) {
  switch (e) {
    case FL_ENTER: hover_ = true; redraw(); break;
    case FL_LEAVE: hover_ = false; redraw(); break;
  }
  return Fl_Button::handle(e);
}

// ---------------------------------------------------------------- Check

Check::Check(int x, int y, int w, int h, const char *l) : Fl_Button(x, y, w, h) {
  copy_label(l);
  type(FL_TOGGLE_BUTTON);
  box(FL_NO_BOX);
  visible_focus(0);
}

void Check::draw() {
  const Theme &t = theme();
  Fl_Color pc = parent() ? parent()->color() : col(t.panel);
  fl_color(pc);
  fl_rectf(x(), y(), w(), h());
  int s = font_size + 2;
  int bx = x(), by = y() + (h() - s) / 2;
  if (value()) {
    fl_color(col(t.accent));
    fl_rounded_rectf(bx, by, s, s, 4);
    draw_icon(I_CHECK, bx + 1, by + 1, s - 2, col(t.bg));
  } else {
    fl_color(col(t.line));
    fl_rounded_rectf(bx, by, s, s, 4);
    fl_color(col(t.bg));
    fl_rounded_rectf(bx + 1, by + 1, s - 2, s - 2, 3);
  }
  fl_font(FL_HELVETICA, font_size);
  fl_color(col(active_r() ? t.fg : t.muted));
  fl_draw(label(), bx + s + font_size / 2, y() + (h() + fl_height()) / 2 - fl_descent());
}

// ---------------------------------------------------------------- Input

Input::Input(int x, int y, int w, int h, const char *ph) : Fl_Input(x, y, w, h) {
  if (ph) placeholder = ph;
  when(FL_WHEN_CHANGED);
  callback([](Fl_Widget *w, void *) {
    Input *i = (Input *)w;
    if (i->on_change) i->on_change();
  });
  restyle();
}

void Input::restyle() {
  const Theme &t = theme();
  box(FL_FLAT_BOX);
  color(col(t.bg));
  textcolor(col(t.fg));
  textfont(FL_HELVETICA);
  textsize(font_size);
  cursor_color(col(t.accent));
  selection_color(col(t.sel));
}

void Input::draw() {
  const Theme &t = theme();
  bool focused = Fl::focus() == this;
  // While typing, Fl_Input_ asks for a partial redraw and repaints only the
  // changed part of the text itself. Painting the whole box then would wipe
  // the rest of the text, so the frame is drawn on full redraws only.
  if (damage() & FL_DAMAGE_ALL) {
    Fl_Color pc = parent() ? parent()->color() : col(t.panel);
    fl_color(pc);
    fl_rectf(x(), y(), w(), h());
    fl_color(col(focused ? t.accent : t.line));
    fl_rounded_rectf(x(), y(), w(), h(), 5);
    fl_color(col(t.bg));
    fl_rounded_rectf(x() + 1, y() + 1, w() - 2, h() - 2, 4);
  }
  int pad = font_size / 2;
  int tx = x() + pad, tw = w() - 2 * pad;
  fl_push_clip(x() + 2, y() + 1, w() - 4, h() - 2);
  if (!size() && !placeholder.empty() && !focused) {
    fl_font(FL_HELVETICA, font_size);
    fl_color(col(mix(t.bg, t.muted, 0.8f)));
    fl_draw(placeholder.c_str(), tx, y() + (h() + fl_height()) / 2 - fl_descent());
  } else {
    drawtext(tx, y() + 2, tw, h() - 4);
  }
  fl_pop_clip();
}

int Input::handle(int e) {
  if (e == FL_KEYBOARD) {
    int k = Fl::event_key();
    if ((k == FL_Enter || k == FL_KP_Enter) && on_enter) { on_enter(); return 1; }
    if (k == FL_Escape && on_escape) { on_escape(); return 1; }
    if (on_nav_key && (k == FL_Up || k == FL_Down || k == FL_Page_Up || k == FL_Page_Down))
      if (on_nav_key(k)) return 1;
  }
  if (e == FL_FOCUS || e == FL_UNFOCUS) redraw();
  return Fl_Input::handle(e);
}

// ---------------------------------------------------------------- FileList

FileList::FileList(int x, int y, int w, int h) : Fl_Group(x, y, w, h) {
  int sb = Fl::scrollbar_size();
  vsb_ = new Fl_Scrollbar(x + w - sb, y, sb, h);
  vsb_->callback(scroll_cb, this);
  vsb_->hide();
  end();
  box(FL_NO_BOX);
  restyle();
}

void FileList::restyle() {
  const Theme &t = theme();
  vsb_->box(FL_FLAT_BOX);
  vsb_->slider(FL_FLAT_BOX);
  vsb_->color(col(t.bg));
  vsb_->selection_color(col(mix(t.bg, t.fg, 0.2f)));
  vsb_->labelcolor(col(mix(t.bg, t.fg, 0.4f)));
  update_scrollbar();
  redraw();
}

int FileList::header_h() const { return row_h(); }

void FileList::resize(int X, int Y, int W, int H) {
  Fl_Widget::resize(X, Y, W, H);
  update_scrollbar();
}

void FileList::col_x(int &sx, int &sw, int &dx, int &dw, int &nw) const {
  fl_font(FL_HELVETICA, font_size);
  int right = x() + w() - (vsb_->visible() ? vsb_->w() : 0) - font_size;
  dw = (int)fl_width("2026-11-11 17:20") + font_size;
  sw = (int)fl_width("999.9 MB") + font_size;
  if (w() < 30 * font_size) dw = 0;  // narrow pane: drop the date column
  dx = right - dw;
  sx = dx - sw;
  nw = sx - (x() + font_size * 2 + 8) - font_size / 2;
}

void FileList::set_entries(const std::vector<Entry> &entries, bool has_parent) {
  all_ = entries;
  sel_.assign(all_.size(), 0);
  has_parent_ = has_parent;
  cursor_ = -1;
  anchor_ = -1;
  top_ = 0;
  message_.clear();
  rebuild_view(false);
  if (!view_.empty()) cursor_ = 0;
  notify_select();
  redraw();
}

void FileList::set_filter(const std::string &f) {
  filter_ = f;
  rebuild_view(true);
  if (cursor_ < 0 && !view_.empty()) cursor_ = 0;
  redraw();
}

void FileList::set_message(const std::string &m, bool error) {
  message_ = m;
  message_error_ = error;
  redraw();
}

void FileList::sort_now() { rebuild_view(true); redraw(); }

void FileList::rebuild_view(bool keep_cursor) {
  int keep = -2;
  if (keep_cursor && cursor_ >= 0 && cursor_ < (int)view_.size()) keep = view_[cursor_];
  view_.clear();
  std::vector<int> idx;
  for (int i = 0; i < (int)all_.size(); i++)
    if (filter_.empty() || util::icontains(all_[i].name, filter_)) idx.push_back(i);
  int sc = sort_col;
  bool desc = sort_desc;
  std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) {
    const Entry &x = all_[a], &y = all_[b];
    if (x.is_dir() != y.is_dir()) return x.is_dir();  // folders first, always
    int c = 0;
    if (sc == 1 && x.size != y.size) c = x.size < y.size ? -1 : 1;
    else if (sc == 2 && x.mtime != y.mtime) c = x.mtime < y.mtime ? -1 : 1;
    if (c == 0) c = util::natural_cmp(x.name, y.name);
    return desc ? c > 0 : c < 0;
  });
  if (has_parent_ && filter_.empty()) view_.push_back(-1);
  view_.insert(view_.end(), idx.begin(), idx.end());
  cursor_ = -1;
  if (keep != -2)
    for (int i = 0; i < (int)view_.size(); i++)
      if (view_[i] == keep) cursor_ = i;
  update_scrollbar();
  if (cursor_ >= 0) ensure_visible(cursor_);
}

void FileList::update_scrollbar() {
  int lh = list_h();
  int ch = content_h();
  if (ch > lh) {
    if (!vsb_->visible()) vsb_->show();
    top_ = std::max(0, std::min(top_, ch - lh));
    vsb_->resize(x() + w() - Fl::scrollbar_size(), list_y(), Fl::scrollbar_size(), lh);
    vsb_->value(top_, lh, 0, ch);
    vsb_->linesize(row_h());
  } else {
    top_ = 0;
    if (vsb_->visible()) vsb_->hide();
  }
}

void FileList::scroll_cb(Fl_Widget *w, void *d) {
  FileList *l = (FileList *)d;
  l->top_ = ((Fl_Scrollbar *)w)->value();
  l->redraw();
}

void FileList::ensure_visible(int r) {
  int rh = row_h();
  int y0 = r * rh;
  if (y0 < top_) top_ = y0;
  else if (y0 + rh > top_ + list_h()) top_ = y0 + rh - list_h();
  update_scrollbar();
  redraw();
}

int FileList::row_at(int my) const {
  if (my < list_y() || my >= y() + h()) return -1;
  int r = (my - list_y() + top_) / row_h();
  return r >= 0 && r < (int)view_.size() ? r : -1;
}

std::vector<int> FileList::selected() const {
  std::vector<int> out;
  for (int v : view_)
    if (v >= 0 && sel_[v]) out.push_back(v);
  return out;
}

int FileList::cursor_entry() const {
  if (cursor_ < 0 || cursor_ >= (int)view_.size()) return -1;
  return view_[cursor_];
}

bool FileList::cursor_on_parent() const {
  return cursor_ >= 0 && cursor_ < (int)view_.size() && view_[cursor_] == -1;
}

std::string FileList::name_at_cursor() const {
  int e = cursor_entry();
  return e >= 0 ? all_[e].name : "";
}

void FileList::select_only(int r) {
  std::fill(sel_.begin(), sel_.end(), 0);
  if (r >= 0 && r < (int)view_.size() && view_[r] >= 0) sel_[view_[r]] = 1;
  cursor_ = anchor_ = r;
}

void FileList::select_range(int a, int b) {
  std::fill(sel_.begin(), sel_.end(), 0);
  if (a > b) std::swap(a, b);
  for (int i = std::max(0, a); i <= b && i < (int)view_.size(); i++)
    if (view_[i] >= 0) sel_[view_[i]] = 1;
}

void FileList::select_name(const std::string &name) {
  for (int i = 0; i < (int)view_.size(); i++) {
    if (view_[i] >= 0 && all_[view_[i]].name == name) {
      select_only(i);
      ensure_visible(i);
      notify_select();
      return;
    }
  }
}

void FileList::select_names(const std::vector<std::string> &names) {
  std::fill(sel_.begin(), sel_.end(), 0);
  int first = -1;
  for (int i = 0; i < (int)view_.size(); i++) {
    if (view_[i] < 0) continue;
    if (std::find(names.begin(), names.end(), all_[view_[i]].name) != names.end()) {
      sel_[view_[i]] = 1;
      if (first < 0) first = i;
    }
  }
  if (first >= 0) { cursor_ = anchor_ = first; ensure_visible(first); }
  notify_select();
}

void FileList::select_all() {
  for (int v : view_)
    if (v >= 0) sel_[v] = 1;
  notify_select();
  redraw();
}

void FileList::clear_selection() {
  std::fill(sel_.begin(), sel_.end(), 0);
  notify_select();
  redraw();
}

void FileList::notify_select() {
  if (on_select) on_select();
}

void FileList::move_cursor(int delta, bool extend) {
  if (view_.empty()) return;
  int n = (int)view_.size();
  int c = cursor_ < 0 ? (delta > 0 ? -1 : n) : cursor_;
  c = std::max(0, std::min(n - 1, c + delta));
  if (extend) {
    if (anchor_ < 0) anchor_ = cursor_ < 0 ? c : cursor_;
    cursor_ = c;
    select_range(anchor_, c);
  } else {
    select_only(c);
  }
  ensure_visible(c);
  notify_select();
}

void FileList::typeahead(const char *text) {
  double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  bool fresh = now - typeahead_time_ > 0.9 || typeahead_.size() > 64;
  if (fresh) typeahead_.clear();
  typeahead_time_ = now;
  typeahead_ += text;
  std::string q = util::lower(typeahead_);
  int n = (int)view_.size();
  if (!n) return;
  // A fresh single letter moves to the *next* match, so pressing "d" again
  // cycles through names starting with d.
  int start = std::max(0, cursor_) + (fresh ? 1 : 0);
  for (int k = 0; k < n; k++) {
    int i = (start + k) % n;
    if (view_[i] < 0) continue;
    if (util::starts_with(util::lower(all_[view_[i]].name), q)) {
      select_only(i);
      ensure_visible(i);
      notify_select();
      return;
    }
  }
}

void FileList::draw() {
  const Theme &t = theme();
  int X = x(), Y = y(), W = w(), H = h();
  fl_push_clip(X, Y, W, H);
  fl_color(col(t.bg));
  fl_rectf(X, Y, W, H);

  int sx, sw, dx, dw, nw;
  col_x(sx, sw, dx, dw, nw);
  int rh = row_h();
  int hh = header_h();
  int name_x = X + font_size + 4 + font_size + 4;
  int icon_x = X + font_size / 2 + 4;

  // Header
  fl_color(col(t.panel));
  fl_rectf(X, Y, W, hh);
  fl_color(col(t.line));
  fl_xyline(X, Y + hh - 1, X + W);
  fl_font(FL_HELVETICA, font_size - 1);
  int base = Y + (hh + fl_height()) / 2 - fl_descent();
  const char *names[3] = {"Name", "Size", "Modified"};
  int hx[3] = {name_x, sx, dx};
  int hw[3] = {nw, sw - font_size / 2, dw};
  for (int c = 0; c < 3; c++) {
    if (c == 2 && dw == 0) continue;
    fl_color(col(sort_col == c ? t.fg : t.muted));
    int tw = (int)fl_width(names[c]);
    int tx = c == 1 ? hx[c] + hw[c] - tw : hx[c];
    fl_draw(names[c], tx, base);
    if (sort_col == c) {
      int ax = c == 1 ? tx - font_size + 2 : tx + tw + 4;
      int ay = Y + hh / 2;
      int a = font_size / 4 + 1;
      if (sort_desc) fl_polygon(ax, ay - a / 2, ax + 2 * a, ay - a / 2, ax + a, ay + a / 2 + 1);
      else fl_polygon(ax, ay + a / 2, ax + 2 * a, ay + a / 2, ax + a, ay - a / 2 - 1);
    }
  }

  // Rows
  int ly = list_y(), lh = list_h();
  int lw = W - (vsb_->visible() ? vsb_->w() : 0);
  fl_push_clip(X, ly, lw, lh);
  int first = top_ / rh;
  int last = std::min((int)view_.size() - 1, (top_ + lh) / rh);
  fl_font(FL_HELVETICA, font_size);
  bool focused = Fl::focus() == this;
  for (int r = first; r <= last; r++) {
    int ry = ly + r * rh - top_;
    int ei = view_[r];
    bool s = ei >= 0 && sel_[ei];
    unsigned bg = (r % 2) ? t.zebra : t.bg;
    if (s) bg = active ? t.sel : t.sel_dim;
    else if (r == hover_) bg = t.hover;
    if (drop_target && drop_row == r) bg = t.sel;
    fl_color(col(bg));
    fl_rectf(X, ry, lw, rh);
    if (r == cursor_ && focused) {
      fl_color(col(mix(bg, t.accent, 0.7f)));
      fl_rect(X + 1, ry, lw - 2, rh);
    }
    int is = font_size + 4;
    int iy = ry + (rh - is) / 2;
    int tb = ry + (rh + fl_height()) / 2 - fl_descent();
    if (ei < 0) {
      draw_icon(I_PARENT, icon_x, iy, is, col(t.muted));
      fl_color(col(t.muted));
      fl_draw("..", name_x, tb);
      continue;
    }
    const Entry &e = all_[ei];
    draw_file_icon(e, icon_x, iy, is);
    fl_color(col(t.fg));
    fl_draw(ellipsize(e.name, nw).c_str(), name_x, tb);
    fl_color(col(t.muted));
    if (!e.is_dir() && e.size >= 0) {
      std::string sz = util::human_size(e.size);
      fl_draw(sz.c_str(), sx + sw - font_size / 2 - (int)fl_width(sz.c_str()), tb);
    }
    if (dw && e.mtime > 0) fl_draw(util::format_mtime(e.mtime).c_str(), dx, tb);
  }
  fl_pop_clip();

  // Empty / loading / error message
  if (!message_.empty() || view_.empty() || (view_.size() == 1 && view_[0] == -1)) {
    std::string m = message_;
    if (m.empty()) m = filter_.empty() ? "This folder is empty" : "Nothing matches \"" + filter_ + "\"";
    fl_font(FL_HELVETICA, font_size);
    fl_color(col(message_error_ ? t.err : t.muted));
    int my = ly + (int)(view_.size()) * rh + font_size * 2;
    if (view_.empty()) my = ly + lh / 3;
    int mw = W - 4 * font_size;
    int mx = X + 2 * font_size;
    fl_draw(m.c_str(), mx, my, mw, lh, FL_ALIGN_TOP | FL_ALIGN_WRAP | FL_ALIGN_CENTER);
  }

  if (drop_target && drop_row == -1) {
    fl_color(col(t.accent));
    fl_line_style(FL_SOLID, 2);
    fl_rect(X + 1, ly + 1, lw - 2, lh - 2);
    fl_line_style(0);
  }
  draw_children();
  fl_pop_clip();
}

int FileList::handle(int e) {
  if ((e == FL_PUSH || e == FL_DRAG || e == FL_RELEASE) && vsb_->visible() &&
      Fl::event_inside(vsb_))
    return Fl_Group::handle(e);

  switch (e) {
    case FL_FOCUS:
    case FL_UNFOCUS:
      redraw();
      if (e == FL_FOCUS && on_focus) on_focus();
      return 1;
    case FL_ENTER: return 1;
    case FL_MOVE: {
      int r = row_at(Fl::event_y());
      if (r != hover_) { hover_ = r; redraw(); }
      return 1;
    }
    case FL_LEAVE:
      if (hover_ != -1) { hover_ = -1; redraw(); }
      return 1;
    case FL_MOUSEWHEEL: {
      if (!vsb_->visible()) return 1;
      int ch = content_h(), lh = list_h();
      top_ = std::max(0, std::min(ch - lh, top_ + Fl::event_dy() * row_h() * 3));
      update_scrollbar();
      hover_ = row_at(Fl::event_y());
      redraw();
      return 1;
    }
    case FL_PUSH: {
      if (Fl::focus() != this) { Fl::focus(this); redraw(); if (on_focus) on_focus(); }
      int ex = Fl::event_x(), ey = Fl::event_y();
      if (ey < list_y()) {  // header: sort
        int sx, sw, dx, dw, nw;
        col_x(sx, sw, dx, dw, nw);
        int c = ex >= dx && dw ? 2 : ex >= sx ? 1 : 0;
        if (Fl::event_button() == FL_LEFT_MOUSE) {
          if (sort_col == c) sort_desc = !sort_desc;
          else { sort_col = c; sort_desc = c != 0; }  // size/date: biggest/newest first
          rebuild_view(true);
          if (on_select) on_select();  // lets the owner remember the sort
          redraw();
        }
        return 1;
      }
      int r = row_at(ey);
      push_row_ = -1;
      if (Fl::event_button() == FL_RIGHT_MOUSE) {
        if (r >= 0 && !(view_[r] >= 0 && sel_[view_[r]])) select_only(r);
        if (r < 0) { std::fill(sel_.begin(), sel_.end(), 0); }
        notify_select();
        redraw();
        if (on_context) on_context(Fl::event_x(), Fl::event_y());
        return 1;
      }
      if (Fl::event_button() != FL_LEFT_MOUSE) return 1;
      if (r < 0) {
        if (!Fl::event_state(FL_CTRL | FL_SHIFT)) { std::fill(sel_.begin(), sel_.end(), 0); notify_select(); }
        redraw();
        return 1;
      }
      if (Fl::event_clicks() && r == cursor_) {
        Fl::event_clicks(0);
        if (on_open) on_open(view_[r]);
        return 1;
      }
      int ei = view_[r];
      if (Fl::event_state(FL_CTRL)) {
        if (ei >= 0) sel_[ei] = !sel_[ei];
        cursor_ = anchor_ = r;
      } else if (Fl::event_state(FL_SHIFT)) {
        if (anchor_ < 0) anchor_ = cursor_ < 0 ? r : cursor_;
        cursor_ = r;
        select_range(anchor_, r);
      } else if (ei >= 0 && sel_[ei]) {
        cursor_ = r;  // may become a drag; reselect on release otherwise
        push_was_selected_ = true;
      } else {
        select_only(r);
        push_was_selected_ = false;
      }
      push_row_ = r;
      push_x_ = ex;
      push_y_ = ey;
      notify_select();
      redraw();
      return 1;
    }
    case FL_DRAG: {
      if (push_row_ >= 0 && on_drag &&
          (std::abs(Fl::event_x() - push_x_) > 6 || std::abs(Fl::event_y() - push_y_) > 6)) {
        int ei = view_[push_row_];
        push_row_ = -1;
        if (ei >= 0 && sel_[ei]) on_drag();
      }
      return 1;
    }
    case FL_RELEASE:
      if (push_row_ >= 0 && push_was_selected_ && !Fl::event_state(FL_CTRL | FL_SHIFT)) {
        select_only(push_row_);
        notify_select();
        redraw();
      }
      push_row_ = -1;
      push_was_selected_ = false;
      return 1;
    case FL_KEYBOARD: {
      int k = Fl::event_key();
      bool shift = Fl::event_state(FL_SHIFT), ctrl = Fl::event_state(FL_CTRL);
      bool alt = Fl::event_state(FL_ALT);
      int page = std::max(1, list_h() / row_h() - 1);
      if (!alt) {
        switch (k) {
          case FL_Up: move_cursor(-1, shift); return 1;
          case FL_Down: move_cursor(1, shift); return 1;
          case FL_Page_Up: move_cursor(-page, shift); return 1;
          case FL_Page_Down: move_cursor(page, shift); return 1;
          case FL_Home: move_cursor(-(int)view_.size(), shift); return 1;
          case FL_End: move_cursor((int)view_.size(), shift); return 1;
          case FL_Insert: {  // toggle and move down, like Midnight Commander
            int ei = cursor_entry();
            if (ei >= 0) sel_[ei] = !sel_[ei];
            if (cursor_ + 1 < (int)view_.size()) cursor_++;
            anchor_ = cursor_;
            ensure_visible(cursor_);
            notify_select();
            redraw();
            return 1;
          }
        }
        if (k == ' ' && ctrl) {
          int ei = cursor_entry();
          if (ei >= 0) { sel_[ei] = !sel_[ei]; notify_select(); redraw(); }
          return 1;
        }
        if (k == 'a' && ctrl) { select_all(); return 1; }
      }
      if (on_key && on_key(k)) return 1;
      if (k == FL_Enter || k == FL_KP_Enter) {
        if (cursor_ >= 0 && on_open) on_open(view_[cursor_]);
        return 1;
      }
      const char *txt = Fl::event_text();
      if (!ctrl && !alt && txt && (unsigned char)txt[0] > ' ' && txt[0] != 127) {
        typeahead(txt);
        return 1;
      }
      return 0;
    }
    case FL_DND_ENTER:
      if (accepts_drop && !accepts_drop()) return 0;
      drop_target = true;
      drop_row = -1;
      redraw();
      return 1;
    case FL_DND_DRAG: {
      int r = row_at(Fl::event_y());
      int dr = (r >= 0 && view_[r] >= 0 && all_[view_[r]].is_dir()) ? r : -1;
      if (dr != drop_row) { drop_row = dr; redraw(); }
      return 1;
    }
    case FL_DND_LEAVE:
      drop_target = false;
      drop_row = -2;
      redraw();
      return 1;
    case FL_DND_RELEASE:
      return 1;
    case FL_PASTE: {
      int entry = drop_row >= 0 && drop_row < (int)view_.size() ? view_[drop_row] : -1;
      bool was_drop = drop_target;
      drop_target = false;
      drop_row = -2;
      redraw();
      if (was_drop && on_drop && Fl::event_text()) on_drop(Fl::event_text(), entry);
      return 1;
    }
  }
  return Fl_Group::handle(e);
}

// ---------------------------------------------------------------- PathBar

PathBar::PathBar(int x, int y, int w, int h) : Fl_Group(x, y, w, h) {
  input_ = new Input(x, y, w, h);
  input_->hide();
  input_->on_enter = [this] {
    std::string v = input_->value();
    stop_edit();
    if (on_typed) on_typed(v);
  };
  input_->on_escape = [this] { stop_edit(); };
  end();
  box(FL_NO_BOX);
}

void PathBar::restyle() { input_->restyle(); redraw(); }

void PathBar::set_crumbs(const std::vector<Crumb> &c, const std::string &edit_text) {
  crumbs_ = c;
  edit_text_ = edit_text;
  hover_ = -1;
  layout_hits();
  redraw();
}

void PathBar::resize(int X, int Y, int W, int H) {
  Fl_Group::resize(X, Y, W, H);
  input_->resize(X, Y, W, H);
  layout_hits();
}

void PathBar::start_edit() {
  input_->value(edit_text_.c_str());
  input_->show();
  input_->take_focus();
  input_->insert_position(input_->size(), 0);
  input_->insert_position(0, input_->size());  // select all: typing replaces
  redraw();
}

void PathBar::stop_edit() {
  if (!input_->visible()) return;
  input_->hide();
  redraw();
}

// Crumb positions; leading crumbs collapse into "…" when they don't fit.
void PathBar::layout_hits() {
  hits_.clear();
  fl_font(FL_HELVETICA, font_size);
  int pad = font_size / 2;
  int chev = font_size;
  int is = font_size + 2;
  std::vector<int> wd;
  for (size_t i = 0; i < crumbs_.size(); i++) {
    const Crumb &c = crumbs_[i];
    fl_font(i + 1 == crumbs_.size() ? FL_HELVETICA_BOLD : FL_HELVETICA, font_size);  // last one is bold
    wd.push_back((c.icon != I_NONE ? is + (c.label.empty() ? 0 : 4) : 0) + (int)fl_width(c.label.c_str()) + 2 * pad);
  }
  fl_font(FL_HELVETICA, font_size);
  int avail = w() - pad * 2;
  int n = (int)crumbs_.size();
  int first_shown = 1;  // crumbs [first_shown, n) plus crumb 0
  auto total = [&](int from) {
    int s = n ? wd[0] : 0;
    if (from > 1) s += chev + (int)fl_width("\xE2\x80\xA6") + 2 * pad;
    for (int i = from; i < n; i++) s += chev + wd[i];
    return s;
  };
  while (first_shown < n - 1 && total(first_shown) > avail) first_shown++;
  int cx = x() + pad;
  for (int i = 0; i < n; i++) {
    if (i > 0 && i < first_shown) {
      if (i == first_shown - 1) {
        int ew = (int)fl_width("\xE2\x80\xA6") + 2 * pad;
        cx += chev;
        hits_.push_back({cx, ew, -(i + 1)});  // negative: the collapsed crumb i
        cx += ew;
      }
      continue;
    }
    if (i > 0) cx += chev;
    hits_.push_back({cx, std::min(wd[i], x() + w() - cx - pad), i});
    cx += wd[i];
  }
}

void PathBar::draw() {
  if (input_->visible()) { draw_children(); return; }
  const Theme &t = theme();
  Fl_Color pc = parent() ? parent()->color() : col(t.panel);
  fl_color(pc);
  fl_rectf(x(), y(), w(), h());
  fl_color(col(t.line));
  fl_rounded_rectf(x(), y(), w(), h(), 5);
  fl_color(col(t.bg));
  fl_rounded_rectf(x() + 1, y() + 1, w() - 2, h() - 2, 4);
  fl_push_clip(x() + 2, y() + 1, w() - 4, h() - 2);
  fl_font(FL_HELVETICA, font_size);
  int pad = font_size / 2;
  int is = font_size + 2;
  int base = y() + (h() + fl_height()) / 2 - fl_descent();
  for (size_t k = 0; k < hits_.size(); k++) {
    const Hit &hit = hits_[k];
    if (k > 0) draw_icon(I_CHEVRON, hit.x - font_size, y() + (h() - font_size) / 2, font_size,
                         col(mix(t.bg, t.muted, 0.7f)));
    bool last = k + 1 == hits_.size();
    if ((int)k == hover_) {
      fl_color(col(t.hover));
      fl_rounded_rectf(hit.x, y() + 3, hit.w, h() - 6, 4);
    }
    if (hit.index < 0) {
      fl_color(col(t.muted));
      fl_draw("\xE2\x80\xA6", hit.x + pad, base);
      continue;
    }
    const Crumb &c = crumbs_[hit.index];
    int cx = hit.x + pad;
    if (c.icon != I_NONE) {
      draw_icon(c.icon, cx, y() + (h() - is) / 2, is, col(last ? t.fg : t.muted));
      cx += is + 4;
    }
    fl_color(col(last ? t.fg : t.muted));
    fl_font(last ? FL_HELVETICA_BOLD : FL_HELVETICA, font_size);
    fl_draw(ellipsize(c.label, hit.x + hit.w - cx - pad / 2).c_str(), cx, base);
    fl_font(FL_HELVETICA, font_size);
  }
  fl_pop_clip();
}

int PathBar::handle(int e) {
  if (input_->visible()) {
    if (e == FL_UNFOCUS || (e == FL_PUSH && !Fl::event_inside(input_))) stop_edit();
    int r = Fl_Group::handle(e);
    // Clicking elsewhere ends editing.
    if (input_->visible() && Fl::focus() != input_ && e != FL_PUSH) stop_edit();
    return r;
  }
  switch (e) {
    case FL_ENTER: return 1;
    case FL_MOVE: {
      int hv = -1;
      for (size_t k = 0; k < hits_.size(); k++)
        if (Fl::event_x() >= hits_[k].x && Fl::event_x() < hits_[k].x + hits_[k].w) hv = (int)k;
      if (hv != hover_) { hover_ = hv; redraw(); }
      return 1;
    }
    case FL_LEAVE:
      hover_ = -1;
      redraw();
      return 1;
    case FL_PUSH: {
      for (const Hit &hit : hits_) {
        if (Fl::event_x() >= hit.x && Fl::event_x() < hit.x + hit.w) {
          int idx = hit.index < 0 ? -hit.index - 1 : hit.index;
          if (on_go) on_go(crumbs_[idx].path);
          return 1;
        }
      }
      start_edit();
      return 1;
    }
  }
  return Fl_Group::handle(e);
}

// ---------------------------------------------------------------- dialogs

namespace {
struct DialogWin : Fl_Double_Window {
  int result = -1;
  DialogWin(int w, int h, const char *t) : Fl_Double_Window(w, h, t) {}
  int handle(int e) override {
    if (e == FL_KEYBOARD && Fl::event_key() == FL_Escape) { result = -1; hide(); return 1; }
    return Fl_Double_Window::handle(e);
  }
};

int run_dialog(const std::string &title, const std::string &message, const std::vector<std::string> &buttons,
               int danger, std::string *text, bool select_stem, bool secret = false) {
  if (dialog_hook) return dialog_hook(title, message, text);
  const Theme &t = theme();
  int fs = font_size;
  int pad = fs + 6;
  int W = std::max(420, fs * 34);
  fl_font(FL_HELVETICA, fs);
  int mw = W - 2 * pad, mh = 0;
  fl_measure(message.c_str(), mw, mh, 0);
  if (mw > W - 2 * pad) mw = W - 2 * pad;
  int bh = (int)std::lround(fs * 2.3);
  int title_h = fs + 8;
  int H = pad + title_h + fs / 2 + mh + (text ? bh + fs : 0) + pad + bh + pad;

  DialogWin *win = new DialogWin(W, H, title.c_str());
  win->color(col(t.panel));
  int y = pad;
  Fl_Box *tb = new Fl_Box(pad, y, W - 2 * pad, title_h);
  tb->copy_label(title.c_str());
  tb->labelfont(FL_HELVETICA_BOLD);
  tb->labelsize(fs + 2);
  tb->labelcolor(col(t.fg));
  tb->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
  y += title_h + fs / 2;
  Fl_Box *mb = new Fl_Box(pad, y, W - 2 * pad, mh);
  mb->copy_label(message.c_str());
  mb->labelsize(fs);
  mb->labelcolor(col(t.muted));
  mb->align(FL_ALIGN_LEFT | FL_ALIGN_TOP | FL_ALIGN_INSIDE | FL_ALIGN_WRAP);
  y += mh + (mh ? fs / 2 : 0);
  Input *in = nullptr;
  if (text) {
    y += fs / 2;
    in = new Input(pad, y, W - 2 * pad, bh);
    in->value(text->c_str());
    if (secret) in->type(FL_SECRET_INPUT);
    y += bh;
  }
  int bx = W - pad;
  std::vector<Button *> bs;
  for (size_t i = 0; i < buttons.size(); i++) {
    Button *b = new Button(0, H - pad - bh, 10, bh, buttons[i].c_str());
    int bw = std::max(b->natural_w(), fs * 6);
    bx -= bw;
    b->resize(bx, H - pad - bh, bw, bh);
    bx -= fs / 2;
    if (i == 0) { b->primary = true; b->shortcut(FL_Enter); }
    if ((int)i == danger) b->danger = true;
    b->callback([](Fl_Widget *w, void *d) {
      DialogWin *dw = (DialogWin *)w->window();
      dw->result = (int)(intptr_t)d;
      dw->hide();
    }, (void *)(intptr_t)i);
    bs.push_back(b);
  }
  win->end();
  win->set_modal();
  win->callback([](Fl_Widget *w, void *) { ((DialogWin *)w)->result = -1; w->hide(); });
  if (in) {
    in->on_enter = [win] { win->result = 0; win->hide(); };
    in->on_escape = [win] { win->result = -1; win->hide(); };
  }
  // Center on the main window.
  Fl_Window *top = Fl::first_window();
  if (top && top != win) win->position(top->x() + (top->w() - W) / 2, top->y() + (top->h() - H) / 3);
  win->show();
  if (in) {
    in->take_focus();
    int end = in->size();
    if (select_stem && text) {
      size_t dot = text->rfind('.');
      if (dot != std::string::npos && dot > 0) end = (int)dot;
    }
    in->insert_position(0, end);
  } else if (!bs.empty()) {
    bs[0]->take_focus();
  }
  // Enter presses the default button.
  while (win->shown()) {
    Fl::wait();
  }
  int r = win->result;
  if (text && in && r == 0) *text = in->value();
  Fl::delete_widget(win);
  return r;
}

// Enter in a dialog without an input: handled via the default shortcut.
}  // namespace

int ask(const std::string &title, const std::string &message, const std::vector<std::string> &buttons,
        int danger) {
  return run_dialog(title, message, buttons, danger, nullptr, false, false);
}

bool ask_text(const std::string &title, const std::string &message, std::string &value,
              const std::string &ok, bool select_stem, bool secret) {
  return run_dialog(title, message, {ok, "Cancel"}, -1, &value, select_stem, secret) == 0;
}

void info(const std::string &title, const std::string &message) {
  run_dialog(title, message, {"OK"}, -1, nullptr, false, false);
}

namespace {
// Draws a column of shortcut sections: bold section titles, then rows with the
// keys in a fixed-width column and the description beside them.
struct KeyTable : Fl_Widget {
  const std::vector<KeySection> *secs;
  size_t from, to;
  int key_w, line_h;
  KeyTable(int x, int y, int w, int h, const std::vector<KeySection> *s, size_t a, size_t b, int kw, int lh)
      : Fl_Widget(x, y, w, h), secs(s), from(a), to(b), key_w(kw), line_h(lh) {}
  void draw() override {
    const Theme &t = theme();
    int fs = font_size;
    int yy = y();
    for (size_t i = from; i < to; i++) {
      const KeySection &sec = (*secs)[i];
      if (i > from) yy += line_h / 2;
      fl_font(FL_HELVETICA_BOLD, fs);
      fl_color(col(t.fg));
      fl_draw(sec.title.c_str(), x(), yy, w(), line_h, FL_ALIGN_LEFT | FL_ALIGN_INSIDE, nullptr, 0);
      yy += line_h;
      fl_color(col(t.line));
      fl_xyline(x(), yy - 3, x() + w() - 1);
      for (auto &r : sec.rows) {
        fl_font(FL_HELVETICA_BOLD, fs);
        fl_color(col(t.accent));
        fl_draw(r.first.c_str(), x(), yy, key_w, line_h, FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP, nullptr, 0);
        fl_font(FL_HELVETICA, fs);
        fl_color(col(t.muted));
        fl_draw(r.second.c_str(), x() + key_w, yy, w() - key_w, line_h, FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP,
                nullptr, 0);
        yy += line_h;
      }
    }
  }
};

int sections_h(const std::vector<KeySection> &s, size_t a, size_t b, int lh) {
  int h = 0;
  for (size_t i = a; i < b; i++) h += (i > a ? lh / 2 : 0) + lh * (int)(1 + s[i].rows.size());
  return h;
}
}  // namespace

void show_keys(const std::string &title, const std::vector<KeySection> &sections, const std::string &footer) {
  if (dialog_hook) {
    std::string flat;
    for (auto &s : sections) {
      flat += s.title + "\n";
      for (auto &r : s.rows) flat += r.first + "  " + r.second + "\n";
    }
    dialog_hook(title, flat + footer, nullptr);
    return;
  }
  const Theme &t = theme();
  int fs = font_size;
  int pad = fs + 6;
  int lh = fs + 9;
  int gap = fs * 3;

  // Split into two columns of roughly equal height, keeping sections whole.
  size_t split = sections.size();
  int best = 1 << 30;
  for (size_t i = 1; i < sections.size(); i++) {
    int d = std::max(sections_h(sections, 0, i, lh), sections_h(sections, i, sections.size(), lh));
    if (d < best) { best = d; split = i; }
  }
  auto col_w = [&](size_t a, size_t b, int &kw) {
    kw = 0;
    int dw = 0;
    for (size_t i = a; i < b; i++) {
      for (auto &r : sections[i].rows) {
        fl_font(FL_HELVETICA_BOLD, fs);
        kw = std::max(kw, (int)fl_width(r.first.c_str()));
        fl_font(FL_HELVETICA, fs);
        dw = std::max(dw, (int)fl_width(r.second.c_str()));
      }
      fl_font(FL_HELVETICA_BOLD, fs);
      dw = std::max(dw, (int)fl_width(sections[i].title.c_str()) - kw);
    }
    kw += fs * 3 / 2;
    return kw + dw + 4;
  };
  int kw1, kw2 = 0;
  int w1 = col_w(0, split, kw1);
  int w2 = split < sections.size() ? col_w(split, sections.size(), kw2) : 0;
  int ch = std::max(sections_h(sections, 0, split, lh), sections_h(sections, split, sections.size(), lh));

  int W = pad + 3 + w1 + (w2 ? gap + w2 : 0) + pad;
  W = std::max(W, 420);
  int title_h = fs + 8;
  int bh = (int)std::lround(fs * 2.3);
  fl_font(FL_HELVETICA, fs);
  int fw = W - 2 * pad, fh = 0;
  if (!footer.empty()) fl_measure(footer.c_str(), fw, fh, 0);
  int H = pad + title_h + fs / 2 + ch + (fh ? fs + fh : 0) + pad + bh + pad;

  DialogWin *win = new DialogWin(W, H, title.c_str());
  win->color(col(t.panel));
  int y = pad;
  Fl_Box *tb = new Fl_Box(pad, y, W - 2 * pad, title_h);
  tb->copy_label(title.c_str());
  tb->labelfont(FL_HELVETICA_BOLD);
  tb->labelsize(fs + 2);
  tb->labelcolor(col(t.fg));
  tb->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
  y += title_h + fs / 2;
  int tx = pad + 3;  // line up with the inset label text above and below
  new KeyTable(tx, y, w1, ch, &sections, 0, split, kw1, lh);
  if (w2) new KeyTable(tx + w1 + gap, y, w2, ch, &sections, split, sections.size(), kw2, lh);
  y += ch;
  if (fh) {
    y += fs;
    Fl_Box *fb = new Fl_Box(pad, y, W - 2 * pad, fh);
    fb->copy_label(footer.c_str());
    fb->labelsize(fs);
    fb->labelcolor(col(t.muted));
    fb->align(FL_ALIGN_LEFT | FL_ALIGN_TOP | FL_ALIGN_INSIDE | FL_ALIGN_WRAP);
  }
  Button *ok = new Button(0, H - pad - bh, 10, bh, "OK");
  int bw = std::max(ok->natural_w(), fs * 6);
  ok->resize(W - pad - bw, H - pad - bh, bw, bh);
  ok->primary = true;
  ok->shortcut(FL_Enter);
  ok->callback([](Fl_Widget *w, void *) { w->window()->hide(); });
  win->end();
  win->set_modal();
  win->callback([](Fl_Widget *w, void *) { w->hide(); });
  Fl_Window *top = Fl::first_window();
  if (top && top != win) win->position(top->x() + (top->w() - W) / 2, top->y() + (top->h() - H) / 3);
  win->show();
  ok->take_focus();
  while (win->shown()) Fl::wait();
  Fl::delete_widget(win);
}

}  // namespace ui
