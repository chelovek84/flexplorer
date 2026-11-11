// local.cpp - local file system side, plus helpers shared by remotes.

#include "backend.h"
#include "util.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

std::unique_ptr<Remote> make_s3(const Site &s);
std::unique_ptr<Remote> make_azure(const Site &s);

std::unique_ptr<Remote> make_remote(const Site &s) {
  return s.type == Site::S3 ? make_s3(s) : make_azure(s);
}

std::string Site::root_label() const {
  if (!name.empty()) return name;
  return type == S3 ? "S3" : (account.empty() ? "Azure" : account);
}

void split_bucket(const std::string &path, std::string &bucket, std::string &key) {
  size_t s = path.find('/');
  if (s == std::string::npos) {
    bucket = path;
    key.clear();
  } else {
    bucket = path.substr(0, s);
    key = path.substr(s + 1);
  }
}

std::string join_remote(const std::string &dir, const std::string &name) {
  if (dir.empty()) return name;
  return dir + "/" + name;
}

// ---------------------------------------------------------------- local

static Result errno_status(const std::string &what) {
  return Result::fail(what + ": " + strerror(errno));
}

Result local_list(const std::string &dir, std::vector<Entry> &out, bool show_hidden) {
  out.clear();
  DIR *d = opendir(dir.c_str());
  if (!d) return errno_status("Can't open " + util::tilde(dir));
  while (struct dirent *e = readdir(d)) {
    std::string n = e->d_name;
    if (n == "." || n == "..") continue;
    if (!show_hidden && n[0] == '.') continue;
    Entry en;
    en.name = n;
    struct stat st;
    std::string full = util::join_path(dir, n);
    if (stat(full.c_str(), &st) == 0 || lstat(full.c_str(), &st) == 0) {
      en.kind = S_ISDIR(st.st_mode) ? Entry::DIR : Entry::FILE;
      en.size = S_ISDIR(st.st_mode) ? -1 : (int64_t)st.st_size;
      en.mtime = st.st_mtime;
    }
    out.push_back(en);
  }
  closedir(d);
  return {};
}

static void walk_rec(const std::string &root, const std::string &rel,
                     std::vector<std::pair<std::string, Entry>> &out, Result &st,
                     const std::atomic<bool> *cancel, int depth) {
  if (depth > 64) return;  // symlink loops
  std::string dir = rel.empty() ? root : util::join_path(root, rel);
  DIR *d = opendir(dir.c_str());
  if (!d) {
    st = errno_status("Can't open " + util::tilde(dir));
    return;
  }
  std::vector<std::string> subdirs;
  bool any = false;
  while (struct dirent *e = readdir(d)) {
    if (cancel && cancel->load()) break;
    std::string n = e->d_name;
    if (n == "." || n == "..") continue;
    any = true;
    std::string r = rel.empty() ? n : rel + "/" + n;
    struct stat s;
    if (stat(util::join_path(root, r).c_str(), &s) != 0) continue;  // dangling link
    if (S_ISDIR(s.st_mode)) {
      subdirs.push_back(r);
    } else if (S_ISREG(s.st_mode)) {
      Entry en;
      en.name = n;
      en.size = s.st_size;
      en.mtime = s.st_mtime;
      out.push_back({r, en});
    }
  }
  closedir(d);
  // Keep empty folders: they are recreated on the other side.
  if (!any && !rel.empty()) {
    Entry en;
    en.kind = Entry::DIR;
    en.name = util::basename_of(rel);
    out.push_back({rel, en});
  }
  for (const std::string &s : subdirs) walk_rec(root, s, out, st, cancel, depth + 1);
}

Result local_walk(const std::string &dir, std::vector<std::pair<std::string, Entry>> &out,
                  const std::atomic<bool> *cancel) {
  out.clear();
  Result st;
  walk_rec(dir, "", out, st, cancel, 0);
  return st;
}

Result local_make_dir(const std::string &path) {
  // mkdir -p
  std::string cur;
  for (const std::string &part : util::split(path, '/')) {
    if (part.empty()) { if (cur.empty()) cur = "/"; continue; }
    cur = util::join_path(cur, part);
    if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST)
      return errno_status("Can't create " + util::tilde(cur));
  }
  return {};
}

Result local_remove(const std::string &path, const std::atomic<bool> *cancel) {
  struct stat st;
  if (lstat(path.c_str(), &st) != 0) return errno_status("Can't delete " + util::tilde(path));
  if (S_ISDIR(st.st_mode)) {
    DIR *d = opendir(path.c_str());
    if (!d) return errno_status("Can't open " + util::tilde(path));
    std::vector<std::string> names;
    while (struct dirent *e = readdir(d)) {
      std::string n = e->d_name;
      if (n != "." && n != "..") names.push_back(n);
    }
    closedir(d);
    for (const std::string &n : names) {
      if (cancel && cancel->load()) return Result::fail("Cancelled");
      Result s = local_remove(util::join_path(path, n), cancel);
      if (!s.ok()) return s;
    }
    if (rmdir(path.c_str()) != 0) return errno_status("Can't delete " + util::tilde(path));
  } else if (unlink(path.c_str()) != 0) {
    return errno_status("Can't delete " + util::tilde(path));
  }
  return {};
}

Result local_rename(const std::string &from, const std::string &to) {
  if (access(to.c_str(), F_OK) == 0) return Result::fail(util::basename_of(to) + " already exists");
  if (rename(from.c_str(), to.c_str()) != 0) return errno_status("Can't rename");
  return {};
}

bool local_exists(const std::string &path, Entry *out) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0) return false;
  if (out) {
    out->kind = S_ISDIR(st.st_mode) ? Entry::DIR : Entry::FILE;
    out->size = S_ISDIR(st.st_mode) ? -1 : (int64_t)st.st_size;
    out->mtime = st.st_mtime;
    out->name = util::basename_of(path);
  }
  return true;
}
