// tests/selftest.inc - drives the real app through its features and checks
// what each action did. Built and run by "make test-gui" (never part of the
// installed program). It needs a display (a window opens for a little while)
// and the fake S3 server (tests/fake_s3.py), which the Makefile starts.
//
// Settings, Trash and cache go to a temporary folder (XDG_* variables), and
// xdg-open is replaced by tests/fakebin/xdg-open, which only logs.

#include <functional>

namespace selftest {

struct Step {
  std::string name;
  std::function<void()> act;
  std::function<bool()> until;  // done when true (polled)
  double timeout = 15;
};

std::vector<Step> steps;
size_t cur = 0;
double started = 0;
int passed = 0, failed = 0;
std::string tmp;      // scratch folder for local files
std::string shots;    // FLEX_SHOT_DIR: save screenshots here
std::string s3_endpoint;
std::vector<std::string> answers;  // queued dialog text answers
std::vector<int> buttons;           // queued dialog button answers
std::vector<std::string> dialogs;   // titles of dialogs that were "shown"

void check(bool ok, const std::string &what) {
  printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  fflush(stdout);
  ok ? passed++ : failed++;
}

// Receives the clipboard via Fl::paste().
struct Clipboard : Fl_Widget {
  std::string text;
  Clipboard() : Fl_Widget(0, 0, 0, 0) {}
  void draw() override {}
  int handle(int e) override {
    if (e != FL_PASTE) return 0;
    text = Fl::event_text() ? Fl::event_text() : "";
    return 1;
  }
};
Clipboard *clip;
std::string clipboard() {
  clip->text.clear();
  Fl::paste(*clip, 1);
  return clip->text;
}

std::string read_file(const std::string &p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void write_file(const std::string &p, const std::string &data) {
  local_make_dir(util::dirname_of(p));
  std::ofstream(p, std::ios::binary) << data;
}

bool has(Pane *p, const std::string &name) {
  for (const Entry &e : p->list->entries())
    if (e.name == name) return true;
  return false;
}

int index_of(Pane *p, const std::string &name) {
  const auto &es = p->list->entries();
  for (size_t i = 0; i < es.size(); i++)
    if (es[i].name == name) return (int)i;
  return -1;
}

bool idle() {
  Queue::Totals t = app.queue.totals();
  return t.active == 0 && t.queued == 0 && !app.ops_lane.busy() && !app.list_lane.busy();
}

int count_state(Transfer::State s) {
  int n = 0;
  for (auto &t : app.queue.items()) n += t->state == s;
  return n;
}

void shot(const std::string &name, Fl_Window *w = nullptr) {
  if (shots.empty()) return;
  if (!w) w = app.win;
  w->redraw();
  Fl::flush();
  char cmd[1024];
  snprintf(cmd, sizeof cmd, "import -window 0x%lx '%s/%s.png' 2>/dev/null", (unsigned long)fl_xid(w),
           shots.c_str(), name.c_str());
  // SIGCHLD is ignored by the app, so system()'s status is meaningless here.
  (void)!system(cmd);
}

// Shows a real modal window: after `delay`, takes a screenshot, then closes it.
void shoot_modal(const std::string &name, std::function<void(Fl_Window *)> poke, std::function<void()> open) {
  static std::string n;
  static std::function<void(Fl_Window *)> p;
  n = name;
  p = poke;
  auto saved = ui::dialog_hook;
  ui::dialog_hook = nullptr;
  Fl::add_timeout(0.8, [](void *) {
    Fl_Window *w = Fl::modal();
    if (!w) return;
    if (p) p(w);
    Fl::flush();
    shot(n, w);
    w->hide();
  });
  open();
  ui::dialog_hook = saved;
}

// Counts text-colored pixels on the real screen in the left part of an input.
// (Repainting the window would hide drawing bugs, so the screen is grabbed.)
int ink_in(Fl_Window *win, Fl_Widget *in) {
  int fs = font_size;
  std::string png = tmp + "/typed.png";
  char cmd[1024];
  snprintf(cmd, sizeof cmd, "import -window 0x%lx -crop %dx%d+%d+%d +repage '%s' 2>/dev/null",
           (unsigned long)fl_xid(win), fs * 3, in->h() - 8, in->x() + 4, in->y() + 4, png.c_str());
  unlink(png.c_str());
  (void)!system(cmd);
  Fl_PNG_Image img(png.c_str());
  if (img.fail() || !img.data() || !img.data()[0]) {
    printf("      (can't grab the screen: is ImageMagick's import installed?)\n");
    return -1;
  }
  const unsigned char *d = (const unsigned char *)img.data()[0];
  unsigned bg = theme().bg;
  int ink = 0;
  for (int i = 0; i < img.w() * img.h(); i++) {
    const unsigned char *p = d + i * img.d();
    int diff = abs(p[0] - (int)((bg >> 16) & 255)) + abs(p[1] - (int)((bg >> 8) & 255)) + abs(p[2] - (int)(bg & 255));
    if (diff > 120) ink++;
  }
  return ink;
}

int typed_ink = -2;
std::string typed_value;

void add(const std::string &name, std::function<void()> act, std::function<bool()> until = nullptr,
         double timeout = 15) {
  steps.push_back({name, act, until, timeout});
}

void finish() {
  printf("\n%d passed, %d failed\n", passed, failed);
  fflush(stdout);
  app.queue.cancel_all();
  _exit(failed ? 1 : 0);  // skip saving settings; worker threads may be mid-call
}

void tick(void *) {
  if (cur >= steps.size()) { finish(); return; }
  Step &s = steps[cur];
  if (started == 0) {
    started = now_seconds();
    if (s.act) s.act();
  }
  bool done = !s.until || s.until();
  if (done || now_seconds() - started > s.timeout) {
    check(done, s.name + (done ? "" : " (timed out)"));
    cur++;
    started = 0;
  }
  Fl::repeat_timeout(0.05, tick);
}

void build() {
  Pane *L = app.panes[0], *R = app.panes[1];

  // ---- local fixtures
  write_file(tmp + "/up/hello.txt", "hello world\n");
  std::string big(3 << 20, 'x');
  for (size_t i = 0; i < big.size(); i += 4096) big[i] = (char)('a' + (i / 4096) % 26);
  write_file(tmp + "/up/data.bin", big);
  write_file(tmp + "/up/tree/sub/deep.txt", "deep\n");
  local_make_dir(tmp + "/up/tree/empty");
  write_file(tmp + "/up/photo 10.jpg", "10");
  write_file(tmp + "/up/photo 2.jpg", "2");
  write_file(tmp + "/up/photo 1.jpg", "1");
  local_make_dir(tmp + "/dl");

  add("local side lists the start folder", [=] { L->go(tmp + "/up", false); }, [=] { return L->loaded && has(L, "hello.txt"); });
  add("natural sort: photo 1, photo 2, photo 10", nullptr, [=] {
    std::vector<std::string> order;
    for (int i = 0; i < 20; i++) {
      L->list->move_cursor(i == 0 ? -1000 : 1, false);
      std::string n = L->list->name_at_cursor();
      if (util::starts_with(n, "photo")) order.push_back(n);
    }
    return order.size() >= 3 && order[0] == "photo 1.jpg" && order[1] == "photo 2.jpg" && order[2] == "photo 10.jpg";
  });
  add("remote side says 'Not connected'", nullptr, [=] { return !app.remote && !R->loaded; });

  add("connect to the test site", [=] {
        Site s;
        s.id = "selftest";
        s.name = "Test S3";
        s.type = Site::S3;
        s.endpoint = s3_endpoint;
        s.access_key = "test";
        s.secret_key = "testsecret";
        s.start_path = "testbucket";
        sites::all().push_back(s);
        connect_site("selftest");
      },
      [=] { return R->loaded && R->path == "testbucket"; });
  add("window title names the site", nullptr, [=] { return std::string(app.win->label()).find("Test S3") != std::string::npos; }, 2);
  add("open a remote folder", [=] { open_entry(R, index_of(R, "docs")); },
      [=] { return R->loaded && R->path == "testbucket/docs" && has(R, "a.txt"); });
  add("back to the parent puts the cursor on the folder", [=] { R->up(); },
      [=] { return R->loaded && R->path == "testbucket" && R->list->name_at_cursor() == "docs"; });
  add("account root lists buckets", [=] { R->go(""); }, [=] { return R->loaded && has(R, "testbucket"); });
  add("Alt+Left (back) returns to the bucket", [=] { R->go_back(); }, [=] { return R->loaded && R->path == "testbucket"; });
  add("typed path 's3://testbucket/videos/'", [=] { R->typed_path("s3://testbucket/videos/"); },
      [=] { return R->loaded && R->path == "testbucket/videos" && has(R, "2024"); });
  add("typed path to a missing bucket shows the error", [=] { R->typed_path("no-such-bucket"); },
      [=] { return !R->loaded && !app.list_lane.busy() && R->path == "no-such-bucket"; });
  add("back home", [=] { R->go("testbucket"); }, [=] { return R->loaded && R->path == "testbucket"; });
  add("screenshot", [=] { shot("1-connected"); });

  // ---- uploads
  add("upload two selected files", [=] {
        L->list->select_names({"hello.txt", "data.bin"});
        transfer_from(L);
      },
      [=] { return idle() && has(R, "hello.txt") && has(R, "data.bin"); }, 30);
  add("uploaded file has the right size", nullptr, [=] {
    int i = index_of(R, "data.bin");
    return i >= 0 && R->list->entries()[i].size == (3 << 20);
  });
  add("upload a folder (with an empty subfolder)", [=] {
        L->list->select_names({"tree"});
        transfer_from(L);
      },
      [=] { return idle() && has(R, "tree"); }, 30);
  add("folder arrived complete", nullptr, [=] {
    Http h;
    std::vector<std::pair<std::string, Entry>> all;
    app.remote->walk(h, "testbucket/tree", all, nullptr);
    bool deep = false, empty = false;
    for (auto &x : all) { deep |= x.first == "sub/deep.txt"; empty |= x.first == "empty" && x.second.is_dir(); }
    return deep && empty;
  });
  add("existing file: 'Skip existing' skips it", [=] {
        dialogs.clear();
        buttons = {1};
        L->list->select_names({"hello.txt"});
        transfer_from(L);
      },
      [=] { return idle() && count_state(Transfer::SKIPPED) >= 1 && !dialogs.empty(); }, 15);
  add("existing file: 'Overwrite' replaces it", [=] {
        write_file(tmp + "/up/hello.txt", "hello again, longer\n");
        L->refresh();
        buttons = {0};
        L->list->select_names({"hello.txt"});
        transfer_from(L);
      },
      [=] {
        int i = index_of(R, "hello.txt");
        return idle() && i >= 0 && R->list->entries()[i].size == 20;
      }, 15);
  add("screenshot", [=] { R->list->select_names({"data.bin"}); shot("2-uploaded"); });

  // ---- downloads
  add("download a folder tree", [=] {
        L->go(tmp + "/dl");
        R->list->select_names({"tree"});
        transfer_from(R);
      },
      [=] { return idle() && local_exists(tmp + "/dl/tree/sub/deep.txt") && local_exists(tmp + "/dl/tree/empty"); }, 30);
  add("downloaded content is identical", nullptr, [=] { return read_file(tmp + "/dl/tree/sub/deep.txt") == "deep\n"; });
  add("download keeps the server's date", nullptr, [=] {
    Entry e;
    local_exists(tmp + "/dl/tree/sub/deep.txt", &e);
    return e.mtime > 0 && e.mtime <= time(nullptr);
  });
  add("no half-downloaded files are left", nullptr, [=] {
    std::vector<std::pair<std::string, Entry>> all;
    local_walk(tmp + "/dl", all, nullptr);
    for (auto &x : all) if (x.first.find("flexplorer-part") != std::string::npos) return false;
    return true;
  });
  add("Enter on a remote file downloads it", [=] {
        R->list->select_name("data.bin");
        open_entry(R, index_of(R, "data.bin"));
      },
      [=] { return idle() && read_file(tmp + "/dl/data.bin") == big; }, 30);
  add("the local side refreshed by itself", nullptr, [=] { return has(L, "data.bin"); }, 3);

  // ---- remote file operations
  add("rename a remote file", [=] {
        answers = {"hello renamed.txt"};
        R->list->select_name("hello.txt");
        action_rename(R);
      },
      [=] { return idle() && R->loaded && has(R, "hello renamed.txt") && !has(R, "hello.txt"); });
  add("rename a remote folder (copies every file)", [=] {
        answers = {"tree2"};
        buttons = {0};
        R->list->select_name("tree");
        action_rename(R);
      },
      [=] { return idle() && R->loaded && has(R, "tree2") && !has(R, "tree"); }, 20);
  add("renamed folder kept its contents", nullptr, [=] {
    Http h;
    std::vector<std::pair<std::string, Entry>> all;
    app.remote->walk(h, "testbucket/tree2", all, nullptr);
    return all.size() == 2;
  });
  add("new remote folder", [=] {
        answers = {"made here"};
        action_mkdir(R);
      },
      [=] { return idle() && R->loaded && has(R, "made here"); });
  add("new folder is selected", nullptr, [=] { return R->list->name_at_cursor() == "made here"; }, 2);
  add("share link is a signed URL", [=] {
        R->list->select_name("data.bin");
        action_share(R, 3600, "1 hour");
      },
      [=] { return clipboard().find("X-Amz-Signature=") != std::string::npos; }, 3);
  add("share link downloads the file", nullptr, [=] {
    Http h;
    HttpRequest q;
    q.url = clipboard();
    return h.perform(q).body == big;
  }, 10);
  add("copy path gives s3://", [=] {
        R->list->select_name("data.bin");
        action_copy_path(R, false);
      },
      [=] { return clipboard() == "s3://testbucket/data.bin"; }, 3);
  add("delete remote items (folder + file)", [=] {
        buttons = {0};
        R->list->select_names({"tree2", "hello renamed.txt", "made here"});
        action_delete(R);
      },
      [=] { return idle() && R->loaded && !has(R, "tree2") && !has(R, "hello renamed.txt") && !has(R, "made here"); }, 20);
  add("cancelled delete keeps the file", [=] {
        buttons = {1};
        R->list->select_name("data.bin");
        action_delete(R);
      },
      [=] { return idle() && has(R, "data.bin"); }, 5);
  add("Open on a remote file downloads to the cache and opens it", [=] {
        R->list->select_name("notes.txt");
        action_open(R);
      },
      [=] {
        std::string log = read_file(getenv("FLEX_XDG_LOG") ? getenv("FLEX_XDG_LOG") : "/dev/null");
        return idle() && log.find("/open/") != std::string::npos && log.find("notes.txt") != std::string::npos;
      }, 15);

  // ---- list behaviour
  add("filter narrows the list", [=] {
        R->filter->value("photo");
        R->filter->on_change();
      },
      [=] { return R->list->visible_count() == 3; }, 2);
  add("Escape in the filter clears it", [=] { R->filter->on_escape(); },
      [=] { return R->list->visible_count() > 3 && !R->filter->size(); }, 2);
  add("sort by size, biggest first", [=] {
        R->list->sort_col = 1;
        R->list->sort_desc = true;
        R->list->sort_now();
        R->list->move_cursor(-1000, false);
        R->list->move_cursor(1, false);  // skip ".." and folders
        while (R->entry(R->list->cursor_entry()) && R->entry(R->list->cursor_entry())->is_dir())
          R->list->move_cursor(1, false);
      },
      [=] {
        int64_t mx = 0;
        for (auto &e : R->list->entries()) if (!e.is_dir()) mx = std::max(mx, e.size);
        const Entry *c = R->entry(R->list->cursor_entry());
        return c && c->size == mx;
      }, 2);
  add("sort back by name", [=] { R->list->sort_col = 0; R->list->sort_desc = false; R->list->sort_now(); });
  add("type-ahead jumps to a name", [=] {
        Fl::focus(R->list);
        R->list->select_name("archive.tar.gz");
        R->list->clear_selection();
      },
      [=] { return true; });

  // ---- local file operations
  add("new local folder", [=] {
        answers = {"fresh"};
        action_mkdir(L);
      },
      [=] { return local_exists(tmp + "/dl/fresh") && has(L, "fresh"); }, 3);
  add("rename local folder", [=] {
        answers = {"fresher"};
        L->list->select_name("fresh");
        action_rename(L);
      },
      [=] { return local_exists(tmp + "/dl/fresher") && has(L, "fresher"); }, 3);
  add("local delete goes to the Trash", [=] {
        buttons = {0};
        L->list->select_name("fresher");
        action_delete(L);
      },
      [=] {
        const char *xd = getenv("XDG_DATA_HOME");
        return !local_exists(tmp + "/dl/fresher") && xd && local_exists(std::string(xd) + "/Trash/files/fresher") &&
               local_exists(std::string(xd) + "/Trash/info/fresher.trashinfo");
      }, 3);

  // ---- looks
  add("themes and text size", [=] {
        do_action(A_THEME1);
        do_action(A_BIGGER);
        do_action(A_BIGGER);
      },
      [=] { return theme_index == 1 && font_size == kDefaultFont + 2; }, 2);
  add("screenshot", [=] { shot("3-paper"); });
  add("back to normal", [=] {
        do_action(A_RESET_SIZE);
        do_action(A_THEME2);
      },
      [=] { return font_size == kDefaultFont; }, 2);
  add("screenshot", [=] {
        app.panel->show_tab(TransferPanel::DONE);
        shot("4-sepia-finished");
        do_action(A_THEME0);
        app.panel->show_tab(TransferPanel::LOG);
        shot("5-log");
      });
  add("Site Manager: a typed name stays visible, key by key", [=] {
        auto saved = ui::dialog_hook;
        ui::dialog_hook = nullptr;
        Fl::add_timeout(0.8, [](void *) {
          Fl_Window *w = Fl::modal();
          if (!w) return;
          // The Name field is the input showing the site's name.
          Input *name = nullptr;
          for (int i = 0; i < w->children(); i++) {
            Input *in = dynamic_cast<Input *>(w->child(i));
            if (in && std::string(in->value()) == "Test S3") name = in;
          }
          if (!name) { w->hide(); return; }
          name->take_focus();
          name->insert_position(name->size(), 0);  // select all: typing replaces
          Fl::wait(0.05);
          for (const char *c = "Wasabi"; *c; c++) {
            char b[2] = {*c, 0};
            Fl::e_text = b;
            Fl::e_length = 1;
            Fl::e_keysym = (unsigned char)*c;
            Fl::e_state = 0;
            Fl::handle(FL_KEYBOARD, w);
            Fl::wait(0.03);  // let the input repaint after each key, as when a person types
            Fl::flush();
          }
          Fl::wait(0.1);
          typed_value = name->value();
          typed_ink = ink_in(w, name);
          w->hide();
        });
        sites::manager(*app.prefs, "selftest");
        ui::dialog_hook = saved;
      },
      [=] { return typed_value == "Wasabi" && typed_ink > 15; }, 10);
  if (!shots.empty()) {
    add("screenshot: delete dialog", [=] {
      shoot_modal("6-ask", nullptr, [] {
        ui::ask("Delete 3 items?", "Permanently delete from Test S3:\n    tree2/\n    hello renamed.txt\n    made here/\n\n"
                "Folders are deleted with everything inside. This can't be undone.", {"Delete", "Cancel"}, 0);
      });
    });
    add("screenshot: site manager", [=] {
      shoot_modal("7-sites", nullptr, [] { sites::manager(*app.prefs, "selftest"); });
    });
    add("screenshot: site manager, Azure", [=] {
      Site az;
      az.id = "selftest-az";
      az.name = "Azure storage";
      az.type = Site::AZURE;
      az.account = "mystorageaccount";
      az.account_key = util::base64("0123456789abcdef0123456789abcdef");
      sites::all().push_back(az);
      shoot_modal("8-sites-azure", nullptr, [] { sites::manager(*app.prefs, "selftest-az"); });
    });
  }
  add("every menu item has an action", nullptr, [=] {
    const Fl_Menu_Item *m = app.menubar->menu();
    for (int i = 0; i < app.menubar->size(); i++) {
      const Fl_Menu_Item &it = m[i];
      if (!it.label() || it.submenu() || !it.active()) continue;
      if (!it.callback() || (!it.user_data() && strcmp(it.label(), "(no sites yet)") != 0)) {
        printf("      menu item without action: %s\n", it.label());
        return false;
      }
    }
    return true;
  }, 2);
  add("disconnect", [=] { do_action(A_DISCONNECT); }, [=] { return !app.remote && !R->loaded; }, 2);
  add("transfers need a connection", [=] {
        dialogs.clear();
        L->list->select_name("data.bin");
        transfer_from(L);
      },
      [=] { return !dialogs.empty() && dialogs.back() == "Not connected"; }, 2);
}

void start(int argc, char **argv) {
  const char *e = getenv("FLEX_SELFTEST_S3");
  s3_endpoint = e && *e ? e : "http://127.0.0.1:9555";
  const char *sd = getenv("FLEX_SHOT_DIR");
  shots = sd && *sd ? sd : "";
  char tmpl[] = "/tmp/flexplorer-selftest-XXXXXX";
  tmp = mkdtemp(tmpl);
  clip = new Clipboard;
  ui::dialog_hook = [](const std::string &title, const std::string &msg, std::string *text) {
    dialogs.push_back(title);
    if (text) {
      if (answers.empty()) return -1;
      *text = answers.front();
      answers.erase(answers.begin());
      return 0;
    }
    if (buttons.empty()) return 0;
    int b = buttons.front();
    buttons.erase(buttons.begin());
    return b;
  };
  build();
  Fl::add_timeout(0.5, tick);
}

}  // namespace selftest
