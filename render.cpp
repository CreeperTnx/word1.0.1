/* =============================================================
 * render.cpp — 实现见 render.hpp
 * 字体图集：2048x2048 RGBA，固定 64px 单元格（32x32=1024 个字）。
 * 需要时惰性光栅化（CoreText → CGBitmapContext → glTexSubImage2D）。
 * ============================================================= */
#include "render.hpp"

#import <OpenGL/gl.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <Cocoa/Cocoa.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

/* ------------------------------------------------- 状态 ---- */
static float   g_log_w = 1280, g_log_h = 800;
static float   g_scale = 1.0f;
static float   g_bg = 0.06f;

/* ------------------------------------------------- 字体图集 ---- */
#define ATLAS_SZ 2560
#define CELL_SZ  96             /* 单元格：64pt 字形 约 68px 高 + 四周安全边距 */
#define CELLS_PER_ROW (ATLAS_SZ / CELL_SZ)

struct Glyph {
  unsigned cell;     /* 图集中的单元格索引 */
  float    advance;  /* 逻辑前进宽度（64px 基准下的比例） */
};

static GLuint              g_atlas_tex = 0;
static std::unordered_map<unsigned, Glyph> g_glyphs;
static std::vector<unsigned> g_free_cells;
static unsigned            g_next_cell = 0;
static CTFontRef           g_font = nil;
static CGContextRef        g_cg = nil;
static unsigned char      *g_cell_buf = nullptr; /* 64x64 RGBA 临时缓冲 */
static CGColorSpaceRef     g_cs = nil;
static CGContextRef        g_cell_ctx = nullptr;

/* GPU 上保存每格“已上传”标记 */
static unsigned char *g_uploaded = nullptr; /* 1024 bytes */

static unsigned char *utf8_next(const unsigned char *p, unsigned *cp_out) {
  *cp_out = 0;
  if (!*p) return nullptr;
  if (*p < 0x80) { *cp_out = *p; return (unsigned char *)p + 1; }
  int n = 0;
  if ((*p & 0xE0) == 0xC0)      n = 1;
  else if ((*p & 0xF0) == 0xE0) n = 2;
  else if ((*p & 0xF8) == 0xF0) n = 3;
  else return (unsigned char *)p + 1; /* 非法字节，跳过 */
  unsigned cp = *p & (0x7F >> n);
  for (int i = 1; i <= n; i++) {
    if (!p[i]) break;
    cp = (cp << 6) | (p[i] & 0x3F);
  }
  *cp_out = cp;
  return (unsigned char *)p + n + 1;
}

