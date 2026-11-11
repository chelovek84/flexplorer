// FLExplorer - a calm two-pane file manager for S3 and Azure Blob Storage.
// FLTK 1.4 + libcurl + OpenSSL + libxml2.

#include "app.h"
#include "icon_data.h"
#include "sites.h"
#include "util.h"

#include <FL/Fl.H>
#include <FL/Fl_PNG_Image.H>
#include <FL/Fl_Tile.H>
#include <FL/Fl_Tooltip.H>
#include <FL/fl_draw.H>
#include <FL/platform.H>

#include <algorithm>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>

extern char **environ;

using namespace ui;

App app;

static const int kMenuH = 30;
static const int kMinFont = 11, kMaxFont = 24, kDefaultFont = 14;

// ---------------------------------------------------------------- helpers

void xdg_open(const std::string &target) {
  pid_t pid;
  const char *argv[] = {"xdg-open", target.c_str(), nullptr};
  posix_spawnp(&pid, "xdg-open", nullptr, nullptr, (char *const *)argv, environ);
}

void log_msg(const std::string &text, bool error) {
  app.log.push_back({time(nullptr), text, error});
  if (app.log.size() > 2000) app.log.erase(app.log.begin(), app.log.begin() + 500);
  if (app.panel && app.panel->tab == TransferPanel::LOG) {
    app.panel->refresh();
  } else if (app.panel) {
    app.panel->redraw();
  }
}

void report_error(const std::string &title, const std::string &message) {
  log_msg(title + ": " + message, true);
  ui::info(title, message);
}

std::string local_cache_dir() {
  const char *c = getenv("XDG_CACHE_HOME");
  std::string base = c && *c ? c : std::string(getenv("HOME") ? getenv("HOME") : "/tmp") + "/.cache";
  return base + "/flexplorer";
}

