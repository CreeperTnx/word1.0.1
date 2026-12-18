/* =============================================================
 * word — 第一人称 3D 开放世界（C++17）
 *
 * 特性：
 *   · 程序化无限地形（高度场 + 噪声：海洋/沙滩/平原/森林/高山/雪线）
 *   · 第一人称视角（鼠标转向）、WASD 移动、昼夜循环、生物 AI
 *   · 低模资产由 Blender 生成（tools/gen_models.py → assets/models 下的 OBJ）
 *   · 音效实时合成（AudioQueue，无音频素材文件）
 *   · 多槽位存档：自动槽 + 3 个手动槽
 *   · 模组系统：mods/ 目录下 .dylib 自动加载（C ABI，见 word_api.h）
 *   · UI 由 openGUI 组件库绘制（见 opengui.cpp）
 *
 * 编译：make    运行：make run    自测：./word --selftest
 * ============================================================= */
#include "word_api.h"
#include "mac_window.h"
#include "render.hpp"
#include "opengui.hpp"
#include "model.hpp"
#include "audio.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <algorithm>

#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

/* ============================ 基础配置 ============================ */
#define DAY_LEN     120.0    /* 昼夜循环秒数 */
#define MAX_ENTS    60
#define MAX_ITEMS   200
#define MAP_PANEL_W 150.0
#define SAVE_SLOTS  4        /* 槽 0 = 自动存档，1..3 = 手动槽 */
#define WORD_VERSION "1.0.1" /* 正式版版本号 */

#define EYE_H       1.68f    /* 眼睛离地高度 */
#define WATER_Y     (-1.0f)  /* 水面高度（世界单位） */
#define TILE_UNIT   4.0f     /* 模组地块边长（与 set_tile 对应） */
#define CELL        3.0f     /* 地形网格边长 */
#define VIEW_N      44       /* 地形网格每边格数 */
#define VIEW_R      78.0f    /* 可见半径 */

/* 游戏状态 */
enum {
  ST_TITLE, ST_PLAY, ST_PAUSE, ST_DEAD, ST_HELP, ST_INV, ST_MODS, ST_SAVES
};

/* 地块类型（模组 set_tile 使用） */
enum {
  T_DEEP = 0, T_WATER, T_SAND, T_GRASS, T_FOREST, T_MOUNT, T_SNOW, T_ROCK
};

/* 核心物品类型 */
enum {
  I_BERRY = 1,      /* 浆果 */
  I_STICK = 2,      /* 树枝 */
  I_STONE = 3,      /* 石头 */
  I_WOOD = 4,       /* 木头 */
  I_SAPLING = 5,    /* 树苗 */
  I_WOOD_SWORD = 6, /* 木剑 */
  I_STONE_AXE = 7,  /* 石斧 */
  I_TORCH = 8,      /* 火把 */
  I_CUSTOM = 100    /* 模组注册物品 id 从此开始 */
};

/* 核心生物类型 */
enum {
  C_CHICKEN = 1, /* 鸡 */
  C_DEER = 2,    /* 鹿 */
  C_WOLF = 3,    /* 狼（敌对） */
  C_GOBLIN = 4,  /* 妖（敌对） */
  C_CUSTOM = 100 /* 模组注册生物 id 从此开始 */
};

/* ============================ 数据结构 ============================ */

struct ItemDef {
  char name[64];
  char glyph[8];
  int  heal;
  int  satiety;
};

struct CreatureDef {
  char name[64];
  char glyph[8];
  int  hp;
  int  hostile;
};

struct Item {
  int kind;
  double x, z;
};

struct Ent {
  int kind;
  int alive;
  double x, z;
  double hp, maxhp;
  double atk_cd;
  double dir_t;
  double dir_x, dir_z;
};

struct Mod {
  void *dl;
  char  path[256];
  const char *(*fn_name)(void);
  const char *(*fn_version)(void);
  int         (*fn_init)(const WordAPI *);
  void        (*fn_tick)(const WordAPI *, double);
  int         (*fn_key)(const WordAPI *, int);
  int         (*fn_mouse)(const WordAPI *, int, int, int, double, double);
  int enabled;
};

struct Game {
  /* 世界 */
  unsigned seed;
  std::unordered_map<long long, int> overrides; /* 模组 set_tile 覆盖 */
  std::unordered_map<int, int> ai_mode;         /* 模组设置的行为模式（0=冻结 2=只游荡） */

  /* 玩家 */
  double px, pz;      /* 水平位置 */
  double eye_y;       /* 相机高度 */
  double yaw, pitch;  /* 视角（弧度；yaw=0 朝 -z，pitch>0 抬头） */
  double walk;        /* 步行相位（头部晃动） */
  double hp, hunger;
  double atk_cd;
  double hurt_cd;     /* 受击无敌帧 */
  double hurt_flash;  /* 受击白边闪 */
  int night_known;

  /* 世界内容 */
  std::vector<Item> items;
  std::vector<Ent>  ents;
  double spawn_t;
  double item_t;     /* 掉落物刷新计时 */

  /* 物品/生物注册表 */
  std::vector<ItemDef>     items_def;
  std::vector<CreatureDef> creatures_def;

  /* 背包 */
  std::unordered_map<int, int> inv;
  /* 被砍过的树：键 = 格子坐标，值 = 已砍次数（>=3 表示已倒下） */
  std::unordered_map<long long, int> tree_hits;

  /* 模组 */
  std::vector<Mod> mods;

  /* 状态机 */
  int  state;
  int  ret_state;     /* 从标题/暂停打开面板后返回的状态 */
  int  sel_slot;
  double t;
  int  sprint;
  int  started;
  int  captured;
  int  pause_from_focus; /* 暂停是“窗口失焦”自动触发的（回到窗口时自动恢复） */
  double step_t;      /* 脚步音效计时 */
  double auto_t;      /* 自动存档计时 */
  int    del_slot;    /* 待确认删除的存档槽 */
  double del_t;       /* 删除确认倒计时 */

  /* 消息栏 */
  char msgs[4][160];
  double msg_t[4];

  /* 输入 */
  bool key[2048];
  int  win_w, win_h;
  int  mx, my;
  int  clicks;        /* 累计的按下次数（渲染帧消费，避免快速点击被丢掉） */
  int  frame;
  bool gl_inited;
};

static Game g;

/* 前置声明 */
static void save_game(void);
static void save_slot(int slot);
static void load_slot(int slot);
static void delete_slot(int slot);
static int  slot_exists(int slot);
static int  slot_meta(int slot, char *out, size_t n);
static int  latest_slot(void);
static void reload_mods(void);

static void set_state(int st);
static const CreatureDef *creature_def(int kind);
static const ItemDef *item_def(int kind);

/* --render-test：自动截图验证 */
static int dbg_mode = 0;
static int dbg_frame = 0;
static int click_pass = 0;

/* ============================ 噪声与地形 ============================ */

static uint32_t h2(uint32_t x, uint32_t z, uint32_t s) {
  uint32_t h = s;
  h ^= x * 374761393u;
  h ^= z * 668265263u;
  h ^= h >> 13;
  h *= 1274126177u;
  h ^= h >> 16;
  return h;
}

static float vnoise(int x, int z, uint32_t s) {
  return ((h2((uint32_t)x, (uint32_t)z, s) & 0xFFFF) / 32767.5f) - 1.0f;
}

static float snoise(float x, float z, uint32_t s) {
  int xi = (int)floorf(x), zi = (int)floorf(z);
  float xf = x - xi, zf = z - zi;
  float u = xf * xf * (3 - 2 * xf), v = zf * zf * (3 - 2 * zf);
  float a = vnoise(xi, zi, s), b = vnoise(xi + 1, zi, s);
  float c = vnoise(xi, zi + 1, s), d = vnoise(xi + 1, zi + 1, s);
  return a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v;
}

static float fbm(float x, float z, uint32_t s) {
  float sum = 0, amp = 1, f = 1;
  for (int i = 0; i < 4; i++) {
    sum += snoise(x * f, z * f, s + (uint32_t)i * 101) * amp;
    amp *= 0.5f; f *= 2.05f;
  }
  return sum;
}

/* 地形高度（世界单位，水面为 WATER_Y） */
static float terrain_h(float x, float z) {
  float e = fbm(x * 0.0085f + 7.3f, z * 0.0085f + 1.9f, g.seed);
  float h = e * 8.0f;
  if (h > 2.5f) {
    /* 山脉：越高的地方叠加脊线噪声，形成雪峰 */
    float ridge = 1.0f - fabsf(fbm(x * 0.0045f + 12.1f, z * 0.0045f + 5.7f, g.seed + 31));
    if (ridge < 0) ridge = 0;
    h += (h - 2.5f) * ridge * 1.8f;
  }
  return h;
}

static float moist(float x, float z) {
  return fbm(x * 0.012f + 41.7f, z * 0.012f + 87.1f, g.seed + 999);
}

static long long tile_key(int tx, int tz) {
  return ((long long)tx << 32) ^ (uint32_t)tz;
}

/* 地形基准灰阶（模组的 set_tile 覆盖优先） */
static float tile_gray(int t) {
  switch (t) {
    case T_DEEP:   return 0.16f;
    case T_WATER:  return 0.28f;
    case T_SAND:   return 0.62f;
    case T_GRASS:  return 0.42f;
    case T_FOREST: return 0.30f;
    case T_MOUNT:  return 0.55f;
    case T_SNOW:   return 0.90f;
    case T_ROCK:   return 0.52f;
  }
  return 0.42f;
}

/* 地表颜色（按高度分带：水底/沙滩/草地/森林/岩地/雪线；模组覆盖优先） */
static void cell_rgb(float x, float z, float h, float *out_r, float *out_g, float *out_b) {
  int tx = (int)floorf(x / TILE_UNIT), tz = (int)floorf(z / TILE_UNIT);
  auto it = g.overrides.find(tile_key(tx, tz));
  if (it != g.overrides.end() && it->second >= 0) {
    float v = tile_gray(it->second);
    *out_r = v * 0.94f; *out_g = v; *out_b = v * 0.90f;
    return;
  }
  if (h < WATER_Y - 0.02f)      { *out_r = 0.14f; *out_g = 0.28f; *out_b = 0.34f; }
  else if (h < WATER_Y + 0.60f) { *out_r = 0.78f; *out_g = 0.70f; *out_b = 0.46f; }
  else if (h > 9.5f)            { *out_r = 0.93f; *out_g = 0.95f; *out_b = 0.99f; }
  else if (h > 5.6f)            { *out_r = 0.52f; *out_g = 0.50f; *out_b = 0.48f; }
  else if (moist(x, z) > 0.12f) { *out_r = 0.22f; *out_g = 0.42f; *out_b = 0.22f; }
  else                          { *out_r = 0.38f; *out_g = 0.58f; *out_b = 0.28f; }
}

static const char *biome_name(float x, float z) {
  float h = terrain_h(x, z);
  if (h < WATER_Y - 0.45f) return "深水";
  if (h < WATER_Y + 0.10f) return "浅滩";
  if (h < WATER_Y + 0.65f) return "沙滩";
  if (h > 9.5f) return "雪原";
  if (h > 5.6f) return "山地";
  if (moist(x, z) > 0.12f) return "森林";
  return "平原";
}

/* ============================ 昼夜 ============================ */

static double day_light(void) { /* 1=正午 0=午夜 */
  return 0.5 + 0.5 * cos(2.0 * M_PI * g.t / DAY_LEN);
}

static double brightness(void) {
  double b = 0.34 + 0.54 * day_light();
  /* 背包里有火把时，夜里会亮一圈 */
  if (g.inv[I_TORCH] > 0 && day_light() < 0.5) b += 0.12;
  return b > 1.0 ? 1.0 : b;
}

static const char *day_phase(void) {
  double l = day_light();
  if (l > 0.55) return "正午";
  if (l > 0.15) return l > 0.35 ? "黄昏" : "夜晚";
  return "深夜";
}

/* ============================ 消息栏 ============================ */

static void add_msg(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  for (int i = 3; i > 0; i--) {
    memcpy(g.msgs[i], g.msgs[i - 1], sizeof(g.msgs[i]));
    g.msg_t[i] = g.msg_t[i - 1];
  }
  memcpy(g.msgs[0], buf, sizeof(g.msgs[0]));
  g.msg_t[0] = 5.0;
}

/* ============================ 模组系统 ============================ */

static WordAPI g_api;

static int api_register_item(const char *name, int heal, int satiety) {
  ItemDef d;
  memset(&d, 0, sizeof(d));
  strncpy(d.name, name, 63);
  {
    const unsigned char *p = (const unsigned char *)name;
    size_t len = 1;
    if (*p < 0x80) len = 1;
    else if ((*p & 0xE0) == 0xC0) len = 2;
    else if ((*p & 0xF0) == 0xE0) len = 3;
    else if ((*p & 0xF8) == 0xF0) len = 4;
    if (len <= 7) { memcpy(d.glyph, name, len); d.glyph[len] = 0; }
  }
  d.heal = heal; d.satiety = satiety;
  g.items_def.push_back(d);
  return I_CUSTOM + (int)g.items_def.size() - 1;
}

static int api_register_creature(const char *name, int hp, int hostile) {
  CreatureDef d;
  memset(&d, 0, sizeof(d));
  strncpy(d.name, name, 63);
  {
    const unsigned char *p = (const unsigned char *)name;
    size_t len = 1;
    if (*p < 0x80) len = 1;
    else if ((*p & 0xE0) == 0xC0) len = 2;
    else if ((*p & 0xF0) == 0xE0) len = 3;
    else if ((*p & 0xF8) == 0xF0) len = 4;
    if (len <= 7) { memcpy(d.glyph, name, len); d.glyph[len] = 0; }
  }
  d.hp = hp; d.hostile = hostile;
  g.creatures_def.push_back(d);
  return C_CUSTOM + (int)g.creatures_def.size() - 1;
}

