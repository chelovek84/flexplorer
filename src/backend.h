// backend.h - what the two panes and the transfer queue need from a storage.
//
// Paths are plain strings:
//   local:  absolute POSIX paths, "/home/me/x"
//   remote: "" is the account root (lists buckets/containers),
//           "bucket" or "bucket/dir/sub" below it. No leading or trailing '/'.
//
// Every call blocks and is made from a worker thread, never the UI thread.
// Each worker passes its own Http client, so one Remote can serve many
// threads at once.
#pragma once

#include "http.h"

#include <atomic>
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct Entry {
  enum Kind { FILE, DIR, BUCKET } kind = FILE;
  std::string name;   // display name: last path component
  int64_t size = -1;  // -1 = unknown / not applicable
  time_t mtime = 0;
  bool is_dir() const { return kind != FILE; }
};

// Result of an operation. Empty message = success.
struct Result {
  std::string error;
  bool not_found = false;
  bool cancelled = false;
  bool ok() const { return error.empty(); }
  static Result fail(const std::string &e) { Result s; s.error = e; return s; }
};

using Progress = std::function<void(int64_t done, int64_t total)>;

struct Site {
  enum Type { S3 = 0, AZURE = 1 } type = S3;
  std::string id;        // stable key in the preferences file
  std::string name;
  // S3
  std::string endpoint;  // "" = AWS
  std::string region;    // "" = guess from endpoint
  std::string access_key, secret_key;
  bool path_style = true;
  // Azure
  std::string account, account_key, sas;  // key or SAS
  std::string blob_endpoint;              // "" = https://<account>.blob.core.windows.net
  // both
  std::string start_path;   // e.g. "bucket/folder"
  bool save_secret = true;  // keep the secret in the config file

  std::string type_name() const { return type == S3 ? "S3" : "Azure Blob"; }
  std::string root_label() const;  // what the breadcrumb shows for ""
};

class Remote {
 public:
  explicit Remote(const Site &s) : site_(s) {}
  virtual ~Remote() = default;
  const Site &site() const { return site_; }

  // Lists one level. At "" this lists buckets/containers.
  virtual Result list(Http &h, const std::string &path, std::vector<Entry> &out) = 0;
  // Every file below a folder, with paths relative to it ("a/b.txt").
  virtual Result walk(Http &h, const std::string &path, std::vector<std::pair<std::string, Entry>> &out,
                      const std::atomic<bool> *cancel) = 0;
  // size/mtime of one file; not_found set if it doesn't exist.
  virtual Result stat(Http &h, const std::string &path, Entry &out) = 0;
  virtual Result download(Http &h, const std::string &path, const std::string &local_file,
                          Progress p, const std::atomic<bool> *cancel) = 0;
  virtual Result upload(Http &h, const std::string &local_file, const std::string &path,
                        Progress p, const std::atomic<bool> *cancel) = 0;
  virtual Result remove_file(Http &h, const std::string &path) = 0;
  // Deletes a folder: everything below it and its own marker, if any.
  virtual Result remove_tree(Http &h, const std::string &path,
                             const std::function<void(int)> &done_count,
                             const std::atomic<bool> *cancel) = 0;
  virtual Result copy_file(Http &h, const std::string &from, const std::string &to) = 0;
  // Creates an empty "folder/" marker (or a bucket/container at the root).
  virtual Result make_dir(Http &h, const std::string &path) = 0;
  virtual Result make_bucket(Http &h, const std::string &name) = 0;
  virtual Result remove_bucket(Http &h, const std::string &name) = 0;
  // A link anyone can open for `seconds` (presigned URL / SAS). Empty + error if not possible.
  virtual Result share_link(const std::string &path, long seconds, std::string &url) = 0;
  // Plain URL of an object (no credentials).
  virtual std::string object_url(const std::string &path) = 0;

 protected:
  Site site_;
};

std::unique_ptr<Remote> make_remote(const Site &s);

// Fills an Azure site from a connection string. False if it has no account.
bool parse_azure_connection_string(const std::string &cs, Site &s);

// "bucket/a/b" -> {"bucket", "a/b"}
void split_bucket(const std::string &path, std::string &bucket, std::string &key);
std::string join_remote(const std::string &dir, const std::string &name);

// ---- local file system (blocking, but fast enough to run anywhere)
Result local_list(const std::string &dir, std::vector<Entry> &out, bool show_hidden);
Result local_walk(const std::string &dir, std::vector<std::pair<std::string, Entry>> &out,
                  const std::atomic<bool> *cancel);
Result local_make_dir(const std::string &path);
Result local_remove(const std::string &path, const std::atomic<bool> *cancel);  // recursive
Result local_rename(const std::string &from, const std::string &to);
bool local_exists(const std::string &path, Entry *out = nullptr);
