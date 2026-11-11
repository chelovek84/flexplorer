// util.h - small string, time, crypto and XML helpers shared by everything.
#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

namespace util {

// ---- strings
std::string lower(std::string s);
std::string trim(const std::string &s);
bool starts_with(const std::string &s, const std::string &p);
bool ends_with(const std::string &s, const std::string &p);
std::vector<std::string> split(const std::string &s, char sep);
std::string basename_of(const std::string &p);  // "a/b/" -> "b"
std::string dirname_of(const std::string &p);   // "/a/b" -> "/a"
std::string join_path(const std::string &dir, const std::string &name);
std::string tilde(const std::string &p);        // "/home/me/x" -> "~/x"
std::string lower_ext(const std::string &name);

// Case-insensitive "natural" compare: "file2" < "file10".
int natural_cmp(const std::string &a, const std::string &b);
bool icontains(const std::string &hay, const std::string &needle);

// ---- formatting
std::string human_size(int64_t bytes);           // "1.4 MB"
std::string human_rate(double bytes_per_sec);    // "12.3 MB/s"
std::string human_duration(double seconds);      // "1:05", "2:03:10"
std::string format_mtime(time_t t);              // "2026-11-11 17:20" (local time)
std::string with_commas(int64_t n);              // "1,234,567"

// ---- encodings
// RFC 3986 percent-encoding. Unreserved characters (and '/' when keep_slash)
// are left alone, everything else becomes %XX with uppercase hex.
std::string url_encode(const std::string &s, bool keep_slash = false);
std::string url_decode(const std::string &s);
std::string base64(const std::string &bin);
std::string base64_decode(const std::string &s);  // empty on bad input
std::string hex(const std::string &bin);

// ---- crypto (OpenSSL)
std::string sha256(const std::string &data);  // raw 32 bytes
std::string md5(const std::string &data);     // raw 16 bytes
std::string hmac_sha256(const std::string &key, const std::string &data);  // raw
// SHA-256 of a byte range of a file (hex). Empty on error.
std::string sha256_file_hex(const std::string &path, int64_t offset, int64_t len);

// ---- time
std::string iso8601_basic(time_t t);  // 20261111T172000Z (SigV4)
std::string rfc1123(time_t t);        // Wed, 11 Nov 2026 17:20:00 GMT
std::string iso8601_z(time_t t);      // 2026-11-11T17:20:00Z
time_t parse_iso8601(const std::string &s);  // 2026-11-11T17:20:00.000Z
time_t parse_rfc1123(const std::string &s);

// ---- XML (libxml2). A tiny DOM, enough for S3/Azure list responses.
struct Xml {
  std::string name, text;
  std::vector<Xml> kids;
  const Xml *child(const char *n) const;             // first child with this name
  std::vector<const Xml *> all(const char *n) const;  // all direct children
  std::string get(const char *n) const;               // text of child, or ""
};
bool parse_xml(const std::string &doc, Xml &root);  // false if malformed
std::string xml_escape(const std::string &s);

// Unique-ish random id, hex.
std::string random_hex(int bytes);

}  // namespace util
