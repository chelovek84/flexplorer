// backend_test.cpp - tests for the storage code, without the GUI.
//
//   backend_test --offline   helpers, parsers, connection strings (no network)
//   backend_test --live      every operation against real servers, configured
//                            with environment variables (see tests/README.md)
//
// The live test works inside a fresh "flexplorer-test-XXXX/" folder in the
// bucket/container you name and deletes it at the end.

#include "backend.h"
#include "util.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

static int passed = 0, failed = 0;

static void check(bool ok, const std::string &what, const std::string &detail = "") {
  printf("%s  %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(), ok || detail.empty() ? "" : ": ",
         ok ? "" : detail.c_str());
  fflush(stdout);
  ok ? passed++ : failed++;
}

static std::string env(const char *k) {
  const char *v = getenv(k);
  return v ? v : "";
}

// ---------------------------------------------------------------- offline

static void offline() {
  using namespace util;
  check(natural_cmp("file2", "file10") < 0, "natural sort: file2 < file10");
  check(natural_cmp("File", "file") != 0 && natural_cmp("a", "B") < 0, "natural sort ignores case");
  check(url_encode("a b/c+ü~", true) == "a%20b/c%2B%C3%BC~", "url_encode keeps / and ~", url_encode("a b/c+ü~", true));
  check(url_encode("a/b") == "a%2Fb", "url_encode encodes /");
  check(base64("hello") == "aGVsbG8=" && base64_decode("aGVsbG8=") == "hello", "base64 round trip");
  check(base64_decode("not base64!").empty(), "base64_decode rejects junk");
  check(hex(sha256("")) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 of empty");
  check(hex(hmac_sha256("key", "The quick brown fox jumps over the lazy dog")) ==
            "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8",
        "hmac-sha256 test vector");
  check(parse_iso8601("2026-11-11T17:20:00.000Z") == 1794417600, "parse ISO 8601",
        std::to_string(parse_iso8601("2026-11-11T17:20:00.000Z")));
  check(parse_rfc1123("Wed, 11 Nov 2026 17:20:00 GMT") == 1794417600, "parse RFC 1123");
  check(rfc1123(1794417600) == "Wed, 11 Nov 2026 17:20:00 GMT", "format RFC 1123", rfc1123(1794417600));
  check(human_size(999) == "999 B" && human_size(1500) == "1.5 KB" && human_size(25000000) == "25 MB",
        "human sizes", human_size(1500) + " " + human_size(25000000));
  check(basename_of("a/b/") == "b" && dirname_of("/a/b") == "/a" && dirname_of("/a") == "/", "path helpers");

  Xml x;
  bool okx = parse_xml("\xEF\xBB\xBF<?xml version=\"1.0\"?><R><A>1</A><B><C>x &amp; y</C></B><A>2</A></R>", x);
  check(okx && x.all("A").size() == 2 && x.child("B")->get("C") == "x & y", "xml parsing (BOM, entities)");

  Site s;
  s.type = Site::AZURE;
  check(parse_azure_connection_string(
            "DefaultEndpointsProtocol=https;AccountName=acme;AccountKey=a2V5;EndpointSuffix=core.windows.net", s) &&
            s.account == "acme" && s.account_key == "a2V5" && s.blob_endpoint.empty(),
        "azure connection string (account key)");
  Site s2;
  check(parse_azure_connection_string(
            "BlobEndpoint=https://acme.blob.core.windows.net/;SharedAccessSignature=sv=2022-11-02&sig=abc", s2) &&
            s2.account == "acme" && s2.sas == "sv=2022-11-02&sig=abc",
        "azure connection string (SAS)");
  Site s3;
  check(parse_azure_connection_string("UseDevelopmentStorage=true", s3) && s3.account == "devstoreaccount1" &&
            s3.blob_endpoint == "http://127.0.0.1:10000/devstoreaccount1",
        "azure connection string (Azurite)");
  Site s4;
  check(!parse_azure_connection_string("hello", s4), "azure connection string: junk rejected");

  // Local file system round trip.
  char tmpl[] = "/tmp/flexplorer-test-XXXXXX";
  std::string dir = mkdtemp(tmpl);
  check(local_make_dir(dir + "/a/b/c").ok(), "mkdir -p");
  { std::ofstream(dir + "/a/one.txt") << "1"; std::ofstream(dir + "/a/b/two.txt") << "22"; }
  std::vector<std::pair<std::string, Entry>> w;
  local_walk(dir + "/a", w, nullptr);
  bool has_one = false, has_two = false, has_c = false;
  for (auto &e : w) {
    has_one |= e.first == "one.txt" && e.second.size == 1;
    has_two |= e.first == "b/two.txt" && e.second.size == 2;
    has_c |= e.first == "b/c" && e.second.is_dir();
  }
  check(has_one && has_two && has_c && w.size() == 3, "local walk (files + empty folder)");
  check(local_rename(dir + "/a/one.txt", dir + "/a/b/two.txt").error.find("exists") != std::string::npos,
        "rename refuses to overwrite");
  check(local_remove(dir, nullptr).ok() && !local_exists(dir), "recursive delete");
}

// ---------------------------------------------------------------- live

static std::string read_file(const std::string &p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static bool make_file(const std::string &path, int64_t size) {
  // Patterned data so misplaced parts show up in the comparison.
  FILE *f = fopen(path.c_str(), "wb");
  if (!f) return false;
  std::string block(1 << 20, '\0');
  for (int64_t off = 0; off < size; off += block.size()) {
    for (size_t i = 0; i < block.size(); i += 8) {
      int64_t v = off + (int64_t)i;
      memcpy(&block[i], &v, 8);
    }
    fwrite(block.data(), 1, (size_t)std::min<int64_t>(block.size(), size - off), f);
  }
  return fclose(f) == 0;
}

static bool same_files(const std::string &a, const std::string &b) {
  FILE *fa = fopen(a.c_str(), "rb"), *fb = fopen(b.c_str(), "rb");
  bool same = fa && fb;
  std::vector<char> x(1 << 16), y(1 << 16);
  while (same) {
    size_t na = fread(x.data(), 1, x.size(), fa), nb = fread(y.data(), 1, y.size(), fb);
    if (na != nb || memcmp(x.data(), y.data(), na) != 0) same = false;
    if (na == 0) break;
  }
  if (fa) fclose(fa);
  if (fb) fclose(fb);
  return same;
}

static bool listed(const std::vector<Entry> &v, const std::string &name, Entry::Kind kind) {
  for (auto &e : v)
    if (e.name == name && e.kind == kind) return true;
  return false;
}

// Wraps a Remote so that nothing outside the test folder can be changed:
// any write, copy target or delete elsewhere stops the program on the spot.
// This is what makes it safe to point the live test at a bucket with real data.
class Guard : public Remote {
 public:
  Guard(std::unique_ptr<Remote> r, const std::string &base) : Remote(r->site()), r_(std::move(r)), base_(base) {}
  Result list(Http &h, const std::string &p, std::vector<Entry> &o) override { return r_->list(h, p, o); }
  Result walk(Http &h, const std::string &p, std::vector<std::pair<std::string, Entry>> &o,
              const std::atomic<bool> *c) override { return r_->walk(h, p, o, c); }
  Result stat(Http &h, const std::string &p, Entry &o) override { return r_->stat(h, p, o); }
  Result download(Http &h, const std::string &p, const std::string &f, Progress pr,
                  const std::atomic<bool> *c) override { return r_->download(h, p, f, pr, c); }
  Result upload(Http &h, const std::string &f, const std::string &p, Progress pr,
                const std::atomic<bool> *c) override { mine(p); return r_->upload(h, f, p, pr, c); }
  Result remove_file(Http &h, const std::string &p) override { mine(p); return r_->remove_file(h, p); }
  Result remove_tree(Http &h, const std::string &p, const std::function<void(int)> &d,
                     const std::atomic<bool> *c) override { mine(p); return r_->remove_tree(h, p, d, c); }
  Result copy_file(Http &h, const std::string &f, const std::string &t) override { mine(f); mine(t); return r_->copy_file(h, f, t); }
  Result make_dir(Http &h, const std::string &p) override { mine(p); return r_->make_dir(h, p); }
  Result make_bucket(Http &, const std::string &n) override { refuse("create bucket " + n); return {}; }
  Result remove_bucket(Http &, const std::string &n) override { refuse("delete bucket " + n); return {}; }
  Result share_link(const std::string &p, long s, std::string &u) override { return r_->share_link(p, s, u); }
  std::string object_url(const std::string &p) override { return r_->object_url(p); }

 private:
  std::unique_ptr<Remote> r_;
  std::string base_;
  void mine(const std::string &p) {
    if (p == base_ || util::starts_with(p, base_ + "/")) return;
    refuse("touch " + p);
  }
  [[noreturn]] void refuse(const std::string &what) {
    fprintf(stderr, "\nSAFETY STOP: the test tried to %s, outside %s. Nothing was sent.\n", what.c_str(),
            base_.c_str());
    _exit(3);
  }
};

// Names, sizes and dates of the bucket root and of each top-level folder
// (except the test folder): compared before and after the test.
static std::string snapshot(Remote &r, Http &h, const std::string &bucket, Result &st) {
  std::vector<Entry> root;
  st = r.list(h, bucket, root);
  if (!st.ok()) return "";
  std::string out;
  std::vector<std::string> dirs;
  for (const Entry &e : root) {
    if (util::starts_with(e.name, "flexplorer-test-")) continue;
    out += e.name + (e.is_dir() ? "/" : " " + std::to_string(e.size) + " " + std::to_string(e.mtime)) + "\n";
    if (e.is_dir()) dirs.push_back(e.name);
  }
  for (const std::string &d : dirs) {
    std::vector<Entry> v;
    st = r.list(h, bucket + "/" + d, v);
    if (!st.ok()) return "";
    for (const Entry &e : v)
      out += d + "/" + e.name + (e.is_dir() ? "/" : " " + std::to_string(e.size) + " " + std::to_string(e.mtime)) + "\n";
  }
  return out;
}

static void live_one(const std::string &label, const Site &site, const std::string &bucket) {
  printf("\n== %s (%s)\n", label.c_str(), bucket.c_str());
  Http h;
  std::string base = bucket + "/flexplorer-test-" + util::random_hex(3);
  std::unique_ptr<Remote> guarded(new Guard(make_remote(site), base));
  Remote *r = guarded.get();
  char tmpl[] = "/tmp/flexplorer-live-XXXXXX";
  std::string tmp = mkdtemp(tmpl);

  std::vector<Entry> v;
  Result st;
  std::string before = snapshot(*r, h, bucket, st);
  check(st.ok(), label + ": list bucket root", st.error);
  if (!st.ok()) return;
  {
    size_t lines = 0;
    for (char c : before) lines += c == '\n';
    printf("      (snapshot before: %zu entries in the root and its top-level folders)\n", lines);
  }
  std::vector<std::pair<std::string, Entry>> pre;
  st = r->walk(h, base, pre, nullptr);
  if (!st.ok() || !pre.empty()) {
    check(false, label + ": test folder " + base + " must not exist yet; stopping before any write");
    return;
  }
  st = r->list(h, "", v);
  printf("      (account root listing: %s)\n", st.ok() ? (std::to_string(v.size()) + " buckets").c_str() : st.error.c_str());

  // Small file with an awkward name.
  std::string small = tmp + "/small.txt";
  { std::ofstream(small) << "hello from flexplorer\n"; }
  std::string odd = base + "/sub dir/ünïcode + plus (1).txt";
  st = r->upload(h, small, odd, nullptr, nullptr);
  check(st.ok(), label + ": upload small file with odd name", st.error);
  Entry e;
  st = r->stat(h, odd, e);
  check(st.ok() && e.size == 22, label + ": stat", st.error + " size=" + std::to_string(e.size));

  st = r->list(h, base, v);
  check(st.ok() && listed(v, "sub dir", Entry::DIR), label + ": list shows the folder", st.error);
  st = r->list(h, base + "/sub dir", v);
  check(st.ok() && listed(v, "ünïcode + plus (1).txt", Entry::FILE), label + ": list shows the file", st.error);

  std::string back = tmp + "/back.txt";
  st = r->download(h, odd, back, nullptr, nullptr);
  check(st.ok() && read_file(back) == "hello from flexplorer\n", label + ": download matches", st.error);

  // Large file: multipart / block upload with progress.
  std::string big = tmp + "/big.bin";
  int64_t big_size = (70ll << 20) + 12345;
  make_file(big, big_size);
  int64_t last = 0;
  st = r->upload(h, big, base + "/big.bin", [&](int64_t d, int64_t) { last = d; }, nullptr);
  check(st.ok(), label + ": upload 70 MB (multipart)", st.error);
  check(last == big_size, label + ": upload progress reaches 100%", std::to_string(last));
  std::string big_back = tmp + "/big.back";
  st = r->download(h, base + "/big.bin", big_back, nullptr, nullptr);
  check(st.ok() && same_files(big, big_back), label + ": 70 MB download is identical", st.error);

  // Cancel mid-upload.
  std::atomic<bool> cancel{false};
  st = r->upload(h, big, base + "/cancelled.bin", [&](int64_t d, int64_t) { if (d > (5 << 20)) cancel = true; },
                 &cancel);
  check(st.cancelled, label + ": cancel stops an upload", st.error);

  // Folder marker, copy, delete.
  st = r->make_dir(h, base + "/empty folder");
  check(st.ok(), label + ": create folder", st.error);
  st = r->list(h, base, v);
  check(st.ok() && listed(v, "empty folder", Entry::DIR), label + ": new folder is listed", st.error);
  st = r->list(h, base + "/empty folder", v);
  check(st.ok() && v.empty(), label + ": new folder is empty", st.error + " n=" + std::to_string(v.size()));

  st = r->copy_file(h, odd, base + "/copy.txt");
  check(st.ok(), label + ": server-side copy", st.error);
  st = r->stat(h, base + "/copy.txt", e);
  check(st.ok() && e.size == 22, label + ": copy has the right size", st.error);

  std::string url;
  st = r->share_link(base + "/copy.txt", 600, url);
  if (st.ok()) {
    HttpRequest q;
    q.url = url;
    HttpResponse resp = h.perform(q);
    check(resp.status == 200 && resp.body == "hello from flexplorer\n", label + ": share link works",
          std::to_string(resp.status) + " " + resp.body.substr(0, 200));
  } else {
    check(false, label + ": share link", st.error);
  }

  std::vector<std::pair<std::string, Entry>> all;
  st = r->walk(h, base, all, nullptr);
  bool has_big = false, has_odd = false, has_empty = false;
  for (auto &x : all) {
    has_big |= x.first == "big.bin";
    has_odd |= x.first == "sub dir/ünïcode + plus (1).txt";
    has_empty |= x.first == "empty folder" && x.second.is_dir();
  }
  check(st.ok() && has_big && has_odd && has_empty, label + ": walk finds files and empty folders",
        st.error + " n=" + std::to_string(all.size()));

  st = r->remove_file(h, base + "/copy.txt");
  check(st.ok(), label + ": delete file", st.error);
  st = r->stat(h, base + "/copy.txt", e);
  check(st.not_found, label + ": deleted file is gone");

  int n = 0;
  st = r->remove_tree(h, base, [&](int k) { n = k; }, nullptr);
  check(st.ok(), label + ": delete folder tree", st.error);
  st = r->list(h, bucket, v);
  check(st.ok() && !listed(v, util::basename_of(base), Entry::DIR), label + ": test folder is gone");

  std::string after = snapshot(*r, h, bucket, st);
  check(st.ok() && after == before, label + ": everything outside the test folder is unchanged",
        st.ok() ? "the listing differs!" : st.error);

  // Errors are readable (read-only: a listing with a wrong key).
  Site bad = site;
  if (bad.type == Site::S3) bad.secret_key = "wrong" + bad.secret_key;
  else if (!bad.account_key.empty()) bad.account_key = util::base64("wrong key wrong key wrong key wrong");
  auto rb = make_remote(bad);
  st = rb->list(h, bucket, v);
  check(!st.ok() && st.error.find("<") == std::string::npos, label + ": wrong key gives a readable error", st.error);
  printf("      (wrong key says: %s)\n", st.error.c_str());

  local_remove(tmp, nullptr);
}

static int live() {
  bool any = false;
  if (!env("FLEX_TEST_S3_BUCKET").empty()) {
    Site s;
    s.type = Site::S3;
    s.endpoint = env("FLEX_TEST_S3_ENDPOINT");
    s.region = env("FLEX_TEST_S3_REGION");
    s.access_key = env("FLEX_TEST_S3_ACCESS_KEY");
    s.secret_key = env("FLEX_TEST_S3_SECRET_KEY");
    s.path_style = env("FLEX_TEST_S3_PATH_STYLE") != "0";
    live_one("S3", s, env("FLEX_TEST_S3_BUCKET"));
    any = true;
  }
  if (!env("FLEX_TEST_AZURE_CONTAINER").empty()) {
    Site s;
    s.type = Site::AZURE;
    if (!parse_azure_connection_string(env("FLEX_TEST_AZURE_CONNECTION_STRING"), s)) {
      check(false, "Azure: FLEX_TEST_AZURE_CONNECTION_STRING is missing or invalid");
    } else {
      live_one("Azure", s, env("FLEX_TEST_AZURE_CONTAINER"));
    }
    any = true;
  }
  if (!any) {
    printf("Nothing to test. Set FLEX_TEST_S3_* and/or FLEX_TEST_AZURE_* (see tests/README.md).\n");
    return 2;
  }
  return 0;
}

int main(int argc, char **argv) {
  Http::global_init();
  std::string mode = argc > 1 ? argv[1] : "--offline";
  if (mode == "--offline") offline();
  else if (mode == "--live") { int r = live(); if (r) return r; }
  else if (mode == "--guard-check") {
    // Proves the guard: tries to delete "<bucket>/outside.txt" and must stop first.
    Site s;
    s.type = Site::S3;
    s.endpoint = env("FLEX_TEST_S3_ENDPOINT");
    s.access_key = env("FLEX_TEST_S3_ACCESS_KEY");
    s.secret_key = env("FLEX_TEST_S3_SECRET_KEY");
    std::string b = env("FLEX_TEST_S3_BUCKET");
    Guard g(make_remote(s), b + "/flexplorer-test-guard");
    Http h;
    g.remove_file(h, b + "/outside.txt");
    printf("guard did NOT stop the delete\n");
    return 1;
  }
  else { fprintf(stderr, "usage: backend_test --offline | --live\n"); return 2; }
  printf("\n%d passed, %d failed\n", passed, failed);
  return failed ? 1 : 0;
}
