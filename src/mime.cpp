// mime.cpp - see mime.h

#include "mime.h"

#include "util.h"

#include <cstring>

namespace {
struct Ext { const char *ext; const char *mime; FileKind kind; };
const Ext kExts[] = {
    {"png", "image/png", K_IMAGE},          {"jpg", "image/jpeg", K_IMAGE},
    {"jpeg", "image/jpeg", K_IMAGE},        {"gif", "image/gif", K_IMAGE},
    {"webp", "image/webp", K_IMAGE},        {"svg", "image/svg+xml", K_IMAGE},
    {"bmp", "image/bmp", K_IMAGE},          {"ico", "image/x-icon", K_IMAGE},
    {"tif", "image/tiff", K_IMAGE},         {"tiff", "image/tiff", K_IMAGE},
    {"heic", "image/heic", K_IMAGE},        {"avif", "image/avif", K_IMAGE},
    {"mp4", "video/mp4", K_VIDEO},          {"m4v", "video/mp4", K_VIDEO},
    {"mkv", "video/x-matroska", K_VIDEO},   {"webm", "video/webm", K_VIDEO},
    {"mov", "video/quicktime", K_VIDEO},    {"avi", "video/x-msvideo", K_VIDEO},
    {"ts", "video/mp2t", K_VIDEO},          {"m3u8", "application/vnd.apple.mpegurl", K_VIDEO},
    {"mp3", "audio/mpeg", K_AUDIO},         {"m4a", "audio/mp4", K_AUDIO},
    {"aac", "audio/aac", K_AUDIO},          {"flac", "audio/flac", K_AUDIO},
    {"ogg", "audio/ogg", K_AUDIO},          {"opus", "audio/opus", K_AUDIO},
    {"wav", "audio/wav", K_AUDIO},
    {"zip", "application/zip", K_ARCHIVE},  {"gz", "application/gzip", K_ARCHIVE},
    {"tgz", "application/gzip", K_ARCHIVE}, {"bz2", "application/x-bzip2", K_ARCHIVE},
    {"xz", "application/x-xz", K_ARCHIVE},  {"zst", "application/zstd", K_ARCHIVE},
    {"7z", "application/x-7z-compressed", K_ARCHIVE},
    {"rar", "application/vnd.rar", K_ARCHIVE}, {"tar", "application/x-tar", K_ARCHIVE},
    {"deb", "application/vnd.debian.binary-package", K_ARCHIVE},
    {"iso", "application/x-iso9660-image", K_ARCHIVE},
    {"pdf", "application/pdf", K_DOC},
    {"doc", "application/msword", K_DOC},
    {"docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document", K_DOC},
    {"xls", "application/vnd.ms-excel", K_DOC},
    {"xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", K_DOC},
    {"ppt", "application/vnd.ms-powerpoint", K_DOC},
    {"pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation", K_DOC},
    {"odt", "application/vnd.oasis.opendocument.text", K_DOC},
    {"ods", "application/vnd.oasis.opendocument.spreadsheet", K_DOC},
    {"epub", "application/epub+zip", K_DOC},
    {"html", "text/html", K_CODE},          {"htm", "text/html", K_CODE},
    {"css", "text/css", K_CODE},            {"js", "text/javascript", K_CODE},
    {"mjs", "text/javascript", K_CODE},     {"json", "application/json", K_CODE},
    {"xml", "application/xml", K_CODE},     {"yaml", "application/yaml", K_CODE},
    {"yml", "application/yaml", K_CODE},    {"toml", "application/toml", K_CODE},
    {"c", "text/x-c", K_CODE},              {"h", "text/x-c", K_CODE},
    {"cpp", "text/x-c++", K_CODE},          {"hpp", "text/x-c++", K_CODE},
    {"py", "text/x-python", K_CODE},        {"rs", "text/x-rust", K_CODE},
    {"go", "text/x-go", K_CODE},            {"java", "text/x-java", K_CODE},
    {"php", "text/x-php", K_CODE},          {"sh", "text/x-shellscript", K_CODE},
    {"sql", "application/sql", K_CODE},     {"ts", "video/mp2t", K_VIDEO},
    {"txt", "text/plain", K_TEXT},          {"md", "text/markdown", K_TEXT},
    {"csv", "text/csv", K_TEXT},            {"log", "text/plain", K_TEXT},
    {"ini", "text/plain", K_TEXT},          {"conf", "text/plain", K_TEXT},
};

const Ext *find(const std::string &name) {
  std::string e = util::lower_ext(name);
  if (e.empty()) return nullptr;
  for (const Ext &x : kExts)
    if (e == x.ext) return &x;
  return nullptr;
}
}  // namespace

const char *mime_type(const std::string &name) {
  const Ext *x = find(name);
  return x ? x->mime : "application/octet-stream";
}

FileKind file_kind(const std::string &name) {
  const Ext *x = find(name);
  return x ? x->kind : K_OTHER;
}