static const Glyph *ensure_glyph(unsigned cp) {
  auto it = g_glyphs.find(cp);
  if (it != g_glyphs.end()) return &it->second;

  unsigned cell;
  if (!g_free_cells.empty()) {
    cell = g_free_cells.back();
    g_free_cells.pop_back();
  } else if (g_next_cell < 1024) {
    cell = g_next_cell++;
  } else {
    static const Glyph fallback{0, 0.5f};
    return &fallback; /* 图集满，退化为空格 */
  }

  /* 光栅化到 CELL_SZ x CELL_SZ 临时缓冲（自然字号，不缩放，带安全边距） */
  memset(g_cell_buf, 0, CELL_SZ * CELL_SZ * 4);
  CFStringRef s = CFStringCreateWithFormat(kCFAllocatorDefault, nullptr,
                                           CFSTR("%C"), (unsigned short)cp);
  CFAttributedStringRef as = CFAttributedStringCreate(kCFAllocatorDefault, s,
      (__bridge CFDictionaryRef)@{(__bridge NSString *)kCTFontAttributeName:(__bridge id)g_font,
                                  (__bridge NSString *)kCTForegroundColorAttributeName:(__bridge id)[NSColor whiteColor]});
  CTLineRef line = CTLineCreateWithAttributedString(as);
  double ctw = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
  CGContextSaveGState(g_cell_ctx);
  CGContextSetTextDrawingMode(g_cell_ctx, kCGTextFill);
  CGContextSetShouldAntialias(g_cell_ctx, true);
  CGContextSetRGBFillColor(g_cell_ctx, 1, 1, 1, 1);
  {
    /* 关键：CoreText 墨水画在基线“上方”，字体 ascent 比真实墨迹高得多。
     * 先把文字位置归零再取样墨迹矩形（CTLineGetImageBounds 依赖当前
     * 文字位置，否则会被上一个字形的位置污染），然后按墨迹居中。 */
    CGContextSetTextPosition(g_cell_ctx, 0, 0);
    CGRect lb = CTLineGetImageBounds(line, g_cell_ctx);
    double tx = (CELL_SZ - (double)lb.size.width) * 0.5 - (double)lb.origin.x;
    double ty = (CELL_SZ - (double)lb.size.height) * 0.5 - (double)lb.origin.y;
    CGContextSetTextPosition(g_cell_ctx, (CGFloat)tx, (CGFloat)ty);
  }
  CTLineDraw(line, g_cell_ctx);
  CGContextRestoreGState(g_cell_ctx);
  CFRelease(line);
  CFRelease(as);
  CFRelease(s);

  /* 上传到图集（g_cell_ctx 的内存即 g_cell_buf，已包含绘制结果） */
  int cx = (int)(cell % CELLS_PER_ROW) * CELL_SZ;
  int cy = (int)(cell / CELLS_PER_ROW) * CELL_SZ;
  glBindTexture(GL_TEXTURE_2D, g_atlas_tex);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, CELL_SZ);
  glTexSubImage2D(GL_TEXTURE_2D, 0, cx, cy, CELL_SZ, CELL_SZ, GL_RGBA, GL_UNSIGNED_BYTE, g_cell_buf);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  g_uploaded[cell] = 1;

  float adv = (float)(ctw / CTFontGetSize(g_font));
  if (adv <= 0.05f || adv > 1.4f) adv = 0.62f;

  Glyph g{cell, adv};
  g_glyphs[cp] = g;
  return &g_glyphs[cp];
}

/* ------------------------------------------------- 实现 ---- */
void r_init(int fb_w, int fb_h, int logic_w, int logic_h, float scale) {
  (void)fb_w; (void)fb_h;
  g_log_w = (float)logic_w; g_log_h = (float)logic_h;
  g_scale = scale > 0 ? scale : 1.0f;

  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); /* 图集数据为预乘 alpha */
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glEnable(GL_TEXTURE_2D);

  glGenTextures(1, &g_atlas_tex);
  glBindTexture(GL_TEXTURE_2D, g_atlas_tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ATLAS_SZ, ATLAS_SZ, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

  g_uploaded = new unsigned char[1024]();

  /* 系统中文首选字体 */
  const char *names[] = {"PingFang SC", "Hiragino Sans GB", "Helvetica", nullptr};
  for (int i = 0; names[i]; i++) {
    g_font = CTFontCreateWithName(CFStringCreateWithCString(kCFAllocatorDefault, names[i], kCFStringEncodingUTF8), 64.0f, nullptr);
    if (g_font) break;
  }

  g_cell_buf = new unsigned char[CELL_SZ * CELL_SZ * 4];
  g_cs = CGColorSpaceCreateDeviceRGB();
  g_cell_ctx = CGBitmapContextCreate(g_cell_buf, CELL_SZ, CELL_SZ, 8, CELL_SZ * 4, g_cs,
                                     kCGImageAlphaPremultipliedLast);
}

void r_resize(int logic_w, int logic_h) {
  g_log_w = (float)logic_w; g_log_h = (float)logic_h;
}

void r_begin_frame(void) {
  glViewport(0, 0, (GLsizei)(g_log_w * g_scale), (GLsizei)(g_log_h * g_scale));
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0, g_log_w, g_log_h, 0, -1, 1);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glClearColor(g_bg, g_bg, g_bg, 1);
  glClear(GL_COLOR_BUFFER_BIT);
}

void r_set_bg(float gray) { g_bg = gray; }

void r_end_frame(void) { glFlush(); }

static void set_c(float g, float a) { glColor4f(g, g, g, a); }

