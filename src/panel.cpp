// panel.cpp - the transfer panel at the bottom: Queue, Failed, Finished, Log.

#include "app.h"
#include "util.h"

#include <FL/Fl.H>
#include <FL/fl_draw.H>

#include <algorithm>
#include <cmath>

using namespace ui;

// ---------------------------------------------------------------- TransferList

class TransferList : public Fl_Group {
 public:
  std::vector<TransferPtr> items;
  std::vector<LogLine> lines;
  bool log_mode = false;
  int sel = -1;
  int top = 0;
  Fl_Scrollbar *vsb;

  TransferList(int X, int Y, int W, int H) : Fl_Group(X, Y, W, H) {
    vsb = new Fl_Scrollbar(X + W - Fl::scrollbar_size(), Y, Fl::scrollbar_size(), H);
    vsb->callback([](Fl_Widget *w, void *d) {
      TransferList *l = (TransferList *)d;
      l->top = ((Fl_Scrollbar *)w)->value();
      l->redraw();
    }, this);
    vsb->hide();
    end();
    restyle();
  }

  void restyle() {
    const Theme &t = theme();
    vsb->box(FL_FLAT_BOX);
    vsb->slider(FL_FLAT_BOX);
    vsb->color(col(t.bg));
    vsb->selection_color(col(mix(t.bg, t.fg, 0.2f)));
    vsb->labelcolor(col(mix(t.bg, t.fg, 0.4f)));
  }

  int rh() const { return row_h(); }
  int count() const { return log_mode ? (int)lines.size() : (int)items.size(); }

  void update_scroll() {
    int ch = count() * rh();
    if (ch > h()) {
      vsb->show();
      top = std::max(0, std::min(top, ch - h()));
      vsb->resize(x() + w() - Fl::scrollbar_size(), y(), Fl::scrollbar_size(), h());
      vsb->value(top, h(), 0, ch);
      vsb->linesize(rh());
    } else {
      top = 0;
      vsb->hide();
    }
  }

  void resize(int X, int Y, int W, int H) override {
    Fl_Widget::resize(X, Y, W, H);
    update_scroll();
  }

  void scroll_to_end() {
    top = std::max(0, count() * rh() - h());
    update_scroll();
  }

  void draw() override {
    const Theme &t = theme();
    fl_push_clip(x(), y(), w(), h());
    fl_color(col(t.bg));
    fl_rectf(x(), y(), w(), h());
    int fs = font_size;
    int r_h = rh();
    int lw = w() - (vsb->visible() ? vsb->w() : 0);
    int first = top / r_h, last = std::min(count() - 1, (top + h()) / r_h);
    fl_font(FL_HELVETICA, fs);
    for (int i = first; i <= last; i++) {
      int ry = y() + i * r_h - top;
      unsigned bg = i == sel ? t.sel : (i % 2 ? t.zebra : t.bg);
      fl_color(col(bg));
      fl_rectf(x(), ry, lw, r_h);
      int base = ry + (r_h + fl_height()) / 2 - fl_descent();
      if (log_mode) {
        const LogLine &l = lines[i];
        struct tm tm;
        localtime_r(&l.when, &tm);
        char ts[16];
        strftime(ts, sizeof ts, "%H:%M:%S", &tm);
        fl_color(col(t.muted));
        fl_draw(ts, x() + fs, base);
        fl_color(col(l.error ? t.err : t.fg));
        fl_draw(l.text.c_str(), x() + fs + (int)fl_width("00:00:00") + fs, base);
        continue;
      }
      draw_item(*items[i], ry, lw, base);
    }
    if (count() == 0) {
      fl_color(col(t.muted));
      const char *m = log_mode ? "Nothing has happened yet."
                               : "Nothing here. Drag files between the two sides, or select them and press Enter.";
      fl_draw(m, x(), y(), lw, std::min(h(), r_h * 3), FL_ALIGN_CENTER | FL_ALIGN_WRAP);
    }
    draw_children();
    fl_pop_clip();
  }

