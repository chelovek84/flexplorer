// pane.cpp - one side of the window: a folder, its breadcrumbs and its list.

#include "app.h"
#include "util.h"

#include <FL/Fl.H>
#include <FL/fl_draw.H>

#include <cmath>
#include <cstdlib>
#include <sys/stat.h>

using namespace ui;

static std::string home_dir() {
  const char *h = getenv("HOME");
  return h && *h ? h : "/";
}

Pane::Pane(int X, int Y, int W, int H, bool is_remote) : Fl_Group(X, Y, W, H), remote(is_remote) {
  title = new Button(X, Y, 10, 10, "This computer", I_COMPUTER);
  ((Button *)title)->quiet = true;
  title->tooltip("Your files. Click to go to your home folder.");
  title->callback([](Fl_Widget *, void *d) { ((Pane *)d)->go(getenv("HOME") ? getenv("HOME") : "/"); }, this);
  if (remote) {
    site_btn = new Button(X, Y, 10, 10, "Not connected", I_CLOUD);
    site_btn->tooltip("Connect to a site (Ctrl+S opens the Site Manager)");
    site_btn->callback([](Fl_Widget *, void *) { show_site_menu(); });
    title->hide();
  }
  filter = new Input(X, Y, 10, 10, "Filter");
  filter->tooltip("Show only names containing this text (Ctrl+F)");
  b_back = new Button(X, Y, 10, 10, nullptr, I_BACK);
  b_back->tooltip("Back (Alt+Left)");
  b_fwd = new Button(X, Y, 10, 10, nullptr, I_FORWARD);
  b_fwd->tooltip("Forward (Alt+Right)");
  b_up = new Button(X, Y, 10, 10, nullptr, I_UP);
  b_up->tooltip("Parent folder (Backspace)");
  bar = new PathBar(X, Y, 10, 10);
  b_refresh = new Button(X, Y, 10, 10, nullptr, I_REFRESH);
  b_refresh->tooltip("Refresh (F5)");
  b_mkdir = new Button(X, Y, 10, 10, nullptr, I_PLUS);
  b_mkdir->tooltip("New folder (F7)");
  list = new FileList(X, Y, 10, 10);
  status = new Fl_Box(X, Y, 10, 10);
  status->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
  end();
  resizable(list);

  for (Button *b : {b_back, b_fwd, b_up, b_refresh, b_mkdir}) b->quiet = true;
  b_back->callback([](Fl_Widget *, void *d) { ((Pane *)d)->go_back(); }, this);
  b_fwd->callback([](Fl_Widget *, void *d) { ((Pane *)d)->go_forward(); }, this);
  b_up->callback([](Fl_Widget *, void *d) { ((Pane *)d)->up(); }, this);
  b_refresh->callback([](Fl_Widget *, void *d) { ((Pane *)d)->refresh(); }, this);
  b_mkdir->callback([](Fl_Widget *, void *d) {
    pane_activated((Pane *)d);
    extern void action_mkdir(Pane *);
    action_mkdir((Pane *)d);
  }, this);

  bar->on_go = [this](const std::string &p) { go(p); focus_list(); };
  bar->on_typed = [this](const std::string &t) { typed_path(t); focus_list(); };

  filter->on_change = [this] { list->set_filter(filter->value()); update_status(); };
  filter->on_escape = [this] {
    filter->value("");
    list->set_filter("");
    update_status();
    focus_list();
  };
  filter->on_enter = [this] { focus_list(); };
  filter->on_nav_key = [this](int k) {
    int page = std::max(1, list->h() / row_h() - 2);
    list->move_cursor(k == FL_Up ? -1 : k == FL_Down ? 1 : k == FL_Page_Up ? -page : page, false);
    return 1;
  };

  list->on_open = [this](int e) { open_entry(this, e); };
  list->on_select = [this] { update_status(); };
  list->on_focus = [this] { pane_activated(this); };
  list->on_context = [this](int, int) { pane_activated(this); show_pane_menu(this); };
  list->on_drag = [this] { start_drag(this); };
  list->accepts_drop = [this] { return !remote || app.remote != nullptr; };
  list->on_drop = [this](const std::string &text, int entry) { drop_on(this, text, entry); };
  list->on_key = [this](int k) {
    bool alt = Fl::event_state(FL_ALT), ctrl = Fl::event_state(FL_CTRL);
    if (k == FL_BackSpace || (alt && k == FL_Up)) { up(); return 1; }
    if (alt && k == FL_Left) { go_back(); return 1; }
    if (alt && k == FL_Right) { go_forward(); return 1; }
    if (k == FL_Escape) {
      if (filter->size()) { filter->value(""); list->set_filter(""); update_status(); return 1; }
      list->clear_selection();
      return 1;
    }
    if (k == FL_Tab && !ctrl && !alt) {
      app.panes[1 - index()]->focus_list();
      return 1;
    }
    return 0;
  };

  restyle();
}

