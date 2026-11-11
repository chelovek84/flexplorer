// sites.cpp - see sites.h

#include "sites.h"

#include "engine.h"
#include "ui.h"
#include "util.h"

#include <FL/Fl.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Double_Window.H>
#include <FL/fl_draw.H>

#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

namespace sites {

static std::vector<Site> g_sites;
static std::map<std::string, std::string> g_session_secret;

std::vector<Site> &all() { return g_sites; }

Site *find(const std::string &id) {
  for (Site &s : g_sites)
    if (s.id == id) return &s;
  return nullptr;
}

static std::string get(Fl_Preferences &p, const char *k) {
  char *v = nullptr;
  p.get(k, v, "");
  std::string s = v ? v : "";
  free(v);
  return s;
}

void load(Fl_Preferences &prefs) {
  g_sites.clear();
  Fl_Preferences root(prefs, "sites");
  int n = root.groups();
  for (int i = 0; i < n; i++) {
    Fl_Preferences g(root, root.group(i));
    Site s;
    int type = 0, ps = 1, save = 1;
    g.get("type", type, 0);
    s.type = type == 1 ? Site::AZURE : Site::S3;
    s.id = get(g, "id");
    s.name = get(g, "name");
    s.endpoint = get(g, "endpoint");
    s.region = get(g, "region");
    s.access_key = get(g, "access_key");
    s.secret_key = get(g, "secret_key");
    g.get("path_style", ps, 1);
    s.path_style = ps != 0;
    s.account = get(g, "account");
    s.account_key = get(g, "account_key");
    s.sas = get(g, "sas");
    s.blob_endpoint = get(g, "blob_endpoint");
    s.start_path = get(g, "start_path");
    g.get("save_secret", save, 1);
    s.save_secret = save != 0;
    if (s.id.empty()) s.id = util::random_hex(6);
    g_sites.push_back(s);
  }
}

static void make_private(Fl_Preferences &prefs) {
  // The file holds secrets: owner-only, like ~/.ssh.
  char path[4096];
  if (!prefs.filename(path, sizeof path)) return;
  chmod(path, 0600);
  std::string dir = util::dirname_of(path);
  chmod(dir.c_str(), 0700);
}

void save(Fl_Preferences &prefs) {
  prefs.deleteGroup("sites");
  Fl_Preferences root(prefs, "sites");
  char key[32];
  for (size_t i = 0; i < g_sites.size(); i++) {
    const Site &s = g_sites[i];
    snprintf(key, sizeof key, "site%03d", (int)i);
    Fl_Preferences g(root, key);
    g.set("id", s.id.c_str());
    g.set("name", s.name.c_str());
    g.set("type", (int)s.type);
    g.set("endpoint", s.endpoint.c_str());
    g.set("region", s.region.c_str());
    g.set("access_key", s.access_key.c_str());
    g.set("secret_key", s.save_secret ? s.secret_key.c_str() : "");
    g.set("path_style", s.path_style ? 1 : 0);
    g.set("account", s.account.c_str());
    g.set("account_key", s.save_secret ? s.account_key.c_str() : "");
    g.set("sas", s.save_secret ? s.sas.c_str() : "");
    g.set("blob_endpoint", s.blob_endpoint.c_str());
    g.set("start_path", s.start_path.c_str());
    g.set("save_secret", s.save_secret ? 1 : 0);
  }
  prefs.flush();
  make_private(prefs);
}

void set_session_secret(const std::string &id, const std::string &secret) { g_session_secret[id] = secret; }

static bool has_secret(const Site &s) {
  return s.type == Site::S3 ? !s.secret_key.empty() : (!s.account_key.empty() || !s.sas.empty());
}

bool needs_secret(const Site &s) { return !has_secret(s) && !g_session_secret.count(s.id); }

bool apply_session_secret(Site &s) {
  if (has_secret(s)) return true;
  auto it = g_session_secret.find(s.id);
  if (it == g_session_secret.end()) return false;
  if (s.type == Site::S3) s.secret_key = it->second;
  else if (util::starts_with(it->second, "sv=") || util::starts_with(it->second, "?sv=")) s.sas = it->second;
  else s.account_key = it->second;
  return true;
}

// ---------------------------------------------------------------- dialog

namespace {

using namespace ui;

// The list of sites on the left side of the manager.
class SiteList : public Fl_Widget {
 public:
  int sel = -1;
  std::function<void(int)> on_pick;
  SiteList(int x, int y, int w, int h) : Fl_Widget(x, y, w, h) {}
  int rh() const { return (int)std::lround(font_size * 2.9); }
  void draw() override {
    const Theme &t = theme();
    fl_push_clip(x(), y(), w(), h());
    fl_color(col(t.bg));
    fl_rectf(x(), y(), w(), h());
    for (size_t i = 0; i < g_sites.size(); i++) {
      const Site &s = g_sites[i];
      int ry = y() + (int)i * rh();
      if ((int)i == sel) {
        fl_color(col(t.sel));
        fl_rectf(x(), ry, w(), rh());
      }
      int is = font_size + 6;
      draw_icon(I_CLOUD, x() + font_size / 2, ry + (rh() - is) / 2, is,
                col(s.type == Site::S3 ? t.archive : t.doc));
      int tx = x() + font_size / 2 + is + font_size / 2;
      fl_font(FL_HELVETICA, font_size);
      fl_color(col(t.fg));
      std::string name = s.name.empty() ? "(unnamed)" : s.name;
      fl_draw(name.c_str(), tx, ry + rh() / 2 - 2);
      fl_font(FL_HELVETICA, font_size - 2);
      fl_color(col(t.muted));
      fl_draw(s.type_name().c_str(), tx, ry + rh() / 2 + font_size - 2);
    }
    if (g_sites.empty()) {
      fl_font(FL_HELVETICA, font_size);
      fl_color(col(t.muted));
      fl_draw("No sites yet.\nClick \"New site\".", x() + 8, y() + 8, w() - 16, h() / 2,
              FL_ALIGN_TOP | FL_ALIGN_CENTER | FL_ALIGN_WRAP);
    }
    fl_color(col(t.line));
    fl_rect(x(), y(), w(), h());
    fl_pop_clip();
  }
  int handle(int e) override {
    if (e == FL_PUSH) {
      int i = (Fl::event_y() - y()) / rh();
      if (i >= 0 && i < (int)g_sites.size() && on_pick) on_pick(i);
      return 1;
    }
    return Fl_Widget::handle(e);
  }
};

struct Manager {
  Fl_Double_Window *win = nullptr;
  SiteList *list = nullptr;
  Input *name = nullptr;
  Button *t_s3 = nullptr, *t_az = nullptr;
  // S3
  Input *endpoint = nullptr, *region = nullptr, *access = nullptr, *secret = nullptr;
  Check *path_style = nullptr;
  // Azure
  Input *conn = nullptr, *account = nullptr, *akey = nullptr, *sas = nullptr, *blob_ep = nullptr;
  // both
  Input *start = nullptr;
  Check *save_secret = nullptr;
  Button *eye = nullptr, *eye2 = nullptr;
  Fl_Box *status = nullptr, *start_label = nullptr;
  int s3_end = 0, az_end = 0;
  Button *test = nullptr, *connect = nullptr, *del = nullptr, *dup = nullptr;
  std::vector<Fl_Widget *> s3_rows, az_rows, form_rows;
  int cur = -1;
  bool loading = false;
  std::string result;  // site id to connect to
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  Lane *lane = nullptr;