/* 3D 中模组的 (x,y) 参数对应世界水平坐标 (x,z) */
static void api_drop_item(int id, double x, double y) {
  if (g.items.size() < MAX_ITEMS) g.items.push_back({id, x, y});
}

static void api_spawn_creature(int id, double x, double y) {
  if (g.ents.size() >= MAX_ENTS) return;
  Ent e;
  memset(&e, 0, sizeof(e));
  e.kind = id; e.alive = 1; e.x = x; e.z = y; e.hp = 40; e.maxhp = 40;
  g.ents.push_back(e);
}

static void api_log_msg(const char *text) { add_msg("%s", text); }

static void api_get_player(double *x, double *y) {
  if (x) *x = g.px;
  if (y) *y = g.pz;
}

static void api_get_view(double *yaw, double *pitch) {
  if (yaw) *yaw = g.yaw;
  if (pitch) *pitch = g.pitch;
}

static double api_now_time(void) { return g.t; }

static void api_set_tile(int x, int y, int tile) {
  long long key = tile_key(x, y);
  if (tile < 0) g.overrides.erase(key);
  else g.overrides[key] = tile;
}

static unsigned api_world_seed(void) { return g.seed; }

/* ---- 实体操作（模组 API v2） ---- */

static int ent_valid(int idx) { return idx >= 0 && idx < (int)g.ents.size(); }

static int api_entity_spawn(int kind, double x, double z) {
  if (g.ents.size() >= MAX_ENTS) return -1;
  Ent e;
  memset(&e, 0, sizeof(e));
  e.kind = kind; e.alive = 1; e.x = x; e.z = z;
  const CreatureDef *cd = creature_def(kind);
  e.hp = e.maxhp = cd->hp > 0 ? cd->hp : 60;
  g.ents.push_back(e);
  return (int)g.ents.size() - 1;
}

static int api_entity_count(void) { return (int)g.ents.size(); }

static int api_entity_get(int idx, int *kind, double *x, double *z,
                          double *hp, double *maxhp, int *alive) {
  if (!ent_valid(idx)) return 0;
  Ent &e = g.ents[idx];
  if (kind) *kind = e.kind;
  if (x) *x = e.x;
  if (z) *z = e.z;
  if (hp) *hp = e.hp;
  if (maxhp) *maxhp = e.maxhp;
  if (alive) *alive = e.alive;
  return 1;
}

static void api_entity_move(int idx, double x, double z) {
  if (!ent_valid(idx) || !g.ents[idx].alive) return;
  g.ents[idx].x = x;
  g.ents[idx].z = z;
}

static void kill_entity(Ent *e) {
  if (!e || !e->alive) return;
  e->alive = 0;
  e->hp = 0;
  add_msg("%s 倒下了", creature_def(e->kind)->name);
  g.inv[I_STICK]++;
}

static void api_entity_kill(int idx) {
  if (ent_valid(idx)) kill_entity(&g.ents[idx]);
}

static int api_entity_nearest_hostile(double x, double z, double radius) {
  int best = -1;
  double bd = radius;
  for (int i = 0; i < (int)g.ents.size(); i++) {
    Ent &e = g.ents[i];
    if (!e.alive) continue;
    if (!creature_def(e.kind)->hostile) continue;
    double d = hypot(e.x - x, e.z - z);
    if (d < bd) { bd = d; best = i; }
  }
  return best;
}

static int api_entity_is_hostile(int idx) {
  return ent_valid(idx) ? creature_def(g.ents[idx].kind)->hostile : 0;
}

static int api_entity_pickup(double x, double z, double radius) {
  int n = 0;
  for (size_t i = 0; i < g.items.size();) {
    if (hypot(g.items[i].x - x, g.items[i].z - z) <= radius) {
      g.inv[g.items[i].kind]++;
      g.items.erase(g.items.begin() + (long)i);
      n++;
    } else {
      i++;
    }
  }
  if (n > 0) add_msg("Python 实体搜取了 %d 件物品", n);
  return n;
}

static void api_creature_set_ai(int kind, int mode) { g.ai_mode[kind] = mode; }

static int api_item_count(void) { return (int)g.items.size(); }

static int api_item_get(int idx, int *kind, double *x, double *z) {
  if (idx < 0 || idx >= (int)g.items.size()) return 0;
  const Item &it = g.items[idx];
  if (kind) *kind = it.kind;
  if (x) *x = it.x;
  if (z) *z = it.z;
  return 1;
}

static void api_open_file(const char *path) {
  if (!path || !*path) return;
  pid_t pid = fork();
  if (pid == 0) {
    execl("/usr/bin/open", "open", "-t", path, (char *)NULL);
    _exit(127);
  }
}

static void load_mods(void) {
  g_api.api_version     = WORD_API_VERSION;
  g_api.register_item   = api_register_item;
  g_api.register_creature = api_register_creature;
  g_api.drop_item       = api_drop_item;
  g_api.spawn_creature  = api_spawn_creature;
  g_api.log_msg         = api_log_msg;
  g_api.get_player      = api_get_player;
  g_api.get_view        = api_get_view;
  g_api.now_time        = api_now_time;
  g_api.set_tile        = api_set_tile;
  g_api.world_seed      = api_world_seed;
  g_api.entity_spawn    = api_entity_spawn;
  g_api.entity_count    = api_entity_count;
  g_api.entity_get      = api_entity_get;
  g_api.entity_move     = api_entity_move;
  g_api.entity_kill     = api_entity_kill;
  g_api.entity_nearest_hostile = api_entity_nearest_hostile;
  g_api.entity_is_hostile = api_entity_is_hostile;
  g_api.entity_pickup   = api_entity_pickup;
  g_api.item_count      = api_item_count;
  g_api.item_get        = api_item_get;
  g_api.creature_set_ai = api_creature_set_ai;
  g_api.open_file       = api_open_file;
  g_api.reserved        = nullptr;

  DIR *d = opendir("mods");
  if (!d) return;
  struct dirent *de;
  while ((de = readdir(d))) {
    size_t n = strlen(de->d_name);
    if (n < 7) continue;
    if (strcmp(de->d_name + n - 6, ".dylib") && strcmp(de->d_name + n - 3, ".so")) continue;
    char path[320];
    snprintf(path, sizeof(path), "mods/%s", de->d_name);
    void *h = dlopen(path, RTLD_NOW);
    if (!h) { add_msg("模组加载失败 %s: %s", de->d_name, dlerror()); continue; }
    Mod m;
    memset(&m, 0, sizeof(m));
    m.dl = h;
    strncpy(m.path, path, 255);
    m.fn_name    = (const char *(*)(void))dlsym(h, "mod_name");
    m.fn_version = (const char *(*)(void))dlsym(h, "mod_version");
    m.fn_init    = (int (*)(const WordAPI *))dlsym(h, "mod_init");
    m.fn_tick    = (void (*)(const WordAPI *, double))dlsym(h, "mod_tick");
    m.fn_key     = (int (*)(const WordAPI *, int))dlsym(h, "mod_key");
    m.fn_mouse   = (int (*)(const WordAPI *, int, int, int, double, double))dlsym(h, "mod_mouse");
    m.enabled    = 1;
    if (!m.fn_name) { dlclose(h); add_msg("模组无效(缺 mod_name): %s", de->d_name); continue; }
    if (m.fn_init && m.fn_init(&g_api) != 0) { dlclose(h); add_msg("模组 init 失败: %s", m.fn_name()); continue; }
    g.mods.push_back(m);
    add_msg("已装载模组 [%s] v%s", m.fn_name(), m.fn_version ? m.fn_version() : "?");
  }
  closedir(d);
}

static void mods_tick(double dt) {
  for (auto &m : g.mods)
    if (m.enabled && m.fn_tick) m.fn_tick(&g_api, dt);
}

static int mods_key(int key) {
  for (auto &m : g.mods)
    if (m.enabled && m.fn_key && m.fn_key(&g_api, key)) return 1;
  return 0;
}

static int mods_mouse(int button, int down, int target, double wx, double wz) {
  for (auto &m : g.mods)
    if (m.enabled && m.fn_mouse && m.fn_mouse(&g_api, button, down, target, wx, wz)) return 1;
  return 0;
}

/* 卸载全部模组并重新扫描 mods/（供 UI 的「重新载入」按钮调用） */
static void reload_mods(void) {
  for (auto &m : g.mods)
    if (m.dl) dlclose(m.dl);
  g.mods.clear();
  g.items_def.clear();
  g.creatures_def.clear();
  load_mods();
  add_msg("已重新扫描 mods/：%d 个模组", (int)g.mods.size());
}

/* ============================ 取定义 ============================ */

static const ItemDef *item_def(int kind) {
  static const ItemDef core[] = {
    {"", "", 0, 0},
    {"浆果", "果", 4, 6},
    {"树枝", "枝", 0, 0},
    {"石头", "石", 0, 0},
    {"木头", "木", 0, 0},
    {"树苗", "苗", 0, 0},
    {"木剑", "剑", 0, 0},
    {"石斧", "斧", 0, 0},
    {"火把", "炬", 0, 0},
  };
  if (kind >= 1 && kind <= 8) return &core[kind];
  int idx = kind - I_CUSTOM;
  if (idx >= 0 && idx < (int)g.items_def.size()) return &g.items_def[idx];
  return &core[0];
}

static const CreatureDef *creature_def(int kind) {
  static const CreatureDef core[] = {
    {"", "", 0, 0},
    {"鸡",   "鸡", 10, 0},
    {"鹿",   "鹿", 30, 0},
    {"狼",   "狼", 45, 1},
    {"妖",   "妖", 60, 1},
  };
  if (kind >= 1 && kind <= 4) return &core[kind];
  int idx = kind - C_CUSTOM;
  if (idx >= 0 && idx < (int)g.creatures_def.size()) return &g.creatures_def[idx];
  return &core[0];
}

/* ============================ 模型（Blender 生成） ============================ */

enum {
  MDL_WOLF = 0, MDL_DEER, MDL_CHICKEN, MDL_GOBLIN, MDL_TREE,
  MDL_BERRY, MDL_STICK, MDL_STONE, MDL_FISH, MDL_COUNT
};

static const char *MDL_FILES[MDL_COUNT] = {
  "wolf", "deer", "chicken", "goblin", "tree",
  "berry", "stick", "stone", "fish"
};

static Model g_models[MDL_COUNT];

static void load_models(void) {
  int missing = 0;
  for (int i = 0; i < MDL_COUNT; i++) {
    char path[160];
    snprintf(path, sizeof(path), "assets/models/%s.obj", MDL_FILES[i]);
    if (!mdl_load(path, &g_models[i])) missing++;
  }
  /* 每个模型一个整体色调，避免所有低模看起来都是同一块灰石头 */
  static const float tints[MDL_COUNT][3] = {
    {0.70f, 0.72f, 0.78f},  /* 狼：冷灰 */
    {1.00f, 0.80f, 0.60f},  /* 鹿：暖棕 */
    {1.00f, 0.96f, 0.84f},  /* 鸡：米白 */
    {0.58f, 0.92f, 0.52f},  /* 妖：绿皮 */
    {1.00f, 1.00f, 1.00f},  /* 树：树皮+针叶已有颜色 */
    {1.00f, 0.42f, 0.44f},  /* 浆果：红果 */
    {1.00f, 1.00f, 1.00f},  /* 树枝：木色 */
    {0.90f, 0.92f, 0.96f},  /* 石头：青灰 */
    {0.55f, 0.74f, 0.96f},  /* 鱼：蓝 */
  };
  for (int i = 0; i < MDL_COUNT; i++) {
    g_models[i].tint[0] = tints[i][0];
    g_models[i].tint[1] = tints[i][1];
    g_models[i].tint[2] = tints[i][2];
  }
  if (missing) add_msg("缺少 %d 个模型文件（回退到简化几何体）", missing);
}

/* 物品 / 生物 -> 模型索引（模组内容按名字匹配，否则用默认模型） */
static int item_model(int kind) {
  if (kind == I_BERRY) return MDL_BERRY;
  if (kind == I_STICK) return MDL_STICK;
  if (kind == I_STONE) return MDL_STONE;
  if (kind == I_WOOD) return MDL_STICK;     /* 木头复用树枝模型 */
  if (kind == I_SAPLING) return MDL_TREE;   /* 树苗 = 缩小版树 */
  const ItemDef *d = item_def(kind);
  if (strcmp(d->name, "鱼") == 0) return MDL_FISH;
  return MDL_BERRY;
}

static int creature_model(int kind) {
  switch (kind) {
    case C_WOLF:    return MDL_WOLF;
    case C_DEER:    return MDL_DEER;
    case C_CHICKEN: return MDL_CHICKEN;
    case C_GOBLIN:  return MDL_GOBLIN;
  }
  const CreatureDef *d = creature_def(kind);
  if (strcmp(d->name, "鱼") == 0) return MDL_FISH;
  if (kind >= C_CUSTOM) return MDL_GOBLIN;   /* 模组生物用一个通用人形 */
  return MDL_CHICKEN;
}

/* 物品模型缩放（浆果原模型很小，放大一点才看得清） */
static float item_scale(int kind) {
  if (kind == I_BERRY) return 1.7f;
  if (kind == I_STICK) return 1.2f;
  if (kind == I_WOOD) return 1.7f;
  if (kind == I_SAPLING) return 0.16f;
  const ItemDef *d = item_def(kind);
  if (strcmp(d->name, "鱼") == 0) return 1.5f;
  return 1.3f;
}