void Pane::restyle() {
  const Theme &t = theme();
  color(col(t.panel));
  status->labelsize(font_size - 1);
  status->labelcolor(col(t.muted));
  filter->restyle();
  bar->restyle();
  list->restyle();
  layout();
  redraw();
}

void Pane::resize(int X, int Y, int W, int H) {
  Fl_Widget::resize(X, Y, W, H);
  layout();
}

void Pane::layout() {
  int fs = font_size;
  int pad = fs / 2 + 2;
  int bh = bar_h();
  int X = x(), Y = y(), W = w();
  int y0 = Y + pad;
  // Row 1: title / site button, filter on the right.
  int fw = std::min(fs * 13, W / 3);
  filter->resize(X + W - pad - fw, y0, fw, bh);
  if (site_btn) {
    int sw = std::min(site_btn->natural_w() + fs * 2, W - fw - 3 * pad);
    site_btn->resize(X + pad, y0, std::max(sw, bh), bh);
  }
  title->resize(X + pad, y0, std::min(((Button *)title)->natural_w(), W - fw - 3 * pad), bh);
  y0 += bh + pad;
  // Row 2: navigation + breadcrumbs.
  int bx = X + pad;
  for (Button *b : {b_back, b_fwd, b_up}) {
    b->resize(bx, y0, bh, bh);
    bx += bh + 2;
  }
  int right = X + W - pad;
  b_mkdir->resize(right - bh, y0, bh, bh);
  b_refresh->resize(right - 2 * bh - 2, y0, bh, bh);
  bar->resize(bx + 4, y0, right - 2 * bh - 8 - bx - 4, bh);
  y0 += bh + pad;
  int sh = fs + 12;
  list->resize(X, y0, W, Y + h() - sh - y0);
  status->resize(X + pad + 2, Y + h() - sh, W - 2 * pad, sh);
}

void Pane::draw() {
  const Theme &t = theme();
  // Background in the panel color; the list paints itself. When only a
  // child changed (e.g. a key typed in the path bar or filter), the child
  // repaints just its changed part, so the background must stay untouched.
  if (damage() & ~FL_DAMAGE_CHILD) {
    fl_color(col(t.panel));
    fl_rectf(x(), y(), w(), list->y() - y());
    fl_rectf(x(), list->y() + list->h(), w(), y() + h() - list->y() - list->h());
  }
  draw_children();
  // Lines above/below the list and on the edge to the other pane.
  fl_color(col(t.line));
  fl_xyline(x(), list->y() - 1, x() + w());
  fl_xyline(x(), list->y() + list->h(), x() + w());
  if (!remote) fl_yxline(x() + w() - 1, y(), y() + h());
  // The active pane gets an accent line on top.
  if (app.active == index()) {
    fl_color(col(t.accent));
    fl_rectf(x(), y(), w(), 2);
  }
}

int Pane::handle(int e) {
  if (e == FL_PUSH) pane_activated(this);
  return Fl_Group::handle(e);
}

void Pane::focus_list() {
  Fl::focus(list);
  list->redraw();
  pane_activated(this);
}

bool Pane::at_root() const { return remote ? path.empty() : path == "/"; }

std::string Pane::child(const std::string &name) const {
  if (remote) return join_remote(path, name);
  return util::join_path(path, name);
}

const Entry *Pane::entry(int i) const {
  if (i < 0 || i >= (int)list->entries().size()) return nullptr;
  return &list->entries()[i];
}

std::vector<int> Pane::targets() const {
  std::vector<int> v = list->selected();
  if (v.empty() && list->cursor_entry() >= 0) v.push_back(list->cursor_entry());
  return v;
}

std::string Pane::label() const {
  if (!remote) return util::tilde(path);
  std::string s = app.site.root_label();
  return path.empty() ? s : s + ": " + path;
}

void Pane::show_message(const std::string &m, bool error) {
  list->set_entries({}, false);
  list->set_message(m, error);
  update_status();
}