void r_fill_rect(float x, float y, float w, float h, float gray) {
  glDisable(GL_TEXTURE_2D);
  set_c(gray, 1);
  glBegin(GL_QUADS);
  glVertex2f(x, y); glVertex2f(x + w, y); glVertex2f(x + w, y + h); glVertex2f(x, y + h);
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

void r_fill_rect_a(float x, float y, float w, float h, float gray, float alpha) {
  glDisable(GL_TEXTURE_2D);
  glColor4f(gray, gray, gray, alpha);
  glBegin(GL_QUADS);
  glVertex2f(x, y); glVertex2f(x + w, y); glVertex2f(x + w, y + h); glVertex2f(x, y + h);
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

void r_outline_rect(float x, float y, float w, float h, float gray, float lw) {
  r_fill_rect(x, y, w, lw, gray);
  r_fill_rect(x, y + h - lw, w, lw, gray);
  r_fill_rect(x, y, lw, h, gray);
  r_fill_rect(x + w - lw, y, lw, h, gray);
}

void r_fill_round(float x, float y, float w, float h, float r, float gray) {
  (void)r;
  r_fill_rect(x, y, w, h, gray); /* 简化：先按直角，视觉上统一 */
}

void r_outline_round(float x, float y, float w, float h, float r, float gray, float lw) {
  (void)r;
  r_outline_rect(x, y, w, h, gray, lw);
}

void r_fill_circle(float cx, float cy, float rad, float gray) {
  glDisable(GL_TEXTURE_2D);
  set_c(gray, 1);
  glBegin(GL_TRIANGLE_FAN);
  glVertex2f(cx, cy);
  for (int i = 0; i <= 24; i++) {
    float a = (float)(i * 2.0 * M_PI / 24.0);
    glVertex2f(cx + cosf(a) * rad, cy + sinf(a) * rad);
  }
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

void r_line(float x1, float y1, float x2, float y2, float gray, float lw) {
  r_line_rgb(x1, y1, x2, y2, gray, gray, gray, lw);
}

void r_line_rgb(float x1, float y1, float x2, float y2,
                float r, float g, float b, float lw) {
  glDisable(GL_TEXTURE_2D);
  glColor4f(r, g, b, 1);
  glLineWidth(lw);
  glBegin(GL_LINES);
  glVertex2f(x1, y1); glVertex2f(x2, y2);
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

void r_fill_rect_rgb(float x, float y, float w, float h, float r, float g, float b) {
  glDisable(GL_TEXTURE_2D);
  glColor4f(r, g, b, 1);
  glBegin(GL_QUADS);
  glVertex2f(x, y); glVertex2f(x + w, y); glVertex2f(x + w, y + h); glVertex2f(x, y + h);
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

void r_fill_rect_rgba(float x, float y, float w, float h, float r, float g, float b, float a) {
  glDisable(GL_TEXTURE_2D);
  glColor4f(r, g, b, a);
  glBegin(GL_QUADS);
  glVertex2f(x, y); glVertex2f(x + w, y); glVertex2f(x + w, y + h); glVertex2f(x, y + h);
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

float r_text(float x, float y, float size_px, const char *utf8, float gray, int center_x) {
  return r_text_rgb(x, y, size_px, utf8, gray, gray, gray, center_x);
}

float r_text_rgb(float x, float y, float size_px, const char *utf8,
                 float r, float g, float b, int center_x) {
  float w = r_text_width(size_px, utf8);
  float px = center_x ? x - w * 0.5f : x;
  float sc = size_px / (float)CELL_SZ;

  glBindTexture(GL_TEXTURE_2D, g_atlas_tex);
  glColor4f(r, g, b, 1);

  float cx = px;
  const unsigned char *p = (const unsigned char *)utf8;
  unsigned cp;
  while ((p = utf8_next(p, &cp)) && cp) {
    const Glyph *g = ensure_glyph(cp);
    int cx0 = (int)(g->cell % CELLS_PER_ROW) * CELL_SZ;
    int cy0 = (int)(g->cell / CELLS_PER_ROW) * CELL_SZ;
    float u0 = cx0 / (float)ATLAS_SZ, v0 = cy0 / (float)ATLAS_SZ;
    float u1 = (cx0 + CELL_SZ) / (float)ATLAS_SZ, v1 = (cy0 + CELL_SZ) / (float)ATLAS_SZ;
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0); glVertex2f(cx, y);
    glTexCoord2f(u1, v0); glVertex2f(cx + CELL_SZ * sc, y);
    glTexCoord2f(u1, v1); glVertex2f(cx + CELL_SZ * sc, y + CELL_SZ * sc);
    glTexCoord2f(u0, v1); glVertex2f(cx, y + CELL_SZ * sc);
    glEnd();
    cx += g->advance * (float)CELL_SZ * sc;
  }
  return w;
}

float r_text_width(float size_px, const char *utf8) {
  float sc = size_px / (float)CELL_SZ;
  float w = 0;
  const unsigned char *p = (const unsigned char *)utf8;
  unsigned cp;
  while ((p = utf8_next(p, &cp)) && cp) {
    const Glyph *g = ensure_glyph(cp);
    w += g->advance * (float)CELL_SZ * sc;
  }
  return w;
}

/* ============================ 图片占位 ============================ */

struct ImageTex { GLuint tex; int w, h; };
static std::vector<ImageTex> g_images;

int r_image_load(const char *path) {
  if (!path || !*path) return 0;
  CFStringRef cs = CFStringCreateWithCString(kCFAllocatorDefault, path, kCFStringEncodingUTF8);
  if (!cs) return 0;
  CFURLRef url = CFURLCreateWithFileSystemPath(kCFAllocatorDefault, cs, kCFURLPOSIXPathStyle, false);
  CFRelease(cs);
  if (!url) return 0;
  CGImageSourceRef src = CGImageSourceCreateWithURL(url, nullptr);
  CFRelease(url);
  if (!src) return 0;
  CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
  CFRelease(src);
  if (!img) return 0;

  size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img);
  if (w == 0 || h == 0) { CGImageRelease(img); return 0; }
  std::vector<unsigned char> px(w * h * 4);
  CGContextRef ctx = CGBitmapContextCreate(px.data(), w, h, 8, w * 4, g_cs,
                                           kCGImageAlphaPremultipliedLast);
  if (!ctx) { CGImageRelease(img); return 0; }
  CGContextDrawImage(ctx, CGRectMake(0, 0, (double)w, (double)h), img);
  CGContextRelease(ctx);
  CGImageRelease(img);

  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0,
               GL_RGBA, GL_UNSIGNED_BYTE, px.data());

  g_images.push_back({tex, (int)w, (int)h});
  return (int)g_images.size();
}

void r_image_draw(int id, float x, float y, float w, float h) {
  if (id <= 0 || id > (int)g_images.size()) return;
  glEnable(GL_TEXTURE_2D);
  glBindTexture(GL_TEXTURE_2D, g_images[id - 1].tex);
  glColor4f(1, 1, 1, 1);
  glBegin(GL_QUADS);
  glTexCoord2f(0, 0); glVertex2f(x, y);
  glTexCoord2f(1, 0); glVertex2f(x + w, y);
  glTexCoord2f(1, 1); glVertex2f(x + w, y + h);
  glTexCoord2f(0, 1); glVertex2f(x, y + h);
  glEnd();
  glBindTexture(GL_TEXTURE_2D, g_atlas_tex);
}

/* ============================ 3D 渲染 ============================ */

static float g_cam_yaw = 0, g_cam_pitch = 0;

/* 固定方向光（已归一化）：从左上前方照下来 */
static float shade3(float nx, float ny, float nz) {
  const float lx = 0.408f, ly = 0.816f, lz = 0.408f;
  float d = nx * lx + ny * ly + nz * lz;
  if (d < 0) d = 0;
  return 0.34f + 0.62f * d;   /* 环境光 0.34，强化坡面明暗 */
}

void r3d_sky(float gray_top, float gray_horizon) {
  r3d_sky_rgb(gray_top, gray_top, gray_top, gray_horizon, gray_horizon, gray_horizon);
}

void r3d_sky_rgb(float tr, float tg, float tb, float hr, float hg, float hb) {
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_FOG);
  glDisable(GL_TEXTURE_2D);
  glBegin(GL_QUADS);
  glColor4f(tr, tg, tb, 1);
  glVertex2f(0, 0); glVertex2f(g_log_w, 0);
  glColor4f(hr, hg, hb, 1);
  glVertex2f(g_log_w, g_log_h); glVertex2f(0, g_log_h);
  glEnd();
  glEnable(GL_TEXTURE_2D);
}

void r3d_begin(const R3DCamera *cam, float aspect) {
  g_cam_yaw = cam->yaw;
  g_cam_pitch = cam->pitch;
  if (aspect <= 0.01f) aspect = 1.0f;

  glViewport(0, 0, (GLsizei)(g_log_w * g_scale), (GLsizei)(g_log_h * g_scale));
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  float nearz = 0.08f, farz = 260.0f;
  float top = nearz * tanf(cam->fov * 0.5f * (float)M_PI / 180.0f);
  float right = top * aspect;
  glFrustum(-right, right, -top, top, nearz, farz);

  /* 手工 look-at（不依赖 GLU） */
  float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
  float fx = sinf(cam->yaw) * cp, fy = sp, fz = -cosf(cam->yaw) * cp;
  float cyw = cosf(cam->yaw), syw = sinf(cam->yaw);
  float sx = cyw, sy = 0, sz = syw;                       /* right = normalize(cross(f, up)) */
  float ux = -syw * sp, uy = cp, uz = cyw * sp;           /* up = cross(right, f) */
  float m[16] = {
    sx, ux, -fx, 0,
    sy, uy, -fy, 0,
    sz, uz, -fz, 0,
    -(sx * cam->x + sy * cam->y + sz * cam->z),
    -(ux * cam->x + uy * cam->y + uz * cam->z),
     (fx * cam->x + fy * cam->y + fz * cam->z),
    1
  };
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glMultMatrixf(m);

  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LEQUAL);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glDisable(GL_TEXTURE_2D);
  glColor4f(1, 1, 1, 1);
  glClear(GL_DEPTH_BUFFER_BIT);
}

void r3d_end(void) {
  glDisable(GL_FOG);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glEnable(GL_TEXTURE_2D);
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0, g_log_w, g_log_h, 0, -1, 1);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glColor4f(1, 1, 1, 1);
}

