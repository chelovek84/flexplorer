// s3.cpp - Amazon S3 and S3-compatible storage (Wasabi, MinIO, R2, ...)
// over the REST API, signed with AWS Signature Version 4.

#include "backend.h"
#include "mime.h"
#include "util.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <sys/stat.h>

namespace {

using Query = std::vector<std::pair<std::string, std::string>>;

const int64_t kSinglePutMax = 64ll << 20;  // bigger files use multipart upload
const int64_t kMinPart = 16ll << 20;

bool looks_like_region(const std::string &s) {
  // us-east-1, eu-central-2, ap-southeast-1, us-gov-west-1, ...
  auto parts = util::split(s, '-');
  if (parts.size() < 3 || parts[0].size() != 2) return false;
  for (char c : parts[0]) if (!islower((unsigned char)c)) return false;
  const std::string &last = parts.back();
  if (last.empty()) return false;
  for (char c : last) if (!isdigit((unsigned char)c)) return false;
  return true;
}

std::string friendly_s3_error(const std::string &code, const std::string &msg, long status) {
  if (code == "InvalidAccessKeyId") return "The access key ID is not known to this server.";
  if (code == "SignatureDoesNotMatch") return "The secret key doesn't match the access key.";
  if (code == "AccessDenied") return "Access denied." + (msg.empty() || msg == "Access Denied" ? "" : " " + msg);
  if (code == "NoSuchBucket") return "That bucket doesn't exist.";
  if (code == "NoSuchKey") return "That file doesn't exist any more.";
  if (code == "BucketNotEmpty") return "The bucket isn't empty. Delete its contents first.";
  if (code == "BucketAlreadyExists") return "That bucket name is taken (bucket names are global).";
  if (code == "BucketAlreadyOwnedByYou") return "You already own a bucket with that name.";
  if (code == "InvalidBucketName") return "That isn't a valid bucket name (use 3-63 lowercase letters, digits, '-' and '.').";
  if (code == "RequestTimeTooSkewed") return "Your computer's clock is too far off for the server. Check the system time.";
  if (code == "EntityTooLarge") return "The file is too large for this operation.";
  if (!msg.empty()) return msg + (code.empty() ? "" : " (" + code + ")");
  if (!code.empty()) return code;
  switch (status) {
    case 400: return "The server rejected the request (400).";
    case 401: case 403: return "Access denied (" + std::to_string(status) + ").";
    case 404: return "Not found.";
    case 405: return "The server doesn't allow this operation.";
    case 409: return "Conflict (409).";
    case 501: return "The server doesn't support this operation.";
  }
  return "Server error " + std::to_string(status) + ".";
}

class S3 : public Remote {
 public:
  explicit S3(const Site &s) : Remote(s) {
    std::string ep = util::trim(s.endpoint);
    while (!ep.empty() && ep.back() == '/') ep.pop_back();
    aws_ = ep.empty();
    if (util::starts_with(ep, "http://")) { scheme_ = "http"; ep = ep.substr(7); }
    else if (util::starts_with(ep, "https://")) ep = ep.substr(8);
    size_t sl = ep.find('/');
    if (sl != std::string::npos) ep = ep.substr(0, sl);
    host_ = ep;

    region_ = util::trim(s.region);
    if (region_.empty()) {
      for (const std::string &label : util::split(util::lower(host_), '.'))
        if (looks_like_region(label)) { region_ = label; break; }
    }
    if (region_.empty()) region_ = "us-east-1";
    if (aws_) host_ = "s3." + region_ + ".amazonaws.com";
    path_style_ = s.path_style;
  }

