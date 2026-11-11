// mime.h - Content-Type for uploads, and a file "kind" for icon colors.
#pragma once

#include <string>

const char *mime_type(const std::string &name);

enum FileKind { K_OTHER, K_IMAGE, K_VIDEO, K_AUDIO, K_ARCHIVE, K_CODE, K_DOC, K_TEXT };
FileKind file_kind(const std::string &name);