static float creature_scale(int kind) {
  if (kind == C_CHICKEN) return 1.15f;
  const CreatureDef *d = creature_def(kind);
  if (strcmp(d->name, "鱼") == 0) return 1.7f;
  return 1.0f;
}

/* 生物头顶高度（血条挂在模型上方） */
static float creature_top(int kind) {
  switch (kind) {
    case C_WOLF:    return 1.35f;
    case C_DEER:    return 2.50f;
    case C_CHICKEN: return 1.00f;
    case C_GOBLIN:  return 2.00f;
  }
  const CreatureDef *d = creature_def(kind);
  if (strcmp(d->name, "鱼") == 0) return 0.80f;
  return 1.80f;
}

/* ============================ 世界生成辅助 ============================ */

static void find_spawn(void) {
  g.px = 0; g.pz = 0;
  if (terrain_h(0, 0) > WATER_Y + 0.6f) return;
  for (int r = 1; r < 80; r++) {
    for (int a = 0; a < 16; a++) {
      double ang = a * 2.0 * M_PI / 16.0;
      double x = cos(ang) * r * 4.0, z = sin(ang) * r * 4.0;
      if (terrain_h((float)x, (float)z) > WATER_Y + 0.6f) {
        g.px = x; g.pz = z;
        return;
      }
    }
  }
}

static void seed_scatter(void) {
  /* 出生点周围撒一些初始资源（确定性） */
  for (int i = 0; i < 36; i++) {
    uint32_t h = h2((uint32_t)i, g.seed, 0xA11CE);
    double a = (h & 0xFFFF) / 65535.0 * 2 * M_PI;
    double r = ((h >> 16) & 0xFF) / 255.0 * 22.0 + 2.0;
    int kind = 1 + (int)(h % 3);
    g.items.push_back({kind, g.px + cos(a) * r, g.pz + sin(a) * r});
  }
}

/* 统计玩家附近的可食用物品 / 全部物品 */
static int count_food_near(double radius) {
  int n = 0;
  for (auto &it : g.items) {
    if (item_def(it.kind)->heal <= 0) continue;
    if (hypot(it.x - g.px, it.z - g.pz) <= radius) n++;
  }
  return n;
}

static int count_items_near(double radius) {
  int n = 0;
  for (auto &it : g.items)
    if (hypot(it.x - g.px, it.z - g.pz) <= radius) n++;
  return n;
}

/* ============================ 树木 ============================ */

/* 树按格子确定性散布：同一格子永远是同一棵树，砍倒后靠 tree_hits 记住 */
static long long tree_key(int gx, int gz) {
  return ((long long)gx << 32) ^ (unsigned int)gz;
}

static int tree_in_cell(int gx, int gz, double *x, double *z,
                        float *scale, float *yaw) {
  uint32_t hh = h2((uint32_t)gx, (uint32_t)gz, g.seed ^ 0x7EE5u);
  float cx = (gx + 0.5f) * CELL, cz = (gz + 0.5f) * CELL;
  float hgt = terrain_h(cx, cz);
  if (hgt < WATER_Y + 0.55f) return 0;
  float m = moist(cx, cz);
  int chance = 0;
  if (hgt < 6.5f) chance = (m > 0.12f) ? 24 : 3;
  if ((int)(hh % 100) >= chance) return 0;
  float jx = ((hh >> 8) & 0xFF) / 255.0f * (CELL * 0.6f) + CELL * 0.2f;
  float jz = ((hh >> 16) & 0xFF) / 255.0f * (CELL * 0.6f) + CELL * 0.2f;
  if (x) *x = cx - CELL * 0.5f + jx;
  if (z) *z = cz - CELL * 0.5f + jz;
  if (scale) *scale = 0.75f + ((hh >> 24) & 0xFF) / 255.0f * 0.30f;
  if (yaw) *yaw = ((hh >> 4) & 1023) / 1023.0f * 6.2832f;
  return 1;
}

static int tree_cut(int gx, int gz) {
  auto it = g.tree_hits.find(tree_key(gx, gz));
  return it != g.tree_hits.end() && it->second >= 3;
}

/* 准星前方最近的树 */
static int tree_at_crosshair(double maxd, long long *out_key,
                             double *ox, double *oz) {
  double fx = sin(g.yaw), fz = -cos(g.yaw);
  double bd = maxd;
  int found = 0, best_gx = 0, best_gz = 0;
  double best_x = 0, best_z = 0;
  int cx = (int)floor(g.px / CELL), cz = (int)floor(g.pz / CELL);
  for (int dz = -2; dz <= 2; dz++) {
    for (int dx = -2; dx <= 2; dx++) {
      int gx = cx + dx, gz = cz + dz;
      if (tree_cut(gx, gz)) continue;
      double x, z;
      if (!tree_in_cell(gx, gz, &x, &z, nullptr, nullptr)) continue;
      double ddx = x - g.px, ddz = z - g.pz;
      double d = hypot(ddx, ddz);
      if (d > bd || d < 0.001) continue;
      if ((ddx / d * fx + ddz / d * fz) < 0.40) continue;  /* 必须大致朝向 */
      bd = d;
      found = 1;
      best_gx = gx; best_gz = gz; best_x = x; best_z = z;
    }
  }
  if (found) {
    if (out_key) *out_key = tree_key(best_gx, best_gz);
    if (ox) *ox = best_x;
    if (oz) *oz = best_z;
  }
  return found;
}

/* 周期刷新掉落物：优先在玩家附近补充食物，
 * 避免出生点被捡空、或走到新地方后找不到吃的而饿死 */
static void respawn_items(double dt) {
  g.item_t -= dt;
  if (g.item_t > 0) return;
  g.item_t = 6.0;

  /* 快满时清掉远处没人要的旧物品，给刷新腾空间 */
  if (g.items.size() > MAX_ITEMS - 16) {
    g.items.erase(
      std::remove_if(g.items.begin(), g.items.end(), [](const Item &it) {
        return hypot(it.x - g.px, it.z - g.pz) > 140.0;
      }),
      g.items.end());
  }

  /* 附近食物不足就立刻补一批浆果 */
  int food = count_food_near(28.0);
  for (int tries = 0; food < 6 && tries < 30 && g.items.size() < MAX_ITEMS; tries++) {
    double a = (rand() / (double)RAND_MAX) * 2 * M_PI;
    double r = 5.0 + (rand() / (double)RAND_MAX) * 13.0;
    double x = g.px + cos(a) * r, z = g.pz + sin(a) * r;
    if (terrain_h((float)x, (float)z) < WATER_Y + 0.35f) continue;
    g.items.push_back({I_BERRY, x, z});
    food++;
  }

  /* 附近物品太冷清时，顺带刷新树枝 / 石头 */
  if (count_items_near(28.0) < 22) {
    for (int k = 0; k < 2 && g.items.size() < MAX_ITEMS; k++) {
      double a = (rand() / (double)RAND_MAX) * 2 * M_PI;
      double r = 6.0 + (rand() / (double)RAND_MAX) * 18.0;
      double x = g.px + cos(a) * r, z = g.pz + sin(a) * r;
      if (terrain_h((float)x, (float)z) < WATER_Y + 0.35f) continue;
      g.items.push_back({(rand() % 2) ? I_STICK : I_STONE, x, z});
    }
  }
}

static void spawn_ambient(void) {
  int count = 0, hostile = 0;
  for (auto &e : g.ents) {
    if (!e.alive) continue;
    count++;
    if (creature_def(e.kind)->hostile) hostile++;
  }
  int want = 14;        /* 生物总数上限 */
  int hostile_cap = 5;  /* 敌对生物上限 */
  while (count < want) {
    double a = (rand() / (double)RAND_MAX) * 2 * M_PI;
    double r = 10 + (rand() / (double)RAND_MAX) * 26;
    double x = g.px + cos(a) * r, z = g.pz + sin(a) * r;
    if (terrain_h((float)x, (float)z) < WATER_Y + 0.3f) continue;
    int kind;
    int roll = rand() % 100;
    if (day_light() < 0.3) {
      if (roll < 30) kind = C_WOLF;
      else if (roll < 60) kind = C_GOBLIN;
      else if (roll < 78) kind = C_CHICKEN;
      else kind = C_DEER;
    } else {
      if (roll < 40) kind = C_CHICKEN;
      else if (roll < 70) kind = C_DEER;
      else if (roll < 88) kind = C_WOLF;
      else kind = C_GOBLIN;
    }
    if (creature_def(kind)->hostile && hostile >= hostile_cap)
      kind = (rand() % 2) ? C_CHICKEN : C_DEER;
    Ent e;
    memset(&e, 0, sizeof(e));
    e.kind = kind;
    e.alive = 1;
    e.x = x; e.z = z;
    const CreatureDef *cd = creature_def(kind);
    e.hp = e.maxhp = cd->hp;
    if (cd->hostile) hostile++;
    g.ents.push_back(e);
    count++;
  }
  for (auto &e : g.ents) {
    if (e.alive && hypot(e.x - g.px, e.z - g.pz) > 72) e.alive = 0;
  }
}

/* ============================ 玩家动作 ============================ */

static int pickup_nearby(void) {
  double best = 3.0;
  int bi = -1;
  for (size_t i = 0; i < g.items.size(); i++) {
    double d = hypot(g.items[i].x - g.px, g.items[i].z - g.pz);
    if (d < best) { best = d; bi = (int)i; }
  }
  if (bi >= 0) {
    const ItemDef *id = item_def(g.items[bi].kind);
    g.inv[g.items[bi].kind]++;
    add_msg("拾取 %s", id->name);
    audio_sfx(SFX_PICKUP);
    g.items.erase(g.items.begin() + bi);
    return 1;
  }
  return 0;
}

/* 砍树掉落：3 木头 + 1 树苗 + 3 树枝，散落在树根附近 */
static void drop_near(int kind, double x, double z, double spread) {
  if (g.items.size() >= MAX_ITEMS) return;
  double a = (rand() / (double)RAND_MAX) * 6.2832;
  double r = spread * (rand() / (double)RAND_MAX);
  g.items.push_back({kind, x + cos(a) * r, z + sin(a) * r});
}

static void chop_tree(void) {
  long long key;
  double tx = 0, tz = 0;
  if (!tree_at_crosshair(4.2, &key, &tx, &tz)) {
    add_msg("准星前方没有可砍的树（靠近树干再按 E）");
    return;
  }
  if (g.atk_cd > 0) return;
  g.atk_cd = 0.30;
  audio_sfx(SFX_HIT);
  int &hits = g.tree_hits[key];
  hits++;
  if (g.inv[I_STONE_AXE] > 0) hits = 3;   /* 石斧一击即倒 */
  if (hits < 3) {
    add_msg("砍树中… %d/3（合出石斧可一击）", hits);
    return;
  }
  hits = 3;
  for (int i = 0; i < 3; i++) drop_near(I_WOOD, tx, tz, 0.9);
  drop_near(I_SAPLING, tx, tz, 0.5);
  for (int i = 0; i < 3; i++) drop_near(I_STICK, tx, tz, 1.0);
  add_msg("树倒下了：木头 ×3、树苗 ×1、树枝 ×3（按 E 拾取）");
  audio_sfx(SFX_PICKUP);
}

/* E 键：先拾取脚边物品，没有物品就尝试砍树 */
static void pickup_or_chop(void) {
  if (pickup_nearby()) return;
  chop_tree();
}

/* ============================ 合成 ============================ */

struct Recipe {
  const char *name;  /* 产物名 */
  int out, out_n;    /* 产物与数量 */
  int a, na;         /* 材料 A */
  int b, nb;         /* 材料 B（0 表示不需要） */
  const char *desc;
};

static const Recipe RECIPES[] = {
  {"木剑", I_WOOD_SWORD, 1, I_WOOD, 2, I_STICK, 1, "攻击 +15"},
  {"石斧", I_STONE_AXE,  1, I_STONE, 2, I_STICK, 1, "砍树一击即倒"},
  {"火把", I_TORCH,      1, I_WOOD, 1, I_STICK, 1, "夜间视野更亮"},
};
static const int RECIPE_N = (int)(sizeof(RECIPES) / sizeof(RECIPES[0]));

static int recipe_ok(const Recipe &r) {
  return g.inv[r.a] >= r.na && (r.b == 0 || g.inv[r.b] >= r.nb);
}

static void craft(int idx) {
  if (idx < 0 || idx >= RECIPE_N) return;
  const Recipe &r = RECIPES[idx];
  if (!recipe_ok(r)) { add_msg("材料不足，无法合成%s", r.name); return; }
  g.inv[r.a] -= r.na;
  if (r.b) g.inv[r.b] -= r.nb;
  g.inv[r.out] += r.out_n;
  add_msg("合成 %s ×%d", r.name, r.out_n);
  audio_sfx(SFX_PICKUP);
}

static void eat_food(void) {
  for (auto &kv : g.inv) {
    const ItemDef *id = item_def(kv.first);
    if (kv.second > 0 && id->heal > 0) {
      kv.second--;
      g.hp += id->heal; if (g.hp > 100) g.hp = 100;
      g.hunger += id->satiety; if (g.hunger > 100) g.hunger = 100;
      add_msg("吃下%s：生命+%d 饱食+%d", id->name, id->heal, id->satiety);
      audio_sfx(SFX_EAT);
      return;
    }
  }
  add_msg("背包里没有可吃的东西");
}