  void draw_item(const Transfer &tr, int ry, int lw, int base) {
    const Theme &t = theme();
    int fs = font_size;
    int r_h = rh();
    int is = fs + 2;
    int X = x() + fs / 2;
    Transfer::State st = tr.state.load();
    unsigned icon_c = tr.dir == Transfer::UPLOAD ? t.accent : t.ok;
    if (st == Transfer::FAILED) icon_c = t.err;
    draw_icon(tr.dir == Transfer::UPLOAD ? I_UPLOAD : I_DOWNLOAD, X, ry + (r_h - is) / 2, is, col(icon_c));
    X += is + fs / 2;

    // Right-hand columns: info | size | progress
    int info_w = fs * 13, size_w = fs * 6, prog_w = std::min(fs * 10, lw / 6);
    int right = x() + lw - fs / 2;
    int info_x = right - info_w;
    int size_x = info_x - size_w;
    int prog_x = size_x - prog_w - fs;
    int text_w = prog_x - X - fs;

    std::string name = tr.name() + (tr.make_dir ? "/" : "");
    std::string dest = tr.dir == Transfer::UPLOAD
                           ? tr.site_name + ": " + util::dirname_of(tr.remote)
                           : util::tilde(util::dirname_of(tr.local));
    if (tr.dir == Transfer::UPLOAD && tr.remote.find('/') == std::string::npos) dest = tr.site_name;
    fl_font(FL_HELVETICA, fs);
    fl_color(col(t.fg));
    int nw = std::min((int)fl_width(name.c_str()), text_w * 2 / 3);
    fl_push_clip(X, ry, nw, r_h);
    fl_draw(name.c_str(), X, base);
    fl_pop_clip();
    std::string to = "\xE2\x86\x92 " + dest;
    fl_color(col(t.muted));
    fl_font(FL_HELVETICA, fs - 1);
    fl_push_clip(X + nw + fs, ry, std::max(0, text_w - nw - fs), r_h);
    fl_draw(to.c_str(), X + nw + fs, base);
    fl_pop_clip();
    fl_font(FL_HELVETICA, fs);

    // Progress bar
    double frac = tr.size > 0 ? std::min(1.0, (double)tr.done.load() / (double)tr.size) : 0;
    if (st == Transfer::DONE || st == Transfer::SKIPPED) frac = 1;
    int bh = std::max(4, fs / 3);
    int by = ry + (r_h - bh) / 2;
    if (st == Transfer::ACTIVE || st == Transfer::QUEUED) {
      fl_color(col(mix(t.bg, t.fg, 0.12f)));
      fl_rounded_rectf(prog_x, by, prog_w, bh, bh / 2);
      if (frac > 0) {
        fl_color(col(t.accent));
        fl_rounded_rectf(prog_x, by, std::max(bh, (int)(prog_w * frac)), bh, bh / 2);
      }
    }

    // Size
    fl_color(col(t.muted));
    std::string sz;
    if (tr.make_dir) sz = "folder";
    else if (st == Transfer::ACTIVE && tr.size > 0)
      sz = util::human_size(tr.done.load()) + " / " + util::human_size(tr.size);
    else if (tr.size >= 0) sz = util::human_size(tr.size);
    if (st == Transfer::ACTIVE && tr.size > 0) {
      int w2 = (int)fl_width(sz.c_str());
      fl_draw(sz.c_str(), size_x + size_w - w2, base);
    } else {
      fl_draw(sz.c_str(), size_x + size_w - (int)fl_width(sz.c_str()), base);
    }

    // Info: speed + time left, or the state.
    std::string info;
    unsigned ic = t.muted;
    switch (st) {
      case Transfer::QUEUED: info = "Waiting"; break;
      case Transfer::ACTIVE: {
        if (tr.rate > 0) {
          info = util::human_rate(tr.rate);
          if (tr.size > 0) {
            double left = (tr.size - tr.done.load()) / tr.rate;
            info += "  " + util::human_duration(left);
          }
        } else {
          info = "Starting\xE2\x80\xA6";
        }
        ic = t.fg;
        break;
      }
      case Transfer::DONE: info = "Done"; ic = t.ok; break;
      case Transfer::SKIPPED: info = "Skipped (exists)"; break;
      case Transfer::CANCELLED: info = "Cancelled"; break;
      case Transfer::FAILED: info = tr.error.empty() ? "Failed" : tr.error; ic = t.err; break;
    }
    fl_color(col(ic));
    if (st == Transfer::FAILED) {
      // Failures get the room of the destination and progress columns.
      int fx = prog_x;
      fl_push_clip(fx, ry, right - fx, r_h);
      fl_draw(info.c_str(), fx, base);
      fl_pop_clip();
    } else {
      fl_push_clip(info_x + fs / 2, ry, info_w - fs / 2, r_h);
      fl_draw(info.c_str(), info_x + fs / 2, base);
      fl_pop_clip();
    }
  }

