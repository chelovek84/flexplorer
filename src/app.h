// app.h - the application's shared state and the pieces of the main window.
#pragma once

#include "backend.h"
#include "engine.h"
#include "ui.h"

#include <FL/Fl_Box.H>
#include <FL/Fl_Double_Window.H>
#include <FL/Fl_Menu_Bar.H>
#include <FL/Fl_Menu_Button.H>
#include <FL/Fl_Preferences.H>

#include <memory>
#include <string>
#include <vector>

#ifndef FLEX_VERSION
#define FLEX_VERSION "dev"
#endif

#define APP_NAME "FLExplorer"

// ---------------------------------------------------------------- Pane

// One side of the window: local files (left) or the remote storage (right).
class Pane : public Fl_Group {
 public:
  Pane(int x, int y, int w, int h, bool remote);
  const bool remote;
  int index() const { return remote ? 1 : 0; }

  std::string path;  // local: absolute; remote: "" (root), "bucket", "bucket/dir"
  bool loaded = false;  // a listing of `path` is on screen
  std::vector<std::string> back, fwd;

  ui::FileList *list;
  ui::PathBar *bar;
  ui::Input *filter;
  ui::Button *b_back, *b_fwd, *b_up, *b_refresh, *b_mkdir;
  ui::Button *site_btn = nullptr;  // remote only
  Fl_Widget *title;  // "This computer" (local side)
  Fl_Box *status;

  void go(const std::string &p, bool push = true, const std::string &select = "");
  void refresh(bool keep_selection = true);
  void up();
  void go_back();
  void go_forward();
  void typed_path(const std::string &t);

  std::string child(const std::string &name) const;  // path of an entry in this folder
  const Entry *entry(int i) const;
  std::vector<int> targets() const;  // selected entries, or the one under the cursor
  bool at_root() const;               // remote: account root (no bucket)
  std::string label() const;          // "~/Run" or "Wasabi: bucket/dir"
  void update_status();
  void update_chrome();  // crumbs, title, buttons
  void show_message(const std::string &m, bool error = false);
  void focus_list();

  void resize(int x, int y, int w, int h) override;
  void draw() override;
  int handle(int e) override;
  void restyle();

 private:
  int gen_ = 0;  // ignores late results of an older listing
  void set_listing(const std::vector<Entry> &v, bool keep, const std::string &select);
  void layout();
};

// ---------------------------------------------------------------- transfer panel

class TransferList;

class TransferPanel : public Fl_Group {
 public:
  TransferPanel(int x, int y, int w, int h);
  enum Tab { QUEUE, FAILED, DONE, LOG };
  int tab = QUEUE;
  TransferList *list;
  ui::Button *b_pause, *b_retry, *b_clear, *b_cancel;
  void refresh();  // pull a new snapshot from the queue
  void resize(int x, int y, int w, int h) override;
  void draw() override;
  int handle(int e) override;
  void restyle();
  void show_tab(int t);

 private:
  struct TabHit { int x, w, tab; };
  std::vector<TabHit> tab_hits_;
  int counts_[4] = {0, 0, 0, 0};
  std::string summary_;
  void layout();
};

// ---------------------------------------------------------------- app

struct LogLine {
  time_t when;
  std::string text;
  bool error;
};

class MainWin;

struct App {
  Fl_Preferences *prefs = nullptr;
  Fl_Double_Window *win = nullptr;
  Fl_Menu_Bar *menubar = nullptr;
  Fl_Menu_Button *popup = nullptr;  // never shown; styles context menus
  Pane *panes[2] = {nullptr, nullptr};
  int active = 0;
  TransferPanel *panel = nullptr;
  Fl_Group *tile = nullptr, *pane_tile = nullptr;

  Queue queue;
  Lane list_lane;  // remote listings
  Lane ops_lane;   // deletes, renames, folder scans

  Site site;                       // connected site (with secrets filled in)
  std::shared_ptr<Remote> remote;  // null = not connected
  int session = 0;                 // bumps on every connect/disconnect

  bool show_hidden = false;
  int exists_policy = 0;  // 0 ask, 1 overwrite, 2 skip
  std::vector<LogLine> log;
};
extern App app;

void log_msg(const std::string &text, bool error = false);
void report_error(const std::string &title, const std::string &message);
void update_title();
void pane_activated(Pane *p);
void transfer_from(Pane *src, int into_entry = -1, const std::vector<int> *only = nullptr);
void drop_on(Pane *dst, const std::string &text, int entry);
void start_drag(Pane *src);
void show_pane_menu(Pane *p);
void show_site_menu();
void open_entry(Pane *p, int entry);  // Enter / double-click
void xdg_open(const std::string &target);
void schedule_refresh(Pane *p);
std::string local_cache_dir();
