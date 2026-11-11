// util.cpp - see util.h

#include "util.h"

#include <libxml/parser.h>
#include <libxml/tree.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace util {

// ---------------------------------------------------------------- strings

std::string lower(std::string s) {
  for (char &c : s) c = (char)tolower((unsigned char)c);
  return s;
}

std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace((unsigned char)s[a])) a++;
  while (b > a && isspace((unsigned char)s[b - 1])) b--;
  return s.substr(a, b - a);
}

bool starts_with(const std::string &s, const std::string &p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

bool ends_with(const std::string &s, const std::string &p) {
  return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::vector<std::string> split(const std::string &s, char sep) {
  std::vector<std::string> out;
  size_t a = 0;
  for (;;) {
    size_t b = s.find(sep, a);
    out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
    if (b == std::string::npos) break;
    a = b + 1;
  }
  return out;
}

std::string basename_of(const std::string &p) {
  std::string s = p;
  while (s.size() > 1 && s.back() == '/') s.pop_back();
  size_t k = s.rfind('/');
  return k == std::string::npos ? s : s.substr(k + 1);
}

std::string dirname_of(const std::string &p) {
  std::string s = p;
  while (s.size() > 1 && s.back() == '/') s.pop_back();
  size_t k = s.rfind('/');
  if (k == std::string::npos) return "";
  if (k == 0) return "/";
  return s.substr(0, k);
}

std::string join_path(const std::string &dir, const std::string &name) {
  if (dir.empty()) return name;
  if (dir.back() == '/') return dir + name;
  return dir + "/" + name;
}

std::string tilde(const std::string &p) {
  const char *home = getenv("HOME");
  if (home && *home) {
    std::string h = home;
    if (p == h) return "~";
    if (starts_with(p, h + "/")) return "~" + p.substr(h.size());
  }
  return p;
}

std::string lower_ext(const std::string &name) {
  size_t d = name.rfind('.');
  if (d == std::string::npos || d == 0) return "";
  return lower(name.substr(d + 1));
}

int natural_cmp(const std::string &a, const std::string &b) {
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    unsigned char ca = a[i], cb = b[j];
    if (isdigit(ca) && isdigit(cb)) {
      size_t si = i, sj = j;
      while (si < a.size() && a[si] == '0') si++;
      while (sj < b.size() && b[sj] == '0') sj++;
      size_t ei = si, ej = sj;
      while (ei < a.size() && isdigit((unsigned char)a[ei])) ei++;
      while (ej < b.size() && isdigit((unsigned char)b[ej])) ej++;
      if (ei - si != ej - sj) return ei - si < ej - sj ? -1 : 1;
      int c = a.compare(si, ei - si, b, sj, ej - sj);
      if (c) return c < 0 ? -1 : 1;
      i = ei;
      j = ej;
      continue;
    }
    int la = tolower(ca), lb = tolower(cb);
    if (la != lb) return la < lb ? -1 : 1;
    i++;
    j++;
  }
  if (i < a.size()) return 1;
  if (j < b.size()) return -1;
  return a.compare(b) < 0 ? -1 : (a == b ? 0 : 1);
}

bool icontains(const std::string &hay, const std::string &needle) {
  if (needle.empty()) return true;
  return lower(hay).find(lower(needle)) != std::string::npos;
}

// ---------------------------------------------------------------- formatting

std::string human_size(int64_t n) {
  if (n < 0) return "";
  if (n < 1000) return std::to_string(n) + " B";
  static const char *units[] = {"KB", "MB", "GB", "TB", "PB"};
  double v = (double)n;
  int u = -1;
  while (v >= 1000 && u < 4) { v /= 1000; u++; }
  char b[32];
  snprintf(b, sizeof b, v < 10 ? "%.1f %s" : "%.0f %s", v, units[u]);
  return b;
}

std::string human_rate(double r) {
  if (r <= 0) return "";
  return human_size((int64_t)r) + "/s";
}

std::string human_duration(double s) {
  if (s < 0 || !std::isfinite(s)) return "";
  long t = (long)(s + 0.5);
  char b[32];
  if (t >= 3600) snprintf(b, sizeof b, "%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60);
  else snprintf(b, sizeof b, "%ld:%02ld", t / 60, t % 60);
  return b;
}

std::string format_mtime(time_t t) {
  if (t <= 0) return "";
  struct tm tm;
  localtime_r(&t, &tm);
  char b[32];
  strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
  return b;
}

std::string with_commas(int64_t n) {
  std::string s = std::to_string(n < 0 ? -n : n), o;
  int k = 0;
  for (size_t i = s.size(); i-- > 0;) {
    o.insert(o.begin(), s[i]);
    if (++k % 3 == 0 && i > 0) o.insert(o.begin(), ',');
  }
  return n < 0 ? "-" + o : o;
}

// ---------------------------------------------------------------- encodings

std::string url_encode(const std::string &s, bool keep_slash) {
  static const char *hx = "0123456789ABCDEF";
  std::string o;
  o.reserve(s.size() * 3 / 2);
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || (keep_slash && c == '/')) {
      o += (char)c;
    } else {
      o += '%';
      o += hx[c >> 4];
      o += hx[c & 15];
    }
  }
  return o;
}