/* 背包面板按格子顺序取物品（与绘制顺序一致） */
static int inv_kind_at(int idx) {
  int i = 0;
  for (auto &kv : g.inv) {
    if (kv.second <= 0) continue;
    if (i == idx) return kv.first;
    i++;
  }
  return 0;
}

static void eat_selected(void) {
  int kind = inv_kind_at(g.sel_slot);
  if (!kind) { add_msg("没有选中物品"); return; }
  const ItemDef *id = item_def(kind);
  if (id->heal <= 0) { add_msg("%s 不能吃", id->name); return; }
  g.inv[kind]--;
  g.hp += id->heal; if (g.hp > 100) g.hp = 100;
  g.hunger += id->satiety; if (g.hunger > 100) g.hunger = 100;
  add_msg("吃下%s：生命+%d 饱食+%d", id->name, id->heal, id->satiety);
  audio_sfx(SFX_EAT);
}

static void place_stone(void) {
  if (g.inv[I_STONE] > 0) {
    g.inv[I_STONE]--;
    api_set_tile((int)floor(g.px / TILE_UNIT), (int)floor(g.pz / TILE_UNIT), T_ROCK);
    add_msg("在脚下铺了一块岩石地面");
  } else {
    add_msg("需要石头（在平原/山地捡）");
  }
}

static void do_attack(void) {
  if (g.atk_cd > 0) return;
  g.atk_cd = 0.45;
  double fx = sin(g.yaw), fz = -cos(g.yaw);
  double bd = 3.2;
  Ent *bt = nullptr;
  for (auto &e : g.ents) {
    if (!e.alive) continue;
    if (!creature_def(e.kind)->hostile) continue;
    double dx = e.x - g.px, dz = e.z - g.pz;
    double d = hypot(dx, dz);
    if (d > bd) continue;
    if (d > 0.001 && (dx / d * fx + dz / d * fz) < 0.35) continue; /* 必须朝向目标 */
    bd = d; bt = &e;
  }
  if (!bt) return;
  const CreatureDef *cd = creature_def(bt->kind);
  int dmg = g.inv[I_WOOD_SWORD] > 0 ? 45 : 30;   /* 木剑加成 */
  bt->hp -= dmg;
  audio_sfx(SFX_HIT);
  double dx = bt->x - g.px, dz = bt->z - g.pz;
  double l = hypot(dx, dz) + 0.001;
  bt->x += dx / l * 1.1;
  bt->z += dz / l * 1.1;
  if (bt->hp <= 0) {
    kill_entity(bt);
  } else {
    add_msg("你重击了%s(-%d)", cd->name, dmg);
  }
}

/* ============================ 状态与光标 ============================ */

/* 准星指向的实体（用于模组的右键交互） */
static int ent_under_crosshair(double maxd) {
  double fx = sin(g.yaw), fz = -cos(g.yaw);
  double bd = maxd;
  int bi = -1;
  for (int i = 0; i < (int)g.ents.size(); i++) {
    Ent &e = g.ents[i];
    if (!e.alive) continue;
    double dx = e.x - g.px, dz = e.z - g.pz;
    double d = hypot(dx, dz);
    if (d > bd) continue;
    if (d > 0.001 && (dx / d * fx + dz / d * fz) < 0.55) continue;
    bd = d; bi = i;
  }
  return bi;
}

static void try_capture(int on) {
  g.captured = on ? 1 : 0;
  if (!dbg_mode) win_capture_cursor(on);
}

static void set_state(int st) {
  g.state = st;
  if (st != ST_SAVES) { g.del_slot = -1; g.del_t = 0; }
  try_capture(st == ST_PLAY);
}

/* ============================ 输入与逻辑 ============================ */

static void key_clear(void) { memset(g.key, 0, sizeof(g.key)); }

/* 开始新冒险（标题页按钮与 Enter/WASD 共用） */
static void start_new_game(void) {
  g.started = 1;
  set_state(ST_PLAY);
  key_clear();
  g.pitch = -0.04;
  add_msg("你站在 word 的无尽原野上");
  add_msg("转动鼠标环顾四周，捡浆果(F 吃)，小心夜晚的狼群");
}

static void game_input_key(int key, int is_down) {
  if (key > 0 && key < 2048) g.key[key] = is_down != 0;

  /* 标题页直接开局：Enter / 空格 / WASD，避免误以为按键失灵 */
  if (is_down && g.state == ST_TITLE &&
      (key == VK_ENTER || key == VK_SPACE ||
       key == 'w' || key == 'W' || key == 'a' || key == 'A' ||
       key == 's' || key == 'S' || key == 'd' || key == 'D')) {
    start_new_game();
    return;
  }
  if (is_down) return;

  if (g.state == ST_PLAY) {
    if (key == 'e' || key == 'E') pickup_or_chop();
    else if (key == 'f' || key == 'F') eat_food();
    else if (key == 'b' || key == 'B') place_stone();
    else if (key == VK_SPACE) do_attack();
    else if (key == VK_TAB) { g.sprint = !g.sprint; add_msg(g.sprint ? "奔跑：开" : "奔跑：关"); }
    else if (key == 'h' || key == 'H') set_state(ST_HELP);
    else if (key == 'i' || key == 'I') { g.sel_slot = 0; set_state(ST_INV); }
    else if (key == 'm' || key == 'M') { g.ret_state = ST_PLAY; set_state(ST_MODS); }
    else if (key == VK_ESC || key == 'p' || key == 'P') {
      g.pause_from_focus = 0;
      set_state(ST_PAUSE);
    }
    else if (key > 0) mods_key(key);
  } else if (g.state == ST_HELP) {
    if (key == 'h' || key == 'H' || key == VK_ESC) set_state(ST_PLAY);
  } else if (g.state == ST_INV) {
    if (key == 'i' || key == 'I' || key == VK_ESC) set_state(ST_PLAY);
  } else if (g.state == ST_MODS) {
    if (key == 'm' || key == 'M' || key == VK_ESC) set_state(g.ret_state);
  } else if (g.state == ST_SAVES) {
    if (key == VK_ESC) set_state(g.ret_state);
  } else if (g.state == ST_PAUSE) {
    if (key == VK_ESC || key == 'p' || key == 'P') set_state(ST_PLAY);
  }
}

static void game_tick(double dt) {
  g.frame++;

  if (g.del_t > 0) {
    g.del_t -= dt;
    if (g.del_t <= 0) { g.del_t = 0; g.del_slot = -1; }
  }

  if (g.state == ST_TITLE) return;

  if (g.state != ST_PLAY) {
    for (int i = 0; i < 4; i++)
      if (g.msg_t[i] > 0) g.msg_t[i] -= dt;
    return;
  }

  g.t += dt;

  /* 自动存档（槽 0） */
  g.auto_t += dt;
  if (g.auto_t >= 75.0) { g.auto_t = 0; save_slot(0); }

  /* ---- 移动（相对视角方向） ---- */
  double fwd = 0, str = 0;
  if (g.key['w'] || g.key['W'] || g.key[VK_UP])    fwd += 1;
  if (g.key['s'] || g.key['S'] || g.key[VK_DOWN])  fwd -= 1;
  if (g.key['d'] || g.key['D'] || g.key[VK_RIGHT]) str += 1;
  if (g.key['a'] || g.key['A'] || g.key[VK_LEFT])  str -= 1;
  int moving = 0;
  if (fwd != 0 || str != 0) {
    double fx = sin(g.yaw), fz = -cos(g.yaw);
    double rx = cos(g.yaw), rz = sin(g.yaw);
    double mx = fx * fwd + rx * str, mz = fz * fwd + rz * str;
    double l = hypot(mx, mz);
    mx /= l; mz /= l;
    double sp = g.sprint ? 8.6 : 5.0;
    if (terrain_h((float)g.px, (float)g.pz) < WATER_Y + 0.2f) sp *= 0.5; /* 涉水减速 */
    double nx = g.px + mx * sp * dt;
    double nz = g.pz + mz * sp * dt;
    if (terrain_h((float)nx, (float)nz) > WATER_Y - 0.55f) {
      g.px = nx; g.pz = nz;
      moving = 1;
      g.walk += sp * dt;
      /* 脚步音效（奔跑时更密） */
      g.step_t += dt;
      double step_gap = g.sprint ? 0.30 : 0.46;
      if (g.step_t >= step_gap) { g.step_t = 0; audio_sfx(SFX_STEP); }
    }
  }

  /* ---- 相机高度（贴地 + 轻微头部晃动） ---- */
  double eye = terrain_h((float)g.px, (float)g.pz) + EYE_H;
  if (moving) eye += sin(g.walk * 2.2) * 0.045;
  if (g.eye_y < eye - 3.0 || g.eye_y > eye + 3.0) g.eye_y = eye; /* 首次/重生直接贴合 */
  g.eye_y += (eye - g.eye_y) * (1.0 - exp(-16.0 * dt));

  /* ---- 属性 ---- */
  g.hunger -= 0.55 * dt;
  if (g.hunger < 0) { g.hunger = 0; g.hp -= 0.9 * dt; }
  if (g.hunger > 55 && g.hp < 100) g.hp += 0.16 * dt;
  if (g.hp < 0) g.hp = 0;
  if (g.atk_cd > 0) g.atk_cd -= dt;
  if (g.hurt_cd > 0) g.hurt_cd -= dt;
  if (g.hurt_flash > 0) g.hurt_flash -= dt;
  if (g.hp <= 0) { set_state(ST_DEAD); audio_sfx(SFX_DEATH); add_msg("你被击倒了…"); return; }

  /* ---- 消息淡出 ---- */
  for (int i = 0; i < 4; i++)
    if (g.msg_t[i] > 0) g.msg_t[i] -= dt;

  /* ---- 生物生成 / AI ---- */
  g.spawn_t -= dt;
  if (g.spawn_t <= 0) {
    g.spawn_t = 1.2;
    spawn_ambient();
  }
  double night = day_light() < 0.3 ? 1.0 : 0.0;
  for (auto &e : g.ents) {
    if (!e.alive) continue;
    auto ait = g.ai_mode.find(e.kind);
    int ai = ait == g.ai_mode.end() ? 1 : ait->second;
    if (ai == 0) continue;   /* 模组冻结的实体：不动不攻击 */
    const CreatureDef *cd = creature_def(e.kind);
    double dx = g.px - e.x, dz = g.pz - e.z;
    double d = hypot(dx, dz);
    double aggro = (cd->hostile && ai != 2) ? (night ? 7.5 : 4.5) : 0.0;
    e.atk_cd -= dt;
    if (cd->hostile && ai != 2 && d < aggro) {
      double s = e.kind == C_GOBLIN ? 3.4 : (night ? 4.9 : 4.4);
      double nx = e.x + dx / (d + 0.01) * s * dt;
      double nz = e.z + dz / (d + 0.01) * s * dt;
      if (terrain_h((float)nx, (float)nz) > WATER_Y - 0.4f) { e.x = nx; e.z = nz; }
      if (d < 1.5 && e.atk_cd <= 0) {
        e.atk_cd = 1.0;
        if (g.hurt_cd > 0) continue; /* 无敌帧 */
        int dmg = e.kind == C_GOBLIN ? 9 : 7;
        g.hp -= dmg;
        g.hurt_cd = 0.5;
        g.hurt_flash = 0.25;
        audio_sfx(SFX_HURT);
        add_msg("%s 咬了你(-%d)", cd->name, dmg);
        if (g.hp <= 0) { set_state(ST_DEAD); audio_sfx(SFX_DEATH); add_msg("你被%s击倒了…", cd->name); return; }
      }
    } else if (d < 12) {
      e.dir_t -= dt;
      if (e.dir_t <= 0) {
        e.dir_t = 1.5 + (rand() / (double)RAND_MAX) * 2.5;
        double a = (rand() / (double)RAND_MAX) * 2 * M_PI;
        e.dir_x = cos(a); e.dir_z = sin(a);
      }
      double s = 1.2;
      double nx = e.x + e.dir_x * s * dt;
      double nz = e.z + e.dir_z * s * dt;
      if (terrain_h((float)nx, (float)nz) > WATER_Y - 0.3f) { e.x = nx; e.z = nz; }
      else { e.dir_t = 0; }
    }
  }

  /* ---- 掉落物刷新（食物/资源） ---- */
  respawn_items(dt);

  mods_tick(dt);
}

/* ============================ 3D 世界绘制 ============================ */

static float g_hgrid[(VIEW_N + 1) * (VIEW_N + 1)];

static void draw_tree(float x, float z, float b, float scale, float yaw) {
  float y = terrain_h(x, z);
  if (g_models[MDL_TREE].loaded) {
    mdl_draw(&g_models[MDL_TREE], x, y, z, yaw, scale, b);
    return;
  }
  r3d_cyl(x, y, z, 0.14f * scale, 1.5f * scale, 0.19f * b, 6);
  r3d_cone(x, y + 1.15f * scale, z, 1.05f * scale, 2.5f * scale, 0.24f * b, 7);
  r3d_cone(x, y + 2.30f * scale, z, 0.72f * scale, 1.8f * scale, 0.27f * b, 7);
}