  Result list(Http &h, const std::string &path, std::vector<Entry> &out) override {
    out.clear();
    if (path.empty()) return list_buckets(h, out);
    std::string bucket, key;
    split_bucket(path, bucket, key);
    std::string prefix = key.empty() ? "" : key + "/";
    std::string token;
    for (;;) {
      Query q = {{"list-type", "2"}, {"delimiter", "/"}, {"prefix", prefix}, {"max-keys", "1000"}};
      if (!token.empty()) q.push_back({"continuation-token", token});
      HttpRequest r;
      HttpResponse resp = call(h, "GET", bucket, "", q, r, kEmptyHash);
      if (!resp.ok()) return error(resp);
      util::Xml x;
      if (!util::parse_xml(resp.body, x)) return Result::fail("The server sent a listing that isn't valid XML.");
      for (const util::Xml *c : x.all("CommonPrefixes")) {
        std::string p = c->get("Prefix");
        std::string name = p.substr(std::min(prefix.size(), p.size()));
        while (!name.empty() && name.back() == '/') name.pop_back();
        if (name.empty()) continue;
        Entry e;
        e.kind = Entry::DIR;
        e.name = name;
        out.push_back(e);
      }
      for (const util::Xml *c : x.all("Contents")) {
        std::string k = c->get("Key");
        if (k == prefix || k.size() <= prefix.size()) continue;  // the folder marker itself
        Entry e;
        e.name = k.substr(prefix.size());
        e.size = strtoll(c->get("Size").c_str(), nullptr, 10);
        e.mtime = util::parse_iso8601(c->get("LastModified"));
        out.push_back(e);
      }
      if (x.get("IsTruncated") != "true") break;
      token = x.get("NextContinuationToken");
      if (token.empty()) break;
    }
    return {};
  }

  Result walk(Http &h, const std::string &path, std::vector<std::pair<std::string, Entry>> &out,
              const std::atomic<bool> *cancel) override {
    out.clear();
    std::string bucket, key;
    split_bucket(path, bucket, key);
    std::string prefix = key.empty() ? "" : key + "/";
    std::string token;
    for (;;) {
      if (cancel && cancel->load()) return cancelled();
      Query q = {{"list-type", "2"}, {"prefix", prefix}, {"max-keys", "1000"}};
      if (!token.empty()) q.push_back({"continuation-token", token});
      HttpRequest r;
      HttpResponse resp = call(h, "GET", bucket, "", q, r, kEmptyHash);
      if (!resp.ok()) return error(resp);
      util::Xml x;
      if (!util::parse_xml(resp.body, x)) return Result::fail("The server sent a listing that isn't valid XML.");
      for (const util::Xml *c : x.all("Contents")) {
        std::string k = c->get("Key");
        if (k.size() <= prefix.size()) continue;
        std::string rel = k.substr(prefix.size());
        Entry e;
        if (rel.back() == '/') {  // empty folder marker
          rel.pop_back();
          if (rel.empty()) continue;
          e.kind = Entry::DIR;
        } else {
          e.size = strtoll(c->get("Size").c_str(), nullptr, 10);
          e.mtime = util::parse_iso8601(c->get("LastModified"));
        }
        e.name = util::basename_of(rel);
        out.push_back({rel, e});
      }
      if (x.get("IsTruncated") != "true") break;
      token = x.get("NextContinuationToken");
      if (token.empty()) break;
    }
    return {};
  }

  Result stat(Http &h, const std::string &path, Entry &out) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    HttpRequest r;
    HttpResponse resp = call(h, "HEAD", bucket, key, {}, r, kEmptyHash);
    if (resp.status == 404) { Result s = Result::fail("Not found."); s.not_found = true; return s; }
    if (!resp.ok()) return error(resp);
    out = Entry();
    out.name = util::basename_of(key);
    out.size = strtoll(resp.header("content-length").c_str(), nullptr, 10);
    out.mtime = util::parse_rfc1123(resp.header("last-modified"));
    return {};
  }

  Result download(Http &h, const std::string &path, const std::string &local_file, Progress p,
                  const std::atomic<bool> *cancel) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    FILE *f = fopen(local_file.c_str(), "wb");
    if (!f) return Result::fail("Can't write " + util::tilde(local_file) + ": " + strerror(errno));
    HttpRequest r;
    r.sink = f;
    r.progress = p;
    r.cancel = cancel;
    HttpResponse resp = call(h, "GET", bucket, key, {}, r, kEmptyHash);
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
    std::string bucket, key;
    split_bucket(path, bucket, key);
    if (size > kSinglePutMax) return multipart(h, local_file, size, bucket, key, p, cancel);

