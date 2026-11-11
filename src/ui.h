// ui.h - themed widgets: icon buttons, inputs, the file list, the path bar,
// simple dialogs, and the vector icons they draw.
#pragma once

#include "backend.h"
#include "theme.h"

#include <FL/Enumerations.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Group.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Scrollbar.H>

#include <functional>
#include <string>
#include <vector>

namespace ui {

extern int theme_index;
extern int font_size;  // base UI text size in pixels (zoomable)
const Theme &theme();
Fl_Color col(unsigned rgb);
unsigned mix(unsigned a, unsigned b, float f);
int row_h();     // file list row height for the current font size
int bar_h();     // toolbar / path bar height

// Flat box with a 1px border in `line` color.
extern Fl_Boxtype BORDER_BOX;
// Rounded flat box (buttons, inputs).
extern Fl_Boxtype ROUND_BOX;
void register_boxtypes();

enum Icon {
  I_NONE, I_FOLDER, I_FILE, I_BUCKET, I_UP, I_BACK, I_FORWARD, I_REFRESH, I_HOME, I_CLOUD,
  I_COMPUTER, I_GEAR, I_PLUS, I_CLOSE, I_UPLOAD, I_DOWNLOAD, I_SEARCH, I_LINK, I_TRASH,
  I_CHEVRON, I_CHECK, I_ALERT, I_PLUG, I_EYE, I_RETRY, I_PARENT
};
void draw_icon(Icon ic, int x, int y, int size, Fl_Color c);
// File icon tinted by kind (image, video, ...).
void draw_file_icon(const Entry &e, int x, int y, int size);

// Flat button: optional icon, optional label, hover highlight.
class Button : public Fl_Button {
 public:
  Button(int x, int y, int w, int h, const char *label = nullptr, Icon icon = I_NONE);
  Icon icon;
  bool primary = false;  // accent background (the dialog's default action)
  bool quiet = false;    // no background until hovered
  bool danger = false;   // with primary: red (Delete)
  void draw() override;
  int handle(int e) override;
  // Width that fits icon + label at the current font size.
  int natural_w() const;

 private:
  bool hover_ = false;
};

// Check box drawn in the theme: [v] Label
class Check : public Fl_Button {
 public:
  Check(int x, int y, int w, int h, const char *label);
  void draw() override;
};

// Single-line input, flat and themed, with placeholder text.
class Input : public Fl_Input {
 public:
  Input(int x, int y, int w, int h, const char *placeholder = nullptr);
  std::string placeholder;
  std::function<void()> on_change, on_enter, on_escape;
  // Up/Down/PgUp/PgDn go here (e.g. to move in the list while filtering).
  std::function<int(int key)> on_nav_key;
  void draw() override;
  int handle(int e) override;
  void restyle();
};

// ---------------------------------------------------------------- file list

class FileList : public Fl_Group {
 public:
  FileList(int x, int y, int w, int h);

  void set_entries(const std::vector<Entry> &entries, bool has_parent);
  const std::vector<Entry> &entries() const { return all_; }
  void set_filter(const std::string &f);
  void set_message(const std::string &m, bool error = false);  // shown when empty
  void clear_message() { set_message(""); }

  // Selection (indices into entries()).
  std::vector<int> selected() const;
  int cursor_entry() const;  // entry under the cursor, -1 for none or ".."
  bool cursor_on_parent() const;
  void select_name(const std::string &name);  // put the cursor on it, select only it
  void select_names(const std::vector<std::string> &names);
  void select_all();
  void clear_selection();
  int visible_count() const { return (int)view_.size(); }
  std::string name_at_cursor() const;

  bool active = false;     // focused pane: brighter selection
  int drop_row = -2;       // folder row under a drag (-1 = whole list)
  bool drop_target = false;

  std::function<void(int entry)> on_open;  // -1 = ".." row
  std::function<void(int x, int y)> on_context;
  std::function<void()> on_select;
  std::function<void()> on_focus;
  std::function<void()> on_drag;  // start dragging the selection
  // Drop: text is the dropped payload, entry is the folder row (-1 = list itself).
  std::function<void(const std::string &text, int entry)> on_drop;
  std::function<bool()> accepts_drop;  // can something be dropped here?
  std::function<int(int key)> on_key;  // keys the list doesn't handle itself

