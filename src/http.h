// http.h - a small blocking HTTP client on top of libcurl.
//
// One Http object per thread; it keeps its connection alive between
// requests. Request bodies come from a string or from a byte range of a
// file; responses go to a string or straight into a file.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct HttpRequest {
  std::string method = "GET";
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;

  // Body: either `body`, or `body_file` from `body_offset`, `body_len` bytes.
  std::string body;
  std::string body_file;
  int64_t body_offset = 0, body_len = 0;

  // Response body goes to this file (opened by the caller) instead of `body`.
  FILE *sink = nullptr;

  // Called with (bytes done, bytes total) for the transfer that matters
  // (upload for PUT/POST with a body, download otherwise).
  std::function<void(int64_t, int64_t)> progress;
  const std::atomic<bool> *cancel = nullptr;
  long timeout_s = 0;  // 0 = no total limit (big transfers); stalls still abort
};

struct HttpResponse {
  long status = 0;              // 0 = no response (see error)
  std::string error;            // transport error text, empty if we got a response
  std::map<std::string, std::string> headers;  // names lowercased
  std::string body;
  bool cancelled = false;

  bool ok() const { return status >= 200 && status < 300; }
  std::string header(const std::string &lower_name) const;
};

class Http {
 public:
  Http();
  ~Http();
  Http(const Http &) = delete;
  Http &operator=(const Http &) = delete;
  HttpResponse perform(const HttpRequest &req);

  static void global_init();
  static bool verbose;  // FLEXPLORER_DEBUG=1: log requests to stderr

 private:
  void *curl_;
};