static void draw_world3d(void) {
  int n = VIEW_N;
  int ox = (int)floorf((float)g.px / CELL) - n / 2;
  int oz = (int)floorf((float)g.pz / CELL) - n / 2;
  float b = (float)brightness();

  for (int j = 0; j <= n; j++)
    for (int i = 0; i <= n; i++)
      g_hgrid[j * (n + 1) + i] = terrain_h((ox + i) * CELL, (oz + j) * CELL);

  /* 地形 */
  for (int j = 0; j < n; j++) {
    float z0 = (oz + j) * CELL, z1 = z0 + CELL;
    for (int i = 0; i < n; i++) {
      float x0 = (ox + i) * CELL, x1 = x0 + CELL;
      float dx = x0 + CELL * 0.5f - (float)g.px;
      float dz = z0 + CELL * 0.5f - (float)g.pz;
      if (dx * dx + dz * dz > VIEW_R * VIEW_R) continue;
      float h00 = g_hgrid[j * (n + 1) + i];
      float h10 = g_hgrid[j * (n + 1) + i + 1];
      float h01 = g_hgrid[(j + 1) * (n + 1) + i];
      float h11 = g_hgrid[(j + 1) * (n + 1) + i + 1];
      float hc = (h00 + h10 + h11 + h01) * 0.25f;
      float cr, cg, cb;
      cell_rgb(x0, z0, hc, &cr, &cg, &cb);
      /* 每个格子一点确定性的亮度扰动，制造程序化“地表纹理” */
      uint32_t th = h2((uint32_t)(ox + i), (uint32_t)(oz + j), g.seed ^ 0x51EDu);
      float v = 0.985f + 0.03f * ((th & 255) / 255.0f);
      r3d_cell_rgb(x0, z0, x1, z1, h00, h10, h11, h01,
                   cr * b * v, cg * b * v, cb * b * v);
    }
  }

  /* 水面（单独一遍，便于透明混合） */
  for (int j = 0; j < n; j++) {
    float z0 = (oz + j) * CELL, z1 = z0 + CELL;
    for (int i = 0; i < n; i++) {
      float x0 = (ox + i) * CELL, x1 = x0 + CELL;
      float dx = x0 + CELL * 0.5f - (float)g.px;
      float dz = z0 + CELL * 0.5f - (float)g.pz;
      if (dx * dx + dz * dz > VIEW_R * VIEW_R) continue;
      float hc = (g_hgrid[j * (n + 1) + i] + g_hgrid[j * (n + 1) + i + 1] +
                  g_hgrid[(j + 1) * (n + 1) + i] + g_hgrid[(j + 1) * (n + 1) + i + 1]) * 0.25f;
      if (hc < WATER_Y)
        r3d_quad_xz_rgb(x0, z0, x1, z1, WATER_Y,
                        0.18f * b, 0.44f * b, 0.68f * b, 0.72f);
    }
  }

  /* 树木（确定性散布；砍倒的不再绘制） */
  for (int j = 0; j < n; j++) {
    for (int i = 0; i < n; i++) {
      int gx = ox + i, gz = oz + j;
      if (tree_cut(gx, gz)) continue;
      double tx, tz;
      float ts, ty;
      if (!tree_in_cell(gx, gz, &tx, &tz, &ts, &ty)) continue;
      float dx = (float)tx - (float)g.px, dz = (float)tz - (float)g.pz;
      if (dx * dx + dz * dz > (VIEW_R * 0.9f) * (VIEW_R * 0.9f)) continue;
      draw_tree((float)tx, (float)tz, b, ts, ty);
    }
  }

  /* 地面物品 */
  for (size_t i = 0; i < g.items.size(); i++) {
    auto &it = g.items[i];
    float dx = (float)(it.x - g.px), dz = (float)(it.z - g.pz);
    if (dx * dx + dz * dz > VIEW_R * VIEW_R) continue;
    float y = terrain_h((float)it.x, (float)it.z);
    /* 落地阴影，避免物品看起来悬浮 */
    r3d_quad_xz((float)it.x - 0.32f, (float)it.z - 0.32f,
                (float)it.x + 0.32f, (float)it.z + 0.32f, y + 0.03f, 0.03f, 0.55f);
    int mi = item_model(it.kind);
    float bob = 0.04f + 0.03f * sinf((float)g.t * 2.0f + (float)i);
    if (g_models[mi].loaded) {
      mdl_draw(&g_models[mi], (float)it.x, y + bob, (float)it.z,
               (float)g.t * 1.1f + (float)i, item_scale(it.kind), b);
    } else {
      r3d_box((float)it.x, y + 0.30f + bob, (float)it.z, 0.30f, 0.30f, 0.30f, 0.88f * b);
    }
  }

  /* 生物 */
  for (auto &e : g.ents) {
    if (!e.alive) continue;
    float dx = (float)(e.x - g.px), dz = (float)(e.z - g.pz);
    float d2 = dx * dx + dz * dz;
    if (d2 > VIEW_R * VIEW_R) continue;
    float d = sqrtf(d2);
    float y = terrain_h((float)e.x, (float)e.z);
    const CreatureDef *cd = creature_def(e.kind);
    float bg = cd->hostile ? 0.20f : 0.58f;
    /* 落地阴影 */
    r3d_quad_xz((float)e.x - 0.55f, (float)e.z - 0.55f,
                (float)e.x + 0.55f, (float)e.z + 0.55f, y + 0.03f, 0.03f, 0.50f);
    int cm = creature_model(e.kind);
    if (g_models[cm].loaded && d < 42) {
      /* 朝向：敌对生物盯着玩家，和平生物沿自己的漫步方向 */
      float fx, fz;
      if (cd->hostile) { fx = -dx; fz = -dz; }
      else { fx = (float)e.dir_x; fz = (float)e.dir_z; }
      if (fx * fx + fz * fz < 1e-4f) { fx = 0; fz = -1; }
      float myaw = atan2f(-fx, -fz);
      mdl_draw(&g_models[cm], (float)e.x, y, (float)e.z, myaw,
               creature_scale(e.kind), b);
    } else if (d > 34) {
      /* 远处用简单体块，省绘制开销 */
      r3d_box((float)e.x, y + 0.6f, (float)e.z, 0.8f, 1.2f, 0.8f, bg * b);
    } else {
      r3d_sphere((float)e.x, y + 0.55f, (float)e.z, 0.50f, bg * b, 7);
      r3d_sphere((float)e.x, y + 1.10f, (float)e.z, 0.30f, (bg + 0.12f) * b, 6);
      if (cd->hostile) r3d_cone((float)e.x, y + 1.22f, (float)e.z, 0.20f, 0.55f, 0.14f * b, 5);
    }
    /* 血条（相机朝向的公告板） */
    if (e.hp < e.maxhp && d < 30) {
      float f = (float)(e.hp / e.maxhp);
      if (f < 0) f = 0;
      float rx = cosf((float)g.yaw), rz = sinf((float)g.yaw);
      float off = -0.45f + 0.45f * f;
      r3d_billboard((float)e.x + rx * off, y + creature_top(e.kind), (float)e.z + rz * off,
                    0.90f * f, 0.07f, 0.92f, 0.95f);
    }
  }
}

/* ============================ HUD ============================ */

static void cross_lines(float cx, float cy, float gap, float len, float gray, float lw) {
  r_line(cx - gap - len, cy, cx - gap, cy, gray, lw);
  r_line(cx + gap, cy, cx + gap + len, cy, gray, lw);
  r_line(cx, cy - gap - len, cx, cy - gap, gray, lw);
  r_line(cx, cy + gap, cx, cy + gap + len, gray, lw);
}

static void draw_crosshair(void) {
  float cx = g.win_w * 0.5f, cy = g.win_h * 0.5f;
  float gap = 5.0f + (g.atk_cd > 0 ? 3.0f : 0.0f);
  cross_lines(cx, cy, gap, 8, 0.05f, 4.0f);   /* 深色描边 */
  cross_lines(cx, cy, gap, 8, 0.92f, 1.8f);   /* 亮色内芯 */
}

static void draw_hud(void) {
  char buf[192];
  float px = 14, py = 14, pw = 250, ph = 124;

  ui_panel(px, py, pw, ph, "word");
  snprintf(buf, sizeof(buf), "生命  %.0f", g.hp);
  r_text_rgb(px + 14, py + 42, 18, buf, 0.96f, 0.45f, 0.46f, 0);
  ui_bar_rgb(px + 14, py + 66, pw - 28, 13, (float)(g.hp / 100.0), 0.82f, 0.20f, 0.24f);
  snprintf(buf, sizeof(buf), "饱食  %.0f", g.hunger);
  r_text_rgb(px + 14, py + 86, 18, buf, 0.96f, 0.76f, 0.38f, 0);
  ui_bar_rgb(px + 14, py + 108, pw - 28, 13, (float)(g.hunger / 100.0), 0.86f, 0.58f, 0.18f);

  snprintf(buf, sizeof(buf), "%s · %s · (%.0f,%.0f)",
           day_phase(), biome_name((float)g.px, (float)g.pz), g.px, g.pz);
  r_text_rgb(px + 14, py + ph + 12, 16, buf, 0.56f, 0.78f, 0.84f, 0);

  /* 右上小地图（按高度采样着色） */
  float mx = g.win_w - MAP_PANEL_W - 14, my = 14;
  ui_panel(mx, my, MAP_PANEL_W, MAP_PANEL_W, "地图");
  float inner = MAP_PANEL_W - 38;
  float cxm = mx + MAP_PANEL_W / 2, cym = my + 30 + inner / 2;
  float half = inner / 2;
  int N = 13;
  float step = 6.0f;
  float b = (float)brightness();
  float mstep = half / N;
  float block = mstep + 0.8f;
  for (int j = -N; j <= N; j++) {
    for (int i = -N; i <= N; i++) {
      float wx = (float)g.px + i * step, wz = (float)g.pz + j * step;
      float h = terrain_h(wx, wz);
      float cr, cg, cb;
      if (h < WATER_Y - 0.02f)      { cr = 0.10f; cg = 0.24f; cb = 0.46f; }
      else if (h < WATER_Y + 0.60f) { cr = 0.20f; cg = 0.44f; cb = 0.66f; }
      else if (h > 9.5f)            { cr = 0.94f; cg = 0.96f; cb = 0.99f; }
      else if (h > 5.6f)            { cr = 0.56f; cg = 0.56f; cb = 0.60f; }
      else if (moist(wx, wz) > 0.12f) { cr = 0.16f; cg = 0.38f; cb = 0.22f; }
      else                          { cr = 0.36f; cg = 0.62f; cb = 0.34f; }
      float sx = cxm + i * mstep - block * 0.5f;
      float sy = cym + j * mstep - block * 0.5f;
      r_fill_rect_rgb(sx, sy, block, block, cr * b, cg * b, cb * b);
    }
  }
  /* 朝向三角 */
  {
    float fx = (float)sin(g.yaw), fz = (float)-cos(g.yaw);
    float rx = (float)cos(g.yaw), rz = (float)sin(g.yaw);
    float tx = cxm + fx * 8, ty = cym + fz * 8;
    float lx = cxm - fx * 4 - rx * 4, ly = cym - fz * 4 - rz * 4;
    float ox2 = cxm - fx * 4 + rx * 4, oy2 = cym - fz * 4 + rz * 4;
    r_line_rgb(tx, ty, lx, ly, 1.00f, 0.84f, 0.30f, 2);
    r_line_rgb(tx, ty, ox2, oy2, 1.00f, 0.84f, 0.30f, 2);
    r_line_rgb(lx, ly, ox2, oy2, 1.00f, 0.84f, 0.30f, 2);
  }

  /* 底部快捷栏 */
  int nslots = 0;
  int kinds[8];
  for (auto &kv : g.inv) {
    if (kv.second > 0 && nslots < 8) kinds[nslots++] = kv.first;
  }
  float bx = g.win_w / 2 - nslots * 24 + 3;
  for (int i = 0; i < nslots; i++) {
    float sx = bx + i * 48;
    r_fill_rect_rgb(sx, g.win_h - 48, 42, 42, 0.10f, 0.12f, 0.18f);
    r_fill_rect_rgb(sx, g.win_h - 48, 42, 1.2f, 0.36f, 0.46f, 0.54f);
    r_fill_rect_rgb(sx, g.win_h - 6.2f, 42, 1.2f, 0.36f, 0.46f, 0.54f);
    r_fill_rect_rgb(sx, g.win_h - 48, 1.2f, 42, 0.36f, 0.46f, 0.54f);
    r_fill_rect_rgb(sx + 40.8f, g.win_h - 48, 1.2f, 42, 0.36f, 0.46f, 0.54f);
    const ItemDef *id = item_def(kinds[i]);
    float ir = 0.85f, ig = 0.88f, ib = 0.92f;
    if (kinds[i] == I_BERRY)      { ir = 0.95f; ig = 0.36f; ib = 0.42f; }
    else if (kinds[i] == I_STICK) { ir = 0.66f; ig = 0.48f; ib = 0.30f; }
    else if (kinds[i] == I_STONE) { ir = 0.70f; ig = 0.74f; ib = 0.78f; }
    else if (kinds[i] == I_WOOD)  { ir = 0.62f; ig = 0.42f; ib = 0.24f; }
    else if (kinds[i] == I_SAPLING) { ir = 0.36f; ig = 0.78f; ib = 0.40f; }
    else if (kinds[i] == I_WOOD_SWORD) { ir = 0.88f; ig = 0.90f; ib = 0.94f; }
    else if (kinds[i] == I_STONE_AXE)  { ir = 0.72f; ig = 0.76f; ib = 0.80f; }
    else if (kinds[i] == I_TORCH)      { ir = 1.00f; ig = 0.72f; ib = 0.30f; }
    else if (kinds[i] >= I_CUSTOM) { ir = 0.45f; ig = 0.86f; ib = 0.92f; }
    r_text_rgb(sx + 21, g.win_h - 34, 22, id->glyph, ir, ig, ib, 1);
    snprintf(buf, sizeof(buf), "%d", g.inv[kinds[i]]);
    r_text_rgb(sx + 36, g.win_h - 15, 12, buf, 0.80f, 0.86f, 0.92f, 0);
  }

  /* 操作提示 + 消息栏（消息在提示行上方，避免重叠） */
  r_text_rgb(14, g.win_h - 72, 16,
             "WASD 移动 · 空格 攻击 · E 拾取/砍树 · F 进食 · B 铺石 · I 背包 · M 模组 · H 帮助 · Esc 暂停",
             0.62f, 0.72f, 0.80f, 0);
  for (int i = 0; i < 4; i++) {
    if (g.msg_t[i] > 0) {
      float a = g.msg_t[i] > 1.0f ? 1.0f : (float)g.msg_t[i];
      r_fill_rect_rgba(0, g.win_h - 198 + i * 28, 530, 25, 0.04f, 0.07f, 0.10f, 0.60f * a);
      r_text_rgb(14, g.win_h - 192 + i * 28, 16, g.msgs[i], 0.90f * a, 0.95f * a, 0.98f * a, 0);
    }
  }
}

