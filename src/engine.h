// engine.h - background work, so the window never freezes.
//
// Lane: one worker thread that runs tasks in order (listings, deletes,
//       renames, folder scans). Results come back on the UI thread.
// Queue: the transfer queue with N parallel workers.
#pragma once

#include "backend.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Run `fn` on the UI thread soon (safe to call from any thread).
void on_ui(std::function<void()> fn);

class Lane {
 public:
  Lane();
  ~Lane();
  // work() runs on the lane's thread; done() then runs on the UI thread.
  void post(std::function<void(Http &)> work, std::function<void()> done = nullptr);
  bool busy() const { return busy_.load(); }

 private:
  struct Task { std::function<void(Http &)> work; std::function<void()> done; };
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Task> tasks_;
  std::atomic<bool> busy_{false};
  bool quit_ = false;
  std::thread th_;
  void run();
};

struct Transfer {
  enum Dir { UPLOAD, DOWNLOAD } dir = UPLOAD;
  enum State { QUEUED, ACTIVE, DONE, FAILED, CANCELLED, SKIPPED };
  std::atomic<State> state{QUEUED};
  int id = 0;
  std::string local;   // full local path
  std::string remote;  // full remote path
  bool make_dir = false;      // just create an (empty) folder
  bool skip_existing = false; // skip if the target exists
  bool open_when_done = false; // "Open" on a remote file: view it after download
  int64_t size = -1;
  time_t mtime = 0;           // source mtime (downloads keep it)
  std::shared_ptr<Remote> conn;
  std::string site_name;

  // Live progress (written by a worker, read by the UI).
  std::atomic<int64_t> done{0};
  std::atomic<bool> cancel{false};
  double started = 0, finished = 0;
  double rate = 0;  // smoothed bytes/second
  std::string error;

  std::string name() const;
  std::string source() const { return dir == UPLOAD ? local : remote; }
  std::string target() const { return dir == UPLOAD ? remote : local; }
};
using TransferPtr = std::shared_ptr<Transfer>;

class Queue {
 public:
  Queue();
  ~Queue();
  void add(const std::vector<TransferPtr> &items);
  void set_workers(int n);
  int workers() const { return nworkers_; }

  // Snapshot for the UI (cheap: shared pointers).
  std::vector<TransferPtr> items();
  void cancel(int id);
  void cancel_all();
  void retry_failed();
  void retry(int id);
  void clear_finished();
  void remove(int id);
  bool paused() const { return paused_; }
  void set_paused(bool p);

  struct Totals { int queued = 0, active = 0, failed = 0, done = 0; int64_t bytes_left = 0; double rate = 0; };
  Totals totals();

  // Called on the UI thread when an item finishes (done, failed, skipped).
  std::function<void(const TransferPtr &)> on_finished;
  std::function<void()> on_change;  // throttled: something to redraw

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<TransferPtr> items_;
  std::vector<std::thread> threads_;
  int nworkers_ = 0;
  int wanted_ = 3;
  bool quit_ = false;
  bool paused_ = false;
  int next_id_ = 1;
  std::atomic<bool> change_pending_{false};

  void worker(int index);
  void run_one(Http &h, const TransferPtr &t);
  void changed();
};

double now_seconds();