void r3d_fog(float gray, float start, float end) {
  r3d_fog_rgb(gray, gray, gray, start, end);
}

void r3d_fog_rgb(float r, float g, float b, float start, float end) {
  glEnable(GL_FOG);
  glFogf(GL_FOG_MODE, GL_LINEAR);
  float c[4] = {r, g, b, 1};
  glFogfv(GL_FOG_COLOR, c);
  glFogf(GL_FOG_START, start);
  glFogf(GL_FOG_END, end);
}

void r3d_cell(float x0, float z0, float x1, float z1,
              float h00, float h10, float h11, float h01, float gray) {
  r3d_cell_rgb(x0, z0, x1, z1, h00, h10, h11, h01, gray, gray, gray);
}

void r3d_cell_rgb(float x0, float z0, float x1, float z1,
                  float h00, float h10, float h11, float h01,
                  float r, float g, float b) {
  float dx = x1 - x0, dz = z1 - z0;
  /* 由两条边叉乘得到面法线（再翻转到朝上） */
  float nx = -(h10 - h00) * dz;
  float ny = dx * dz;
  float nz = -dx * (h01 - h00);
  float l = sqrtf(nx * nx + ny * ny + nz * nz);
  if (l > 1e-6f) { nx /= l; ny /= l; nz /= l; }
  float s = shade3(nx, ny, nz);
  float cr = r * s, cg = g * s, cb = b * s;
  if (cr > 1) cr = 1;
  if (cg > 1) cg = 1;
  if (cb > 1) cb = 1;
  glColor4f(cr, cg, cb, 1);
  glBegin(GL_QUADS);
  glVertex3f(x0, h00, z0);
  glVertex3f(x1, h10, z0);
  glVertex3f(x1, h11, z1);
  glVertex3f(x0, h01, z1);
  glEnd();
}

