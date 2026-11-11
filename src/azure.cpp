// azure.cpp - Azure Blob Storage over the REST API.
// Authenticates with the account key (Shared Key) or a SAS token.
//
// Azure has no folders. Like Azure Storage Explorer and ADLS Gen2, a folder
// created here is a zero-length blob with metadata hdi_isfolder=true, and
// "dir/" prefixes in blob names show up as folders too.

#include "backend.h"
#include "mime.h"
#include "util.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sys/stat.h>
#include <thread>

namespace {

using Query = std::vector<std::pair<std::string, std::string>>;

const char *kVersion = "2021-12-02";
const int64_t kSinglePutMax = 64ll << 20;
const int64_t kMinBlock = 16ll << 20;

// Azurite's well-known development account.
const char *kDevAccount = "devstoreaccount1";
const char *kDevKey =
    "Eby8vdM02xNOcqFlqUwJPLlmEtlCDXJ1OUzFT50uSRZ6IFsuFq2UVErCz4I6tq/K1SZFPTOtr/KBHBeksoGMGw==";

std::string friendly_azure_error(const std::string &code, const std::string &msg, long status) {
  if (code == "AuthenticationFailed") return "The account key or SAS token was rejected.";
  if (code == "AuthorizationPermissionMismatch" || code == "AuthorizationFailure")
    return "This key or SAS token isn't allowed to do that.";
  if (code == "AuthorizationResourceTypeMismatch")
    return "The SAS token doesn't cover this kind of resource (needs service/container/object).";
  if (code == "ContainerNotFound") return "That container doesn't exist.";
  if (code == "BlobNotFound") return "That file doesn't exist any more.";
  if (code == "ContainerAlreadyExists") return "A container with that name already exists.";
  if (code == "ContainerBeingDeleted") return "That container is still being deleted. Try again in a minute.";
  if (code == "InvalidResourceName")
    return "That isn't a valid name (containers: 3-63 lowercase letters, digits and '-').";
  if (code == "RequestBodyTooLarge") return "The file is too large for this operation.";
  if (code == "AccountIsDisabled") return "This storage account is disabled.";
  if (!msg.empty()) {
    std::string first = msg.substr(0, msg.find('\n'));
    return first + (code.empty() ? "" : " (" + code + ")");
  }
  if (!code.empty()) return code;
  switch (status) {
    case 400: return "The server rejected the request (400).";
    case 401: case 403: return "Access denied (" + std::to_string(status) + ").";
    case 404: return "Not found.";
    case 409: return "Conflict (409).";
  }
  return "Server error " + std::to_string(status) + ".";
}

class Azure : public Remote {
 public:
  explicit Azure(const Site &s) : Remote(s) {
    std::string ep = util::trim(s.blob_endpoint);
    while (!ep.empty() && ep.back() == '/') ep.pop_back();
    if (ep.empty()) ep = "https://" + s.account + ".blob.core.windows.net";
    if (ep.find("://") == std::string::npos) ep = "https://" + ep;
    // Split "http://127.0.0.1:10000/devstoreaccount1" into base and path prefix.
    size_t scheme_end = ep.find("://") + 3;
    size_t slash = ep.find('/', scheme_end);
    if (slash != std::string::npos) {
      origin_ = ep.substr(0, slash);
      base_path_ = ep.substr(slash);
    } else {
      origin_ = ep;
    }
    key_ = util::base64_decode(util::trim(s.account_key));
    sas_ = util::trim(s.sas);
    if (!sas_.empty() && sas_[0] == '?') sas_ = sas_.substr(1);
  }