  int row_at(int my) const {
    int r = (my - y() + top) / rh();
    return my >= y() && r >= 0 && r < count() ? r : -1;
  }

  int handle(int e) override {
    if ((e == FL_PUSH || e == FL_DRAG || e == FL_RELEASE) && vsb->visible() && Fl::event_inside(vsb))
      return Fl_Group::handle(e);
    switch (e) {
      case FL_MOUSEWHEEL:
        if (vsb->visible()) {
          top = std::max(0, std::min(count() * rh() - h(), top + Fl::event_dy() * rh() * 3));
          update_scroll();
          redraw();
        }
        return 1;
      case FL_FOCUS: case FL_UNFOCUS: return 1;
      case FL_PUSH: {
        Fl::focus(this);
        sel = row_at(Fl::event_y());
        redraw();
        if (log_mode || sel < 0) return 1;
        TransferPtr t = items[sel];
        if (Fl::event_button() == FL_RIGHT_MOUSE) { context(t); return 1; }
        if (Fl::event_clicks()) {
          Fl::event_clicks(0);
          if (t->state == Transfer::FAILED) report_error("Transfer failed", t->name() + "\n\n" + t->error);
          else if (t->state == Transfer::DONE && t->dir == Transfer::DOWNLOAD && !t->make_dir) xdg_open(t->local);
        }
        return 1;
      }
      case FL_KEYBOARD: {
        int k = Fl::event_key();
        if (log_mode || items.empty()) return 0;
        if (k == FL_Up || k == FL_Down) {
          sel = std::max(0, std::min((int)items.size() - 1, sel + (k == FL_Up ? -1 : 1)));
          int ry = sel * rh();
          if (ry < top) top = ry;
          if (ry + rh() > top + h()) top = ry + rh() - h();
          update_scroll();
          redraw();
          return 1;
        }
        if (k == FL_Delete && sel >= 0 && sel < (int)items.size()) {
          app.queue.remove(items[sel]->id);
          return 1;
        }
        return 0;
      }
    }
    return Fl_Group::handle(e);
  }

  void context(const TransferPtr &t) {
    enum { CANCEL = 1, RETRY, REMOVE, OPEN, FOLDER, COPY_ERR, COPY_PATH };
    std::vector<Fl_Menu_Item> m;
    auto add = [&](const char *label, int id, bool on = true, int flags = 0) {
      Fl_Menu_Item it = {label, 0, nullptr, (void *)(intptr_t)id, flags | (on ? 0 : FL_MENU_INACTIVE), 0, 0, 0, 0};
      it.labelsize_ = font_size;
      m.push_back(it);
    };
    Transfer::State st = t->state.load();
    bool live = st == Transfer::QUEUED || st == Transfer::ACTIVE;
    if (live) add("Cancel", CANCEL);
    if (st == Transfer::FAILED || st == Transfer::CANCELLED) add("Retry", RETRY);
    add("Remove from list", REMOVE, !live || st == Transfer::QUEUED, FL_MENU_DIVIDER);
    if (t->dir == Transfer::DOWNLOAD && st == Transfer::DONE && !t->make_dir) add("Open", OPEN);
    add("Show local folder", FOLDER);
    add("Copy local path", COPY_PATH);
    if (st == Transfer::FAILED) add("Copy error message", COPY_ERR);
    m.push_back(Fl_Menu_Item());
    app.popup->menu(m.data());
    const Fl_Menu_Item *p = app.popup->popup();
    if (!p) return;
    switch ((int)(intptr_t)p->user_data()) {
      case CANCEL: app.queue.cancel(t->id); break;
      case RETRY: app.queue.retry(t->id); break;
      case REMOVE: app.queue.remove(t->id); break;
      case OPEN: xdg_open(t->local); break;
      case FOLDER: {
        std::string dir = t->make_dir ? t->local : util::dirname_of(t->local);
        app.panes[0]->go(dir, true, t->make_dir ? "" : util::basename_of(t->local));
        break;
      }
      case COPY_PATH: copy_text(t->local); break;
      case COPY_ERR: copy_text(t->error); break;
    }
  }
};