/* ============================ 界面面板 ============================ */

static void draw_panel_center(const char *title, float w, float h) {
  ui_panel(g.win_w / 2 - w / 2, g.win_h / 2 - h / 2, w, h, title);
}

static void draw_title(void) {
  char buf[256];
  /* 大字标题：双色层叠字——深青投影 + 青色主字 */
  {
    const float size = 84.0f;
    const float x = g.win_w / 2 - r_text_width(size, "Word") * 0.5f;
    r_text_rgb(x + size * 0.06f, 88 + size * 0.07f, size, "Word", 0.14f, 0.32f, 0.36f, 0);
    r_text_rgb(x, 88, size, "Word", 0.40f, 0.85f, 0.92f, 0);
  }
  r_text_rgb(g.win_w / 2, 186, 16, "v" WORD_VERSION, 0.44f, 0.78f, 0.84f, 1);

  /* 图片占位符：有 assets/placeholder.png 就贴原图，没有就用同样的多语言占位文字 */
  {
    static int ph_tex = -1;
    if (ph_tex < 0) ph_tex = r_image_load("assets/placeholder.png");
    float bx = 26, by = 42, bs = 170;
    r_fill_rect_rgb(bx - 5, by - 5, bs + 10, bs + 34, 0.10f, 0.13f, 0.17f);
    if (ph_tex > 0) {
      r_image_draw(ph_tex, bx, by, bs, bs);
    } else {
      r_fill_rect_rgb(bx, by, bs, bs, 0.03f, 0.03f, 0.03f);
      r_text_rgb(bx + bs / 2, by + 14, 20, "这是一个占位符", 0.94f, 0.94f, 0.94f, 1);
      r_text_rgb(bx + bs / 2, by + 48, 13, "This is a placeholder", 0.88f, 0.88f, 0.88f, 1);
      r_text_rgb(bx + bs / 2, by + 72, 12, "これはプレースホルダーです", 0.88f, 0.88f, 0.88f, 1);
      r_text_rgb(bx + bs / 2, by + 94, 12, "이것은 자리 표시자입니다", 0.88f, 0.88f, 0.88f, 1);
      r_text_rgb(bx + bs / 2, by + 116, 12, "Ĉi tio estas lokotenilo.", 0.88f, 0.88f, 0.88f, 1);
    }
    r_text_rgb(bx + bs / 2, by + bs + 10, 12, "图片占位符", 0.58f, 0.66f, 0.74f, 1);
  }
  /* 标题下方的彩色分隔线（替代整块底色，避免压住文字） */
  r_fill_rect_rgb(g.win_w / 2 - 120, 214, 240, 3, 0.30f, 0.74f, 0.84f);
  r_text_rgb(g.win_w / 2, 228, 22, "— 第一人称 · 开放世界 · 模组支持 —", 0.76f, 0.86f, 0.92f, 1);
  r_text_rgb(g.win_w / 2, 260, 14, "低模由 Blender 生成 · 音效实时合成 · 彩色界面", 0.58f, 0.66f, 0.74f, 1);

  snprintf(buf, sizeof(buf), "已装载 %d 个模组", (int)g.mods.size());
  r_text_rgb(g.win_w / 2, 294, 15, buf, 0.52f, 0.76f, 0.78f, 1);
  float my = 316;
  for (auto &m : g.mods) {
    snprintf(buf, sizeof(buf), "· %s v%s%s", m.fn_name(),
             m.fn_version ? m.fn_version() : "?", m.enabled ? "" : " (停用)");
    r_text_rgb(g.win_w / 2, my, 14, buf, 0.62f, 0.70f, 0.78f, 1);
    my += 20;
  }

  float bw = 240, bh = 42;
  float bx = g.win_w / 2 - bw / 2;
  if (ui_button(bx, g.win_h - 272, bw, bh, "开 始 新 冒 险")) start_new_game();
  int ls = latest_slot();
  if (ls >= 0 && ui_button(bx, g.win_h - 220, bw, bh, "继 续 上 次 冒 险")) {
    load_slot(ls);
    g.started = 1;
    key_clear();
    set_state(ST_PLAY);
  }
  if (ui_button(bx, g.win_h - 168, bw, bh, "存 档 管 理")) {
    g.ret_state = ST_TITLE;
    set_state(ST_SAVES);
  }
  if (ui_button(bx, g.win_h - 116, bw, bh, "模 组 管 理")) {
    g.ret_state = ST_TITLE;
    set_state(ST_MODS);
  }
  if (ui_button(bx, g.win_h - 64, bw, bh, "退 出 游 戏")) {
    win_close();
  }
  r_text_rgb(g.win_w / 2, g.win_h - 16, 13,
             "按 Enter / 空格 / WASD 也可直接开始；进入世界后 WASD 移动，Esc 暂停",
             0.50f, 0.58f, 0.66f, 1);
}

static void draw_overlays(void) {
  char buf[256];
  if (g.state == ST_PAUSE) {
    draw_panel_center("暂停", 340, 320);
    float bx = g.win_w / 2 - 110;
    float y = g.win_h / 2 - 82;
    if (ui_button(bx, y, 220, 44, "继续 (Esc)")) set_state(ST_PLAY);
    if (ui_button(bx, y + 56, 220, 44, "存档 / 读档")) {
      g.ret_state = ST_PAUSE;
      set_state(ST_SAVES);
    }
    if (ui_button(bx, y + 112, 220, 44, "回到标题")) {
      save_game();
      g.sel_slot = 0;
      set_state(ST_TITLE);
    }
    if (ui_button(bx, y + 168, 220, 44, "退出游戏")) { save_game(); win_close(); }
  } else if (g.state == ST_HELP) {
    draw_panel_center("帮助", 580, 410);
    const char *lines[] = {
      "鼠标 … 环顾四周            WASD … 前后左右移动",
      "空格 / 左键 … 攻击前方敌对生物",
      "E … 拾取物品 / 对准树干砍树（3 下倒）",
      "F … 吃下食物               B … 在脚下铺岩石",
      "I … 背包 + 合成栏           M … 模组管理",
      "H … 帮助                   Esc / P … 暂停（释放鼠标）",
      "砍树掉落：木头 ×3、树苗 ×1、树枝 ×3",
      "合成：木剑 2木+1枝 / 石斧 2石+1枝 / 火把 1木+1枝",
      "存档：暂停菜单 → 存档 / 读档（3 个手动槽）",
    };
    float y = g.win_h / 2 - 150;
    for (int i = 0; i < 9; i++)
      r_text_rgb(g.win_w / 2 - 240, y + i * 32, 16, lines[i], 0.78f, 0.86f, 0.92f, 0);
    if (ui_button(g.win_w / 2 - 75, g.win_h / 2 + 148, 150, 42, "关闭 (H)")) set_state(ST_PLAY);
  } else if (g.state == ST_INV) {
    float pw = 700, ph = 480;
    draw_panel_center("背包", pw, ph);
    float px0 = g.win_w / 2 - pw / 2, py0 = g.win_h / 2 - ph / 2;
    float ytop = py0 + 46;

    /* 左：物品格 */
    int idx = 0;
    for (auto &kv : g.inv) {
      if (kv.second <= 0) continue;
      if (idx >= 12) break;
      const ItemDef *id = item_def(kv.first);
      float sx = px0 + 14 + (idx % 4) * 92;
      float sy = ytop + (idx / 4) * 76;
      int sel = (g.sel_slot == idx);
      r_fill_rect_rgb(sx, sy, 88, 66, sel ? 0.14f : 0.10f, sel ? 0.26f : 0.12f, sel ? 0.30f : 0.17f);
      r_fill_rect_rgb(sx, sy, 88, 1.4f, sel ? 0.55f : 0.30f, sel ? 0.88f : 0.40f, sel ? 0.92f : 0.50f);
      r_fill_rect_rgb(sx, sy + 64.6f, 88, 1.4f, sel ? 0.55f : 0.30f, sel ? 0.88f : 0.40f, sel ? 0.92f : 0.50f);
      r_fill_rect_rgb(sx, sy, 1.4f, 66, sel ? 0.55f : 0.30f, sel ? 0.88f : 0.40f, sel ? 0.92f : 0.50f);
      r_fill_rect_rgb(sx + 86.6f, sy, 1.4f, 66, sel ? 0.55f : 0.30f, sel ? 0.88f : 0.40f, sel ? 0.92f : 0.50f);
      r_text_rgb(sx + 10, sy + 10, 26, id->glyph, 0.94f, 0.90f, 0.72f, 0);
      snprintf(buf, sizeof(buf), "%s ×%d", id->name, kv.second);
      r_text_rgb(sx + 44, sy + 10, 15, buf, 0.86f, 0.90f, 0.94f, 0);
      const char *hint = nullptr;
      if (id->heal > 0) hint = "可食用";
      else if (kv.first == I_STONE) hint = "B 放置";
      else if (kv.first == I_WOOD) hint = "合成材料";
      else if (kv.first == I_SAPLING) hint = "可种下";
      else if (kv.first == I_WOOD_SWORD) hint = "攻击 +15";
      else if (kv.first == I_STONE_AXE) hint = "砍树一击";
      else if (kv.first == I_TORCH) hint = "夜间照明";
      if (hint) r_text_rgb(sx + 44, sy + 38, 12, hint, 0.55f, 0.78f, 0.70f, 0);
      if (ui_hit(sx, sy, 88, 66)) g.sel_slot = idx;
      idx++;
    }
    if (idx == 0)
      r_text_rgb(px0 + 180, ytop + 80, 16, "背包是空的",
                 0.62f, 0.70f, 0.78f, 1);

    /* 中间分隔线 */
    r_fill_rect_rgb(px0 + 392, ytop - 4, 1.4f, ph - 96, 0.26f, 0.34f, 0.40f);

    /* 右：合成栏 */
    float rx = px0 + 412;
    r_text_rgb(rx, ytop, 18, "合成栏", 0.60f, 0.88f, 0.94f, 0);
    for (int i = 0; i < RECIPE_N; i++) {
      const Recipe &r = RECIPES[i];
      float ry = ytop + 34 + i * 74;
      snprintf(buf, sizeof(buf), "%s ×%d", r.name, r.out_n);
      r_text_rgb(rx, ry, 17, buf, 0.90f, 0.94f, 0.98f, 0);
      const ItemDef *ia = item_def(r.a);
      if (r.b) {
        const ItemDef *ib = item_def(r.b);
        snprintf(buf, sizeof(buf), "%s×%d + %s×%d", ia->name, r.na, ib->name, r.nb);
      } else {
        snprintf(buf, sizeof(buf), "%s×%d", ia->name, r.na);
      }
      r_text_rgb(rx, ry + 22, 13, buf, 0.68f, 0.76f, 0.82f, 0);
      r_text_rgb(rx, ry + 40, 12, r.desc, 0.52f, 0.74f, 0.66f, 0);
      if (recipe_ok(r)) {
        if (ui_button(rx + 168, ry + 2, 78, 34, "合成")) craft(i);
      } else {
        r_text_rgb(rx + 172, ry + 12, 13, "材料不足", 0.62f, 0.42f, 0.42f, 0);
      }
    }

    /* 底部按钮 */
    float by = py0 + ph - 58;
    if (ui_button(px0 + 24, by, 150, 40, "食用选中")) eat_selected();
    if (ui_button(px0 + pw - 174, by, 150, 40, "关闭 (I)")) set_state(ST_PLAY);
    r_text_rgb(px0 + pw / 2, py0 + ph - 32, 13,
               "砍树得木头/树苗/树枝 · 按 I 关闭",
               0.50f, 0.58f, 0.66f, 1);
  } else if (g.state == ST_MODS) {
    draw_panel_center("模组管理", 560, 430);
    float y = g.win_h / 2 - 160;
    if (g.mods.empty())
      r_text_rgb(g.win_w / 2, g.win_h / 2 - 40, 16,
                 "未发现模组。把 .dylib 放进 mods/ 目录即可。", 0.66f, 0.74f, 0.82f, 1);
    for (size_t i = 0; i < g.mods.size() && i < 6; i++) {
      auto &m = g.mods[i];
      snprintf(buf, sizeof(buf), "%s v%s — %s", m.fn_name(),
               m.fn_version ? m.fn_version() : "?", m.enabled ? "[启用]" : "[停用]");
      float sy = y + (float)i * 38;
      if (m.enabled)
        r_text_rgb(g.win_w / 2 - 240, sy, 15, buf, 0.62f, 0.90f, 0.96f, 0);
      else
        r_text_rgb(g.win_w / 2 - 240, sy, 15, buf, 0.52f, 0.55f, 0.60f, 0);
      if (ui_button(g.win_w / 2 + 160, sy - 4, 78, 30, m.enabled ? "停用" : "启用")) {
        m.enabled = !m.enabled;
        add_msg("模组 %s 已%s", m.fn_name(), m.enabled ? "启用" : "停用");
      }
    }
    if (g.mods.size() > 6) {
      snprintf(buf, sizeof(buf), "… 还有 %d 个模组未显示", (int)g.mods.size() - 6);
      r_text(g.win_w / 2 - 240, y + 6 * 38, 14, buf, 0.5f, 0);
    }
    if (ui_button(g.win_w / 2 - 180, g.win_h / 2 + 152, 170, 42, "重新扫描并载入"))
      reload_mods();
    if (ui_button(g.win_w / 2 + 10, g.win_h / 2 + 152, 170, 42, "关闭 (M)"))
      set_state(g.ret_state);
  } else if (g.state == ST_SAVES) {
    draw_panel_center("存档 / 读档", 720, 480);
    char meta[160];
    float left = g.win_w / 2 - 340;
    for (int s = 0; s < SAVE_SLOTS; s++) {
      float sy = g.win_h / 2 - 176 + s * 76;
      int ex = slot_exists(s);
      if (s == 0) snprintf(buf, sizeof(buf), "自动存档");
      else snprintf(buf, sizeof(buf), "槽位 %d", s);
      r_text_rgb(left, sy, 18, buf, ex ? 0.94f : 0.52f, ex ? 0.96f : 0.56f,
                 ex ? 0.99f : 0.62f, 0);
      slot_meta(s, meta, sizeof(meta));
      r_text_rgb(left, sy + 26, 14, meta, 0.62f, 0.72f, 0.80f, 0);
      if (s != 0) {
        if (ui_button(g.win_w / 2 + 70, sy - 2, 80, 40, "保存")) save_slot(s);
      }
      if (ex && ui_button(g.win_w / 2 + 160, sy - 2, 80, 40, "读取")) {
        load_slot(s);
        g.started = 1;
        key_clear();
        set_state(ST_PLAY);
        return;
      }
      if (ex) {
        int confirm = (g.del_slot == s && g.del_t > 0);
        if (ui_button(g.win_w / 2 + 250, sy - 2, 80, 40, confirm ? "确认" : "删除")) {
          if (confirm) {
            delete_slot(s);
            g.del_slot = -1;
            g.del_t = 0;
          } else {
            g.del_slot = s;
            g.del_t = 3.0;
            add_msg("再次点击「确认」删除该存档");
          }
        }
      } else {
        r_fill_rect_rgb(g.win_w / 2 + 250, sy - 2, 80, 40, 0.12f, 0.13f, 0.16f);
        r_text_rgb(g.win_w / 2 + 290, sy + 10, 18, "删除", 0.35f, 0.37f, 0.42f, 1);
      }
      ui_hline(left, sy + 58, 660, 0.16f);
    }
    if (ui_button(g.win_w / 2 - 75, g.win_h / 2 + 158, 150, 42, "关闭 (Esc)"))
      set_state(g.ret_state);
  } else if (g.state == ST_DEAD) {
    r_fill_rect_a(0, 0, (float)g.win_w, (float)g.win_h, 0.0f, 0.72f);
    ui_panel(g.win_w / 2 - 230, g.win_h / 2 - 160, 460, 320, nullptr);
    r_text_rgb(g.win_w / 2, g.win_h / 2 - 120, 46, "你死了", 0.96f, 0.34f, 0.36f, 1);
    r_text_rgb(g.win_w / 2, g.win_h / 2 - 58, 17, "世界依旧运转，而你只是这荒野的一页",
               0.72f, 0.80f, 0.86f, 1);
    float bx = g.win_w / 2 - 110;
    float by = g.win_h / 2 - 6;
    if (ui_button_hc(bx, by, 220, 48, "在出生点重生")) {
      g.px = 0; g.pz = 0;
      find_spawn();
      g.eye_y = terrain_h((float)g.px, (float)g.pz) + EYE_H;
      g.hp = 100; g.hunger = 100;
      set_state(ST_PLAY);
      add_msg("你重生了");
    }
    if (ui_button_hc(bx, by + 60, 220, 48, "回到标题")) {
      set_state(ST_TITLE);
    }
  }
}