void r3d_quad_xz(float x0, float z0, float x1, float z1, float y, float gray, float alpha) {
  r3d_quad_xz_rgb(x0, z0, x1, z1, y, gray, gray, gray, alpha);
}

void r3d_quad_xz_rgb(float x0, float z0, float x1, float z1, float y,
                     float r, float g, float b, float alpha) {
  glColor4f(r * alpha, g * alpha, b * alpha, alpha);   /* 预乘 alpha */
  glBegin(GL_QUADS);
  glVertex3f(x0, y, z0);
  glVertex3f(x1, y, z0);
  glVertex3f(x1, y, z1);
  glVertex3f(x0, y, z1);
  glEnd();
}

static void quad3(float ax, float ay, float az, float bx, float by, float bz,
                  float cx, float cy, float cz, float dx, float dy, float dz,
                  float nx, float ny, float nz, float gray) {
  float g = gray * shade3(nx, ny, nz);
  if (g > 1) g = 1;
  glColor4f(g, g, g, 1);
  glBegin(GL_QUADS);
  glVertex3f(ax, ay, az);
  glVertex3f(bx, by, bz);
  glVertex3f(cx, cy, cz);
  glVertex3f(dx, dy, dz);
  glEnd();
}

void r3d_box(float cx, float cy, float cz, float sx, float sy, float sz, float gray) {
  float hx = sx * 0.5f, hy = sy * 0.5f, hz = sz * 0.5f;
  float x0 = cx - hx, x1 = cx + hx;
  float y0 = cy - hy, y1 = cy + hy;
  float z0 = cz - hz, z1 = cz + hz;
  quad3(x0, y1, z0, x1, y1, z0, x1, y1, z1, x0, y1, z1, 0, 1, 0, gray);   /* 顶 */
  quad3(x0, y0, z1, x1, y0, z1, x1, y0, z0, x0, y0, z0, 0, -1, 0, gray);  /* 底 */
  quad3(x0, y0, z1, x1, y0, z1, x1, y1, z1, x0, y1, z1, 0, 0, 1, gray);   /* +z */
  quad3(x1, y0, z0, x0, y0, z0, x0, y1, z0, x1, y1, z0, 0, 0, -1, gray);  /* -z */
  quad3(x1, y0, z1, x1, y0, z0, x1, y1, z0, x1, y1, z1, 1, 0, 0, gray);   /* +x */
  quad3(x0, y0, z0, x0, y0, z1, x0, y1, z1, x0, y1, z0, -1, 0, 0, gray);  /* -x */
}