  void draw() override;
  int handle(int e) override;
  void resize(int x, int y, int w, int h) override;
  void restyle();
  void move_cursor(int delta, bool extend);
  void ensure_visible(int view_row);
  int scroll() const { return top_; }
  void scroll_to(int px) { top_ = px; update_scrollbar(); redraw(); }

  int sort_col = 0;  // 0 name, 1 size, 2 modified
  bool sort_desc = false;
  void sort_now();

 private:
  std::vector<Entry> all_;
  std::vector<int> view_;   // indices into all_, after filter and sort (-1 = "..")
  std::vector<char> sel_;   // per all_ index
  bool has_parent_ = false;
  std::string filter_;
  std::string message_;
  bool message_error_ = false;
  int cursor_ = -1;  // view index
  int anchor_ = -1;
  int top_ = 0;      // first visible pixel row (scroll offset)
  int hover_ = -1;
  int push_row_ = -1, push_x_ = 0, push_y_ = 0;
  bool push_was_selected_ = false;
  std::string typeahead_;
  double typeahead_time_ = 0;
  Fl_Scrollbar *vsb_;

  int header_h() const;
  int list_y() const { return y() + header_h(); }
  int list_h() const { return h() - header_h(); }
  int content_h() const { return (int)view_.size() * row_h(); }
  int row_at(int my) const;  // view index or -1
  void col_x(int &size_x, int &size_w, int &date_x, int &date_w, int &name_w) const;
  void rebuild_view(bool keep_cursor);
  void update_scrollbar();
  static void scroll_cb(Fl_Widget *w, void *d);
  void select_only(int view_row);
  void select_range(int a, int b);
  void notify_select();
  void typeahead(const char *text);
};

// ---------------------------------------------------------------- path bar

// Breadcrumbs ("Home > Run > flexplorer"). Click a crumb to go there, click
// the empty part (or press Ctrl+L) to type a path.
class PathBar : public Fl_Group {
 public:
  PathBar(int x, int y, int w, int h);
  struct Crumb { std::string label, path; Icon icon = I_NONE; };
  void set_crumbs(const std::vector<Crumb> &c, const std::string &edit_text);
  void start_edit();
  void stop_edit();
  bool editing() const { return input_->visible(); }
  std::function<void(const std::string &path)> on_go;     // a crumb was clicked
  std::function<void(const std::string &typed)> on_typed;  // Enter in edit mode
  void draw() override;
  int handle(int e) override;
  void resize(int x, int y, int w, int h) override;
  void restyle();

 private:
  std::vector<Crumb> crumbs_;
  std::string edit_text_;
  struct Hit { int x, w; int index; };
  std::vector<Hit> hits_;
  int hover_ = -1;
  Input *input_;
  void layout_hits();
};

// ---------------------------------------------------------------- dialogs

// A small modal dialog. Returns the index of the button pressed, -1 if closed.
// The first button is the default (Enter); Escape closes.
int ask(const std::string &title, const std::string &message,
        const std::vector<std::string> &buttons, int danger = -1);
// Like ask() with a text field. Returns false if cancelled.
bool ask_text(const std::string &title, const std::string &message, std::string &value,
              const std::string &ok = "OK", bool select_stem = false, bool secret = false);
void info(const std::string &title, const std::string &message);

// Keyboard shortcut reference: sections of (keys, description) rows laid out
// as an aligned table in two columns.
struct KeySection {
  std::string title;
  std::vector<std::pair<std::string, std::string>> rows;
};
void show_keys(const std::string &title, const std::vector<KeySection> &sections, const std::string &footer);

// Self-test: answers dialogs instead of showing them (returns the button).
extern std::function<int(const std::string &title, const std::string &msg, std::string *text)> dialog_hook;

// Put text on the clipboard and the X selection.
void copy_text(const std::string &s);

}  // namespace ui