  Site *site() { return cur >= 0 && cur < (int)g_sites.size() ? &g_sites[cur] : nullptr; }

  void set_status(const std::string &s, unsigned color) {
    status->copy_label(s.c_str());
    status->labelcolor(col(color));
    status->redraw();
  }

  void show_type() {
    Site *s = site();
    bool any = s != nullptr;
    bool az = any && s->type == Site::AZURE;
    for (Fl_Widget *w : form_rows) any ? w->show() : w->hide();
    for (Fl_Widget *w : s3_rows) (any && !az) ? w->show() : w->hide();
    for (Fl_Widget *w : az_rows) (any && az) ? w->show() : w->hide();
    t_s3->primary = any && !az;
    t_az->primary = az;
    test->activate();
    connect->activate();
    if (!any) { test->deactivate(); connect->deactivate(); del->deactivate(); dup->deactivate(); }
    else { del->activate(); dup->activate(); }
    start->placeholder = az ? "container/folder (optional)" : "bucket/folder (optional)";
    int y0 = az ? az_end : s3_end;
    start_label->position(start_label->x(), y0);
    start->Fl_Widget::position(start->x(), y0);
    save_secret->position(save_secret->x(), y0 + start->h() + (int)std::lround(font_size * 0.6));
    win->redraw();
  }