// ---------------------------------------------------------------- TransferPanel

TransferPanel::TransferPanel(int X, int Y, int W, int H) : Fl_Group(X, Y, W, H) {
  b_pause = new Button(X, Y, 10, 10, "Pause");
  b_retry = new Button(X, Y, 10, 10, "Retry all", I_RETRY);
  b_clear = new Button(X, Y, 10, 10, "Clear");
  b_cancel = new Button(X, Y, 10, 10, "Cancel all", I_CLOSE);
  list = new TransferList(X, Y, W, H);
  end();
  resizable(list);
  for (Button *b : {b_pause, b_retry, b_clear, b_cancel}) b->quiet = true;
  b_pause->callback([](Fl_Widget *, void *) { app.queue.set_paused(!app.queue.paused()); });
  b_retry->callback([](Fl_Widget *, void *) { app.queue.retry_failed(); });
  b_clear->callback([](Fl_Widget *, void *) {
    if (app.panel->tab == LOG) { app.log.clear(); app.panel->refresh(); }
    else app.queue.clear_finished();
  });
  b_cancel->callback([](Fl_Widget *, void *) { app.queue.cancel_all(); });
  restyle();
}

void TransferPanel::restyle() {
  color(col(theme().panel));
  list->restyle();
  layout();
  redraw();
}

void TransferPanel::resize(int X, int Y, int W, int H) {
  Fl_Widget::resize(X, Y, W, H);
  layout();
}

void TransferPanel::layout() {
  int bh = bar_h();
  int pad = font_size / 2;
  int hy = y() + pad / 2 + 1;
  int bx = x() + w() - pad;
  for (Button *b : {b_cancel, b_clear, b_retry, b_pause}) {
    if (!b->visible()) continue;
    int bw = b->natural_w();
    bx -= bw;
    b->resize(bx, hy, bw, bh);
    bx -= 2;
  }
  int top = bh + pad + 2;
  list->resize(x(), y() + top, w(), h() - top);
}

void TransferPanel::show_tab(int t) {
  tab = t;
  list->sel = -1;
  list->top = 0;
  refresh();
  if (t == LOG) list->scroll_to_end();
}

void TransferPanel::refresh() {
  std::vector<TransferPtr> all = app.queue.items();
  counts_[QUEUE] = counts_[FAILED] = counts_[DONE] = 0;
  std::vector<TransferPtr> shown;
  for (auto &t : all) {
    Transfer::State st = t->state.load();
    int tb = (st == Transfer::QUEUED || st == Transfer::ACTIVE) ? QUEUE
             : (st == Transfer::FAILED || st == Transfer::CANCELLED) ? FAILED : DONE;
    counts_[tb]++;
    if (tb == tab) shown.push_back(t);
  }
  counts_[LOG] = (int)app.log.size();
  if (tab == QUEUE) {
    // Running first, then waiting, both in queue order.
    std::stable_sort(shown.begin(), shown.end(), [](const TransferPtr &a, const TransferPtr &b) {
      return (a->state == Transfer::ACTIVE) > (b->state == Transfer::ACTIVE);
    });
  } else if (tab == DONE) {
    std::reverse(shown.begin(), shown.end());  // newest first
  }
  list->items = shown;
  list->log_mode = tab == LOG;
  if (tab == LOG) list->lines = app.log;
  if (list->sel >= list->count()) list->sel = -1;

  Queue::Totals tot = app.queue.totals();
  summary_.clear();
  if (tot.active || tot.queued) {
    summary_ = std::to_string(tot.active + tot.queued) + " left";
    if (tot.rate > 0) {
      summary_ += "  \xC2\xB7  " + util::human_rate(tot.rate);
      if (tot.bytes_left > 0) summary_ += "  \xC2\xB7  " + util::human_duration(tot.bytes_left / tot.rate);
    }
    if (app.queue.paused()) summary_ = "Paused  \xC2\xB7  " + summary_;
  } else if (app.queue.paused()) {
    summary_ = "Paused";
  }

  b_pause->copy_label(app.queue.paused() ? "Resume" : "Pause");
  tab == QUEUE ? b_pause->show() : b_pause->hide();
  tab == QUEUE && counts_[QUEUE] ? b_cancel->show() : b_cancel->hide();
  tab == FAILED && counts_[FAILED] ? b_retry->show() : b_retry->hide();
  (tab == DONE && counts_[DONE]) || (tab == LOG && counts_[LOG]) ? b_clear->show() : b_clear->hide();
  if (tab == FAILED) b_clear->hide();
  layout();
  list->update_scroll();
  redraw();
}