void Pane::update_chrome() {
  std::vector<PathBar::Crumb> crumbs;
  std::string edit;
  if (!remote) {
    std::string home = home_dir();
    std::string rest;
    if (path == home || util::starts_with(path, home + "/")) {
      crumbs.push_back({"Home", home, I_HOME});
      rest = path.substr(home.size());
    } else {
      crumbs.push_back({"", "/", I_COMPUTER});
      rest = path;
    }
    std::string cur = crumbs[0].path;
    for (const std::string &part : util::split(rest, '/')) {
      if (part.empty()) continue;
      cur = util::join_path(cur, part);
      crumbs.push_back({part, cur, I_NONE});
    }
    edit = util::tilde(path);
  } else {
    if (app.remote) {
      crumbs.push_back({app.site.root_label(), "", I_CLOUD});
      std::string cur;
      for (const std::string &part : util::split(path, '/')) {
        if (part.empty()) continue;
        cur = join_remote(cur, part);
        crumbs.push_back({part, cur, I_NONE});
      }
      edit = path.empty() ? "" : path + "/";
      site_btn->copy_label((app.site.root_label() + "  \xE2\x96\xBE").c_str());
      site_btn->icon = I_CLOUD;
      site_btn->primary = false;
    } else {
      crumbs.push_back({"Not connected", "", I_PLUG});
      site_btn->copy_label("Connect to a site  \xE2\x96\xBE");
      site_btn->icon = I_PLUG;
      site_btn->primary = true;
    }
  }
  bar->set_crumbs(crumbs, edit);
  bool can_nav = !remote || app.remote;
  can_nav && !back.empty() ? b_back->activate() : b_back->deactivate();
  can_nav && !fwd.empty() ? b_fwd->activate() : b_fwd->deactivate();
  can_nav && !at_root() ? b_up->activate() : b_up->deactivate();
  can_nav ? b_refresh->activate() : b_refresh->deactivate();
  can_nav ? b_mkdir->activate() : b_mkdir->deactivate();
  b_mkdir->tooltip(remote && path.empty() ? (app.site.type == Site::S3 ? "New bucket (F7)" : "New container (F7)")
                                          : "New folder (F7)");
  layout();
  redraw();
}

void Pane::update_status() {
  const auto &es = list->entries();
  std::vector<int> sel = list->selected();
  std::string s;
  if (!remote || app.remote) {
    if (!sel.empty()) {
      int64_t bytes = 0;
      int files = 0;
      for (int i : sel)
        if (!es[i].is_dir()) { files++; if (es[i].size > 0) bytes += es[i].size; }
      s = std::to_string(sel.size()) + " selected";
      if (files) s += "  \xC2\xB7  " + util::human_size(bytes);
    } else if (loaded) {
      int dirs = 0, files = 0;
      int64_t bytes = 0;
      for (const Entry &e : es) {
        if (e.is_dir()) dirs++;
        else { files++; if (e.size > 0) bytes += e.size; }
      }
      auto plural = [](int n, const char *one, const char *many) {
        return std::to_string(n) + " " + (n == 1 ? one : many);
      };
      bool buckets = remote && path.empty();
      std::vector<std::string> parts;
      if (dirs || !files)
        parts.push_back(buckets ? plural(dirs, app.site.type == Site::S3 ? "bucket" : "container",
                                         app.site.type == Site::S3 ? "buckets" : "containers")
                                : plural(dirs, "folder", "folders"));
      if (files) parts.push_back(plural(files, "file", "files") + "  \xC2\xB7  " + util::human_size(bytes));
      for (size_t i = 0; i < parts.size(); i++) s += (i ? ",  " : "") + parts[i];
      int shown = list->visible_count() - (at_root() || !filter->size() ? 0 : 0);
      if (filter->size()) s = "Showing " + std::to_string(shown) + " of " + std::to_string(es.size());
    }
  }
  status->copy_label(s.c_str());
  status->redraw();
}

void Pane::set_listing(const std::vector<Entry> &v, bool keep, const std::string &select) {
  std::vector<std::string> sel_names;
  std::string cursor = list->name_at_cursor();
  int scroll = list->scroll();
  if (keep)
    for (int i : list->selected()) sel_names.push_back(list->entries()[i].name);
  list->set_entries(v, !at_root());
  loaded = true;
  if (!select.empty()) {
    list->select_name(select);
  } else if (keep) {
    list->scroll_to(scroll);
    if (!sel_names.empty()) list->select_names(sel_names);
    else if (!cursor.empty()) { list->select_name(cursor); list->clear_selection(); }
    list->scroll_to(scroll);
  }
  update_status();
}