  void load_form() {
    loading = true;
    Site *s = site();
    Site empty;
    if (!s) s = &empty;
    name->value(s->name.c_str());
    endpoint->value(s->endpoint.c_str());
    region->value(s->region.c_str());
    access->value(s->access_key.c_str());
    secret->value(s->secret_key.c_str());
    path_style->value(s->path_style);
    conn->value("");
    account->value(s->account.c_str());
    akey->value(s->account_key.c_str());
    sas->value(s->sas.c_str());
    blob_ep->value(s->blob_endpoint.c_str());
    start->value(s->start_path.c_str());
    save_secret->value(s->save_secret);
    list->sel = cur;
    list->redraw();
    set_status("", theme().muted);
    loading = false;
    show_type();
  }

  void store_form() {
    if (loading) return;
    Site *s = site();
    if (!s) return;
    s->name = util::trim(name->value());
    s->endpoint = util::trim(endpoint->value());
    s->region = util::trim(region->value());
    s->access_key = util::trim(access->value());
    s->secret_key = util::trim(secret->value());
    s->path_style = path_style->value() != 0;
    s->account = util::trim(account->value());
    s->account_key = util::trim(akey->value());
    s->sas = util::trim(sas->value());
    s->blob_endpoint = util::trim(blob_ep->value());
    std::string sp = util::trim(start->value());
    while (!sp.empty() && sp.front() == '/') sp.erase(0, 1);
    while (!sp.empty() && sp.back() == '/') sp.pop_back();
    s->start_path = sp;
    s->save_secret = save_secret->value() != 0;
    list->redraw();
  }

  void pick(int i) {
    store_form();
    cur = i;
    load_form();
  }

  void add_site() {
    store_form();
    Site s;
    s.id = util::random_hex(6);
    s.name = "New site";
    g_sites.push_back(s);
    cur = (int)g_sites.size() - 1;
    load_form();
    name->take_focus();
    name->insert_position(0, name->size());
  }

  void duplicate() {
    store_form();
    Site *s = site();
    if (!s) return;
    Site c = *s;
    c.id = util::random_hex(6);
    c.name += " (copy)";
    g_sites.insert(g_sites.begin() + cur + 1, c);
    cur++;
    load_form();
  }

  void remove() {
    Site *s = site();
    if (!s) return;
    std::string n = s->name.empty() ? "this site" : "\"" + s->name + "\"";
    if (ask("Delete site?", "Delete " + n + " and its saved keys? Files on the server aren't touched.",
            {"Delete", "Cancel"}, 0) != 0)
      return;
    g_sites.erase(g_sites.begin() + cur);
    cur = std::min(cur, (int)g_sites.size() - 1);
    load_form();
  }

  void parse_conn() {
    std::string cs = util::trim(conn->value());
    if (cs.empty()) return;
    Site *s = site();
    if (!s) return;
    if (!parse_azure_connection_string(cs, *s)) {
      set_status("That doesn't look like a connection string (no AccountName).", theme().err);
      return;
    }
    if (s->name.empty() || s->name == "New site") s->name = s->account;
    conn->value("");
    load_form();
    set_status("Filled in from the connection string.", theme().ok);
  }

  bool check_ready(Site &s, std::string &why) {
    if (s.type == Site::S3) {
      if (s.access_key.empty()) { why = "Enter the access key ID."; return false; }
      if (s.secret_key.empty()) { why = "Enter the secret access key."; return false; }
    } else {
      if (s.account.empty()) { why = "Enter the storage account name."; return false; }
      if (s.account_key.empty() && s.sas.empty()) { why = "Enter the account key or a SAS token."; return false; }
      if (!s.account_key.empty() && util::base64_decode(s.account_key).empty()) {
        why = "The account key isn't valid base64. Copy it again from the Azure portal.";
        return false;
      }
    }
    return true;
  }

