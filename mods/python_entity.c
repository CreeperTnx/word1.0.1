/* =============================================================
 * python_entity.c — 「Python 实体」模组
 *
 * 玩法：
 *   · Shift+Q      在玩家身边生成一个 Python 实体
 *   · 右键实体      用系统默认编辑器打开它的 .py 脚本（改完保存即生效）
 *   · 脚本每 0.15 秒执行一次，可用指令：
 *       word.move(dx, dz)     移动
 *       word.kill(idx)        击杀怪物（留空击杀最近的）
 *       word.pickup(r)        搜取附近物品到玩家背包
 *       word.say(text)        在消息栏说话
 *
 * 实现：每个实体一个 python3 子进程。C 端每 0.15 秒往它的 stdin 写一行
 * JSON 状态；脚本 print 出来的命令行由 C 端读取并转成游戏动作。
 * ============================================================= */
#include "../word_api.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define PY_MAX_ENTS 4
#define PY_SCRIPT_DIR "mods/py_scripts"
#define PY_RUNNER "mods/py_entity_runner.py"

static const WordAPI *A = NULL;
static int g_kind = -1;

typedef struct {
  int   used;
  int   idx;          /* 游戏内实体下标 */
  char  script[256];
  pid_t pid;
  int   wfd;          /* 写入子进程 stdin */
  int   rfd;          /* 读取子进程 stdout */
  char  buf[8192];
  int   blen;
  double send_t;
  double wait_t;      /* 子进程重启等待（避免崩溃时疯狂重启） */
  double x, z;        /* 最近一次同步的坐标 */
} PyEnt;

static PyEnt g_e[PY_MAX_ENTS];

static const char *DEFAULT_SCRIPT =
"# Python 实体脚本：每 0.15 秒执行一次本文件的全部代码\n"
"# 可用接口（定义见 mods/word.py）：\n"
"#   word.pos()           实体坐标 (x, z)\n"
"#   word.player()        玩家坐标 (x, z)\n"
"#   word.state()         完整状态字典（含 hp / t）\n"
"#   word.hostiles(r)     半径内的敌对怪物 [(idx, x, z), ...]\n"
"#   word.items(r)        半径内的掉落物 [(id, x, z), ...]\n"
"#   word.move(dx, dz)    移动指令\n"
"#   word.kill(idx=None)  击杀指令（不传则击杀最近的怪）\n"
"#   word.pickup(r=2.5)   搜取物品指令（物品进玩家背包）\n"
"#   word.say(text)       在消息栏说话\n"
"import math, word\n"
"\n"
"t = word.state().get(\"t\", 0.0)\n"
"word.move(math.cos(t * 2.0) * 0.5, math.sin(t * 2.0) * 0.5)\n"
"word.pickup(2.5)\n"
"\n"
"# 想打怪就取消下面两行的注释：\n"
"# for e in word.hostiles(6.0):\n"
"#     word.kill(e[0])\n";

/* ------------------------------------------------- 工具 ---- */

static const char *python_path(void) {
  static const char *cands[] = {
    "/Library/Frameworks/Python.framework/Versions/3.15/bin/python3",
    "/Library/Frameworks/Python.framework/Versions/3.14/bin/python3",
    "/Library/Frameworks/Python.framework/Versions/3.13/bin/python3",
    "/opt/homebrew/bin/python3",
    "/usr/local/bin/python3",
    "/usr/bin/python3",
    NULL
  };
  for (int i = 0; cands[i]; i++)
    if (access(cands[i], X_OK) == 0) return cands[i];
  return "python3";
}

static void write_default_script(const char *path) {
  FILE *f = fopen(path, "r");
  if (f) { fclose(f); return; }
  f = fopen(path, "w");
  if (!f) return;
  fputs(DEFAULT_SCRIPT, f);
  fclose(f);
}

/* ------------------------------------------------- 子进程 ---- */

static void stop_proc(PyEnt *p) {
  if (p->pid > 0) {
    kill(p->pid, SIGTERM);
    waitpid(p->pid, NULL, 0);
  }
  if (p->wfd > 0) close(p->wfd);
  if (p->rfd > 0) close(p->rfd);
  p->pid = 0; p->wfd = 0; p->rfd = 0; p->blen = 0;
}