/* ============================ 渲染主循环 ============================ */

/* 调试用：模型陈列室（--model-test），把所有 OBJ 并排渲染出来检查 */
static int g_gallery = 0;
static int g_gallery_frames = 0;

static void model_bbox(const Model *m, float *h_out, float *r_out) {
  *h_out = 1.0f; *r_out = 1.0f;
  if (m->v.empty()) return;
  float ymin = 1e9f, ymax = -1e9f, rmax = 0.001f;
  for (size_t i = 0; i + 2 < m->v.size(); i += 6) {
    float x = m->v[i], y = m->v[i + 1], z = m->v[i + 2];
    if (y < ymin) ymin = y;
    if (y > ymax) ymax = y;
    float r = sqrtf(x * x + z * z);
    if (r > rmax) rmax = r;
  }
  float h = ymax - ymin;
  *h_out = h > 0.01f ? h : 1.0f;
  *r_out = rmax;
}

static void draw_model_gallery(void) {
  static const char *names[MDL_COUNT] = {
    "狼", "鹿", "鸡", "妖", "树", "浆果", "树枝", "石头", "鱼"
  };
  r_set_bg(0.05f);
  r_begin_frame();

  UIInput in;
  memset(&in, 0, sizeof(in));
  in.mx = g.mx; in.my = g.my;
  ui_begin(g.win_w, g.win_h, &in);

  r3d_sky(0.04f, 0.30f);
  R3DCamera cam;
  cam.x = 0; cam.y = 3.0f; cam.z = 12.0f;
  cam.yaw = 0; cam.pitch = -0.13f; cam.fov = 55.0f;
  r3d_begin(&cam, (float)g.win_w / (float)(g.win_h ? g.win_h : 1));
  r3d_quad_xz(-12, -6, 12, 6, 0, 0.26f, 1);
  for (int i = 0; i < MDL_COUNT; i++) {
    if (!g_models[i].loaded) continue;
    float h, r;
    model_bbox(&g_models[i], &h, &r);
    mdl_draw(&g_models[i], -8.0f + (float)i * 2.0f, 0, 0, 0, 2.2f / h, 1.0f);
  }
  r3d_end();

  char buf[128];
  ui_panel(14, 14, 300, 36 + (float)MDL_COUNT * 26, "模型检查");
  for (int i = 0; i < MDL_COUNT; i++) {
    const Model *m = &g_models[i];
    snprintf(buf, sizeof(buf), "%s  %s  verts=%zu", names[i],
             m->loaded ? "OK" : "MISS", m->v.size() / 6);
    r_text_rgb(28, 52 + (float)i * 26, 16, buf,
               m->loaded ? 0.68f : 0.95f, m->loaded ? 0.92f : 0.35f,
               m->loaded ? 0.86f : 0.35f, 0);
  }

  r_end_frame();
  if (++g_gallery_frames == 8) {
    r_screenshot("shot_models.png");
    win_close();
  }
}

static void game_render(void) {
  if (!g.gl_inited) {
    r_init(0, 0, g.win_w, g.win_h, 1.0f);
    g.gl_inited = true;
  }

  if (g_gallery) { draw_model_gallery(); return; }

  double dl = day_light();
  r_set_bg((float)(0.02 + 0.07 * dl));
  r_begin_frame();

  UIInput in;
  memset(&in, 0, sizeof(in));
  in.mx = g.mx; in.my = g.my;
  in.lclick = g.clicks > 0 ? 1 : 0;

  if (g.state == ST_TITLE) {
    ui_begin(g.win_w, g.win_h, &in);
    draw_title();
  } else {
    /* 天空 + 3D 世界（白天蓝、夜晚深蓝） */
    float dlf = (float)dl;
    float st_r = 0.02f + 0.26f * dlf, st_g = 0.04f + 0.48f * dlf, st_b = 0.09f + 0.70f * dlf;
    float sh_r = 0.06f + 0.66f * dlf, sh_g = 0.07f + 0.76f * dlf, sh_b = 0.11f + 0.80f * dlf;
    r3d_sky_rgb(st_r, st_g, st_b, sh_r, sh_g, sh_b);

    R3DCamera cam;
    cam.x = (float)g.px;
    cam.y = (float)g.eye_y;
    cam.z = (float)g.pz;
    cam.yaw = (float)g.yaw;
    cam.pitch = (float)g.pitch;
    cam.fov = 70.0f;
    float aspect = (float)g.win_w / (float)(g.win_h > 0 ? g.win_h : 1);
    r3d_fog_rgb(sh_r, sh_g, sh_b, 30.0f, 80.0f);
    r3d_begin(&cam, aspect);
    draw_world3d();
    r3d_end();

    draw_hud();
    draw_crosshair();

    if (g.state != ST_PLAY) {
      ui_begin(g.win_w, g.win_h, &in);
      draw_overlays();
    }
  }

  /* 受击反馈：锐利白色边框（全局混合为预乘加法，不做全屏提亮） */
  if (g.hurt_flash > 0) {
    float a = (float)(g.hurt_flash / 0.25);
    if (a > 1.0f) a = 1.0f;
    r_outline_rect(0, 0, (float)g.win_w, (float)g.win_h, 0.95f, 2.0f + a * 5.0f);
  }

  r_end_frame();
  g.clicks = 0;

  /* ---- --render-test 自动截图脚本 ---- */
  if (dbg_mode) {
    dbg_frame++;
    if (dbg_frame == 4) {
      r_dump_glyph_stats(0x80CC);   /* 背 */
      r_dump_glyph_stats(0x5305);   /* 包 */
      r_dump_glyph_stats(0x679C);   /* 果 */
      r_dump_glyph_stats(0x9B7C);   /* 鱼 */
      r_dump_glyph_stats('A');
    } else if (dbg_frame == 8) {
      r_screenshot("shot_1_title.png");
    } else if (dbg_frame == 12) {
      g.mx = (int)(g.win_w / 2);
      g.my = (int)(g.win_h - 272 + 21);
      g.clicks = 1;
    } else if (dbg_frame == 13) {
      click_pass = (g.state == ST_PLAY) ? 1 : 0;
      printf("CLICK-TEST: %s\n", click_pass ? "PASS" : "FAIL");
    } else if (dbg_frame == 20) {
      save_slot(1);
    } else if (dbg_frame == 40) {
      printf("3D: eye=(%.1f,%.1f,%.1f) yaw=%.2f h0=%.2f biome=%s\n",
             g.px, g.eye_y, g.pz, g.yaw,
             terrain_h((float)g.px, (float)g.pz),
             biome_name((float)g.px, (float)g.pz));
      r_screenshot("shot_2_world.png");
    } else if (dbg_frame == 44) {
      /* 模拟窗口缩放：UI 与视口应跟随新尺寸重新排布 */
      g.win_w = 1100; g.win_h = 720;
      r_resize(g.win_w, g.win_h);
    } else if (dbg_frame == 46) {
      printf("RESIZE: win=%dx%d aspect=%.3f\n", g.win_w, g.win_h,
             (float)g.win_w / (float)g.win_h);
      r_screenshot("shot_8_small.png");
    } else if (dbg_frame == 48) {
      g.win_w = 1280; g.win_h = 800;
      r_resize(g.win_w, g.win_h);
    } else if (dbg_frame == 60) {
      g.hurt_flash = 0.25;
    } else if (dbg_frame == 61) {
      printf("FLASH frame: hurt_flash=%.3f corner=%.2f edgeL=%.2f\n",
             g.hurt_flash, r_pixel_gray(3, 3), r_pixel_gray(3, 400));
      r_screenshot("shot_3_hurt.png");
      g.inv[I_BERRY] = 5;
      g.inv[I_STONE] = 3;
    } else if (dbg_frame == 80) {
      g.state = ST_INV;
    } else if (dbg_frame == 90) {
      r_screenshot("shot_4_inv.png");
      g.state = ST_MODS;
    } else if (dbg_frame == 100) {
      r_screenshot("shot_5_mods.png");
      g.state = ST_SAVES;
    } else if (dbg_frame == 104) {
      r_screenshot("shot_6_saves.png");
      /* 点击「槽位 2」的保存按钮 */
      g.mx = (int)(g.win_w / 2 + 110);
      g.my = (int)(g.win_h / 2 - 24 + 18);
      g.clicks = 1;
    } else if (dbg_frame == 108) {
      printf("SAVE-SLOT2: %s\n", slot_exists(2) ? "PASS" : "FAIL");
      /* 点击「槽位 3」的保存按钮 */
      g.mx = (int)(g.win_w / 2 + 110);
      g.my = (int)(g.win_h / 2 + 52 + 18);
      g.clicks = 1;
    } else if (dbg_frame == 112) {
      printf("SAVE-SLOT3: %s\n", slot_exists(3) ? "PASS" : "FAIL");
      /* 点击「槽位 3」的删除按钮（第一次 → 进入确认态） */
      g.mx = (int)(g.win_w / 2 + 290);
      g.my = (int)(g.win_h / 2 + 52 + 18);
      g.clicks = 1;
    } else if (dbg_frame == 116) {
      printf("DEL-ARM: %s\n", (g.del_slot == 3 && g.del_t > 0) ? "PASS" : "FAIL");
      g.clicks = 1;   /* 第二次点击 → 确认删除 */
    } else if (dbg_frame == 120) {
      printf("DEL-SLOT3: %s\n", slot_exists(3) ? "FAIL" : "PASS");
      load_slot(1);
      printf("LOAD-SLOT: t=%.1f hp=%.0f inv=%zu\n", g.t, g.hp, g.inv.size());
      g.state = ST_DEAD;
    } else if (dbg_frame == 128) {
      r_screenshot("shot_7_dead.png");
      win_close();
    }
  }
}