    HttpRequest r;
    r.body_file = local_file;
    r.body_len = size;
    r.progress = p;
    r.cancel = cancel;
    r.headers.push_back({"Content-Type", mime_type(key)});
    HttpResponse resp = call(h, "PUT", bucket, key, {}, r, body_hash(local_file, 0, size));
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result remove_file(Http &h, const std::string &path) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    if (key.empty()) return Result::fail("Refusing to delete a bucket as a file.");
    HttpRequest r;
    HttpResponse resp = call(h, "DELETE", bucket, key, {}, r, kEmptyHash);
    if (resp.status == 404) { Result s; s.not_found = true; return s; }
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result remove_tree(Http &h, const std::string &path, const std::function<void(int)> &done_count,
                     const std::atomic<bool> *cancel) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    std::vector<std::pair<std::string, Entry>> all;
    Result st = walk(h, path, all, cancel);
    if (!st.ok()) return st;
    std::vector<std::string> keys;
    std::string prefix = key.empty() ? "" : key + "/";
    for (auto &kv : all) keys.push_back(prefix + kv.first + (kv.second.is_dir() ? "/" : ""));
    if (!key.empty()) keys.push_back(prefix);  // the folder's own marker, if there is one
    return delete_keys(h, bucket, keys, done_count, cancel);
  }

  Result delete_keys(Http &h, const std::string &bucket, const std::vector<std::string> &keys,
                     const std::function<void(int)> &done_count, const std::atomic<bool> *cancel) {
    // DeleteObjects: up to 1000 keys per request.
    int done = 0;
    for (size_t i = 0; i < keys.size(); i += 1000) {
      if (cancel && cancel->load()) return cancelled();
      size_t end = std::min(keys.size(), i + 1000);
      std::string body = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Delete><Quiet>true</Quiet>";
      for (size_t k = i; k < end; k++) body += "<Object><Key>" + util::xml_escape(keys[k]) + "</Key></Object>";
      body += "</Delete>";
      HttpRequest r;
      r.body = body;
      r.headers.push_back({"Content-MD5", util::base64(util::md5(body))});
      r.headers.push_back({"Content-Type", "application/xml"});
      HttpResponse resp = call(h, "POST", bucket, "", {{"delete", ""}}, r, util::hex(util::sha256(body)));
      if (resp.status == 501 || resp.status == 405) {
        // Not supported (some S3 look-alikes): one by one.
        for (size_t k = i; k < keys.size(); k++) {
          if (cancel && cancel->load()) return cancelled();
          Result s = remove_file(h, bucket + "/" + keys[k]);
          if (!s.ok() && !s.not_found) return s;
          if (done_count) done_count((int)k + 1);
        }
        return {};
      }
      if (!resp.ok()) return error(resp);
      util::Xml x;
      if (util::parse_xml(resp.body, x)) {
        for (const util::Xml *e : x.all("Error")) {
          if (e->get("Code") == "NoSuchKey") continue;
          return Result::fail(e->get("Key") + ": " + friendly_s3_error(e->get("Code"), e->get("Message"), 0));
        }
      }
      done = (int)end;
      if (done_count) done_count(done);
    }
    return {};
  }

  Result copy_file(Http &h, const std::string &from, const std::string &to) override {
    std::string fb, fk, tb, tk;
    split_bucket(from, fb, fk);
    split_bucket(to, tb, tk);
    HttpRequest r;
    r.headers.push_back({"x-amz-copy-source", "/" + fb + "/" + util::url_encode(fk, true)});
    HttpResponse resp = call(h, "PUT", tb, tk, {}, r, kEmptyHash);
    if (!resp.ok()) return error(resp);
    // CopyObject can fail with "200 OK" and an <Error> body.
    util::Xml x;
    if (util::parse_xml(resp.body, x) && x.name == "Error")
      return Result::fail(friendly_s3_error(x.get("Code"), x.get("Message"), 200));
    return {};
  }

  Result make_dir(Http &h, const std::string &path) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    if (key.empty()) return make_bucket(h, bucket);
    HttpRequest r;
    r.headers.push_back({"Content-Type", "application/x-directory"});
    HttpResponse resp = call(h, "PUT", bucket, key + "/", {}, r, kEmptyHash);
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result make_bucket(Http &h, const std::string &name) override {
    HttpRequest r;
    std::string reg = region_for(name);
    if (reg != "us-east-1") {
      r.body = "<CreateBucketConfiguration xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\">"
               "<LocationConstraint>" + reg + "</LocationConstraint></CreateBucketConfiguration>";
    }
    HttpResponse resp = call(h, "PUT", name, "", {}, r, util::hex(util::sha256(r.body)));
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result remove_bucket(Http &h, const std::string &name) override {
    HttpRequest r;
    HttpResponse resp = call(h, "DELETE", name, "", {}, r, kEmptyHash);
    if (!resp.ok()) return error(resp);
    return {};
  }

  Result share_link(const std::string &path, long seconds, std::string &url) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    if (seconds > 604800) seconds = 604800;  // SigV4 maximum: 7 days
    time_t now = time(nullptr);
    std::string date = util::iso8601_basic(now), day = date.substr(0, 8);
    std::string reg = region_for(bucket);
    std::string scope = day + "/" + reg + "/s3/aws4_request";
    std::string host = host_for(bucket);
    Query q = {{"X-Amz-Algorithm", "AWS4-HMAC-SHA256"},
               {"X-Amz-Credential", site_.access_key + "/" + scope},
               {"X-Amz-Date", date},
               {"X-Amz-Expires", std::to_string(seconds)},
               {"X-Amz-SignedHeaders", "host"}};
    std::string uri = canonical_uri(bucket, key);
    std::string cq = canonical_query(q);
    std::string creq = "GET\n" + uri + "\n" + cq + "\nhost:" + host + "\n\nhost\nUNSIGNED-PAYLOAD";
    std::string sts = "AWS4-HMAC-SHA256\n" + date + "\n" + scope + "\n" + util::hex(util::sha256(creq));
    std::string sig = util::hex(util::hmac_sha256(signing_key(day, reg), sts));
    url = scheme_ + "://" + host + uri + "?" + cq + "&X-Amz-Signature=" + sig;
    return {};
  }

  std::string object_url(const std::string &path) override {
    std::string bucket, key;
    split_bucket(path, bucket, key);
    return scheme_ + "://" + host_for(bucket) + canonical_uri(bucket, key);
  }

  // Exposed for the signature self-test (tests/sigv4_test.py).
  std::string debug_sign(const std::string &method, const std::string &bucket, const std::string &key,
                         const Query &q, HttpRequest &r, const std::string &payload_hash, time_t now) {
    sign(method, bucket, key, q, r, payload_hash, now);
    return r.url;
  }

 private:
  static constexpr const char *kEmptyHash =
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

  std::string scheme_ = "https";
  std::string host_;
  std::string region_;
  bool aws_ = false;
  bool path_style_ = true;
  std::mutex mu_;
  std::map<std::string, std::string> bucket_region_;  // learned from redirects

  static Result cancelled() { Result s = Result::fail("Cancelled"); s.cancelled = true; return s; }

  Result list_buckets(Http &h, std::vector<Entry> &out) {
    HttpRequest r;
    HttpResponse resp = call(h, "GET", "", "", {}, r, kEmptyHash);
    if (!resp.ok()) return error(resp);
    util::Xml x;
    if (!util::parse_xml(resp.body, x)) return Result::fail("The server sent a bucket list that isn't valid XML.");
    if (const util::Xml *bs = x.child("Buckets")) {
      for (const util::Xml *b : bs->all("Bucket")) {
        Entry e;
        e.kind = Entry::BUCKET;
        e.name = b->get("Name");
        e.mtime = util::parse_iso8601(b->get("CreationDate"));
        out.push_back(e);
      }
    }
    return {};
  }

  std::string region_for(const std::string &bucket) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = bucket_region_.find(bucket);
    return it == bucket_region_.end() ? region_ : it->second;
  }

  bool use_path_style(const std::string &bucket) const {
    // Dots break TLS wildcard certificates with virtual-hosted URLs.
    return path_style_ || bucket.empty() || bucket.find('.') != std::string::npos;
  }

  std::string host_for(const std::string &bucket) {
    std::string h = host_;
    if (aws_) {
      std::string reg = region_for(bucket);
      h = "s3." + reg + ".amazonaws.com";
    }
    if (!use_path_style(bucket)) h = bucket + "." + h;
    return h;
  }

  std::string canonical_uri(const std::string &bucket, const std::string &key) const {
    std::string u = "/";
    if (!bucket.empty() && use_path_style(bucket)) u += bucket + (key.empty() ? "" : "/");
    if (!bucket.empty() && use_path_style(bucket) && key.empty()) return u;
    return u + util::url_encode(key, true);
  }

  static std::string canonical_query(Query q) {
    for (auto &kv : q) {
      kv.first = util::url_encode(kv.first);
      kv.second = util::url_encode(kv.second);
    }
    std::sort(q.begin(), q.end());
    std::string s;
    for (auto &kv : q) {
      if (!s.empty()) s += '&';
      s += kv.first + "=" + kv.second;
    }
    return s;
  }

  std::string signing_key(const std::string &day, const std::string &reg) const {
    std::string k = util::hmac_sha256("AWS4" + site_.secret_key, day);
    k = util::hmac_sha256(k, reg);
    k = util::hmac_sha256(k, "s3");
    return util::hmac_sha256(k, "aws4_request");
  }

  std::string body_hash(const std::string &file, int64_t off, int64_t len) const {
    // Over HTTPS the transport already protects the body; skip hashing it.
    if (scheme_ == "https") return "UNSIGNED-PAYLOAD";
    std::string hsh = util::sha256_file_hex(file, off, len);
    return hsh.empty() ? "UNSIGNED-PAYLOAD" : hsh;
  }

  void sign(const std::string &method, const std::string &bucket, const std::string &key,
            const Query &q, HttpRequest &r, const std::string &payload_hash, time_t now) {
    std::string host = host_for(bucket);
    std::string uri = canonical_uri(bucket, key);
    std::string cq = canonical_query(q);
    std::string date = util::iso8601_basic(now), day = date.substr(0, 8);
    std::string reg = region_for(bucket);

    // Drop headers from a previous attempt, keep the caller's.
    std::vector<std::pair<std::string, std::string>> hs;
    for (auto &kv : r.headers) {
      std::string n = util::lower(kv.first);
      if (n == "host" || n == "x-amz-date" || n == "x-amz-content-sha256" || n == "authorization") continue;
      hs.push_back(kv);
    }
    hs.push_back({"x-amz-date", date});
    hs.push_back({"x-amz-content-sha256", payload_hash});
    r.headers = hs;

    std::vector<std::pair<std::string, std::string>> canon = {{"host", host}};
    for (auto &kv : hs) {
      std::string n = util::lower(kv.first);
      if (util::starts_with(n, "x-amz-") || n == "content-md5" || n == "content-type")
        canon.push_back({n, util::trim(kv.second)});
    }
    std::sort(canon.begin(), canon.end());
    std::string ch, sh;
    for (auto &kv : canon) {
      ch += kv.first + ":" + kv.second + "\n";
      if (!sh.empty()) sh += ';';
      sh += kv.first;
    }
    std::string creq = method + "\n" + uri + "\n" + cq + "\n" + ch + "\n" + sh + "\n" + payload_hash;
    std::string scope = day + "/" + reg + "/s3/aws4_request";
    std::string sts = "AWS4-HMAC-SHA256\n" + date + "\n" + scope + "\n" + util::hex(util::sha256(creq));
    std::string sig = util::hex(util::hmac_sha256(signing_key(day, reg), sts));
    r.headers.push_back({"Authorization", "AWS4-HMAC-SHA256 Credential=" + site_.access_key + "/" + scope +
                                              ", SignedHeaders=" + sh + ", Signature=" + sig});
    r.method = method;
    r.url = scheme_ + "://" + host + uri + (cq.empty() ? "" : "?" + cq);
  }

  // Signs and sends; follows one "wrong region" answer from AWS.
  HttpResponse call(Http &h, const std::string &method, const std::string &bucket, const std::string &key,
                    const Query &q, HttpRequest &r, const std::string &payload_hash) {
    HttpResponse resp;
    for (int attempt = 0; attempt < 2; attempt++) {
      sign(method, bucket, key, q, r, payload_hash, time(nullptr));
      if (r.sink) { fflush(r.sink); rewind(r.sink); }
      resp = h.perform(r);
      if (resp.cancelled || resp.ok() || bucket.empty()) break;
      std::string reg = resp.header("x-amz-bucket-region");
      if (reg.empty() && (resp.status == 301 || resp.status == 400)) {
        util::Xml x;
        if (util::parse_xml(resp.body, x)) reg = x.get("Region");
      }
      if (reg.empty() || reg == region_for(bucket)) break;
      std::lock_guard<std::mutex> l(mu_);
      bucket_region_[bucket] = reg;
    }
    return resp;
  }

  Result error(const HttpResponse &resp) {
    Result s;
    if (resp.cancelled) return cancelled();
    if (resp.status == 0) {
      s.error = "Can't reach " + host_ + ": " + resp.error;
      return s;
    }
    util::Xml x;
    std::string code, msg;
    if (util::parse_xml(resp.body, x)) {
      code = x.get("Code");
      msg = x.get("Message");
    }
    s.not_found = resp.status == 404;
    s.error = friendly_s3_error(code, msg, resp.status);
    return s;
  }

  Result multipart(Http &h, const std::string &file, int64_t size, const std::string &bucket,
                   const std::string &key, Progress p, const std::atomic<bool> *cancel) {
    HttpRequest r;
    r.headers.push_back({"Content-Type", mime_type(key)});
    HttpResponse resp = call(h, "POST", bucket, key, {{"uploads", ""}}, r, kEmptyHash);
    if (!resp.ok()) return error(resp);
    util::Xml x;
    if (!util::parse_xml(resp.body, x) || x.get("UploadId").empty())
      return Result::fail("The server didn't start the multipart upload.");
    std::string upload_id = x.get("UploadId");

    int64_t part = std::max(kMinPart, (size + 9999) / 10000);
    part = (part + (1 << 20) - 1) / (1 << 20) * (1 << 20);  // whole MiB
    std::vector<std::string> etags;
    Result st;
    for (int64_t off = 0, n = 1; off < size; off += part, n++) {
      int64_t len = std::min(part, size - off);
      HttpRequest pr;
      pr.body_file = file;
      pr.body_offset = off;
      pr.body_len = len;
      pr.cancel = cancel;
      if (p) pr.progress = [&, off](int64_t d, int64_t) { p(off + d, size); };
      Query pq = {{"partNumber", std::to_string(n)}, {"uploadId", upload_id}};
      HttpResponse pres;
      for (int tries = 0; tries < 3; tries++) {  // a part is cheap to resend
        pres = call(h, "PUT", bucket, key, pq, pr, body_hash(file, off, len));
        if (pres.ok() || pres.cancelled || (pres.status >= 400 && pres.status < 500)) break;
      }
      if (!pres.ok()) { st = error(pres); break; }
      etags.push_back(pres.header("etag"));
    }
    if (st.ok() && cancel && cancel->load()) st = cancelled();
    if (!st.ok()) {
      HttpRequest ar;
      call(h, "DELETE", bucket, key, {{"uploadId", upload_id}}, ar, kEmptyHash);
      return st;
    }
    std::string body = "<CompleteMultipartUpload>";
    for (size_t i = 0; i < etags.size(); i++)
      body += "<Part><PartNumber>" + std::to_string(i + 1) + "</PartNumber><ETag>" +
              util::xml_escape(etags[i]) + "</ETag></Part>";
    body += "</CompleteMultipartUpload>";
    HttpRequest cr;
    cr.body = body;
    cr.headers.push_back({"Content-Type", "application/xml"});
    cr.timeout_s = 600;
    resp = call(h, "POST", bucket, key, {{"uploadId", upload_id}}, cr, util::hex(util::sha256(body)));
    if (!resp.ok()) return error(resp);
    if (util::parse_xml(resp.body, x) && x.name == "Error")
      return Result::fail(friendly_s3_error(x.get("Code"), x.get("Message"), 200));
    return {};
  }
};

}  // namespace

std::unique_ptr<Remote> make_s3(const Site &s) { return std::unique_ptr<Remote>(new S3(s)); }

// Used only by "flexplorer --sigv4-selftest" (see tests/).
std::string s3_debug_sign(const Site &site, const std::string &method, const std::string &bucket,
                          const std::string &key, const std::vector<std::pair<std::string, std::string>> &q,
                          std::vector<std::pair<std::string, std::string>> &headers,
                          const std::string &payload_hash, time_t now) {
  S3 s(site);
  HttpRequest r;
  r.headers = headers;
  std::string url = s.debug_sign(method, bucket, key, q, r, payload_hash, now);
  headers = r.headers;
  return url;
}