static int start_proc(PyEnt *p) {
  int in_pipe[2], out_pipe[2];
  if (pipe(in_pipe) != 0) return 0;
  if (pipe(out_pipe) != 0) { close(in_pipe[0]); close(in_pipe[1]); return 0; }

  pid_t pid = fork();
  if (pid == 0) {
    dup2(in_pipe[0], 0);
    dup2(out_pipe[1], 1);
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    execl(python_path(), "python3", "-u", PY_RUNNER, p->script, (char *)NULL);
    _exit(127);
  }
  close(in_pipe[0]);
  close(out_pipe[1]);
  if (pid < 0) { close(in_pipe[1]); close(out_pipe[0]); return 0; }

  p->pid = pid;
  p->wfd = in_pipe[1];
  p->rfd = out_pipe[0];
  p->blen = 0;
  p->send_t = 0;
  /* 读写都设为非阻塞：脚本卡住或管道写满时不会拖住游戏主循环 */
  fcntl(p->rfd, F_SETFL, fcntl(p->rfd, F_GETFL) | O_NONBLOCK);
  fcntl(p->wfd, F_SETFL, fcntl(p->wfd, F_GETFL) | O_NONBLOCK);
  return 1;
}

/* ------------------------------------------------- 状态同步 ---- */

static void send_state(PyEnt *p) {
  int kind = 0, alive = 0;
  double x = 0, z = 0, hp = 0, mhp = 1;
  if (!A->entity_get(p->idx, &kind, &x, &z, &hp, &mhp, &alive) || !alive) return;
  p->x = x; p->z = z;

  double px = 0, pz = 0;
  A->get_player(&px, &pz);

  char json[2048];
  int n = snprintf(json, sizeof(json),
                   "{\"x\":%.2f,\"z\":%.2f,\"hp\":%.1f,\"t\":%.2f,"
                   "\"player\":[%.2f,%.2f],\"hostiles\":[",
                   x, z, hp, A->now_time(), px, pz);
  int cnt = 0;
  int total = A->entity_count();
  for (int i = 0; i < total && cnt < 16; i++) {
    int k = 0, al = 0;
    double ex = 0, ez = 0, eh = 0, emh = 1;
    if (i == p->idx) continue;
    if (!A->entity_get(i, &k, &ex, &ez, &eh, &emh, &al) || !al) continue;
    if (!A->entity_is_hostile(i)) continue;
    n += snprintf(json + n, sizeof(json) - n, "%s[%d,%.2f,%.2f]",
                  cnt ? "," : "", i, ex, ez);
    cnt++;
  }
  n += snprintf(json + n, sizeof(json) - n, "],\"items\":[");
  cnt = 0;
  int inum = A->item_count();
  for (int i = 0; i < inum && cnt < 16; i++) {
    int ik = 0;
    double ix = 0, iz = 0;
    if (!A->item_get(i, &ik, &ix, &iz)) continue;
    n += snprintf(json + n, sizeof(json) - n, "%s[%d,%.2f,%.2f]",
                  cnt ? "," : "", ik, ix, iz);
    cnt++;
  }
  n += snprintf(json + n, sizeof(json) - n, "]}\n");
  (void)n;

  ssize_t w = write(p->wfd, json, strlen(json));
  (void)w;
}

/* ------------------------------------------------- 指令执行 ---- */

static void run_command(PyEnt *p, char *line) {
  switch (line[0]) {
    case 'M': {
      double dx = 0, dz = 0;
      if (sscanf(line + 1, "%lf %lf", &dx, &dz) == 2) {
        double nx = p->x + dx, nz = p->z + dz;
        A->entity_move(p->idx, nx, nz);
        p->x = nx; p->z = nz;
      }
      break;
    }
    case 'K': {
      int idx = -1;
      if (sscanf(line + 1, "%d", &idx) != 1) {
        idx = A->entity_nearest_hostile(p->x, p->z, 12.0);
      }
      if (idx >= 0 && idx != p->idx && A->entity_is_hostile(idx))
        A->entity_kill(idx);
      break;
    }
    case 'P': {
      double r = 2.5;
      sscanf(line + 1, "%lf", &r);
      A->entity_pickup(p->x, p->z, r);
      break;
    }
    case 'S': {
      char text[200];
      if (sscanf(line + 1, " %199[^\n]", text) == 1) A->log_msg(text);
      break;
    }
    case 'E': {
      char text[200];
      if (sscanf(line + 1, " %199[^\n]", text) == 1) {
        char out[240];
        snprintf(out, sizeof(out), "Python: %s", text);
        A->log_msg(out);
      }
      break;
    }
    default: break;
  }
}

static void poll_output(PyEnt *p) {
  char tmp[2048];
  for (;;) {
    ssize_t n = read(p->rfd, tmp, sizeof(tmp));
    if (n <= 0) break;
    if (p->blen + (int)n >= (int)sizeof(p->buf)) p->blen = 0;
    memcpy(p->buf + p->blen, tmp, (size_t)n);
    p->blen += (int)n;
  }
  int start = 0;
  for (int i = 0; i < p->blen; i++) {
    if (p->buf[i] != '\n') continue;
    p->buf[i] = 0;
    if (start < i) run_command(p, p->buf + start);
    start = i + 1;
  }
  if (start > 0) {
    memmove(p->buf, p->buf + start, (size_t)(p->blen - start));
    p->blen -= start;
  }
}

