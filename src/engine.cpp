// engine.cpp - see engine.h

#include "engine.h"

#include "util.h"

#include <FL/Fl.H>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

double now_seconds() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static void ui_trampoline(void *p) {
  auto *fn = (std::function<void()> *)p;
  (*fn)();
  delete fn;
}

void on_ui(std::function<void()> fn) {
  Fl::awake(ui_trampoline, new std::function<void()>(std::move(fn)));
}

// ---------------------------------------------------------------- Lane

Lane::Lane() : th_([this] { run(); }) {}

Lane::~Lane() {
  {
    std::lock_guard<std::mutex> l(mu_);
    quit_ = true;
  }
  cv_.notify_all();
  th_.detach();  // a stuck network call must not block quitting
}

void Lane::post(std::function<void(Http &)> work, std::function<void()> done) {
  {
    std::lock_guard<std::mutex> l(mu_);
    tasks_.push_back({std::move(work), std::move(done)});
  }
  cv_.notify_one();
}

void Lane::run() {
  Http h;
  for (;;) {
    Task t;
    {
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait(l, [&] { return quit_ || !tasks_.empty(); });
      if (quit_) return;
      t = std::move(tasks_.front());
      tasks_.pop_front();
      busy_ = true;
    }
    t.work(h);
    busy_ = false;
    if (t.done) on_ui(std::move(t.done));
  }
}

// ---------------------------------------------------------------- Transfer

std::string Transfer::name() const {
  return util::basename_of(dir == UPLOAD ? local : remote);
}

// ---------------------------------------------------------------- Queue

Queue::Queue() { set_workers(3); }

Queue::~Queue() {
  {
    std::lock_guard<std::mutex> l(mu_);
    quit_ = true;
    for (auto &t : items_) t->cancel = true;
  }
  cv_.notify_all();
  for (auto &t : threads_) t.detach();
}

void Queue::set_workers(int n) {
  std::lock_guard<std::mutex> l(mu_);
  wanted_ = std::max(1, std::min(8, n));
  while (nworkers_ < wanted_) {
    int idx = nworkers_++;
    threads_.emplace_back([this, idx] { worker(idx); });
  }
  cv_.notify_all();  // extra workers above wanted_ just idle
}

void Queue::add(const std::vector<TransferPtr> &v) {
  {
    std::lock_guard<std::mutex> l(mu_);
    for (const TransferPtr &t : v) {
      t->id = next_id_++;
      items_.push_back(t);
    }
  }
  cv_.notify_all();
  changed();
}

std::vector<TransferPtr> Queue::items() {
  std::lock_guard<std::mutex> l(mu_);
  return items_;
}

void Queue::cancel(int id) {
  std::lock_guard<std::mutex> l(mu_);
  for (auto &t : items_) {
    if (t->id != id) continue;
    t->cancel = true;
    if (t->state == Transfer::QUEUED) t->state = Transfer::CANCELLED;
  }
  changed();
}

void Queue::cancel_all() {
  std::lock_guard<std::mutex> l(mu_);
  for (auto &t : items_) {
    if (t->state == Transfer::QUEUED) t->state = Transfer::CANCELLED;
    if (t->state == Transfer::ACTIVE) t->cancel = true;
  }
  changed();
}

void Queue::retry_failed() {
  {
    std::lock_guard<std::mutex> l(mu_);
    for (auto &t : items_) {
      if (t->state != Transfer::FAILED && t->state != Transfer::CANCELLED) continue;
      t->state = Transfer::QUEUED;
      t->cancel = false;
      t->done = 0;
      t->error.clear();
      t->rate = 0;
    }
  }
  cv_.notify_all();
  changed();
}

void Queue::retry(int id) {
  {
    std::lock_guard<std::mutex> l(mu_);
    for (auto &t : items_) {
      if (t->id != id) continue;
      if (t->state != Transfer::FAILED && t->state != Transfer::CANCELLED) continue;
      t->state = Transfer::QUEUED;
      t->cancel = false;
      t->done = 0;
      t->error.clear();
      t->rate = 0;
    }
  }
  cv_.notify_all();
  changed();
}

void Queue::clear_finished() {
  std::lock_guard<std::mutex> l(mu_);
  std::vector<TransferPtr> keep;
  for (auto &t : items_)
    if (t->state == Transfer::QUEUED || t->state == Transfer::ACTIVE || t->state == Transfer::FAILED)
      keep.push_back(t);
  items_.swap(keep);
  changed();
}

void Queue::remove(int id) {
  std::lock_guard<std::mutex> l(mu_);
  for (size_t i = 0; i < items_.size(); i++) {
    if (items_[i]->id != id) continue;
    if (items_[i]->state == Transfer::ACTIVE) { items_[i]->cancel = true; return; }
    items_.erase(items_.begin() + i);
    break;
  }
  changed();
}