/* ============================ 存档 ============================ */

static void slot_path(int slot, char *buf, size_t n) {
  if (slot <= 0) snprintf(buf, n, "word_auto.save");
  else snprintf(buf, n, "word_%d.save", slot);
}

static int slot_exists(int slot) {
  char p[64];
  slot_path(slot, p, sizeof(p));
  FILE *f = fopen(p, "r");
  if (!f) return 0;
  fclose(f);
  return 1;
}

/* 读取存档摘要；空槽返回 0 */
static int slot_meta(int slot, char *out, size_t n) {
  char p[64];
  slot_path(slot, p, sizeof(p));
  FILE *f = fopen(p, "r");
  if (!f) { snprintf(out, n, "空槽位"); return 0; }
  unsigned seed = 0;
  double t = 0, px = 0, pz = 0, yaw = 0, pitch = 0, hp = 100, hu = 100;
  int ok = fscanf(f, "%u %lf %lf %lf %lf %lf %lf %lf",
                  &seed, &t, &px, &pz, &yaw, &pitch, &hp, &hu) == 8;
  fclose(f);
  if (!ok) { snprintf(out, n, "存档损坏"); return 0; }
  int day = (int)(t / DAY_LEN) + 1;
  snprintf(out, n, "生命 %.0f · 饱食 %.0f · 第 %d 天 · (%.0f, %.0f)",
           hp, hu, day, px, pz);
  return 1;
}

/* 最近改动过的存档槽（没有存档返回 -1） */
static int latest_slot(void) {
  int best = -1;
  time_t best_t = 0;
  for (int s = 0; s < SAVE_SLOTS; s++) {
    char p[64];
    slot_path(s, p, sizeof(p));
    struct stat st;
    if (stat(p, &st) != 0) continue;
    if (best < 0 || st.st_mtime > best_t) { best = s; best_t = st.st_mtime; }
  }
  return best;
}

static void delete_slot(int slot) {
  char p[64];
  slot_path(slot, p, sizeof(p));
  if (remove(p) == 0) {
    if (slot == 0) add_msg("已删除自动存档");
    else add_msg("已删除槽位 %d", slot);
  } else {
    add_msg("删除失败（槽位为空？）");
  }
}

static void save_slot(int slot) {
  char p[64];
  slot_path(slot, p, sizeof(p));
  FILE *f = fopen(p, "w");
  if (!f) { add_msg("存档失败"); return; }
  fprintf(f, "%u %.3f %.5f %.5f %.5f %.5f %.2f %.2f\n",
          g.seed, g.t, g.px, g.pz, g.yaw, g.pitch, g.hp, g.hunger);
  fprintf(f, "%d\n", (int)g.inv.size());
  for (auto &kv : g.inv) fprintf(f, "%d %d\n", kv.first, kv.second);
  fprintf(f, "%d\n", (int)g.overrides.size());
  for (auto &kv : g.overrides) fprintf(f, "%lld %d\n", kv.first, kv.second);
  fprintf(f, "%d\n", (int)g.tree_hits.size());
  for (auto &kv : g.tree_hits) fprintf(f, "%lld %d\n", kv.first, kv.second);
  fclose(f);
  if (slot == 0) add_msg("已自动存档");
  else add_msg("已保存到槽位 %d", slot);
}

static void load_slot(int slot) {
  char p[64];
  slot_path(slot, p, sizeof(p));
  FILE *f = fopen(p, "r");
  if (!f) { add_msg("该槽位为空"); return; }
  unsigned seed = 0;
  double t = 0, px = 0, pz = 0, yaw = 0, pitch = 0, hp = 100, hu = 100;
  if (fscanf(f, "%u %lf %lf %lf %lf %lf %lf %lf",
             &seed, &t, &px, &pz, &yaw, &pitch, &hp, &hu) != 8) {
    fclose(f);
    add_msg("存档损坏");
    return;
  }
  g.seed = seed; g.t = t; g.px = px; g.pz = pz;
  g.yaw = yaw; g.pitch = pitch; g.hp = hp; g.hunger = hu;
  g.eye_y = terrain_h((float)g.px, (float)g.pz) + EYE_H;
  g.auto_t = 0;
  int n = 0;
  if (fscanf(f, "%d", &n) == 1) {
    g.inv.clear();
    for (int i = 0; i < n; i++) {
      int k, v;
      if (fscanf(f, "%d %d", &k, &v) == 2) g.inv[k] = v;
    }
  }
  if (fscanf(f, "%d", &n) == 1) {
    g.overrides.clear();
    for (int i = 0; i < n; i++) {
      long long k; int v;
      if (fscanf(f, "%lld %d", &k, &v) == 2) g.overrides[k] = v;
    }
  }
  /* 旧存档没有树木段，读不到就保持空表 */
  if (fscanf(f, "%d", &n) == 1) {
    g.tree_hits.clear();
    for (int i = 0; i < n; i++) {
      long long k; int v;
      if (fscanf(f, "%lld %d", &k, &v) == 2) g.tree_hits[k] = v;
    }
  }
  fclose(f);
  if (slot == 0) add_msg("已读取自动存档");
  else add_msg("已读取槽位 %d", slot);
}

/* 默认使用自动槽（自测、退出、返回标题时调用） */
static void save_game(void) { save_slot(0); }

/* ============================ main ============================ */

static WinCallbacks wcb;

static void cb_render(void) { game_render(); }
static void cb_frame(double dt) { game_tick(dt); }
static void cb_key(int key, int is_down) { game_input_key(key, is_down); }

static void cb_mouse(int x, int y, int btn, int is_down) {
  if (dbg_mode) return;   /* 自动测试时忽略真实鼠标，避免覆盖脚本坐标 */
  g.mx = x; g.my = y;
  if (btn == 0) {
    if (is_down) {
      g.clicks++;
      if (g.captured && g.state == ST_PLAY) do_attack();
    }
  } else if (btn == 1 && is_down && g.state == ST_PLAY) {
    /* 右键：把准星指向的实体交给模组（例如右键编辑 Python 代码） */
    int t = ent_under_crosshair(5.0);
    double ex = 0, ez = 0;
    if (t >= 0) { ex = g.ents[t].x; ez = g.ents[t].z; }
    mods_mouse(btn, is_down, t, ex, ez);
  }
}

static void cb_move(int x, int y) {
  if (dbg_mode) return;
  g.mx = x; g.my = y;
}

static void cb_mouse_delta(double dx, double dy) {
  if (dbg_mode) return;
  if (!g.captured || g.state != ST_PLAY) return;
  g.yaw += dx * 0.0026;
  g.pitch -= dy * 0.0026;   /* 鼠标向上 -> 抬头（系统 deltaY 向下为正，故取负） */
  if (g.pitch > 1.45) g.pitch = 1.45;
  if (g.pitch < -1.45) g.pitch = -1.45;
}

static void cb_resize(int w, int h) {
  g.win_w = w; g.win_h = h;
  if (g.gl_inited) r_resize(w, h);
}

static void cb_scroll(double dy) { (void)dy; }

static void cb_focus(int focused) {
  if (!focused && g.state == ST_PLAY) {
    g.pause_from_focus = 1;
    set_state(ST_PAUSE);
  } else if (focused && g.state == ST_PAUSE && g.pause_from_focus) {
    /* 例如右键编辑脚本会切到编辑器，回到游戏窗口时自动继续 */
    g.pause_from_focus = 0;
    set_state(ST_PLAY);
  }
}

/* 无窗口自测 */
static int selftest(void) {
  g.seed = 12345;
  g.win_w = 1280; g.win_h = 800;
  g.state = ST_PLAY;
  g.hp = 100; g.hunger = 100; g.t = 0;
  g.yaw = 0; g.pitch = 0;
  find_spawn();
  g.eye_y = terrain_h((float)g.px, (float)g.pz) + EYE_H;
  srand(12345);
  seed_scatter();
  load_mods();
  int mods_n = (int)g.mods.size();
  g.key['d'] = 1;
  for (int i = 0; i < 240; i++) {
    game_tick(1.0 / 60.0);
    if (i == 60) mods_key('z');   /* 示例模组法术 */
    if (i == 120) mods_key('m');
    if (i == 180) save_game();
  }
  int ents = 0;
  for (auto &e : g.ents) if (e.alive) ents++;
  size_t items0 = g.items.size();
  /* 掉落物刷新自测：清空物品，7 秒后附近应重新出现食物 */
  g.items.clear();
  g.item_t = 0;
  for (int i = 0; i < 60 * 7; i++) game_tick(1.0 / 60.0);
  int food = 0;
  for (auto &it : g.items)
    if (item_def(it.kind)->heal > 0 && hypot(it.x - g.px, it.z - g.pz) < 28.0)
      food++;
  printf("SELFTEST OK: mods=%d items=%zu ents=%d px=%.2f pz=%.2f hp=%.1f h=%.2f eye=%.2f\n",
         mods_n, items0, ents, g.px, g.pz, g.hp,
         terrain_h((float)g.px, (float)g.pz), g.eye_y);
  printf("respawn: food_near=%d items=%zu\n", food, g.items.size());
  printf("terrain: origin_h=%.2f water=%d biome=%s\n",
         terrain_h(0, 0), terrain_h(0, 0) < WATER_Y,
         biome_name((float)g.px, (float)g.pz));

  /* 砍树自测：找一棵树，站到它旁边朝它砍 3 下 */
  double tx = 0, tz = 0;
  int found = 0;
  int cx = (int)floor(g.px / CELL), cz = (int)floor(g.pz / CELL);
  for (int r = 0; r <= 12 && !found; r++) {
    for (int dz = -r; dz <= r && !found; dz++) {
      for (int dx = -r; dx <= r && !found; dx++) {
        if (tree_in_cell(cx + dx, cz + dz, &tx, &tz, nullptr, nullptr)) found = 1;
      }
    }
  }
  int chop_ok = 0;
  if (found) {
    g.px = tx - 2.0;
    g.pz = tz;
    g.yaw = atan2(tx - g.px, -(tz - g.pz));
    int w0 = 0, s0 = 0, t0 = 0;
    for (auto &it : g.items) {
      if (it.kind == I_WOOD) w0++;
      if (it.kind == I_SAPLING) s0++;
      if (it.kind == I_STICK) t0++;
    }
    for (int i = 0; i < 3; i++) { g.atk_cd = 0; chop_tree(); }
    int w1 = 0, s1 = 0, t1 = 0;
    for (auto &it : g.items) {
      if (it.kind == I_WOOD) w1++;
      if (it.kind == I_SAPLING) s1++;
      if (it.kind == I_STICK) t1++;
    }
    chop_ok = (w1 - w0 == 3 && s1 - s0 == 1 && t1 - t0 == 3);
    printf("CHOP-TEST: %s (wood+%d sapling+%d stick+%d)\n",
           chop_ok ? "PASS" : "FAIL", w1 - w0, s1 - s0, t1 - t0);
  } else {
    printf("CHOP-TEST: FAIL (找不到树)\n");
  }

  /* 合成自测：2 木头 + 1 树枝 → 木剑 */
  int sword0 = g.inv[I_WOOD_SWORD];
  g.inv[I_WOOD] = 2;
  g.inv[I_STICK] = 1;
  craft(0);
  printf("CRAFT-TEST: %s (wood=%d stick=%d sword=%d)\n",
         g.inv[I_WOOD_SWORD] - sword0 == 1 ? "PASS" : "FAIL",
         g.inv[I_WOOD], g.inv[I_STICK], g.inv[I_WOOD_SWORD]);
  return 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "--selftest") == 0) return selftest();
  if (argc > 1 && strcmp(argv[1], "--model-test") == 0) { g_gallery = 1; dbg_mode = 1; }
  if (argc > 1 && strcmp(argv[1], "--render-test") == 0) dbg_mode = 1;

  srand((unsigned)time(nullptr));
  if (dbg_mode) {
    /* 找一个出生点在海平面以上的种子，保证截图有地形 */
    g.seed = 20241001;
    for (unsigned s = 20241001; s < 20241001 + 4000; s++) {
      g.seed = s;
      if (terrain_h(0, 0) > WATER_Y + 0.4f) break;
    }
  } else {
    g.seed = (unsigned)time(nullptr);
  }
  find_spawn();
  g.eye_y = terrain_h((float)g.px, (float)g.pz) + EYE_H;
  g.hp = 100; g.hunger = 100;
  g.t = 0; g.yaw = 0; g.pitch = -0.04;
  g.win_w = 1280; g.win_h = 800;
  g.state = ST_TITLE;
  g.sel_slot = 0;
  seed_scatter();
  load_mods();
  load_models();
  add_msg("欢迎来到 word");

  memset(&wcb, 0, sizeof(wcb));
  wcb.on_render     = cb_render;
  wcb.on_frame      = cb_frame;
  wcb.on_key        = cb_key;
  wcb.on_mouse      = cb_mouse;
  wcb.on_move       = cb_move;
  wcb.on_mouse_delta = cb_mouse_delta;
  wcb.on_resize     = cb_resize;
  wcb.on_scroll     = cb_scroll;
  wcb.on_focus      = cb_focus;

  if (!win_open(1280, 800, "word 1.0.1 — 3D 开放世界", &wcb)) {
    printf("无法打开窗口。\n");
    return 1;
  }
  audio_init();
  win_run();
  if (g.started) save_game();
  audio_shutdown();
  win_capture_cursor(0);
  return 0;
}
