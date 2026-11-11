// http.cpp - see http.h

#include "http.h"

#include "util.h"

#include <curl/curl.h>

#include <cstdio>
#include <cstring>

bool Http::verbose = false;

std::string HttpResponse::header(const std::string &n) const {
  auto it = headers.find(n);
  return it == headers.end() ? "" : it->second;
}

void Http::global_init() {
  curl_global_init(CURL_GLOBAL_DEFAULT);
  const char *d = getenv("FLEXPLORER_DEBUG");
  verbose = d && *d && strcmp(d, "0") != 0;
}

Http::Http() : curl_(curl_easy_init()) {}
Http::~Http() { curl_easy_cleanup((CURL *)curl_); }

namespace {

struct Ctx {
  const HttpRequest *req;
  HttpResponse *resp;
  FILE *src = nullptr;
  int64_t src_left = 0;
  size_t mem_pos = 0;
  bool upload = false;
  bool write_failed = false;
};

size_t on_write(char *p, size_t sz, size_t n, void *u) {
  Ctx *c = (Ctx *)u;
  size_t len = sz * n;
  // Error responses always go to memory so they can be parsed and shown.
  if (c->req->sink && c->resp->status >= 200 && c->resp->status < 300) {
    if (fwrite(p, 1, len, c->req->sink) != len) {
      c->write_failed = true;
      return 0;
    }
    return len;
  }
  if (c->resp->body.size() < (8u << 20)) c->resp->body.append(p, len);
  return len;
}

size_t on_read(char *p, size_t sz, size_t n, void *u) {
  Ctx *c = (Ctx *)u;
  size_t want = sz * n;
  if (c->src) {
    if (c->src_left <= 0) return 0;
    if ((int64_t)want > c->src_left) want = (size_t)c->src_left;
    size_t got = fread(p, 1, want, c->src);
    if (got == 0) return CURL_READFUNC_ABORT;  // file shrank under us
    c->src_left -= (int64_t)got;
    return got;
  }
  const std::string &b = c->req->body;
  size_t left = b.size() - c->mem_pos;
  if (want > left) want = left;
  memcpy(p, b.data() + c->mem_pos, want);
  c->mem_pos += want;
  return want;
}

int on_seek(void *u, curl_off_t off, int origin) {
  // Lets curl rewind the body when it must resend it (redirect, auth retry).
  Ctx *c = (Ctx *)u;
  if (origin != SEEK_SET) return CURL_SEEKFUNC_CANTSEEK;
  if (c->src) {
    if (fseeko(c->src, c->req->body_offset + off, SEEK_SET) != 0) return CURL_SEEKFUNC_FAIL;
    c->src_left = c->req->body_len - off;
  } else {
    c->mem_pos = (size_t)off;
  }
  return CURL_SEEKFUNC_OK;
}

size_t on_header(char *p, size_t sz, size_t n, void *u) {
  Ctx *c = (Ctx *)u;
  size_t len = sz * n;
  std::string line(p, len);
  if (util::starts_with(line, "HTTP/")) {
    // A new response (e.g. after "100 Continue"): forget earlier headers.
    c->resp->headers.clear();
    long code = 0;
    size_t sp = line.find(' ');
    if (sp != std::string::npos) code = strtol(line.c_str() + sp + 1, nullptr, 10);
    c->resp->status = code;
    return len;
  }
  size_t colon = line.find(':');
  if (colon != std::string::npos) {
    std::string k = util::lower(util::trim(line.substr(0, colon)));
    c->resp->headers[k] = util::trim(line.substr(colon + 1));
  }
  return len;
}

int on_progress(void *u, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln) {
  Ctx *c = (Ctx *)u;
  if (c->req->cancel && c->req->cancel->load()) return 1;
  if (c->req->progress) {
    if (c->upload) c->req->progress(uln, ult ? ult : c->req->body_len);
    else if (c->resp->status >= 200 && c->resp->status < 300) c->req->progress(dln, dlt);
  }
  return 0;
}

}  // namespace