  void run_test() {
    store_form();
    Site *s = site();
    if (!s) return;
    std::string why;
    if (!check_ready(*s, why)) { set_status(why, theme().err); return; }
    set_status("Connecting\xE2\x80\xA6", theme().muted);
    test->deactivate();
    Site copy = *s;
    auto ok = alive;
    auto result = std::make_shared<std::pair<Result, std::string>>();
    lane->post(
        [copy, result](Http &h) {
          auto r = make_remote(copy);
          std::vector<Entry> v;
          std::string bucket, key;
          split_bucket(copy.start_path, bucket, key);
          // Try the start folder first: keys limited to one bucket often can't list all buckets.
          std::string where = bucket.empty() ? "" : bucket;
          Result st = r->list(h, where, v);
          if (!st.ok() && !where.empty()) {
            result->first = st;
            return;
          }
          result->first = st;
          if (st.ok()) {
            size_t dirs = 0;
            for (auto &e : v) dirs += e.is_dir();
            if (where.empty())
              result->second = std::to_string(v.size()) + (copy.type == Site::S3 ? " bucket" : " container") +
                               (v.size() == 1 ? "" : "s");
            else
              result->second = std::to_string(v.size()) + " item" + (v.size() == 1 ? "" : "s") + " in " + where;
          }
        },
        [this, ok, result] {
          if (!*ok) return;
          test->activate();
          if (result->first.ok())
            set_status("\xE2\x9C\x93 Connected. " + result->second + ".", theme().ok);
          else
            set_status(result->first.error, theme().err);
        });
  }

  void do_connect() {
    store_form();
    Site *s = site();
    if (!s) return;
    std::string why;
    if (!check_ready(*s, why)) { set_status(why, theme().err); return; }
    result = s->id;
    win->hide();
  }
};

}  // namespace

std::string manager(Fl_Preferences &prefs, const std::string &select_id) {
  using namespace ui;
  const Theme &t = theme();
  int fs = font_size;
  int pad = fs + 4;
  int bh = (int)std::lround(fs * 2.2);
  int gap = (int)std::lround(fs * 0.6);
  int list_w = fs * 15;
  int label_w = fs * 10;
  int W = std::max(760, fs * 56);
  int H = std::max(560, fs * 41);

  static Lane lane;  // reused between openings
  Manager m;
  m.lane = &lane;
  m.win = new Fl_Double_Window(W, H, "Site Manager");
  m.win->color(col(t.panel));

  // Left: list + buttons
  int ly = pad;
  Fl_Box *lt = new Fl_Box(pad, ly, list_w, fs + 6, "Sites");
  lt->labelfont(FL_HELVETICA_BOLD);
  lt->labelsize(fs);
  lt->labelcolor(col(t.fg));
  lt->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
  ly += fs + 6 + gap;
  int list_h = H - ly - pad - 2 * (bh + gap);
  m.list = new SiteList(pad, ly, list_w, list_h);
  m.list->on_pick = [&m](int i) { m.pick(i); };
  int by = ly + list_h + gap;
  Button *add = new Button(pad, by, list_w, bh, "New site", I_PLUS);
  add->callback([](Fl_Widget *, void *d) { ((Manager *)d)->add_site(); }, &m);
  by += bh + gap;
  int half = (list_w - gap) / 2;
  m.dup = new Button(pad, by, half, bh, "Duplicate");
  m.dup->callback([](Fl_Widget *, void *d) { ((Manager *)d)->duplicate(); }, &m);
  m.del = new Button(pad + half + gap, by, list_w - half - gap, bh, "Delete");
  m.del->callback([](Fl_Widget *, void *d) { ((Manager *)d)->remove(); }, &m);

  // Right: form
  int fx = pad + list_w + pad * 2;
  int ix = fx + label_w;
  int iw = W - ix - pad;
  int y = pad + fs + 6 + gap;
  auto label = [&](const char *text, int yy, std::vector<Fl_Widget *> *group) {
    Fl_Box *b = new Fl_Box(fx, yy, label_w - gap, bh);
    b->copy_label(text);
    b->labelsize(fs);
    b->labelcolor(col(t.muted));
    b->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    if (group) group->push_back(b);
    return b;
  };
  auto hint = [&](const char *text, int yy, std::vector<Fl_Widget *> *group) {
    Fl_Box *b = new Fl_Box(ix, yy, iw, fs + 4);
    b->copy_label(text);
    b->labelsize(fs - 2);
    b->labelcolor(col(mix(t.panel, t.muted, 0.85f)));
    b->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_TOP | FL_ALIGN_CLIP);
    if (group) group->push_back(b);
  };
  auto changed = [&m](Input *in) { in->on_change = [&m] { m.store_form(); }; };