static std::string plural(size_t n, const char *one, const char *many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

static Pane *active_pane() { return app.panes[app.active]; }
static Pane *other(Pane *p) { return app.panes[1 - p->index()]; }

void update_title() {
  std::string t = APP_NAME;
  if (app.remote) t = app.site.root_label() + " \xE2\x80\x94 " APP_NAME;
  if (app.win) app.win->copy_label(t.c_str());
}

void pane_activated(Pane *p) {
  if (app.active == p->index()) return;
  app.active = p->index();
  for (Pane *q : app.panes) {
    q->list->active = q == p;
    q->redraw();
  }
}

static std::string home_dir() {
  const char *h = getenv("HOME");
  return h && *h ? h : "/";
}

// Debounced refresh, e.g. after a batch of transfers lands in a folder.
static void refresh_cb(void *d) { ((Pane *)d)->refresh(); }
void schedule_refresh(Pane *p) {
  Fl::remove_timeout(refresh_cb, p);
  Fl::add_timeout(0.4, refresh_cb, p);
}

// ---------------------------------------------------------------- local trash

// Moves a file or folder to the freedesktop.org Trash. False if it can't
// (another file system): the caller then offers to delete it for good.
static bool move_to_trash(const std::string &path, std::string &err) {
  const char *xd = getenv("XDG_DATA_HOME");
  std::string trash = (xd && *xd ? std::string(xd) : home_dir() + "/.local/share") + "/Trash";
  local_make_dir(trash + "/files");
  local_make_dir(trash + "/info");
  std::string base = util::basename_of(path), name = base;
  for (int i = 2; local_exists(trash + "/files/" + name) || local_exists(trash + "/info/" + name + ".trashinfo");
       i++)
    name = base + "." + std::to_string(i);
  std::string info = trash + "/info/" + name + ".trashinfo";
  int fd = open(info.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) { err = strerror(errno); return false; }
  char date[32];
  time_t now = time(nullptr);
  struct tm tm;
  localtime_r(&now, &tm);
  strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &tm);
  std::string body = "[Trash Info]\nPath=" + util::url_encode(path, true) + "\nDeletionDate=" + date + "\n";
  bool wrote = write(fd, body.data(), body.size()) == (ssize_t)body.size();
  close(fd);
  if (!wrote || rename(path.c_str(), (trash + "/files/" + name).c_str()) != 0) {
    err = strerror(errno);
    unlink(info.c_str());
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- transfers

struct Source {
  std::string path;  // local absolute path, or remote path
  Entry entry;
};

static std::vector<Source> sources_of(Pane *p, const std::vector<int> &idx) {
  std::vector<Source> v;
  for (int i : idx) {
    const Entry *e = p->entry(i);
    if (e) v.push_back({p->child(e->name), *e});
  }
  return v;
}

static std::string describe(const std::vector<Source> &s) {
  if (s.size() == 1) return "\"" + s[0].entry.name + "\"";
  size_t dirs = 0;
  for (auto &x : s) dirs += x.entry.is_dir();
  if (dirs == 0) return plural(s.size(), "file", "files");
  if (dirs == s.size()) return plural(s.size(), "folder", "folders");
  return plural(s.size(), "item", "items");
}

// Ask what to do when names already exist in the destination.
// Returns 0 overwrite, 1 skip existing, -1 cancel.
static int resolve_conflicts(const std::vector<Source> &src, Pane *dst, const std::string &dest_dir) {
  if (app.exists_policy == 1) return 0;
  if (app.exists_policy == 2) return 1;
  bool shown = dst->loaded && ((dst->remote && dst->path == dest_dir) || (!dst->remote && dst->path == dest_dir));
  if (!shown) return 0;  // dropped onto a folder row: check per file instead
  std::vector<std::string> names;
  for (const Entry &e : dst->list->entries())
    for (const Source &s : src)
      if (s.entry.name == e.name) names.push_back(e.name);
  if (names.empty()) return 0;
  std::string list;
  for (size_t i = 0; i < names.size() && i < 5; i++) list += "\n    " + names[i];
  if (names.size() > 5) list += "\n    \xE2\x80\xA6 and " + std::to_string(names.size() - 5) + " more";
  int r = ask(names.size() == 1 ? "File already exists" : "Files already exist",
              (names.size() == 1 ? "This is already in the destination:" : std::to_string(names.size()) +
                                                                                 " items are already in the destination:") +
                  list + "\n\nFolders are merged; files inside them follow your choice.",
              {"Overwrite", "Skip existing", "Cancel"});
  return r == 2 ? -1 : r;
}

static void queue_transfers(std::vector<TransferPtr> items, const std::string &what) {
  if (items.empty()) return;
  int64_t bytes = 0;
  int files = 0;
  for (auto &t : items)
    if (!t->make_dir) { files++; if (t->size > 0) bytes += t->size; }
  app.queue.add(items);
  log_msg("Queued " + what + ": " + plural(files, "file", "files") + (bytes ? ", " + util::human_size(bytes) : ""));
  if (app.panel->tab != TransferPanel::QUEUE) app.panel->show_tab(TransferPanel::QUEUE);
}

// Uploads local files/folders into remote folder `dest`.
static void queue_upload(const std::vector<Source> &src, const std::string &dest, bool skip) {
  auto conn = app.remote;
  std::string site = app.site.root_label();
  std::vector<TransferPtr> direct;
  std::vector<Source> dirs;
  for (const Source &s : src) {
    if (s.entry.is_dir()) { dirs.push_back(s); continue; }
    auto t = std::make_shared<Transfer>();
    t->dir = Transfer::UPLOAD;
    t->local = s.path;
    t->remote = join_remote(dest, s.entry.name);
    t->size = s.entry.size;
    t->conn = conn;
    t->site_name = site;
    t->skip_existing = skip;
    direct.push_back(t);
  }
  std::string what = describe(src);
  if (dirs.empty()) { queue_transfers(direct, what); return; }
  // Folders: list everything inside on a worker, then queue it all.
  log_msg("Scanning " + plural(dirs.size(), "folder", "folders") + "\xE2\x80\xA6");
  auto items = std::make_shared<std::vector<TransferPtr>>(direct);
  auto err = std::make_shared<std::string>();
  app.ops_lane.post(
      [=](Http &) {
        for (const Source &d : dirs) {
          std::vector<std::pair<std::string, Entry>> files;
          Result st = local_walk(d.path, files, nullptr);
          if (!st.ok()) { *err = st.error; }
          std::string base = join_remote(dest, d.entry.name);
          if (files.empty()) {
            auto t = std::make_shared<Transfer>();
            t->dir = Transfer::UPLOAD;
            t->make_dir = true;
            t->local = d.path;
            t->remote = base;
            t->conn = conn;
            t->site_name = site;
            items->push_back(t);
          }
          for (auto &f : files) {
            auto t = std::make_shared<Transfer>();
            t->dir = Transfer::UPLOAD;
            t->local = util::join_path(d.path, f.first);
            t->remote = join_remote(base, f.first);
            t->size = f.second.size;
            t->make_dir = f.second.is_dir();
            t->conn = conn;
            t->site_name = site;
            t->skip_existing = skip;
            items->push_back(t);
          }
        }
      },
      [=] {
        if (!err->empty()) log_msg("Scanning: " + *err, true);
        queue_transfers(*items, what);
      });
}

// Downloads remote files/folders into local folder `dest`.
static void queue_download(const std::vector<Source> &src, const std::string &dest, bool skip) {
  auto conn = app.remote;
  std::string site = app.site.root_label();
  std::vector<TransferPtr> direct;
  std::vector<Source> dirs;
  for (const Source &s : src) {
    if (s.entry.is_dir()) { dirs.push_back(s); continue; }
    auto t = std::make_shared<Transfer>();
    t->dir = Transfer::DOWNLOAD;
    t->remote = s.path;
    t->local = util::join_path(dest, s.entry.name);
    t->size = s.entry.size;
    t->mtime = s.entry.mtime;
    t->conn = conn;
    t->site_name = site;
    t->skip_existing = skip;
    direct.push_back(t);
  }
  std::string what = describe(src);
  if (dirs.empty()) { queue_transfers(direct, what); return; }
  log_msg("Listing " + plural(dirs.size(), "folder", "folders") + " on " + site + "\xE2\x80\xA6");
  auto items = std::make_shared<std::vector<TransferPtr>>(direct);
  auto err = std::make_shared<std::string>();
  app.ops_lane.post(
      [=](Http &h) {
        for (const Source &d : dirs) {
          std::vector<std::pair<std::string, Entry>> files;
          Result st = conn->walk(h, d.path, files, nullptr);
          if (!st.ok()) { *err = d.entry.name + ": " + st.error; continue; }
          std::string base = util::join_path(dest, d.entry.name);
          auto top = std::make_shared<Transfer>();  // the folder itself, even if empty
          top->dir = Transfer::DOWNLOAD;
          top->make_dir = true;
          top->remote = d.path;
          top->local = base;
          top->conn = conn;
          top->site_name = site;
          items->push_back(top);
          for (auto &f : files) {
            // Names that would escape the folder ("../x") are not downloaded.
            if (f.first.find("..") != std::string::npos) {
              bool bad = false;
              for (const std::string &part : util::split(f.first, '/')) bad |= part == "..";
              if (bad) continue;
            }
            auto t = std::make_shared<Transfer>();
            t->dir = Transfer::DOWNLOAD;
            t->remote = join_remote(d.path, f.first);
            t->local = util::join_path(base, f.first);
            t->size = f.second.size;
            t->mtime = f.second.mtime;
            t->make_dir = f.second.is_dir();
            t->conn = conn;
            t->site_name = site;
            t->skip_existing = skip;
            items->push_back(t);
          }
        }
      },
      [=] {
        if (!err->empty()) report_error("Can't list folder", *err);
        queue_transfers(*items, what);
      });
}

// Transfer the selection of `src` to the other side (or into one of its folders).
void transfer_from(Pane *src, int into_entry, const std::vector<int> *only) {
  Pane *dst = other(src);
  if (!app.remote) {
    report_error("Not connected", "Connect to a site first (Ctrl+S).");
    return;
  }
  if (!src->loaded || !dst->loaded) return;
  std::vector<int> idx = only ? *only : src->targets();
  std::vector<Source> s = sources_of(src, idx);
  if (s.empty()) return;
  std::string dest = dst->path;
  if (into_entry >= 0) {
    const Entry *e = dst->entry(into_entry);
    if (e && e->is_dir()) dest = dst->child(e->name);
  }
  if (dst->remote && dest.empty()) {
    report_error("Choose a bucket", std::string("Open a ") + (app.site.type == Site::S3 ? "bucket" : "container") +
                                        " on the right side first; files can't go into the account root.");
    return;
  }
  int c = resolve_conflicts(s, dst, dest);
  if (c < 0) return;
  if (src->remote) queue_download(s, dest, c == 1);
  else queue_upload(s, dest, c == 1);
}

// ---------------------------------------------------------------- drag and drop

static const char *kDragTag = "flexplorer-drag:";

void start_drag(Pane *src) {
  std::string payload = std::string(kDragTag) + std::to_string(src->index());
  Fl::copy(payload.c_str(), (int)payload.size(), 0);
  Fl::dnd();
}

void drop_on(Pane *dst, const std::string &text, int entry) {
  if (util::starts_with(text, kDragTag)) {
    int from = atoi(text.c_str() + strlen(kDragTag));
    if (from == dst->index() || from < 0 || from > 1) return;  // dropped back on itself
    transfer_from(app.panes[from], entry);
    return;
  }
  // Files dragged in from a file manager: a list of file:// URIs.
  std::vector<Source> src;
  for (std::string line : util::split(text, '\n')) {
    line = util::trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (util::starts_with(line, "file://")) {
      line = line.substr(7);
      if (!line.empty() && line[0] != '/') line = line.substr(line.find('/'));  // file://host/path
      line = util::url_decode(line);
    }
    if (line.empty() || line[0] != '/') continue;
    Entry e;
    if (!local_exists(line, &e)) continue;
    src.push_back({line, e});
  }
  if (src.empty()) return;
  if (!dst->remote) {
    dst->go(util::dirname_of(src[0].path), true, src[0].entry.name);  // show where they are
    return;
  }
  if (!app.remote) { report_error("Not connected", "Connect to a site first (Ctrl+S)."); return; }
  std::string dest = dst->path;
  if (entry >= 0 && dst->entry(entry) && dst->entry(entry)->is_dir()) dest = dst->child(dst->entry(entry)->name);
  if (dest.empty()) {
    report_error("Choose a bucket", "Open a bucket or container first, then drop the files there.");
    return;
  }
  int c = resolve_conflicts(src, dst, dest);
  if (c < 0) return;
  queue_upload(src, dest, c == 1);
}

// ---------------------------------------------------------------- actions

enum Action {
  A_NONE, A_SITES, A_DISCONNECT, A_QUIT, A_TRANSFER, A_OPEN, A_RENAME, A_MKDIR, A_DELETE,
  A_COPY_PATH, A_COPY_URL, A_LINK_1H, A_LINK_1D, A_LINK_7D, A_SELECT_ALL, A_REFRESH, A_HIDDEN,
  A_THEME0, A_THEME1, A_THEME2, A_BIGGER, A_SMALLER, A_RESET_SIZE, A_PAUSE, A_RETRY, A_CLEAR,
  A_CANCEL_ALL, A_WORKERS1, A_WORKERS2, A_WORKERS3, A_WORKERS4, A_WORKERS6, A_EXISTS_ASK,
  A_EXISTS_OVERWRITE, A_EXISTS_SKIP, A_BACK, A_FORWARD, A_UP, A_HOME, A_EDIT_PATH, A_FILTER,
  A_SWITCH, A_KEYS, A_ABOUT, A_SHOW_QUEUE, A_SHOW_LOG, A_CONNECT_SITE = 1000
};

static void do_action(int a);
static void build_menubar();
static void apply_theme();

void open_entry(Pane *p, int e) {
  if (e < 0) { p->up(); return; }
  const Entry *en = p->entry(e);
  if (!en) return;
  if (en->is_dir()) { p->go(p->child(en->name)); return; }
  std::vector<int> one = {e};
  transfer_from(p, -1, &one);  // like FileZilla: a file goes to the other side
}

static void action_open(Pane *p) {
  if (p->list->cursor_on_parent()) { p->up(); return; }
  std::vector<int> t = p->targets();
  if (t.empty()) return;
  const Entry *e = p->entry(t[0]);
  if (e->is_dir()) { p->go(p->child(e->name)); return; }
  if (!p->remote) {
    for (int i : t)
      if (!p->entry(i)->is_dir()) xdg_open(p->child(p->entry(i)->name));
    return;
  }
  // Remote: download to the cache, then open with the default app.
  std::vector<TransferPtr> items;
  for (int i : t) {
    const Entry *en = p->entry(i);
    if (en->is_dir()) continue;
    std::string dir = local_cache_dir() + "/open/" + util::random_hex(4);
    auto tr = std::make_shared<Transfer>();
    tr->dir = Transfer::DOWNLOAD;
    tr->remote = p->child(en->name);
    tr->local = util::join_path(dir, en->name);
    tr->size = en->size;
    tr->mtime = en->mtime;
    tr->conn = app.remote;
    tr->site_name = app.site.root_label();
    tr->open_when_done = true;
    items.push_back(tr);
  }
  queue_transfers(items, "to open");
}

void action_mkdir(Pane *p) {
  if (p->remote && !app.remote) return;
  bool bucket = p->remote && p->path.empty();
  std::string kind = bucket ? (app.site.type == Site::S3 ? "bucket" : "container") : "folder";
  std::string name;
  std::string hint = bucket ? (app.site.type == Site::S3 ? "3-63 characters: lowercase letters, digits, '-' and '.'."
                                                         : "3-63 characters: lowercase letters, digits and '-'.")
                            : "In " + p->label();
  if (!ask_text("New " + kind, hint, name, "Create")) return;
  name = util::trim(name);
  if (name.empty()) return;
  if (name.find('/') != std::string::npos && !p->remote) {
    report_error("Can't create " + kind, "A name can't contain '/'.");
    return;
  }
  while (!name.empty() && name.back() == '/') name.pop_back();
  if (!p->remote) {
    std::string full = p->child(name);
    if (local_exists(full)) { report_error("Can't create folder", "\"" + name + "\" already exists."); return; }
    Result s = local_make_dir(full);
    if (!s.ok()) { report_error("Can't create folder", s.error); return; }
    p->go(p->path, false, name);
    return;
  }
  auto conn = app.remote;
  std::string full = p->child(name);
  auto st = std::make_shared<Result>();
  app.ops_lane.post([=](Http &h) { *st = conn->make_dir(h, full); },
                    [=] {
                      if (!st->ok()) { report_error("Can't create " + kind, st->error); return; }
                      log_msg("Created " + kind + " " + full);
                      if (p->remote && app.remote == conn) p->go(p->path, false, name.substr(0, name.find('/')));
                    });
}

static void action_rename(Pane *p) {
  std::vector<int> t = p->targets();
  if (t.size() != 1) {
    if (t.size() > 1) report_error("Rename", "Select just one item to rename.");
    return;
  }
  const Entry e = *p->entry(t[0]);
  if (e.kind == Entry::BUCKET) {
    report_error("Can't rename", std::string(app.site.type == Site::S3 ? "Buckets" : "Containers") +
                                     " can't be renamed. Create a new one and move the files.");
    return;
  }
  std::string name = e.name;
  if (!ask_text("Rename", "New name for \"" + e.name + "\":", name, "Rename", !e.is_dir())) return;
  name = util::trim(name);
  if (name.empty() || name == e.name) return;
  if (name.find('/') != std::string::npos) { report_error("Can't rename", "A name can't contain '/'."); return; }
  for (const Entry &x : p->list->entries())
    if (x.name == name) { report_error("Can't rename", "\"" + name + "\" already exists here."); return; }
  std::string from = p->child(e.name), to = p->child(name);
  if (!p->remote) {
    Result s = local_rename(from, to);
    if (!s.ok()) { report_error("Can't rename", s.error); return; }
    p->go(p->path, false, name);
    return;
  }
  // Object storage has no rename: copy, then delete the original.
  auto conn = app.remote;
  auto st = std::make_shared<Result>();
  auto count = std::make_shared<int>(0);
  bool dir = e.is_dir();
  if (dir && ask("Rename folder?",
                 "Object storage has no real folders, so renaming one copies every file inside it to the new "
                 "name and then deletes the originals. For big folders this takes a while.",
                 {"Rename", "Cancel"}) != 0)
    return;
  p->status->copy_label("Renaming\xE2\x80\xA6");
  p->status->redraw();
  app.ops_lane.post(
      [=](Http &h) {
        if (!dir) {
          *st = conn->copy_file(h, from, to);
          if (st->ok()) *st = conn->remove_file(h, from);
          if (st->not_found) *st = Result();
          return;
        }
        std::vector<std::pair<std::string, Entry>> files;
        *st = conn->walk(h, from, files, nullptr);
        if (!st->ok()) return;
        if (files.empty()) *st = conn->make_dir(h, to);
        for (auto &f : files) {
          *st = f.second.is_dir() ? conn->make_dir(h, join_remote(to, f.first))
                                  : conn->copy_file(h, join_remote(from, f.first), join_remote(to, f.first));
          if (!st->ok()) { st->error = f.first + ": " + st->error; return; }
          ++*count;
        }
        *st = conn->remove_tree(h, from, nullptr, nullptr);
      },
      [=] {
        if (!st->ok()) report_error("Can't rename", st->error);
        else log_msg("Renamed " + from + " to " + name + (dir ? " (" + plural(*count, "file", "files") + ")" : ""));
        if (app.remote == conn) p->go(p->path, false, name);
      });
}

static void action_delete(Pane *p) {
  std::vector<int> t = p->targets();
  if (t.empty()) return;
  std::vector<Source> s = sources_of(p, t);
  std::string names;
  for (size_t i = 0; i < s.size() && i < 6; i++) names += "\n    " + s[i].entry.name + (s[i].entry.is_dir() ? "/" : "");
  if (s.size() > 6) names += "\n    \xE2\x80\xA6 and " + std::to_string(s.size() - 6) + " more";
  bool any_dir = false;
  for (auto &x : s) any_dir |= x.entry.is_dir();
  std::string msg = p->remote ? "Permanently delete from " + app.site.root_label() + ":" + names +
                                    (any_dir ? "\n\nFolders are deleted with everything inside. " : "\n\n") +
                                    "This can't be undone."
                              : "Move to the Trash:" + names;
  std::string title = "Delete " + describe(s) + "?";
  if (ask(title, msg, {p->remote ? "Delete" : "Move to Trash", "Cancel"}, 0) != 0) return;

  if (!p->remote) {
    std::vector<std::string> hard;
    for (const Source &x : s) {
      std::string err;
      if (!move_to_trash(x.path, err)) hard.push_back(x.path);
    }
    if (!hard.empty()) {
      if (ask("No Trash here", plural(hard.size(), "item", "items") +
                                   " can't be moved to the Trash (different disk). Delete permanently?",
              {"Delete permanently", "Cancel"}, 0) == 0) {
        for (const std::string &h : hard) {
          Result st = local_remove(h, nullptr);
          if (!st.ok()) { report_error("Can't delete", st.error); break; }
        }
      }
    }
    log_msg("Moved " + describe(s) + " to the Trash");
    p->refresh();
    return;
  }
  auto conn = app.remote;
  auto st = std::make_shared<Result>();
  auto files = std::make_shared<std::atomic<int>>(0);
  p->status->copy_label("Deleting\xE2\x80\xA6");
  p->status->redraw();
  app.ops_lane.post(
      [=](Http &h) {
        for (const Source &x : s) {
          if (x.entry.kind == Entry::BUCKET) *st = conn->remove_bucket(h, x.path);
          else if (x.entry.is_dir()) *st = conn->remove_tree(h, x.path, [=](int n) { (void)n; ++*files; }, nullptr);
          else { *st = conn->remove_file(h, x.path); if (st->not_found) *st = Result(); ++*files; }
          if (!st->ok()) { st->error = x.entry.name + ": " + st->error; return; }
        }
      },
      [=] {
        if (!st->ok()) report_error("Can't delete", st->error);
        else log_msg("Deleted " + describe(s) + " from " + app.site.root_label());
        if (app.remote == conn) p->refresh();
      });
}

static std::string remote_uri(const std::string &path) {
  return (app.site.type == Site::S3 ? "s3://" : "az://") + path;
}

static void action_copy_path(Pane *p, bool url) {
  std::vector<int> t = p->targets();
  std::vector<std::string> out;
  if (t.empty()) out.push_back(p->remote ? remote_uri(p->path) : p->path);
  for (int i : t) {
    std::string full = p->child(p->entry(i)->name);
    if (!p->remote) out.push_back(url ? "file://" + util::url_encode(full, true) : full);
    else out.push_back(url ? app.remote->object_url(full) : remote_uri(full));
  }
  std::string s;
  for (auto &x : out) s += (s.empty() ? "" : "\n") + x;
  copy_text(s);
  log_msg("Copied " + (out.size() == 1 ? out[0] : plural(out.size(), "path", "paths")));
}

static void action_share(Pane *p, long secs, const char *label) {
  if (!p->remote || !app.remote) return;
  std::vector<int> t = p->targets();
  std::string s;
  for (int i : t) {
    const Entry *e = p->entry(i);
    if (e->is_dir()) continue;
    std::string url;
    Result st = app.remote->share_link(p->child(e->name), secs, url);
    if (!st.ok()) { report_error("Can't make a link", st.error); return; }
    s += (s.empty() ? "" : "\n") + url;
  }
  if (s.empty()) { report_error("Share link", "Select one or more files (links work for files, not folders)."); return; }
  copy_text(s);
  log_msg(std::string("Copied a share link valid for ") + label);
}

// ---------------------------------------------------------------- connect

static void connect_site(const std::string &id) {
  Site *found = sites::find(id);
  if (!found) return;
  Site s = *found;
  if (!sites::apply_session_secret(s)) {
    std::string secret;
    std::string what = s.type == Site::S3 ? "secret access key" : "account key or SAS token";
    if (!ask_text("Connect to " + s.root_label(), "Enter the " + what + ".\nIt's kept in memory until you quit.", secret,
                  "Connect", false, true))
      return;
    sites::set_session_secret(s.id, util::trim(secret));
    sites::apply_session_secret(s);
  }
  app.site = s;
  app.remote = std::shared_ptr<Remote>(make_remote(s).release());
  app.session++;
  Pane *r = app.panes[1];
  r->back.clear();
  r->fwd.clear();
  r->loaded = false;
  Fl_Preferences lp(app.prefs, "last_path");
  char *last = nullptr;
  lp.get(s.id.c_str(), last, s.start_path.c_str());
  std::string start = last ? last : "";
  free(last);
  app.prefs->set("last_site", s.id.c_str());
  log_msg("Connected to " + s.root_label() + " (" + s.type_name() + ")");
  update_title();
  r->path = "\x01";  // force a fresh listing
  r->go(start, false);
  r->focus_list();
  build_menubar();
}

static void disconnect() {
  if (!app.remote) return;
  log_msg("Disconnected from " + app.site.root_label());
  app.remote.reset();
  app.session++;
  app.site = Site();
  Pane *r = app.panes[1];
  r->back.clear();
  r->fwd.clear();
  r->go("", false);
  update_title();
  build_menubar();
}

static void open_site_manager() {
  std::string id = sites::manager(*app.prefs, app.remote ? app.site.id : "");
  build_menubar();
  if (!id.empty()) connect_site(id);
  else if (app.remote) app.panes[1]->update_chrome();
}

void show_site_menu() {
  std::vector<Fl_Menu_Item> m;
  std::vector<std::string> labels;  // keep strings alive
  auto &all = sites::all();
  labels.reserve(all.size());
  for (size_t i = 0; i < all.size(); i++) {
    labels.push_back(all[i].root_label() + "    " + all[i].type_name());
    int flags = FL_MENU_RADIO | (app.remote && app.site.id == all[i].id ? FL_MENU_VALUE : 0);
    if (i + 1 == all.size()) flags |= FL_MENU_DIVIDER;
    Fl_Menu_Item it = {labels.back().c_str(), 0, nullptr, (void *)(intptr_t)(A_CONNECT_SITE + i), flags, 0, 0, 0, 0};
    it.labelsize_ = font_size;
    m.push_back(it);
  }
  Fl_Menu_Item sm = {"Site Manager\xE2\x80\xA6", 0, nullptr, (void *)(intptr_t)A_SITES, 0, 0, 0, 0, 0};
  sm.labelsize_ = font_size;
  m.push_back(sm);
  if (app.remote) {
    Fl_Menu_Item d = {"Disconnect", 0, nullptr, (void *)(intptr_t)A_DISCONNECT, 0, 0, 0, 0, 0};
    d.labelsize_ = font_size;
    m.push_back(d);
  }
  m.push_back(Fl_Menu_Item());
  Button *b = app.panes[1]->site_btn;
  app.popup->menu(m.data());
  app.popup->position(b->x(), b->y() + b->h());
  const Fl_Menu_Item *p = app.popup->popup();
  if (!p) return;
  int a = (int)(intptr_t)p->user_data();
  if (a >= A_CONNECT_SITE) {
    size_t i = a - A_CONNECT_SITE;
    if (i < all.size()) connect_site(all[i].id);
  } else {
    do_action(a);
  }
}

// ---------------------------------------------------------------- context menu

void show_pane_menu(Pane *p) {
  std::vector<int> t = p->targets();
  bool has = !t.empty();
  bool one = t.size() == 1;
  bool connected = app.remote != nullptr;
  bool any_file = false, any_dir = false, bucket = false;
  for (int i : t) {
    const Entry *e = p->entry(i);
    if (e->is_dir()) any_dir = true; else any_file = true;
    if (e->kind == Entry::BUCKET) bucket = true;
  }
  bool can_transfer = has && connected && other(p)->loaded && (p->remote || !app.panes[1]->path.empty() || bucket);
  std::string xfer = p->remote ? "Download" : "Upload";
  if (has && one) xfer += " \"" + p->entry(t[0])->name + "\"";
  else if (has) xfer += " " + plural(t.size(), "item", "items");
  if (xfer.size() > 60) xfer = xfer.substr(0, 57) + "\xE2\x80\xA6\"";
  std::string open = one && p->entry(t[0])->is_dir() ? "Open folder" : (p->remote ? "Open (download and view)" : "Open");

  std::vector<Fl_Menu_Item> m;
  auto add = [&](const char *label, int a, int sc, bool on, int flags = 0) {
    Fl_Menu_Item it = {label, sc, nullptr, (void *)(intptr_t)a, flags | (on ? 0 : FL_MENU_INACTIVE), 0, 0, 0, 0};
    it.labelsize_ = font_size;
    m.push_back(it);
  };
  add(xfer.c_str(), A_TRANSFER, FL_Enter, can_transfer);
  add(open.c_str(), A_OPEN, FL_SHIFT + FL_Enter, has, FL_MENU_DIVIDER);
  add("Rename\xE2\x80\xA6", A_RENAME, FL_F + 2, one && !bucket && (!p->remote || connected));
  add(p->remote && p->path.empty() ? (app.site.type == Site::S3 ? "New bucket\xE2\x80\xA6" : "New container\xE2\x80\xA6")
                                   : "New folder\xE2\x80\xA6",
      A_MKDIR, FL_F + 7, !p->remote || connected);
  add(p->remote ? "Delete\xE2\x80\xA6" : "Move to Trash\xE2\x80\xA6", A_DELETE, FL_Delete, has, FL_MENU_DIVIDER);
  add(p->remote ? "Copy path (s3:// / az://)" : "Copy path", A_COPY_PATH, FL_CTRL + FL_SHIFT + 'c', true);
  if (p->remote) {
    add("Copy URL", A_COPY_URL, 0, connected && has);
    bool can_link = connected && any_file && !bucket;
    add("Copy share link", 0, 0, can_link, FL_SUBMENU);
    add("Valid for 1 hour", A_LINK_1H, 0, can_link);
    add("Valid for 1 day", A_LINK_1D, 0, can_link);
    add("Valid for 7 days", A_LINK_7D, 0, can_link);
    m.push_back(Fl_Menu_Item());
    m.back().flags = 0;
  }
  m.back().flags |= FL_MENU_DIVIDER;
  add("Select all", A_SELECT_ALL, FL_CTRL + 'a', true);
  add("Refresh", A_REFRESH, FL_F + 5, !p->remote || connected);
  m.push_back(Fl_Menu_Item());
  (void)any_dir;
  app.popup->menu(m.data());
  app.popup->position(Fl::event_x(), Fl::event_y());
  const Fl_Menu_Item *pick = app.popup->popup();
  if (pick && pick->user_data()) do_action((int)(intptr_t)pick->user_data());
}

// ---------------------------------------------------------------- menu bar

static void menu_cb(Fl_Widget *, void *d) { do_action((int)(intptr_t)d); }

static void build_menubar() {
  Fl_Menu_Bar *mb = app.menubar;
  mb->clear();
  auto add = [&](const char *path, int sc, int a, int flags = 0) {
    int i = mb->add(path, sc, menu_cb, (void *)(intptr_t)a, flags);
    Fl_Menu_Item *it = (Fl_Menu_Item *)&mb->menu()[i];
    it->labelsize(font_size);
    return i;
  };
  add("&File/Site Manager\xE2\x80\xA6", FL_CTRL + 's', A_SITES);
  auto &all = sites::all();
  for (size_t i = 0; i < all.size() && i < 30; i++) {
    std::string label = "File/Connect to/" + all[i].root_label();
    std::string esc;
    for (char c : label.substr(16)) { if (c == '/' || c == '\\' || c == '&' || c == '_') esc += '\\'; esc += c; }
    add(("File/Connect to/" + esc).c_str(), 0, A_CONNECT_SITE + (int)i,
        FL_MENU_RADIO | (app.remote && app.site.id == all[i].id ? FL_MENU_VALUE : 0));
  }
  if (all.empty()) add("File/Connect to/(no sites yet)", 0, A_NONE, FL_MENU_INACTIVE);
  add("File/Disconnect", 0, A_DISCONNECT, (app.remote ? 0 : FL_MENU_INACTIVE) | FL_MENU_DIVIDER);
  add("File/Quit", FL_CTRL + 'q', A_QUIT);

  add("&Edit/Transfer to other side", FL_Enter, A_TRANSFER);
  add("Edit/Open", FL_SHIFT + FL_Enter, A_OPEN, FL_MENU_DIVIDER);
  add("Edit/Rename\xE2\x80\xA6", FL_F + 2, A_RENAME);
  add("Edit/New folder\xE2\x80\xA6", FL_F + 7, A_MKDIR);
  add("Edit/Delete\xE2\x80\xA6", FL_Delete, A_DELETE, FL_MENU_DIVIDER);
  add("Edit/Copy path", FL_CTRL + FL_SHIFT + 'c', A_COPY_PATH);
  add("Edit/Copy share link/Valid for 1 hour", 0, A_LINK_1H);
  add("Edit/Copy share link/Valid for 1 day", 0, A_LINK_1D);
  add("Edit/Copy share link/Valid for 7 days", 0, A_LINK_7D);
  add("Edit/Select all", FL_CTRL + 'a', A_SELECT_ALL);

  add("&Go/Back", FL_ALT + FL_Left, A_BACK);
  add("Go/Forward", FL_ALT + FL_Right, A_FORWARD);
  add("Go/Parent folder", FL_ALT + FL_Up, A_UP);
  add("Go/Home", FL_ALT + FL_Home, A_HOME, FL_MENU_DIVIDER);
  add("Go/Type a path\xE2\x80\xA6", FL_CTRL + 'l', A_EDIT_PATH);
  add("Go/Filter", FL_CTRL + 'f', A_FILTER);
  add("Go/Switch side", FL_CTRL + FL_Tab, A_SWITCH);

  add("&View/Refresh", FL_F + 5, A_REFRESH);
  add("View/Show hidden files", FL_CTRL + 'h', A_HIDDEN, FL_MENU_TOGGLE | (app.show_hidden ? FL_MENU_VALUE : 0) |
                                                         FL_MENU_DIVIDER);
  for (int i = 0; i < kThemeCount; i++)
    add((std::string("View/Theme/") + kThemes[i].name).c_str(), 0, A_THEME0 + i,
        FL_MENU_RADIO | (theme_index == i ? FL_MENU_VALUE : 0));
  add("View/Bigger text", FL_CTRL + '=', A_BIGGER);
  add("View/Smaller text", FL_CTRL + '-', A_SMALLER);
  add("View/Normal size", FL_CTRL + '0', A_RESET_SIZE, FL_MENU_DIVIDER);
  add("View/Transfer queue", 0, A_SHOW_QUEUE);
  add("View/Log", 0, A_SHOW_LOG);

  add("&Transfer/Pause or resume", FL_CTRL + 'p', A_PAUSE);
  add("Transfer/Retry failed", 0, A_RETRY);
  add("Transfer/Clear finished", 0, A_CLEAR);
  add("Transfer/Cancel all", 0, A_CANCEL_ALL, FL_MENU_DIVIDER);
  const int ws[] = {1, 2, 3, 4, 6};
  const int wa[] = {A_WORKERS1, A_WORKERS2, A_WORKERS3, A_WORKERS4, A_WORKERS6};
  for (int i = 0; i < 5; i++)
    add(("Transfer/At the same time/" + std::to_string(ws[i]) + (ws[i] == 1 ? " file" : " files")).c_str(), 0, wa[i],
        FL_MENU_RADIO | (app.queue.workers() == ws[i] ? FL_MENU_VALUE : 0));
  add("Transfer/If a file exists/Ask", 0, A_EXISTS_ASK, FL_MENU_RADIO | (app.exists_policy == 0 ? FL_MENU_VALUE : 0));
  add("Transfer/If a file exists/Overwrite", 0, A_EXISTS_OVERWRITE,
      FL_MENU_RADIO | (app.exists_policy == 1 ? FL_MENU_VALUE : 0));
  add("Transfer/If a file exists/Skip", 0, A_EXISTS_SKIP, FL_MENU_RADIO | (app.exists_policy == 2 ? FL_MENU_VALUE : 0));

  add("&Help/Keyboard shortcuts", FL_F + 1, A_KEYS);
  add("Help/About " APP_NAME, 0, A_ABOUT);
  // Submenu titles too.
  for (int i = 0; i < mb->size(); i++) ((Fl_Menu_Item *)&mb->menu()[i])->labelsize(font_size);
  mb->redraw();
}

// ---------------------------------------------------------------- theme

static Fl_Color menu_border = FL_GRAY;
static const Fl_Boxtype kMenuBox = (Fl_Boxtype)(FL_FREE_BOXTYPE + 4);
static const Fl_Boxtype kBarBox = (Fl_Boxtype)(FL_FREE_BOXTYPE + 5);
static void draw_menu_box(int x, int y, int w, int h, Fl_Color c) {
  fl_color(c);
  fl_rectf(x, y, w, h);
  fl_color(menu_border);
  fl_rect(x, y, w, h);
}
static void draw_bar_box(int x, int y, int w, int h, Fl_Color c) {
  fl_color(c);
  fl_rectf(x, y, w, h);
  fl_color(menu_border);
  fl_xyline(x, y + h - 1, x + w - 1);
}

static void style_menu(Fl_Menu_ *m, const Theme &t) {
  m->color(col(t.panel));
  m->textcolor(col(t.fg));
  m->selection_color(col(t.sel));
  m->textfont(FL_HELVETICA);
  m->textsize(font_size);
  m->down_box(FL_FLAT_BOX);
}

class MainWin : public Fl_Double_Window {
 public:
  MainWin(int w, int h) : Fl_Double_Window(w, h, APP_NAME) {}
  int handle(int e) override;
};

static void apply_theme() {
  const Theme &t = theme();
  Fl::background((t.panel >> 16) & 255, (t.panel >> 8) & 255, t.panel & 255);
  Fl::foreground((t.fg >> 16) & 255, (t.fg >> 8) & 255, t.fg & 255);
  Fl::background2((t.bg >> 16) & 255, (t.bg >> 8) & 255, t.bg & 255);
  Fl::set_color(FL_SELECTION_COLOR, col(t.sel));
  // Menu dividers are a 3D groove drawn with these; make them one soft line.
  Fl::set_color(FL_DARK3, col(mix(t.panel, t.fg, 0.18f)));
  Fl::set_color(FL_LIGHT3, col(t.panel));
  menu_border = col(t.line);
  style_menu(app.menubar, t);
  app.menubar->box(kBarBox);
  style_menu(app.popup, t);
  app.popup->box(kMenuBox);
  // Tooltips
  Fl_Tooltip::color(col(t.panel));
  Fl_Tooltip::textcolor(col(t.fg));
  Fl_Tooltip::size(font_size - 1);
  app.win->color(col(t.line));
  for (Pane *p : app.panes) p->restyle();
  app.panel->restyle();
  app.win->redraw();
}

static void relayout() {
  // Font size changed: the menu bar keeps its height, everything else re-flows.
  int mh = std::max(kMenuH, font_size + 16);
  app.menubar->resize(0, 0, app.win->w(), mh);
  app.tile->resize(0, mh, app.win->w(), app.win->h() - mh);
  build_menubar();
  apply_theme();
}

// ---------------------------------------------------------------- dispatcher

static void show_keys() {
  info("Keyboard shortcuts",
       "Enter\tsend the selection to the other side (open a folder)\n"
       "Shift+Enter\topen a file with its app (remote: download and view)\n"
       "Tab\tswitch between the local and remote side\n"
       "Backspace\tparent folder        Alt+Left / Alt+Right   back / forward\n"
       "F2  rename      F5  refresh      F7  new folder      Delete  delete\n"
       "Ctrl+L\ttype a path or bucket name\n"
       "Ctrl+F\tfilter the list (Esc clears it)\n"
       "Ctrl+A\tselect all        Ctrl+click / Shift+click   pick several\n"
       "Insert\tselect and move down (or Ctrl+Space to toggle)\n"
       "Type letters\tjump to a name\n"
       "Ctrl+H\tshow hidden files\n"
       "Ctrl+S\tSite Manager        Ctrl+P   pause / resume transfers\n"
       "Ctrl+= / Ctrl+- / Ctrl+0\ttext size\n\n"
       "Drag files between the sides, or from your file manager onto the remote side.");
}

static void do_action(int a) {
  Pane *p = active_pane();
  if (a >= A_CONNECT_SITE) {
    size_t i = a - A_CONNECT_SITE;
    if (i < sites::all().size()) connect_site(sites::all()[i].id);
    return;
  }
  switch (a) {
    case A_SITES: open_site_manager(); break;
    case A_DISCONNECT: disconnect(); break;
    case A_QUIT: app.win->do_callback(); break;
    case A_TRANSFER: {
      // From the menu: like Enter, but folders are transferred too.
      if (p->list->cursor_on_parent() && p->list->selected().empty()) break;
      transfer_from(p);
      break;
    }
    case A_OPEN: action_open(p); break;
    case A_RENAME: action_rename(p); break;
    case A_MKDIR: action_mkdir(p); break;
    case A_DELETE: action_delete(p); break;
    case A_COPY_PATH: action_copy_path(p, false); break;
    case A_COPY_URL: action_copy_path(p, true); break;
    case A_LINK_1H: action_share(p, 3600, "1 hour"); break;
    case A_LINK_1D: action_share(p, 86400, "1 day"); break;
    case A_LINK_7D: action_share(p, 604800, "7 days"); break;
    case A_SELECT_ALL: p->list->select_all(); break;
    case A_REFRESH: p->refresh(); break;
    case A_HIDDEN:
      app.show_hidden = !app.show_hidden;
      app.prefs->set("show_hidden", app.show_hidden ? 1 : 0);
      app.panes[0]->refresh();
      build_menubar();
      break;
    case A_THEME0: case A_THEME1: case A_THEME2:
      theme_index = a - A_THEME0;
      app.prefs->set("theme", theme_index);
      apply_theme();
      build_menubar();
      break;
    case A_BIGGER: case A_SMALLER: case A_RESET_SIZE:
      font_size = a == A_RESET_SIZE ? kDefaultFont
                                    : std::max(kMinFont, std::min(kMaxFont, font_size + (a == A_BIGGER ? 1 : -1)));
      app.prefs->set("font_size", font_size);
      relayout();
      break;
    case A_PAUSE: app.queue.set_paused(!app.queue.paused()); break;
    case A_RETRY: app.queue.retry_failed(); break;
    case A_CLEAR: app.queue.clear_finished(); break;
    case A_CANCEL_ALL: app.queue.cancel_all(); break;
    case A_WORKERS1: case A_WORKERS2: case A_WORKERS3: case A_WORKERS4: case A_WORKERS6: {
      int n = a == A_WORKERS1 ? 1 : a == A_WORKERS2 ? 2 : a == A_WORKERS3 ? 3 : a == A_WORKERS4 ? 4 : 6;
      app.queue.set_workers(n);
      app.prefs->set("workers", n);
      build_menubar();
      break;
    }
    case A_EXISTS_ASK: case A_EXISTS_OVERWRITE: case A_EXISTS_SKIP:
      app.exists_policy = a - A_EXISTS_ASK;
      app.prefs->set("exists_policy", app.exists_policy);
      build_menubar();
      break;
    case A_BACK: p->go_back(); break;
    case A_FORWARD: p->go_forward(); break;
    case A_UP: p->up(); break;
    case A_HOME:
      if (p->remote) p->go(app.site.start_path);
      else p->go(home_dir());
      break;
    case A_EDIT_PATH:
      if (!p->remote || app.remote) p->bar->start_edit();
      break;
    case A_FILTER: p->filter->take_focus(); break;
    case A_SWITCH: app.panes[1 - app.active]->focus_list(); break;
    case A_SHOW_QUEUE: app.panel->show_tab(TransferPanel::QUEUE); break;
    case A_SHOW_LOG: app.panel->show_tab(TransferPanel::LOG); break;
    case A_KEYS: show_keys(); break;
    case A_ABOUT:
      info("About " APP_NAME,
           APP_NAME " " FLEX_VERSION "\n\nA two-pane file manager for Amazon S3 (and S3-compatible storage such as "
           "Wasabi, MinIO, Cloudflare R2) and Azure Blob Storage.\n\nBuilt with FLTK, libcurl, OpenSSL and libxml2.");
      break;
  }
}

int MainWin::handle(int e) {
  if (e == FL_SHORTCUT || e == FL_KEYBOARD) {
    // Escape must not close the window (FLTK's default).
    if (Fl::event_key() == FL_Escape) return 1;
  }
  return Fl_Double_Window::handle(e);
}

// ---------------------------------------------------------------- fonts / prefs

static void setup_fonts() {
  const char *sans = getenv("FLEX_FONT");
  const char *mono = getenv("FLEX_MONO");
  std::string s = sans && *sans ? sans : "Noto Sans";
  std::string m = mono && *mono ? mono : "DejaVu Sans Mono";
  static std::string names[8];
  names[0] = s; names[1] = s + " Bold"; names[2] = s + " Italic"; names[3] = s + " Bold Italic";
  names[4] = m; names[5] = m + " Bold"; names[6] = m + " Italic"; names[7] = m + " Bold Italic";
  Fl::set_font(FL_HELVETICA, names[0].c_str());
  Fl::set_font(FL_HELVETICA_BOLD, names[1].c_str());
  Fl::set_font(FL_HELVETICA_ITALIC, names[2].c_str());
  Fl::set_font(FL_HELVETICA_BOLD_ITALIC, names[3].c_str());
  Fl::set_font(FL_COURIER, names[4].c_str());
  Fl::set_font(FL_COURIER_BOLD, names[5].c_str());
  Fl::set_font(FL_COURIER_ITALIC, names[6].c_str());
  Fl::set_font(FL_COURIER_BOLD_ITALIC, names[7].c_str());
}

static void save_layout() {
  Fl_Preferences w(app.prefs, "window");
  w.set("x", app.win->x());
  w.set("y", app.win->y());
  w.set("w", app.win->w());
  w.set("h", app.win->h());
  w.set("split", app.panes[0]->w());
  w.set("panel_h", app.panel->h());
  w.set("maximized", app.win->maximize_active() ? 1 : 0);
  for (Pane *p : app.panes) {
    std::string k = p->remote ? "sort_remote" : "sort_local";
    w.set(k.c_str(), p->list->sort_col * 2 + (p->list->sort_desc ? 1 : 0));
  }
  app.prefs->flush();
}

static void close_cb(Fl_Widget *w, void *) {
  if (Fl::event() == FL_SHORTCUT && Fl::event_key() == FL_Escape) return;
  Queue::Totals t = app.queue.totals();
  if (t.active + t.queued > 0 &&
      ask("Quit while transferring?",
          plural(t.active + t.queued, "transfer is", "transfers are") + " still running or waiting. Quitting stops them; "
                                                                        "partly downloaded files are removed.",
          {"Quit", "Keep running"}, 0) != 0)
    return;
  save_layout();
  w->hide();
}

static void clean_open_cache() {
  // Files downloaded with "Open" live a day.
  std::string dir = local_cache_dir() + "/open";
  DIR *d = opendir(dir.c_str());
  if (!d) return;
  time_t cutoff = time(nullptr) - 86400;
  while (struct dirent *e = readdir(d)) {
    std::string n = e->d_name;
    if (n == "." || n == "..") continue;
    std::string full = dir + "/" + n;
    struct stat st;
    if (stat(full.c_str(), &st) == 0 && st.st_mtime < cutoff) local_remove(full, nullptr);
  }
  closedir(d);
}

// Live progress while something is running: panel and window title.
static void tick_cb(void *) {
    Queue::Totals t = app.queue.totals();
    if (t.active) app.panel->refresh();
    std::string title = APP_NAME;
    if (app.remote) title = app.site.root_label() + " \xE2\x80\x94 " APP_NAME;
    if (t.active + t.queued) {
      double pct = 0;
      int64_t total = 0, done = 0;
      for (auto &x : app.queue.items()) {
        if (x->state == Transfer::ACTIVE || x->state == Transfer::QUEUED) {
          if (x->size > 0) { total += x->size; done += x->done.load(); }
        }
      }
      if (total > 0) pct = 100.0 * done / total;
      char b[32];
      snprintf(b, sizeof b, "%d%% \xC2\xB7 ", (int)pct);
      title = b + title;
    }
    if (title != app.win->label()) app.win->copy_label(title.c_str());
  Fl::repeat_timeout(0.5, tick_cb);
}

#ifdef FLEX_SELFTEST
#include "../tests/selftest.inc"
#endif

// Used by "--sigv4-test" (tests/sigv4_test.py compares with botocore).
std::string s3_debug_sign(const Site &site, const std::string &method, const std::string &bucket,
                          const std::string &key, const std::vector<std::pair<std::string, std::string>> &q,
                          std::vector<std::pair<std::string, std::string>> &headers,
                          const std::string &payload_hash, time_t now);

static int sigv4_test(int argc, char **argv) {
  // --sigv4-test ENDPOINT REGION AK SK METHOD BUCKET KEY EPOCH [k=v ...]
  if (argc < 10) return 2;
  Site s;
  s.endpoint = argv[2];
  s.region = argv[3];
  s.access_key = argv[4];
  s.secret_key = argv[5];
  s.path_style = true;
  std::vector<std::pair<std::string, std::string>> q, h;
  for (int i = 10; i < argc; i++) {
    std::string kv = argv[i];
    size_t eq = kv.find('=');
    q.push_back({kv.substr(0, eq), eq == std::string::npos ? "" : kv.substr(eq + 1)});
  }
  std::string url = s3_debug_sign(s, argv[6], argv[7], argv[8], q, h,
                                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                                  (time_t)atoll(argv[9]));
  printf("URL %s\n", url.c_str());
  for (auto &kv : h) printf("H %s: %s\n", kv.first.c_str(), kv.second.c_str());
  return 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "--sigv4-test")) return sigv4_test(argc, argv);
  if (argc > 1 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v"))) {
    printf(APP_NAME " " FLEX_VERSION "\n");
    return 0;
  }
  if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
    printf("Usage: flexplorer [LOCAL_FOLDER]\n\nA two-pane file manager for S3 and Azure Blob Storage.\n");
    return 0;
  }
  signal(SIGCHLD, SIG_IGN);  // reap xdg-open children automatically
  signal(SIGPIPE, SIG_IGN);
  Http::global_init();
  Fl::lock();  // enables Fl::awake() from worker threads
  Fl::scheme("none");
  Fl::visible_focus(0);
  Fl::scrollbar_size(10);
  Fl::menu_linespacing(8);
  register_boxtypes();
  Fl::set_boxtype(kMenuBox, draw_menu_box, 1, 1, 2, 2);
  Fl::set_boxtype(kBarBox, draw_bar_box, 0, 0, 0, 1);
  fl_open_display();
  setup_fonts();

  static Fl_Preferences prefs(Fl_Preferences::USER_L, "flexplorer", "flexplorer");
  app.prefs = &prefs;
  int ti = 0, fsz = kDefaultFont, hidden = 0, workers = 3, policy = 0;
  prefs.get("theme", ti, 0);
  prefs.get("font_size", fsz, kDefaultFont);
  prefs.get("show_hidden", hidden, 0);
  prefs.get("workers", workers, 3);
  prefs.get("exists_policy", policy, 0);
  theme_index = std::max(0, std::min(kThemeCount - 1, ti));
  font_size = std::max(kMinFont, std::min(kMaxFont, fsz));
  app.show_hidden = hidden != 0;
  app.exists_policy = std::max(0, std::min(2, policy));
  app.queue.set_workers(workers);
  sites::load(prefs);

  Fl_Preferences wp(app.prefs, "window");
  int W, H, X, Y, split, panel_h, maxed, sort_l, sort_r;
  wp.get("w", W, 1280);
  wp.get("h", H, 800);
  wp.get("x", X, -1);
  wp.get("y", Y, -1);
  wp.get("split", split, W / 2);
  wp.get("panel_h", panel_h, 220);
  wp.get("maximized", maxed, 0);
  wp.get("sort_local", sort_l, 0);
  wp.get("sort_remote", sort_r, 0);
  W = std::max(W, 700);
  H = std::max(H, 480);

  int mh = std::max(kMenuH, font_size + 16);
  app.win = new MainWin(W, H);
  app.win->size_range(700, 480);
  app.menubar = new Fl_Menu_Bar(0, 0, W, mh);
  app.popup = new Fl_Menu_Button(0, 0, 0, 0);
  app.popup->hide();

  int th = H - mh;
  panel_h = std::max(row_h() * 3 + bar_h(), std::min(panel_h, th - 300));
  Fl_Tile *tile = new Fl_Tile(0, mh, W, th);
  app.tile = tile;
  int ph = th - panel_h;
  Fl_Tile *pt = new Fl_Tile(0, mh, W, ph);
  app.pane_tile = pt;
  split = std::max(300, std::min(split, W - 300));
  app.panes[0] = new Pane(0, mh, split, ph, false);
  app.panes[1] = new Pane(split, mh, W - split, ph, true);
  pt->end();
  pt->size_range(0, 300, 200);
  pt->size_range(1, 300, 200);
  app.panel = new TransferPanel(0, mh + ph, W, panel_h);
  tile->end();
  tile->size_range(0, 300, 200);
  tile->size_range(1, 300, row_h() * 2 + bar_h());
  tile->resizable(pt);
  app.win->end();
  app.win->resizable(tile);
  app.win->callback(close_cb);
  if (X >= 0 && Y >= 0) app.win->position(X, Y);

  app.panes[0]->list->sort_col = sort_l / 2;
  app.panes[0]->list->sort_desc = sort_l % 2;
  app.panes[1]->list->sort_col = sort_r / 2;
  app.panes[1]->list->sort_desc = sort_r % 2;
  app.panes[0]->list->active = true;

  // App icon
  static Fl_PNG_Image icon("flexplorer.png", kIconPng, (int)sizeof kIconPng);
  app.win->icon(&icon);
  app.win->xclass("flexplorer");

  app.queue.on_change = [] {
    app.panel->refresh();
  };
  app.queue.on_finished = [](const TransferPtr &t) {
    if (t->state == Transfer::FAILED) log_msg(t->name() + ": " + t->error, true);
    if (t->state == Transfer::DONE && t->open_when_done) xdg_open(t->local);
    if (t->open_when_done) return;
    // Refresh the side the file landed on, if it's showing that folder.
    if (t->dir == Transfer::DOWNLOAD) {
      Pane *l = app.panes[0];
      std::string dir = t->make_dir ? util::dirname_of(t->local) : util::dirname_of(t->local);
      if (util::starts_with(t->local, l->path + "/") && util::dirname_of(t->local).size() >= l->path.size())
        if (dir == l->path || util::starts_with(dir, l->path + "/")) schedule_refresh(l);
    } else if (app.remote && t->conn == app.remote) {
      Pane *r = app.panes[1];
      if (r->path.empty() || util::starts_with(t->remote, r->path + "/")) schedule_refresh(r);
    }
  };
  Fl::add_timeout(0.5, tick_cb);

  build_menubar();
  apply_theme();
  clean_open_cache();

