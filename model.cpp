/* =============================================================
 * model.cpp — 极简 OBJ 加载器（只支持 Blender 导出的静态三角形网格）
 * 支持 v / vn / usemtl / f（f 支持 v//vn、v/vt/vn、v 三种写法）
 * ============================================================= */
#include "model.hpp"
#include "render.hpp"

#include <OpenGL/gl.h>

#include <cmath>
#include <cstdio>
#include <cstring>

/* 材质名 -> 基础颜色（与 tools/gen_models.py 中的命名对应） */
struct MatColor { float r, g, b; };

static MatColor material_color(const char *name) {
  struct P { const char *n; MatColor c; };
  static const P tab[] = {
    {"dark",   {0.22f, 0.20f, 0.18f}},
    {"mid",    {0.44f, 0.38f, 0.32f}},
    {"body",   {0.58f, 0.46f, 0.36f}},
    {"light",  {0.80f, 0.74f, 0.64f}},
    {"bright", {0.94f, 0.90f, 0.82f}},
    {"bark",   {0.38f, 0.28f, 0.19f}},
    {"leaf",   {0.20f, 0.46f, 0.24f}},
    {"stone",  {0.50f, 0.52f, 0.56f}},
    {"wood",   {0.46f, 0.33f, 0.21f}},
    {"horn",   {0.84f, 0.77f, 0.60f}},
  };
  for (auto &p : tab)
    if (strcmp(p.n, name) == 0) return p.c;
  return {0.65f, 0.65f, 0.65f};
}

static void batch_push(Model *m, MatColor c, const float *verts, int n) {
  if (!m->b.empty() && m->b.back().r == c.r && m->b.back().g == c.g &&
      m->b.back().b == c.b) {
    m->b.back().count += n;
  } else {
    ModelBatch b;
    b.r = c.r; b.g = c.g; b.b = c.b;
    b.start = (int)(m->v.size() / 6);
    b.count = n;
    m->b.push_back(b);
  }
  for (int i = 0; i < n * 6; i++) m->v.push_back(verts[i]);
}

int mdl_load(const char *path, Model *m) {
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  m->v.clear();
  m->b.clear();
  m->tint[0] = m->tint[1] = m->tint[2] = 1.0f;

  std::vector<float> pos;   /* x,y,z ... */
  std::vector<float> nrm;   /* x,y,z ... */
  MatColor cur{0.65f, 0.65f, 0.65f};
  char line[512];

  while (fgets(line, sizeof(line), f)) {
    if (line[0] == 'v' && line[1] == ' ') {
      float x, y, z;
      if (sscanf(line + 2, "%f %f %f", &x, &y, &z) == 3) {
        pos.push_back(x); pos.push_back(y); pos.push_back(z);
      }
    } else if (line[0] == 'v' && line[1] == 'n') {
      float x, y, z;
      if (sscanf(line + 3, "%f %f %f", &x, &y, &z) == 3) {
        nrm.push_back(x); nrm.push_back(y); nrm.push_back(z);
      }
    } else if (strncmp(line, "usemtl", 6) == 0) {
      char name[64] = {0};
      if (sscanf(line + 7, "%63s", name) == 1) cur = material_color(name);
    } else if (line[0] == 'f' && line[1] == ' ') {
      int vi[8], ni[8], cnt = 0;
      char *p = line + 2;
      while (*p && cnt < 8) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n') break;
        char tok[64];
        int k = 0;
        while (*p && *p != ' ' && *p != '\n' && *p != '\r' && k < 63) tok[k++] = *p++;
        tok[k] = 0;
        int a = 0, b = 0;
        /* 支持 a//b 与 a/b/c */
        char *s1 = strchr(tok, '/');
        a = atoi(tok);
        if (s1) {
          char *s2 = strchr(s1 + 1, '/');
          if (s2) b = atoi(s2 + 1);
          else if (s1[1]) b = atoi(s1 + 1);   /* 只有 v/vt 时把第二段当法线是无害的 */
        }
        vi[cnt] = a;
        ni[cnt] = b;
        cnt++;
      }
      if (cnt < 3) continue;
      /* 扇形三角化 */
      for (int t = 1; t + 1 < cnt; t++) {
        float vv[18];
        int idx[3] = {0, t, t + 1};
        int ok = 1;
        for (int q = 0; q < 3; q++) {
          int a = vi[idx[q]];
          if (a < 0) a = (int)(pos.size() / 3) + a + 1;
          if (a < 1 || a * 3 > (int)pos.size()) { ok = 0; break; }
          vv[q * 6 + 0] = pos[(a - 1) * 3 + 0];
          vv[q * 6 + 1] = pos[(a - 1) * 3 + 1];
          vv[q * 6 + 2] = pos[(a - 1) * 3 + 2];
          int b = ni[idx[q]];
          if (b > 0 && b * 3 <= (int)nrm.size()) {
            vv[q * 6 + 3] = nrm[(b - 1) * 3 + 0];
            vv[q * 6 + 4] = nrm[(b - 1) * 3 + 1];
            vv[q * 6 + 5] = nrm[(b - 1) * 3 + 2];
          } else {
            vv[q * 6 + 3] = 0; vv[q * 6 + 4] = 1; vv[q * 6 + 5] = 0;
          }
        }
        if (!ok) continue;
        batch_push(m, cur, vv, 3);
      }
    }
  }
  fclose(f);
  m->loaded = !m->v.empty();
  return m->loaded;
}

void mdl_free(Model *m) {
  m->v.clear();
  m->b.clear();
  m->loaded = 0;
}

void mdl_draw(const Model *m, float x, float y, float z, float yaw, float scale, float bright) {
  if (!m || !m->loaded) return;
  glPushMatrix();
  glTranslatef(x, y, z);
  glRotatef(yaw * 57.29578f, 0.0f, 1.0f, 0.0f);
  glScalef(scale, scale, scale);
  for (auto &b : m->b) {
    if (b.count > 0)
      r3d_verts_rgb(&m->v[(size_t)b.start * 6], b.count,
                    b.r * m->tint[0] * bright,
                    b.g * m->tint[1] * bright,
                    b.b * m->tint[2] * bright);
  }
  glPopMatrix();
}