void r3d_cyl(float cx, float base_y, float cz, float radius, float height, float gray, int seg) {
  if (seg < 3) seg = 3;
  for (int i = 0; i < seg; i++) {
    float a0 = (float)i * 2.0f * (float)M_PI / seg;
    float a1 = (float)(i + 1) * 2.0f * (float)M_PI / seg;
    float am = (a0 + a1) * 0.5f;
    float x0 = cx + cosf(a0) * radius, z0 = cz + sinf(a0) * radius;
    float x1 = cx + cosf(a1) * radius, z1 = cz + sinf(a1) * radius;
    quad3(x0, base_y, z0, x1, base_y, z1, x1, base_y + height, z1, x0, base_y + height, z0,
          cosf(am), 0, sinf(am), gray);
  }
  /* 顶盖 */
  float g = gray * shade3(0, 1, 0);
  if (g > 1) g = 1;
  glColor4f(g, g, g, 1);
  glBegin(GL_TRIANGLE_FAN);
  glVertex3f(cx, base_y + height, cz);
  for (int i = 0; i <= seg; i++) {
    float a = (float)i * 2.0f * (float)M_PI / seg;
    glVertex3f(cx + cosf(a) * radius, base_y + height, cz + sinf(a) * radius);
  }
  glEnd();
}