  label("Name", y, &m.form_rows);
  m.name = new Input(ix, y, iw, bh, "e.g. Wasabi backups");
  changed(m.name);
  m.form_rows.push_back(m.name);
  y += bh + gap;

  label("Type", y, &m.form_rows);
  m.t_s3 = new Button(ix, y, fs * 9, bh, "S3");
  m.t_az = new Button(ix + fs * 9 + gap, y, fs * 9, bh, "Azure Blob");
  m.form_rows.push_back(m.t_s3);
  m.form_rows.push_back(m.t_az);
  m.t_s3->callback([](Fl_Widget *, void *d) {
    Manager *mm = (Manager *)d;
    if (mm->site()) { mm->site()->type = Site::S3; mm->show_type(); }
  }, &m);
  m.t_az->callback([](Fl_Widget *, void *d) {
    Manager *mm = (Manager *)d;
    if (mm->site()) { mm->site()->type = Site::AZURE; mm->show_type(); }
  }, &m);
  y += bh + gap * 2;
  int type_y = y;

  // S3 rows
  label("Endpoint", y, &m.s3_rows);
  m.endpoint = new Input(ix, y, iw, bh, "https://s3.eu-central-1.wasabisys.com");
  changed(m.endpoint);
  m.s3_rows.push_back(m.endpoint);
  y += bh;
  hint("Leave empty for Amazon S3. Others: your provider's URL.", y + 2, &m.s3_rows);
  y += fs + 4 + gap;
  label("Region", y, &m.s3_rows);
  m.region = new Input(ix, y, fs * 14, bh, "auto");
  changed(m.region);
  m.s3_rows.push_back(m.region);
  m.path_style = new Check(ix + fs * 14 + fs, y, iw - fs * 15, bh, "Path-style URLs");
  m.path_style->callback([](Fl_Widget *, void *d) { ((Manager *)d)->store_form(); }, &m);
  m.path_style->tooltip("bucket in the path (host/bucket/key) instead of the host name.\n"
                        "Needed by MinIO and most self-hosted S3 servers.");
  m.s3_rows.push_back(m.path_style);
  y += bh + gap;
  label("Access key ID", y, &m.s3_rows);
  m.access = new Input(ix, y, iw, bh);
  changed(m.access);
  m.s3_rows.push_back(m.access);
  y += bh + gap;
  label("Secret key", y, &m.s3_rows);
  m.secret = new Input(ix, y, iw - bh - gap, bh);
  m.secret->type(FL_SECRET_INPUT);
  changed(m.secret);
  m.s3_rows.push_back(m.secret);
  m.eye = new Button(ix + iw - bh, y, bh, bh, nullptr, I_EYE);
  m.eye->tooltip("Show / hide");
  m.eye->callback([](Fl_Widget *, void *d) {
    Manager *mm = (Manager *)d;
    mm->secret->type(mm->secret->input_type() == FL_SECRET_INPUT ? FL_NORMAL_INPUT : FL_SECRET_INPUT);
    mm->secret->redraw();
  }, &m);
  m.s3_rows.push_back(m.eye);
  int s3_end = y + bh + gap;