void Queue::set_paused(bool p) {
  {
    std::lock_guard<std::mutex> l(mu_);
    paused_ = p;
  }
  cv_.notify_all();
  changed();
}

Queue::Totals Queue::totals() {
  std::lock_guard<std::mutex> l(mu_);
  Totals t;
  for (auto &x : items_) {
    switch (x->state) {
      case Transfer::QUEUED: t.queued++; if (x->size > 0) t.bytes_left += x->size; break;
      case Transfer::ACTIVE:
        t.active++;
        t.rate += x->rate;
        if (x->size > 0) t.bytes_left += std::max<int64_t>(0, x->size - x->done.load());
        break;
      case Transfer::FAILED: t.failed++; break;
      case Transfer::DONE: case Transfer::SKIPPED: t.done++; break;
      default: break;
    }
  }
  return t;
}

void Queue::changed() {
  // Coalesce: at most one pending UI refresh.
  if (change_pending_.exchange(true)) return;
  on_ui([this] {
    change_pending_ = false;
    if (on_change) on_change();
  });
}

void Queue::worker(int index) {
  Http h;
  for (;;) {
    TransferPtr t;
    {
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait(l, [&] {
        if (quit_) return true;
        if (paused_ || index >= wanted_) return false;
        for (auto &x : items_)
          if (x->state == Transfer::QUEUED) return true;
        return false;
      });
      if (quit_) return;
      for (auto &x : items_)
        if (x->state == Transfer::QUEUED) { t = x; break; }
      if (!t) continue;
      t->state = Transfer::ACTIVE;
      t->started = now_seconds();
      t->done = 0;
    }
    changed();
    run_one(h, t);
    {
      std::lock_guard<std::mutex> l(mu_);
      t->finished = now_seconds();
    }
    changed();
    TransferPtr done = t;
    on_ui([this, done] { if (on_finished) on_finished(done); });
  }
}

static void finish(Transfer &t, const Result &s) {
  if (s.ok()) t.state = Transfer::DONE;
  else if (s.cancelled || t.cancel) t.state = Transfer::CANCELLED;
  else { t.state = Transfer::FAILED; t.error = s.error; }
}

void Queue::run_one(Http &h, const TransferPtr &tp) {
  Transfer &t = *tp;
  double last_t = now_seconds();
  int64_t last_b = 0;
  Progress prog = [&](int64_t done, int64_t total) {
    t.done = done;
    if (total > 0 && t.size <= 0) t.size = total;
    double now = now_seconds();
    if (now - last_t >= 0.5) {
      double inst = (done - last_b) / (now - last_t);
      t.rate = t.rate <= 0 ? inst : t.rate * 0.7 + inst * 0.3;
      last_t = now;
      last_b = done;
      changed();
    }
  };

  if (t.dir == Transfer::DOWNLOAD) {
    if (t.make_dir) { finish(t, local_make_dir(t.local)); return; }
    if (t.skip_existing && local_exists(t.local)) { t.state = Transfer::SKIPPED; return; }
    Result s = local_make_dir(util::dirname_of(t.local));
    if (!s.ok()) { finish(t, s); return; }
    // Download next to the target, then move into place: no half files.
    std::string part = util::join_path(util::dirname_of(t.local),
                                       "." + util::basename_of(t.local) + ".flexplorer-part");
    s = t.conn->download(h, t.remote, part, prog, &t.cancel);
    if (s.ok() && rename(part.c_str(), t.local.c_str()) != 0)
      s = Result::fail("Can't move the download into place: " + std::string(strerror(errno)));
    if (!s.ok()) unlink(part.c_str());
    if (s.ok() && t.mtime > 0) {
      struct timespec ts[2] = {{t.mtime, 0}, {t.mtime, 0}};
      utimensat(AT_FDCWD, t.local.c_str(), ts, 0);
    }
    if (s.ok() && t.size > 0) t.done = t.size;
    finish(t, s);
  } else {
    if (t.make_dir) { finish(t, t.conn->make_dir(h, t.remote)); return; }
    if (t.skip_existing) {
      Entry e;
      Result st = t.conn->stat(h, t.remote, e);
      if (st.ok()) { t.state = Transfer::SKIPPED; return; }
    }
    struct stat st;
    if (::stat(t.local.c_str(), &st) == 0) t.size = st.st_size;
    Result s = t.conn->upload(h, t.local, t.remote, prog, &t.cancel);
    if (s.ok() && t.size > 0) t.done = t.size;
    finish(t, s);
  }
}