void TransferPanel::draw() {
  // Only a child changed: repaint just the children, or the header fill
  // below would wipe the buttons that didn't redraw themselves.
  if (!(damage() & ~FL_DAMAGE_CHILD)) { draw_children(); return; }
  const Theme &t = theme();
  int bh = bar_h();
  int pad = font_size / 2;
  int head = bh + pad + 2;
  fl_color(col(t.panel));
  fl_rectf(x(), y(), w(), head);
  fl_color(col(t.line));
  fl_xyline(x(), y(), x() + w());
  fl_xyline(x(), y() + head - 1, x() + w());

  // Tabs
  tab_hits_.clear();
  const char *names[4] = {"Queue", "Failed", "Finished", "Log"};
  int tx = x() + pad;
  int ty = y() + pad / 2 + 1;
  for (int i = 0; i < 4; i++) {
    std::string label = names[i];
    fl_font(i == tab ? FL_HELVETICA_BOLD : FL_HELVETICA, font_size);
    int lw = (int)fl_width(label.c_str());
    std::string cnt = (i != LOG && counts_[i]) ? std::to_string(counts_[i]) : "";
    fl_font(FL_HELVETICA, font_size - 2);
    int cw = cnt.empty() ? 0 : (int)fl_width(cnt.c_str()) + font_size;
    int tw = lw + (cw ? cw + font_size / 2 : 0) + 2 * font_size;
    if (i == tab) {
      fl_color(col(t.bg));
      fl_rounded_rectf(tx, ty, tw, bh, 5);
    }
    fl_font(i == tab ? FL_HELVETICA_BOLD : FL_HELVETICA, font_size);
    fl_color(col(i == tab ? t.fg : t.muted));
    int base = ty + (bh + fl_height()) / 2 - fl_descent();
    fl_draw(label.c_str(), tx + font_size, base);
    if (cw) {
      int bx = tx + font_size + lw + font_size / 2;
      int ph = font_size + 2;
      unsigned pc = i == FAILED ? t.err : i == QUEUE ? t.accent : t.muted;
      fl_color(col(mix(i == tab ? t.bg : t.panel, pc, 0.25f)));
      fl_rounded_rectf(bx, ty + (bh - ph) / 2, cw, ph, ph / 2);
      fl_font(FL_HELVETICA_BOLD, font_size - 2);
      fl_color(col(pc));
      fl_draw(cnt.c_str(), bx, ty + (bh - ph) / 2, cw, ph, FL_ALIGN_CENTER);
    }
    tab_hits_.push_back({tx, tw, i});
    tx += tw + 4;
  }
  // Summary between tabs and buttons.
  int bx = x() + w() - pad;
  for (Button *b : {b_cancel, b_clear, b_retry, b_pause})
    if (b->visible()) bx = std::min(bx, b->x());
  if (!summary_.empty()) {
    fl_font(FL_HELVETICA, font_size);
    fl_color(col(t.muted));
    int sw = (int)fl_width(summary_.c_str());
    int sx = std::max(tx + font_size, bx - sw - font_size);
    fl_push_clip(tx, y(), bx - tx, head);
    fl_draw(summary_.c_str(), sx, ty + (bh + fl_height()) / 2 - fl_descent());
    fl_pop_clip();
  }
  draw_children();
}

int TransferPanel::handle(int e) {
  if (e == FL_PUSH && Fl::event_y() < list->y()) {
    for (const TabHit &h : tab_hits_)
      if (Fl::event_x() >= h.x && Fl::event_x() < h.x + h.w) { show_tab(h.tab); return 1; }
  }
  return Fl_Group::handle(e);
}