std::string url_decode(const std::string &s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) &&
        isxdigit((unsigned char)s[i + 2])) {
      o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
      i += 2;
    } else if (s[i] == '+') {
      o += ' ';
    } else {
      o += s[i];
    }
  }
  return o;
}

std::string base64(const std::string &bin) {
  std::string out(4 * ((bin.size() + 2) / 3) + 1, '\0');
  int n = EVP_EncodeBlock((unsigned char *)&out[0], (const unsigned char *)bin.data(),
                          (int)bin.size());
  out.resize(n < 0 ? 0 : n);
  return out;
}

std::string base64_decode(const std::string &in) {
  std::string s;
  for (char c : in)
    if (!isspace((unsigned char)c)) s += c;
  if (s.empty() || s.size() % 4) return "";
  std::string out(s.size() / 4 * 3 + 1, '\0');
  int n = EVP_DecodeBlock((unsigned char *)&out[0], (const unsigned char *)s.data(), (int)s.size());
  if (n < 0) return "";
  size_t pad = 0;
  if (s.size() >= 1 && s[s.size() - 1] == '=') pad++;
  if (s.size() >= 2 && s[s.size() - 2] == '=') pad++;
  out.resize(n - pad);
  return out;
}

std::string hex(const std::string &bin) {
  static const char *hx = "0123456789abcdef";
  std::string o;
  o.reserve(bin.size() * 2);
  for (unsigned char c : bin) {
    o += hx[c >> 4];
    o += hx[c & 15];
  }
  return o;
}

// ---------------------------------------------------------------- crypto

static std::string digest(const EVP_MD *md, const std::string &data) {
  unsigned char out[EVP_MAX_MD_SIZE];
  unsigned int n = 0;
  EVP_Digest(data.data(), data.size(), out, &n, md, nullptr);
  return std::string((char *)out, n);
}

std::string sha256(const std::string &data) { return digest(EVP_sha256(), data); }
std::string md5(const std::string &data) { return digest(EVP_md5(), data); }

std::string hmac_sha256(const std::string &key, const std::string &data) {
  unsigned char out[EVP_MAX_MD_SIZE];
  unsigned int n = 0;
  HMAC(EVP_sha256(), key.data(), (int)key.size(), (const unsigned char *)data.data(), data.size(),
       out, &n);
  return std::string((char *)out, n);
}

std::string sha256_file_hex(const std::string &path, int64_t offset, int64_t len) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return "";
  if (fseeko(f, offset, SEEK_SET) != 0) { fclose(f); return ""; }
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
  std::vector<char> buf(1 << 16);
  int64_t left = len;
  bool ok = true;
  while (left > 0) {
    size_t want = (size_t)std::min<int64_t>(left, (int64_t)buf.size());
    size_t got = fread(buf.data(), 1, want, f);
    if (got == 0) { ok = false; break; }
    EVP_DigestUpdate(ctx, buf.data(), got);
    left -= (int64_t)got;
  }
  unsigned char out[EVP_MAX_MD_SIZE];
  unsigned int n = 0;
  EVP_DigestFinal_ex(ctx, out, &n);
  EVP_MD_CTX_free(ctx);
  fclose(f);
  return ok ? hex(std::string((char *)out, n)) : "";
}