  // Azure rows
  y = type_y;
  label("Connection string", y, &m.az_rows);
  m.conn = new Input(ix, y, iw, bh, "Paste one to fill in the fields below (optional)");
  m.conn->on_change = [&m] {
    std::string v = m.conn->value();
    if (v.find("AccountName=") != std::string::npos || v.find("BlobEndpoint=") != std::string::npos ||
        v.find("UseDevelopmentStorage") != std::string::npos)
      m.parse_conn();
  };
  m.conn->on_enter = [&m] { m.parse_conn(); };
  m.az_rows.push_back(m.conn);
  y += bh + gap * 2;
  label("Account name", y, &m.az_rows);
  m.account = new Input(ix, y, iw, bh, "mystorageaccount");
  changed(m.account);
  m.az_rows.push_back(m.account);
  y += bh + gap;
  label("Account key", y, &m.az_rows);
  m.akey = new Input(ix, y, iw - bh - gap, bh);
  m.akey->type(FL_SECRET_INPUT);
  changed(m.akey);
  m.az_rows.push_back(m.akey);
  m.eye2 = new Button(ix + iw - bh, y, bh, bh, nullptr, I_EYE);
  m.eye2->tooltip("Show / hide");
  m.eye2->callback([](Fl_Widget *, void *d) {
    Manager *mm = (Manager *)d;
    mm->akey->type(mm->akey->input_type() == FL_SECRET_INPUT ? FL_NORMAL_INPUT : FL_SECRET_INPUT);
    mm->akey->redraw();
  }, &m);
  m.az_rows.push_back(m.eye2);
  y += bh + gap;
  label("or SAS token", y, &m.az_rows);
  m.sas = new Input(ix, y, iw, bh, "sv=2022-11-02&ss=b&srt=sco&sp=rwdlac&...");
  changed(m.sas);
  m.az_rows.push_back(m.sas);
  y += bh + gap;
  label("Blob endpoint", y, &m.az_rows);
  m.blob_ep = new Input(ix, y, iw, bh, "https://<account>.blob.core.windows.net");
  changed(m.blob_ep);
  m.az_rows.push_back(m.blob_ep);
  y += bh;
  hint("Leave empty for Azure. Azurite: paste UseDevelopmentStorage=true above.", y + 2, &m.az_rows);
  int az_end = y + fs + 4 + gap;

  // Common rows: placed under whichever form is showing (see show_type).
  m.s3_end = s3_end + gap;
  m.az_end = az_end + gap;
  y = m.az_end;
  m.start_label = label("Start in", y, &m.form_rows);
  m.start = new Input(ix, y, iw, bh);
  changed(m.start);
  m.form_rows.push_back(m.start);
  y += bh + gap;
  m.save_secret = new Check(ix, y, iw, bh, "Remember the secret on this computer");
  m.save_secret->tooltip("Saved in ~/.config/flexplorer/flexplorer.prefs, readable only by you.\n"
                         "Turn off to be asked once per session instead.");
  m.save_secret->callback([](Fl_Widget *, void *d) { ((Manager *)d)->store_form(); }, &m);
  m.form_rows.push_back(m.save_secret);

  // Bottom bar
  int bot = H - pad - bh;
  m.status = new Fl_Box(fx, bot - bh - gap, W - fx - pad, bh);
  m.status->labelsize(fs);
  m.status->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_WRAP | FL_ALIGN_CLIP);
  int bx = W - pad;
  m.connect = new Button(0, bot, 10, bh, "Connect", I_PLUG);
  int cw = m.connect->natural_w() + fs;
  bx -= cw;
  m.connect->resize(bx, bot, cw, bh);
  m.connect->primary = true;
  m.connect->callback([](Fl_Widget *, void *d) { ((Manager *)d)->do_connect(); }, &m);
  m.test = new Button(0, bot, 10, bh, "Test connection");
  int tw = m.test->natural_w();
  bx -= tw + gap;
  m.test->resize(bx, bot, tw, bh);
  m.test->callback([](Fl_Widget *, void *d) { ((Manager *)d)->run_test(); }, &m);
  Button *close = new Button(0, bot, 10, bh, "Close");
  int clw = std::max(close->natural_w(), fs * 6);
  close->resize(fx, bot, clw, bh);
  close->callback([](Fl_Widget *w, void *) { w->window()->hide(); });

  m.win->end();
  m.win->set_modal();
  Fl_Window *top = Fl::first_window();
  if (top && top != m.win) m.win->position(top->x() + (top->w() - W) / 2, top->y() + (top->h() - H) / 3);

  m.cur = g_sites.empty() ? -1 : 0;
  for (size_t i = 0; i < g_sites.size(); i++)
    if (g_sites[i].id == select_id) m.cur = (int)i;
  m.load_form();
  m.win->show();
  if (g_sites.empty()) m.add_site();

  while (m.win->shown()) Fl::wait();
  m.store_form();
  *m.alive = false;
  // Drop sites the user never filled in.
  g_sites.erase(std::remove_if(g_sites.begin(), g_sites.end(), [](const Site &s) {
    return s.name == "New site" && s.access_key.empty() && s.account.empty() && s.endpoint.empty();
  }), g_sites.end());
  save(prefs);
  Fl::delete_widget(m.win);
  return m.result;
}

}  // namespace sites