void r3d_cone(float cx, float base_y, float cz, float radius, float height, float gray, int seg) {
  if (seg < 3) seg = 3;
  for (int i = 0; i < seg; i++) {
    float a0 = (float)i * 2.0f * (float)M_PI / seg;
    float a1 = (float)(i + 1) * 2.0f * (float)M_PI / seg;
    float am = (a0 + a1) * 0.5f;
    float x0 = cx + cosf(a0) * radius, z0 = cz + sinf(a0) * radius;
    float x1 = cx + cosf(a1) * radius, z1 = cz + sinf(a1) * radius;
    /* 圆锥侧面法线：径向分量与竖直分量按高度/半径比例混合 */
    float nx = cosf(am) * height, ny = radius, nz = sinf(am) * height;
    float l = sqrtf(nx * nx + ny * ny + nz * nz);
    if (l > 1e-6f) { nx /= l; ny /= l; nz /= l; }
    float g = gray * shade3(nx, ny, nz);
    if (g > 1) g = 1;
    glColor4f(g, g, g, 1);
    glBegin(GL_TRIANGLES);
    glVertex3f(x0, base_y, z0);
    glVertex3f(x1, base_y, z1);
    glVertex3f(cx, base_y + height, cz);
    glEnd();
  }
  float g = gray * shade3(0, -1, 0);
  if (g > 1) g = 1;
  glColor4f(g, g, g, 1);
  glBegin(GL_TRIANGLE_FAN);
  glVertex3f(cx, base_y, cz);
  for (int i = 0; i <= seg; i++) {
    float a = (float)i * 2.0f * (float)M_PI / seg;
    glVertex3f(cx + cosf(a) * radius, base_y, cz + sinf(a) * radius);
  }
  glEnd();
}

void r3d_sphere(float cx, float cy, float cz, float radius, float gray, int seg) {
  if (seg < 4) seg = 4;
  int stacks = seg / 2 + 1;      /* 纬度层数 */
  int slices = seg * 2;          /* 经度分段 */
  for (int j = 0; j < stacks; j++) {
    float p0 = -(float)M_PI * 0.5f + (float)M_PI * j / stacks;
    float p1 = -(float)M_PI * 0.5f + (float)M_PI * (j + 1) / stacks;
    float sp0 = sinf(p0), cp0 = cosf(p0), sp1 = sinf(p1), cp1 = cosf(p1);
    for (int i = 0; i < slices; i++) {
      float a0 = (float)i * 2.0f * (float)M_PI / slices;
      float a1 = (float)(i + 1) * 2.0f * (float)M_PI / slices;
      float am = (a0 + a1) * 0.5f, pm = (p0 + p1) * 0.5f;
      float nx = cosf(pm) * cosf(am), ny = sinf(pm), nz = cosf(pm) * sinf(am);
      float g = gray * shade3(nx, ny, nz);
      if (g > 1) g = 1;
      glColor4f(g, g, g, 1);
      glBegin(GL_QUADS);
      glVertex3f(cx + cp0 * cosf(a0) * radius, cy + sp0 * radius, cz + cp0 * sinf(a0) * radius);
      glVertex3f(cx + cp0 * cosf(a1) * radius, cy + sp0 * radius, cz + cp0 * sinf(a1) * radius);
      glVertex3f(cx + cp1 * cosf(a1) * radius, cy + sp1 * radius, cz + cp1 * sinf(a1) * radius);
      glVertex3f(cx + cp1 * cosf(a0) * radius, cy + sp1 * radius, cz + cp1 * sinf(a0) * radius);
      glEnd();
    }
  }
}

void r3d_billboard(float cx, float cy, float cz, float w, float h, float gray, float alpha) {
  float cyw = cosf(g_cam_yaw), syw = sinf(g_cam_yaw);
  float cp = cosf(g_cam_pitch), sp = sinf(g_cam_pitch);
  float rx = cyw, ry = 0, rz = syw;             /* 相机右方向 */
  float ux = -syw * sp, uy = cp, uz = cyw * sp; /* 相机上方向 */
  float hw = w * 0.5f, hh = h * 0.5f;
  float g = gray * alpha;
  glColor4f(g, g, g, alpha);
  glBegin(GL_QUADS);
  glVertex3f(cx - rx * hw + ux * hh, cy - ry * hw + uy * hh, cz - rz * hw + uz * hh);
  glVertex3f(cx + rx * hw + ux * hh, cy + ry * hw + uy * hh, cz + rz * hw + uz * hh);
  glVertex3f(cx + rx * hw - ux * hh, cy + ry * hw - uy * hh, cz + rz * hw - uz * hh);
  glVertex3f(cx - rx * hw - ux * hh, cy - ry * hw - uy * hh, cz - rz * hw - uz * hh);
  glEnd();
}