// ---------------------------------------------------------------- time

static std::string fmt_utc(time_t t, const char *f) {
  struct tm tm;
  gmtime_r(&t, &tm);
  char b[64];
  strftime(b, sizeof b, f, &tm);
  return b;
}

std::string iso8601_basic(time_t t) { return fmt_utc(t, "%Y%m%dT%H%M%SZ"); }
std::string iso8601_z(time_t t) { return fmt_utc(t, "%Y-%m-%dT%H:%M:%SZ"); }

std::string rfc1123(time_t t) {
  // strftime's %a/%b follow the locale; HTTP needs English names.
  static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *mons[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  struct tm tm;
  gmtime_r(&t, &tm);
  char b[64];
  snprintf(b, sizeof b, "%s, %02d %s %04d %02d:%02d:%02d GMT", days[tm.tm_wday], tm.tm_mday,
           mons[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
  return b;
}

time_t parse_iso8601(const std::string &s) {
  struct tm tm = {};
  if (sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
             &tm.tm_min, &tm.tm_sec) < 3)
    return 0;
  tm.tm_year -= 1900;
  tm.tm_mon -= 1;
  return timegm(&tm);
}

time_t parse_rfc1123(const std::string &s) {
  static const char *mons = "JanFebMarAprMayJunJulAugSepOctNovDec";
  struct tm tm = {};
  char mon[4] = {0};
  if (sscanf(s.c_str(), "%*3s, %d %3s %d %d:%d:%d", &tm.tm_mday, mon, &tm.tm_year, &tm.tm_hour,
             &tm.tm_min, &tm.tm_sec) != 6)
    return 0;
  const char *p = strstr(mons, mon);
  if (!p || !mon[0]) return 0;
  tm.tm_mon = (int)(p - mons) / 3;
  tm.tm_year -= 1900;
  return timegm(&tm);
}

// ---------------------------------------------------------------- XML

const Xml *Xml::child(const char *n) const {
  for (const Xml &k : kids)
    if (k.name == n) return &k;
  return nullptr;
}

std::vector<const Xml *> Xml::all(const char *n) const {
  std::vector<const Xml *> v;
  for (const Xml &k : kids)
    if (k.name == n) v.push_back(&k);
  return v;
}

std::string Xml::get(const char *n) const {
  const Xml *c = child(n);
  return c ? c->text : "";
}

static void convert(xmlNode *n, Xml &out) {
  out.name = (const char *)n->name;
  for (xmlNode *c = n->children; c; c = c->next) {
    if (c->type == XML_ELEMENT_NODE) {
      out.kids.emplace_back();
      convert(c, out.kids.back());
    } else if (c->type == XML_TEXT_NODE || c->type == XML_CDATA_SECTION_NODE) {
      if (c->content) out.text += (const char *)c->content;
    }
  }
}

bool parse_xml(const std::string &doc, Xml &root) {
  root = Xml();
  // Some services prefix a UTF-8 BOM.
  size_t skip = doc.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
  xmlDoc *d = xmlReadMemory(doc.data() + skip, (int)(doc.size() - skip), "r.xml", nullptr,
                            XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
  if (!d) return false;
  xmlNode *r = xmlDocGetRootElement(d);
  if (r) convert(r, root);
  xmlFreeDoc(d);
  return r != nullptr;
}

std::string xml_escape(const std::string &s) {
  std::string o;
  for (char c : s) {
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      case '\'': o += "&apos;"; break;
      default: o += c;
    }
  }
  return o;
}

std::string random_hex(int bytes) {
  std::string b(bytes, '\0');
  RAND_bytes((unsigned char *)&b[0], bytes);
  return hex(b);
}

}  // namespace util