#ifdef FLEX_SELFTEST
  selftest::start(argc, argv);
#endif

  app.win->show(argc > 1 && argv[1][0] == '-' ? argc : 1, argv);
  if (maxed) app.win->maximize();

  // Local side: the folder given on the command line, else the last one.
  std::string start;
  if (argc > 1 && argv[1][0] != '-') {
    char buf[PATH_MAX];
    if (realpath(argv[1], buf)) start = buf;
  }
  if (start.empty()) {
    char *lp = nullptr;
    prefs.get("local_path", lp, home_dir().c_str());
    start = lp ? lp : home_dir();
    free(lp);
  }
  Entry e;
  if (!local_exists(start, &e) || !e.is_dir()) start = home_dir();
  app.panes[0]->go(start, false);
  app.panes[1]->go("", false);
  app.panes[0]->focus_list();

  // Reconnect to the last site.
  char *last = nullptr;
  prefs.get("last_site", last, "");
  std::string last_id = last ? last : "";
  free(last);
#ifndef FLEX_SELFTEST
  if (!last_id.empty() && sites::find(last_id) && !sites::needs_secret(*sites::find(last_id))) {
    connect_site(last_id);
    app.panes[0]->focus_list();
  }
#endif
  app.panel->refresh();
  return Fl::run();
}