void r3d_verts(const float *data, int vert_count, float gray) {
  r3d_verts_rgb(data, vert_count, gray, gray, gray);
}

void r3d_verts_rgb(const float *data, int vert_count, float r, float g, float b) {
  glBegin(GL_TRIANGLES);
  for (int i = 0; i < vert_count; i++) {
    const float *p = data + (size_t)i * 6;
    float s = shade3(p[3], p[4], p[5]);
    float cr = r * s, cg = g * s, cb = b * s;
    if (cr > 1) cr = 1;
    if (cg > 1) cg = 1;
    if (cb > 1) cb = 1;
    if (cr < 0) cr = 0;
    if (cg < 0) cg = 0;
    if (cb < 0) cb = 0;
    glColor4f(cr, cg, cb, 1);
    glVertex3f(p[0], p[1], p[2]);
  }
  glEnd();
}

/* ------------------------------------------------- 截图 ---- */
#import <ImageIO/ImageIO.h>

/* 调试用：打印字形墨水像素的包围盒（验证完整落在单元格内、四边留白） */
void r_dump_glyph_stats(unsigned cp) {
  ensure_glyph(cp); /* 内部会把该字形重新光栅化进 g_cell_buf */
  int minx = 999, miny = 999, maxx = -1, maxy = -1, cnt = 0;
  for (int y = 0; y < CELL_SZ; y++) {
    for (int x = 0; x < CELL_SZ; x++) {
      if (g_cell_buf[(size_t)(y * CELL_SZ + x) * 4 + 3] > 30) {
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
        cnt++;
      }
    }
  }
  /* 四边都必须留出 ≥3px 空白才算 PASS */
  int ok = (minx >= 3 && maxx <= CELL_SZ - 3 && miny >= 3 && maxy <= CELL_SZ - 3);
  printf("GLYPH U+%04X bbox x[%d..%d] y[%d..%d] px=%d cell=%d -> %s\n",
         cp, minx, maxx, miny, maxy, cnt, CELL_SZ, ok ? "PASS" : "FAIL");
}

/* 调试用：读取后台缓冲某像素的灰度值（验证覆盖层是否画出） */
float r_pixel_gray(int x, int y) {
  unsigned char px[4] = {0, 0, 0, 0};
  glFinish();
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadBuffer(GL_BACK);
  glReadPixels(x, (int)g_log_h - 1 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  return px[0] / 255.0f;
}

void r_screenshot(const char *path) {
  int w = (int)g_log_w, h = (int)g_log_h;
  unsigned char *buf = new unsigned char[(size_t)w * h * 4];
  glFinish();
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadBuffer(GL_BACK);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);

  CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
  CGContextRef ctx = CGBitmapContextCreate(nullptr, w, h, 8, w * 4, cs,
                                           kCGImageAlphaPremultipliedLast);
  unsigned char *dst = (unsigned char *)CGBitmapContextGetData(ctx);
  for (int y = 0; y < h; y++) /* 上下翻转（GL 与位图行序相反） */
    memcpy(dst + (size_t)y * w * 4, buf + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);

  CGImageRef img = CGBitmapContextCreateImage(ctx);
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(
      kCFAllocatorDefault, (const UInt8 *)path, (CFIndex)strlen(path), false);
  CGImageDestinationRef dest = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, nullptr);
  if (dest) {
    CGImageDestinationAddImage(dest, img, nullptr);
    CGImageDestinationFinalize(dest);
    CFRelease(dest);
  }
  CFRelease(url);
  CGImageRelease(img);
  CGContextRelease(ctx);
  CGColorSpaceRelease(cs);
  delete[] buf;
}