/* ------------------------------------------------- 生成 / 跟踪 ---- */

static void spawn_entity(void) {
  int slot = -1;
  for (int i = 0; i < PY_MAX_ENTS; i++)
    if (!g_e[i].used) { slot = i; break; }
  if (slot < 0) { A->log_msg("Python 实体已达上限（4 个）"); return; }

  double px = 0, pz = 0;
  A->get_player(&px, &pz);
  /* 生成在玩家正前方 2.2 米、略偏右，生成后立刻能看见 */
  double yaw = 0;
  if (A->get_view) A->get_view(&yaw, NULL);
  double fx = sin(yaw), fz = -cos(yaw);
  double rx = cos(yaw), rz = sin(yaw);
  double x = px + fx * 2.2 + rx * 0.8;
  double z = pz + fz * 2.2 + rz * 0.8;
  int idx = A->entity_spawn(g_kind, x, z);
  if (idx < 0) { A->log_msg("生成 Python 实体失败（实体数量已满）"); return; }

  PyEnt *p = &g_e[slot];
  memset(p, 0, sizeof(*p));
  p->used = 1;
  p->idx = idx;
  snprintf(p->script, sizeof(p->script), PY_SCRIPT_DIR "/entity_%d.py", slot + 1);
  write_default_script(p->script);
  start_proc(p);

  A->log_msg("已生成 Python 实体（Shift+Q 再生成，右键编辑代码）");
}

/* ------------------------------------------------- 模组接口 ---- */

static void on_tick(double dt) {
  for (int i = 0; i < PY_MAX_ENTS; i++) {
    PyEnt *p = &g_e[i];
    if (!p->used) continue;

    int kind = 0, alive = 0;
    if (!A->entity_get(p->idx, &kind, NULL, NULL, NULL, NULL, &alive) ||
        kind != g_kind || !alive) {
      stop_proc(p);
      p->used = 0;
      continue;
    }

    /* 子进程已退出（脚本语法错误 / python 缺失等）：回收 fd，稍后重试 */
    if (p->pid > 0 && waitpid(p->pid, NULL, WNOHANG) == p->pid) {
      if (p->wfd > 0) close(p->wfd);
      if (p->rfd > 0) close(p->rfd);
      p->pid = 0; p->wfd = 0; p->rfd = 0; p->blen = 0;
      p->wait_t = 2.0;
    }

    if (p->pid <= 0) {
      if (p->wait_t > 0) { p->wait_t -= dt; continue; }
      if (!start_proc(p)) { p->wait_t = 2.0; continue; }
    }

    p->send_t += dt;
    if (p->send_t >= 0.15) {
      p->send_t = 0;
      send_state(p);
    }
    poll_output(p);
  }
}

WAPI_EXPORT int mod_init(const WordAPI *api) {
  A = api;
  signal(SIGPIPE, SIG_IGN);
  mkdir(PY_SCRIPT_DIR, 0755);
  g_kind = api->register_creature("Python 实体", 9999, 0);
  api->creature_set_ai(g_kind, 0);   /* 冻结，只按脚本指令移动 */
  api->log_msg("模组 [Python 实体] 已就绪：Shift+Q 生成，右键编辑代码");
  return 0;
}

WAPI_EXPORT void mod_tick(const WordAPI *api, double dt) {
  if (api == NULL) return;
  on_tick(dt);
}

WAPI_EXPORT int mod_key(const WordAPI *api, int key) {
  (void)api;
  if (key == 'Q') {   /* Shift+Q：字母为大写 Q */
    spawn_entity();
    return 1;
  }
  return 0;
}

WAPI_EXPORT int mod_mouse(const WordAPI *api, int button, int down, int target,
                          double x, double z) {
  (void)api; (void)x; (void)z;
  if (button != 1 || !down || target < 0) return 0;
  int kind = 0, alive = 0;
  if (!A->entity_get(target, &kind, NULL, NULL, NULL, NULL, &alive) ||
      kind != g_kind || !alive) return 0;

  for (int i = 0; i < PY_MAX_ENTS; i++) {
    if (!g_e[i].used || g_e[i].idx != target) continue;
    A->open_file(g_e[i].script);
    char msg[300];
    snprintf(msg, sizeof(msg), "正在编辑：%s（保存后立即生效）", g_e[i].script);
    A->log_msg(msg);
    return 1;
  }
  return 0;
}

const char *mod_name(void) { return "Python 实体"; }
const char *mod_version(void) { return "1.0"; }