  Result list(Http &h, const std::string &path, std::vector<Entry> &out) override {
    out.clear();
    if (path.empty()) return list_containers(h, out);
    std::string container, key;
    split_bucket(path, container, key);
    std::string prefix = key.empty() ? "" : key + "/";
    std::string marker;
    std::map<std::string, size_t> dirs;  // name -> index, to merge prefixes and folder blobs
    for (;;) {
      Query q = {{"restype", "container"}, {"comp", "list"}, {"delimiter", "/"},
                 {"include", "metadata"}, {"maxresults", "5000"}};
      if (!prefix.empty()) q.push_back({"prefix", prefix});
      if (!marker.empty()) q.push_back({"marker", marker});
      HttpRequest r;
      HttpResponse resp = call(h, "GET", container, "", q, r);
      if (!resp.ok()) return error(resp);
      util::Xml x;
      if (!util::parse_xml(resp.body, x)) return Result::fail("The server sent a listing that isn't valid XML.");
      const util::Xml *blobs = x.child("Blobs");
      if (blobs) {
        auto add_dir = [&](const std::string &name) {
          if (name.empty() || dirs.count(name)) return;
          Entry e;
          e.kind = Entry::DIR;
          e.name = name;
          dirs[name] = out.size();
          out.push_back(e);
        };
        for (const util::Xml *p : blobs->all("BlobPrefix")) {
          std::string n = p->get("Name").substr(std::min(prefix.size(), p->get("Name").size()));
          while (!n.empty() && n.back() == '/') n.pop_back();
          add_dir(n);
        }
        for (const util::Xml *b : blobs->all("Blob")) {
          std::string n = b->get("Name");
          if (n.size() <= prefix.size()) continue;  // "dir/" marker of this folder
          n = n.substr(prefix.size());
          const util::Xml *props = b->child("Properties");
          if (is_folder_blob(*b)) { add_dir(n); continue; }
          Entry e;
          e.name = n;
          if (props) {
            e.size = strtoll(props->get("Content-Length").c_str(), nullptr, 10);
            e.mtime = util::parse_rfc1123(props->get("Last-Modified"));
          }
          out.push_back(e);
        }
      }
      marker = x.get("NextMarker");
      if (marker.empty()) break;
    }
    return {};
  }

  Result walk(Http &h, const std::string &path, std::vector<std::pair<std::string, Entry>> &out,
              const std::atomic<bool> *cancel) override {
    std::vector<std::string> folder_blobs;
    return walk_full(h, path, out, folder_blobs, cancel);
  }

  Result stat(Http &h, const std::string &path, Entry &out) override {
    std::string container, key;
    split_bucket(path, container, key);
    HttpRequest r;
    HttpResponse resp = call(h, "HEAD", container, key, {}, r);
    if (resp.status == 404) { Result s = Result::fail("Not found."); s.not_found = true; return s; }
    if (!resp.ok()) return error(resp);
    out = Entry();
    out.name = util::basename_of(key);
    out.size = strtoll(resp.header("content-length").c_str(), nullptr, 10);
    out.mtime = util::parse_rfc1123(resp.header("last-modified"));
    if (util::lower(resp.header("x-ms-meta-hdi_isfolder")) == "true") out.kind = Entry::DIR;
    return {};
  }