HttpResponse Http::perform(const HttpRequest &req) {
  HttpResponse resp;
  CURL *h = (CURL *)curl_;
  curl_easy_reset(h);

  Ctx ctx;
  ctx.req = &req;
  ctx.resp = &resp;

  bool has_body = !req.body_file.empty() || !req.body.empty();
  if (!req.body_file.empty()) {
    ctx.src = fopen(req.body_file.c_str(), "rb");
    if (!ctx.src) {
      resp.error = "Can't read " + req.body_file + ": " + strerror(errno);
      return resp;
    }
    if (fseeko(ctx.src, req.body_offset, SEEK_SET) != 0) {
      fclose(ctx.src);
      resp.error = "Can't read " + req.body_file;
      return resp;
    }
    ctx.src_left = req.body_len;
  }
  int64_t body_size = req.body_file.empty() ? (int64_t)req.body.size() : req.body_len;
  ctx.upload = has_body;

  curl_easy_setopt(h, CURLOPT_URL, req.url.c_str());
  curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 20L);
  // Abort if the transfer stalls (< 1 byte/s for 60 s) instead of hanging.
  curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
  curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 60L);
  if (req.timeout_s) curl_easy_setopt(h, CURLOPT_TIMEOUT, req.timeout_s);
  curl_easy_setopt(h, CURLOPT_USERAGENT, "flexplorer/" FLEX_VERSION);
  curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");  // let curl decompress listings
  curl_easy_setopt(h, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
  if (verbose) curl_easy_setopt(h, CURLOPT_VERBOSE, 1L);

  if (req.method == "GET") {
    curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
  } else if (req.method == "HEAD") {
    curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
  } else if (req.method == "PUT" || req.method == "POST") {
    // Always stream the body with an exact Content-Length (signatures need it).
    if (req.method == "PUT") curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
    else curl_easy_setopt(h, CURLOPT_POST, 1L);
    if (req.method == "PUT") curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)body_size);
    else curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_size);
    curl_easy_setopt(h, CURLOPT_READFUNCTION, on_read);
    curl_easy_setopt(h, CURLOPT_READDATA, &ctx);
    curl_easy_setopt(h, CURLOPT_SEEKFUNCTION, on_seek);
    curl_easy_setopt(h, CURLOPT_SEEKDATA, &ctx);
  } else {
    curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, req.method.c_str());
  }

  struct curl_slist *hl = nullptr;
  for (auto &kv : req.headers) hl = curl_slist_append(hl, (kv.first + ": " + kv.second).c_str());
  // curl adds these by default; signed requests must not get surprises.
  hl = curl_slist_append(hl, "Expect:");
  if (req.method == "POST") {
    bool has_ct = false;
    for (auto &kv : req.headers) has_ct |= util::lower(kv.first) == "content-type";
    if (!has_ct) hl = curl_slist_append(hl, "Content-Type:");
  }
  curl_easy_setopt(h, CURLOPT_HTTPHEADER, hl);

  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_write);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &ctx);
  curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(h, CURLOPT_HEADERDATA, &ctx);
  curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_progress);
  curl_easy_setopt(h, CURLOPT_XFERINFODATA, &ctx);

  CURLcode rc = curl_easy_perform(h);
  curl_slist_free_all(hl);
  if (ctx.src) fclose(ctx.src);

  if (rc == CURLE_ABORTED_BY_CALLBACK) {
    resp.cancelled = true;
    resp.error = "Cancelled";
  } else if (ctx.write_failed) {
    resp.error = std::string("Can't write the file: ") + strerror(errno);
    resp.status = 0;
  } else if (rc != CURLE_OK) {
    resp.error = curl_easy_strerror(rc);
    resp.status = 0;
  } else {
    long code = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    resp.status = code;
  }
  return resp;
}
