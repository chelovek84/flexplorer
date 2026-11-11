// theme.h - color themes. Same three moods as FLMarkDown: Night, Paper, Sepia.
#pragma once

struct Theme {
  const char *name;
  // all colors are 0xRRGGBB
  unsigned bg;       // list background
  unsigned panel;    // toolbars, headers, menus
  unsigned fg;       // main text (never pure black/white)
  unsigned muted;    // secondary text, sizes, dates
  unsigned line;     // borders and separators
  unsigned zebra;    // every other list row
  unsigned hover;    // row/button under the mouse
  unsigned sel;      // selected rows in the focused pane
  unsigned sel_dim;  // selected rows in the other pane
  unsigned accent;   // focus ring, progress bars, links
  unsigned folder;   // folder icons
  unsigned ok;       // finished transfers
  unsigned err;      // failures
  unsigned image, video, audio, archive, code, doc;  // file icon tints
};

static const Theme kThemes[] = {
    {"Night", 0x1f2228, 0x262a31, 0xc8ccd3, 0x8a909b, 0x363b45, 0x22262c, 0x2c313a, 0x34507a,
     0x2e3a4c, 0x82b1e0, 0xd8b26e, 0x7ccf9a, 0xe58a8a, 0xb69ae0, 0xe0899e, 0x6fc2c9, 0xd09a6a,
     0x8fbf7f, 0x86a8d8},
    {"Paper", 0xfbfaf7, 0xefede7, 0x2e3236, 0x6a6f75, 0xd6d2c8, 0xf4f2ed, 0xe9e6de, 0xbcd5f2,
     0xdfe4ea, 0x2d68b0, 0xc08a2e, 0x2f8a52, 0xc0392b, 0x8059b8, 0xb8466a, 0x23838c, 0xa0622a,
     0x4f7f3a, 0x3a64a8},
    {"Sepia", 0xf6eedd, 0xebe0c8, 0x3d3226, 0x75664f, 0xcdbd9c, 0xf1e8d4, 0xe7dbc0, 0xdcc79b,
     0xe6dcc6, 0x7a4a1c, 0xb07a2a, 0x4f7a2e, 0xa53a24, 0x7a5a9a, 0x9a4a5a, 0x3f7a76, 0x8a5a2a,
     0x5a7a3a, 0x4a5f8a},
};
static const int kThemeCount = sizeof(kThemes) / sizeof(kThemes[0]);