  Result download(Http &h, const std::string &path, const std::string &local_file, Progress p,
                  const std::atomic<bool> *cancel) override {
    std::string container, key;
    split_bucket(path, container, key);
    FILE *f = fopen(local_file.c_str(), "wb");
    if (!f) return Result::fail("Can't write " + util::tilde(local_file) + ": " + strerror(errno));
    HttpRequest r;
    r.sink = f;
    r.progress = p;
    r.cancel = cancel;
    HttpResponse resp = call(h, "GET", container, key, {}, r);
    if (fclose(f) != 0 && resp.ok()) return Result::fail("Can't write " + util::tilde(local_file));
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result upload(Http &h, const std::string &local_file, const std::string &path, Progress p,
                const std::atomic<bool> *cancel) override {
    struct stat st;
    if (::stat(local_file.c_str(), &st) != 0)
      return Result::fail("Can't read " + util::tilde(local_file) + ": " + strerror(errno));
    int64_t size = st.st_size;
    std::string container, key;
    split_bucket(path, container, key);
    if (size > kSinglePutMax) return upload_blocks(h, local_file, size, container, key, p, cancel);
    HttpRequest r;
    r.body_file = local_file;
    r.body_len = size;
    r.progress = p;
    r.cancel = cancel;
    r.headers.push_back({"x-ms-blob-type", "BlockBlob"});
    r.headers.push_back({"Content-Type", mime_type(key)});
    HttpResponse resp = call(h, "PUT", container, key, {}, r);
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result remove_file(Http &h, const std::string &path) override {
    std::string container, key;
    split_bucket(path, container, key);
    if (key.empty()) return Result::fail("Refusing to delete a container as a file.");
    HttpRequest r;
    HttpResponse resp = call(h, "DELETE", container, key, {}, r);
    if (resp.status == 404) { Result s; s.not_found = true; return s; }
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result remove_tree(Http &h, const std::string &path, const std::function<void(int)> &done_count,
                     const std::atomic<bool> *cancel) override {
    std::string container, key;
    split_bucket(path, container, key);
    std::vector<std::pair<std::string, Entry>> all;
    std::vector<std::string> blobs;  // full names of every blob below, incl. folder markers
    Result st = walk_full(h, path, all, blobs, cancel);
    if (!st.ok()) return st;
    // Deepest first, so folder markers go after their contents.
    std::sort(blobs.begin(), blobs.end(), [](const std::string &a, const std::string &b) {
      return a.size() > b.size();
    });
    if (!key.empty()) { blobs.push_back(key + "/"); blobs.push_back(key); }
    int n = 0;
    for (const std::string &b : blobs) {
      if (cancel && cancel->load()) return cancelled();
      Result s = remove_file(h, container + "/" + b);
      if (!s.ok() && !s.not_found) return s;
      if (done_count) done_count(++n);
    }
    return {};
  }

  Result copy_file(Http &h, const std::string &from, const std::string &to) override {
    std::string fc, fk, tc, tk;
    split_bucket(from, fc, fk);
    split_bucket(to, tc, tk);
    HttpRequest r;
    std::string src = url_for(fc, fk);
    if (!sas_.empty()) src += "?" + sas_;
    r.headers.push_back({"x-ms-copy-source", src});
    HttpResponse resp = call(h, "PUT", tc, tk, {}, r);
    if (!resp.ok()) return error(resp);
    // Copies inside one account are normally done at once; wait if not.
    std::string status = resp.header("x-ms-copy-status");
    for (int i = 0; status == "pending" && i < 600; i++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(i < 10 ? 200 : 1000));
      HttpRequest hr;
      HttpResponse hresp = call(h, "HEAD", tc, tk, {}, hr);
      if (!hresp.ok()) return error(hresp);
      status = hresp.header("x-ms-copy-status");
    }
    if (status == "pending") return Result::fail("The copy is still running on the server; try again later.");
    if (status == "failed" || status == "aborted") return Result::fail("The server-side copy " + status + ".");
    return {};
  }

  Result make_dir(Http &h, const std::string &path) override {
    std::string container, key;
    split_bucket(path, container, key);
    if (key.empty()) return make_bucket(h, container);
    HttpRequest r;
    r.headers.push_back({"x-ms-blob-type", "BlockBlob"});
    r.headers.push_back({"x-ms-meta-hdi_isfolder", "true"});
    HttpResponse resp = call(h, "PUT", container, key, {}, r);
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result make_bucket(Http &h, const std::string &name) override {
    HttpRequest r;
    HttpResponse resp = call(h, "PUT", name, "", {{"restype", "container"}}, r);
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result remove_bucket(Http &h, const std::string &name) override {
    HttpRequest r;
    HttpResponse resp = call(h, "DELETE", name, "", {{"restype", "container"}}, r);
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result share_link(const std::string &path, long seconds, std::string &url) override {
    std::string container, key;
    split_bucket(path, container, key);
    if (key_.empty()) {
      if (sas_.empty()) return Result::fail("A share link needs the account key or a SAS token.");
      url = url_for(container, key) + "?" + sas_;  // the site's own token
      return {};
    }
    // Service SAS, read-only, for one blob.
    const std::string sv = "2020-12-06";
    std::string start = util::iso8601_z(time(nullptr) - 300);
    std::string expiry = util::iso8601_z(time(nullptr) + seconds);
    std::string resource = "/blob/" + site_.account + "/" + container + "/" + key;
    std::string sts = "r\n" + start + "\n" + expiry + "\n" + resource + "\n\n\n\n" + sv + "\nb\n\n\n\n\n\n\n";
    std::string sig = util::base64(util::hmac_sha256(key_, sts));
    url = url_for(container, key) + "?sv=" + sv + "&st=" + util::url_encode(start) + "&se=" +
          util::url_encode(expiry) + "&sr=b&sp=r&sig=" + util::url_encode(sig);
    return {};
  }

  std::string object_url(const std::string &path) override {
    std::string container, key;
    split_bucket(path, container, key);
    return url_for(container, key);
  }

 private:
  std::string origin_, base_path_;
  std::string key_;  // decoded account key
  std::string sas_;

  static Result cancelled() { Result s = Result::fail("Cancelled"); s.cancelled = true; return s; }

  static bool is_folder_blob(const util::Xml &b) {
    const util::Xml *m = b.child("Metadata");
    if (!m) return false;
    for (const util::Xml &k : m->kids)
      if (util::lower(k.name) == "hdi_isfolder" && util::lower(k.text) == "true") return true;
    return false;
  }

  std::string uri_path(const std::string &container, const std::string &key) const {
    std::string p = base_path_ + "/";
    if (!container.empty()) p += container;
    if (!key.empty()) p += "/" + util::url_encode(key, true);
    return p;
  }

  std::string url_for(const std::string &container, const std::string &key) const {
    return origin_ + uri_path(container, key);
  }

  Result walk_full(Http &h, const std::string &path, std::vector<std::pair<std::string, Entry>> &out,
                   std::vector<std::string> &blob_names, const std::atomic<bool> *cancel) {
    out.clear();
    blob_names.clear();
    std::string container, key;
    split_bucket(path, container, key);
    std::string prefix = key.empty() ? "" : key + "/";
    std::string marker;
    for (;;) {
      if (cancel && cancel->load()) return cancelled();
      Query q = {{"restype", "container"}, {"comp", "list"}, {"include", "metadata"},
                 {"maxresults", "5000"}};
      if (!prefix.empty()) q.push_back({"prefix", prefix});
      if (!marker.empty()) q.push_back({"marker", marker});
      HttpRequest r;
      HttpResponse resp = call(h, "GET", container, "", q, r);
      if (!resp.ok()) return error(resp);
      util::Xml x;
      if (!util::parse_xml(resp.body, x)) return Result::fail("The server sent a listing that isn't valid XML.");
      if (const util::Xml *blobs = x.child("Blobs")) {
        for (const util::Xml *b : blobs->all("Blob")) {
          std::string n = b->get("Name");
          if (n.size() <= prefix.size()) continue;
          blob_names.push_back(n);  // full blob name
          std::string rel = n.substr(prefix.size());
          Entry e;
          bool dir = is_folder_blob(*b);
          if (!rel.empty() && rel.back() == '/') { rel.pop_back(); dir = true; }
          if (rel.empty()) continue;
          e.name = util::basename_of(rel);
          if (dir) {
            e.kind = Entry::DIR;
          } else if (const util::Xml *props = b->child("Properties")) {
            e.size = strtoll(props->get("Content-Length").c_str(), nullptr, 10);
            e.mtime = util::parse_rfc1123(props->get("Last-Modified"));
          }
          out.push_back({rel, e});
        }
      }
      marker = x.get("NextMarker");
      if (marker.empty()) break;
    }
    return {};
  }

  Result list_containers(Http &h, std::vector<Entry> &out) {
    std::string marker;
    for (;;) {
      Query q = {{"comp", "list"}};
      if (!marker.empty()) q.push_back({"marker", marker});
      HttpRequest r;
      HttpResponse resp = call(h, "GET", "", "", q, r);
      if (!resp.ok()) return error(resp);
      util::Xml x;
      if (!util::parse_xml(resp.body, x)) return Result::fail("The server sent a listing that isn't valid XML.");
      if (const util::Xml *cs = x.child("Containers")) {
        for (const util::Xml *c : cs->all("Container")) {
          Entry e;
          e.kind = Entry::BUCKET;
          e.name = c->get("Name");
          if (const util::Xml *p = c->child("Properties")) e.mtime = util::parse_rfc1123(p->get("Last-Modified"));
          out.push_back(e);
        }
      }
      marker = x.get("NextMarker");
      if (marker.empty()) break;
    }
    return {};
  }

  void sign(const std::string &method, const std::string &container, const std::string &key,
            const Query &q, HttpRequest &r) {
    std::vector<std::pair<std::string, std::string>> hs;
    for (auto &kv : r.headers) {
      std::string n = util::lower(kv.first);
      if (n == "x-ms-date" || n == "x-ms-version" || n == "authorization") continue;
      hs.push_back(kv);
    }
    hs.push_back({"x-ms-date", util::rfc1123(time(nullptr))});
    hs.push_back({"x-ms-version", kVersion});

    std::string path = uri_path(container, key);
    std::string query;
    for (auto &kv : q) {
      query += query.empty() ? "?" : "&";
      query += util::url_encode(kv.first) + "=" + util::url_encode(kv.second);
    }
    if (!sas_.empty() && key_.empty()) query += (query.empty() ? "?" : "&") + sas_;
    r.method = method;
    r.url = origin_ + path + query;

    if (!key_.empty()) {
      auto hv = [&](const char *name) {
        for (auto &kv : hs)
          if (util::lower(kv.first) == name) return util::trim(kv.second);
        return std::string();
      };
      int64_t len = r.body_file.empty() ? (int64_t)r.body.size() : r.body_len;
      std::string cl = len > 0 ? std::to_string(len) : "";
      std::vector<std::pair<std::string, std::string>> ms;
      for (auto &kv : hs) {
        std::string n = util::lower(kv.first);
        if (util::starts_with(n, "x-ms-")) ms.push_back({n, util::trim(kv.second)});
      }
      std::sort(ms.begin(), ms.end());
      std::string canon_headers;
      for (auto &kv : ms) canon_headers += kv.first + ":" + kv.second + "\n";
      std::string canon_res = "/" + site_.account + path;
      Query qs = q;
      for (auto &kv : qs) kv.first = util::lower(kv.first);
      std::sort(qs.begin(), qs.end());
      for (size_t i = 0; i < qs.size(); i++) {
        if (i > 0 && qs[i].first == qs[i - 1].first) { canon_res += "," + qs[i].second; continue; }
        canon_res += "\n" + qs[i].first + ":" + qs[i].second;
      }
      std::string sts = method + "\n" + hv("content-encoding") + "\n" + hv("content-language") + "\n" + cl +
                        "\n" + hv("content-md5") + "\n" + hv("content-type") + "\n\n" +
                        hv("if-modified-since") + "\n" + hv("if-match") + "\n" + hv("if-none-match") + "\n" +
                        hv("if-unmodified-since") + "\n" + hv("range") + "\n" + canon_headers + canon_res;
      std::string sig = util::base64(util::hmac_sha256(key_, sts));
      hs.push_back({"Authorization", "SharedKey " + site_.account + ":" + sig});
    }
    r.headers = hs;
  }

  HttpResponse call(Http &h, const std::string &method, const std::string &container, const std::string &key,
                    const Query &q, HttpRequest &r) {
    sign(method, container, key, q, r);
    return h.perform(r);
  }

  Result error(const HttpResponse &resp) {
    if (resp.cancelled) return cancelled();
    Result s;
    if (resp.status == 0) {
      s.error = "Can't reach " + origin_ + ": " + resp.error;
      return s;
    }
    util::Xml x;
    std::string code = resp.header("x-ms-error-code"), msg;
    if (util::parse_xml(resp.body, x)) {
      if (code.empty()) code = x.get("Code");
      msg = x.get("Message");
    }
    s.not_found = resp.status == 404;
    s.error = friendly_azure_error(code, msg, resp.status);
    return s;
  }

  Result upload_blocks(Http &h, const std::string &file, int64_t size, const std::string &container,
                       const std::string &key, Progress p, const std::atomic<bool> *cancel) {
    int64_t block = std::max(kMinBlock, (size + 49999) / 50000);
    block = (block + (1 << 20) - 1) / (1 << 20) * (1 << 20);
    std::vector<std::string> ids;
    std::string run = util::random_hex(4);
    for (int64_t off = 0, n = 0; off < size; off += block, n++) {
      if (cancel && cancel->load()) return cancelled();
      int64_t len = std::min(block, size - off);
      char idbuf[64];
      snprintf(idbuf, sizeof idbuf, "%s-%08lld", run.c_str(), (long long)n);  // ids must be equal length
      std::string id = util::base64(idbuf);
      HttpRequest br;
      br.body_file = file;
      br.body_offset = off;
      br.body_len = len;
      br.cancel = cancel;
      if (p) br.progress = [&, off](int64_t d, int64_t) { p(off + d, size); };
      HttpResponse bres;
      for (int tries = 0; tries < 3; tries++) {
        bres = call(h, "PUT", container, key, {{"comp", "block"}, {"blockid", id}}, br);
        if (bres.ok() || bres.cancelled || (bres.status >= 400 && bres.status < 500)) break;
      }
      if (!bres.ok()) return error(bres);  // uncommitted blocks expire on their own
      ids.push_back(id);
    }
    std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><BlockList>";
    for (const std::string &id : ids) body += "<Latest>" + id + "</Latest>";
    body += "</BlockList>";
    HttpRequest lr;
    lr.body = body;
    lr.headers.push_back({"x-ms-blob-content-type", mime_type(key)});
    lr.timeout_s = 600;
    HttpResponse resp = call(h, "PUT", container, key, {{"comp", "blocklist"}}, lr);
    if (!resp.ok()) return error(resp);
    return {};
  }
};

}  // namespace

std::unique_ptr<Remote> make_azure(const Site &s) { return std::unique_ptr<Remote>(new Azure(s)); }

bool parse_azure_connection_string(const std::string &cs, Site &s) {
  std::map<std::string, std::string> kv;
  for (const std::string &part : util::split(cs, ';')) {
    size_t eq = part.find('=');
    if (eq == std::string::npos) continue;
    kv[util::lower(util::trim(part.substr(0, eq)))] = util::trim(part.substr(eq + 1));
  }
  if (util::lower(kv["usedevelopmentstorage"]) == "true") {
    s.account = kDevAccount;
    s.account_key = kDevKey;
    s.blob_endpoint = std::string("http://127.0.0.1:10000/") + kDevAccount;
    s.sas.clear();
    return true;
  }
  std::string account = kv["accountname"];
  std::string blob = kv["blobendpoint"];
  if (account.empty() && !blob.empty()) {
    // https://<account>.blob.core.windows.net/
    size_t a = blob.find("://");
    std::string host = blob.substr(a == std::string::npos ? 0 : a + 3);
    account = host.substr(0, host.find('.'));
  }
  if (account.empty()) return false;
  s.account = account;
  s.account_key = kv["accountkey"];
  s.sas = kv["sharedaccesssignature"];
  if (!blob.empty()) {
    s.blob_endpoint = blob;
  } else {
    std::string proto = kv.count("defaultendpointsprotocol") ? kv["defaultendpointsprotocol"] : "https";
    std::string suffix = kv.count("endpointsuffix") ? kv["endpointsuffix"] : "core.windows.net";
    s.blob_endpoint = suffix == "core.windows.net" && proto == "https"
                          ? "" : proto + "://" + account + ".blob." + suffix;
  }
  return true;
}