void Pane::go(const std::string &p_in, bool push, const std::string &select) {
  std::string p = p_in;
  if (remote) {
    while (!p.empty() && p.front() == '/') p.erase(0, 1);
    while (!p.empty() && p.back() == '/') p.pop_back();
  }
  if (push && p != path && loaded) {
    back.push_back(path);
    if (back.size() > 100) back.erase(back.begin());
    fwd.clear();
  }
  bool same = p == path;
  path = p;
  filter->value("");
  list->set_filter("");
  bar->stop_edit();

  if (!remote) {
    std::vector<Entry> v;
    Result s = local_list(path, v, app.show_hidden);
    update_chrome();
    if (!s.ok()) {
      loaded = false;
      show_message(s.error, true);
      return;
    }
    set_listing(v, same, select);
    app.prefs->set("local_path", path.c_str());
    return;
  }

  update_chrome();
  if (!app.remote) {
    loaded = false;
    show_message("Not connected.\n\nPick a site with the button above,\nor press Ctrl+S to open the Site Manager.");
    return;
  }
  int g = ++gen_;
  loaded = false;
  if (!same) list->set_entries({}, false);
  list->set_message("Loading\xE2\x80\xA6");
  update_status();
  auto conn = app.remote;
  int session = app.session;
  auto result = std::make_shared<std::pair<Result, std::vector<Entry>>>();
  std::string where = path;
  app.list_lane.post([conn, where, result](Http &h) { result->first = conn->list(h, where, result->second); },
                     [this, g, session, result, same, select] {
                       if (g != gen_ || session != app.session) return;  // outdated
                       if (!result->first.ok()) {
                         loaded = false;
                         std::string m = result->first.error;
                         if (path.empty() && !result->first.not_found)
                           m += "\n\nThese keys may only see some buckets. Type a bucket name with Ctrl+L,\n"
                                "or set \"Start in\" in the Site Manager (Ctrl+S).";
                         show_message(m, true);
                         log_msg("Listing " + label() + ": " + result->first.error, true);
                         return;
                       }
                       list->clear_message();
                       set_listing(result->second, same, select);
                       Fl_Preferences sp(app.prefs, "last_path");
                       sp.set(app.site.id.c_str(), path.c_str());
                     });
}

void Pane::refresh(bool keep) {
  (void)keep;
  go(path, false);
}

void Pane::up() {
  if (at_root()) return;
  if (remote && !app.remote) return;
  std::string from = util::basename_of(path);
  std::string parent = remote ? (path.find('/') == std::string::npos ? "" : path.substr(0, path.rfind('/')))
                              : util::dirname_of(path);
  if (!remote && parent.empty()) parent = "/";
  go(parent, true, from);
}

void Pane::go_back() {
  if (back.empty()) return;
  std::string p = back.back();
  back.pop_back();
  fwd.push_back(path);
  std::string from = util::starts_with(path, p) ? path.substr(p.size()) : "";
  while (!from.empty() && from[0] == '/') from.erase(0, 1);
  from = from.substr(0, from.find('/'));
  go(p, false, from);
}

void Pane::go_forward() {
  if (fwd.empty()) return;
  std::string p = fwd.back();
  fwd.pop_back();
  back.push_back(path);
  go(p, false);
}

void Pane::typed_path(const std::string &t_in) {
  std::string t = util::trim(t_in);
  if (t.empty()) return;
  if (!remote) {
    if (t == "~") t = home_dir();
    else if (util::starts_with(t, "~/")) t = home_dir() + t.substr(1);
    else if (util::starts_with(t, "file://")) t = util::url_decode(t.substr(7));
    if (t[0] != '/') t = util::join_path(path, t);
    // Normalise "a/./b", "a/../b" and trailing slashes.
    std::vector<std::string> parts;
    for (const std::string &p : util::split(t, '/')) {
      if (p.empty() || p == ".") continue;
      if (p == "..") { if (!parts.empty()) parts.pop_back(); continue; }
      parts.push_back(p);
    }
    std::string norm = "/";
    for (const std::string &p : parts) norm = util::join_path(norm, p);
    Entry e;
    if (local_exists(norm, &e) && !e.is_dir()) {
      go(util::dirname_of(norm), true, util::basename_of(norm));
      return;
    }
    go(norm);
    return;
  }
  for (const char *pre : {"s3://", "az://", "azure://", "wasb://"})
    if (util::starts_with(util::lower(t), pre)) t = t.substr(strlen(pre));
  go(t);
}
