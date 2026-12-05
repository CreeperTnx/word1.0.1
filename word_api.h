/* =============================================================
 * word — 模组 API 头文件（C ABI，C 与 C++ 模组通用）
 *
 * mods/ 目录下的动态库（.dylib / .so）会被游戏自动加载。
 * 模组必须导出的函数（均为可选，extern "C"）：
 *   const char* mod_name(void);            // 模组名（必须有）
 *   const char* mod_version(void);         // 版本号
 *   int         mod_init(const WordAPI*);  // 装载时调用，返回 0 表示成功
 *   void        mod_tick(const WordAPI*, double dt);   // 每帧调用
 *   int         mod_key(const WordAPI*, int key);      // 按键事件；返回 1 表示已处理
 *   int         mod_mouse(const WordAPI*, int button, int down, int target,
 *                         double x, double z);        // 鼠标事件；target 为瞄准的实体下标
 *
 * 导出宏：见本文件底部 WAPI_EXPORT
 * ============================================================= */
#ifndef WORD_API_H
#define WORD_API_H

#ifdef __cplusplus
extern "C" {
#endif

#define WORD_API_VERSION 2

/* ---- 特殊按键码（普通可打印字符直接用 ASCII） ---- */
#define VK_UP    1001
#define VK_DOWN  1002
#define VK_LEFT  1003
#define VK_RIGHT 1004
#define VK_ESC   27
#define VK_SPACE 32
#define VK_ENTER 13
#define VK_TAB   9

/* ---- 提供给模组的游戏接口（函数指针表） ---- */
typedef struct WordAPI {
  int api_version;

  /* 注册一个新的物品类型，返回物品 id（>0 成功）。heal/satiety 为食用效果 */
  int (*register_item)(const char *name, int heal, int satiety);

  /* 注册一个新的生物种类，返回生物 id。敌对生物会在夜间主动攻击玩家 */
  int (*register_creature)(const char *name, int hp, int hostile);

  /* 在地面生成一个物品 / 一只生物 */
  void (*drop_item)(int item_id, double x, double y);
  void (*spawn_creature)(int creature_id, double x, double y);

  /* 在消息栏输出一行文字 */
  void (*log_msg)(const char *text);

  /* 查询玩家当前位置 */
  void (*get_player)(double *x, double *y);

  /* 查询玩家视角朝向（yaw 左右、pitch 上下，单位弧度；可为 NULL） */
  void (*get_view)(double *yaw, double *pitch);

  /* 游戏内时间（秒，0 为白昼开始，昼夜循环 120 秒） */
  double (*now_time)(void);

  /* 修改指定格子为特殊地块。tile: 0=深水 1=浅水 2=沙滩 3=草地 4=森林
   * 5=高山 6=雪地 7=岩石地面。传入 -1 恢复为程序生成的地形 */
  void (*set_tile)(int x, int y, int tile);

  /* 世界随机种子（只读，模组可用于生成确定性内容） */
  unsigned (*world_seed)(void);

  /* ---- 实体操作（v2） ---- */

  /* 生成实体并返回其下标（失败返回 -1） */
  int  (*entity_spawn)(int kind, double x, double z);
  int  (*entity_count)(void);
  /* 读取实体信息；返回 1 成功，0 表示下标无效 */
  int  (*entity_get)(int idx, int *kind, double *x, double *z,
                     double *hp, double *maxhp, int *alive);
  /* 直接把实体移动到指定水平坐标 */
  void (*entity_move)(int idx, double x, double z);
  /* 击杀实体（与玩家击杀一致，会掉落树枝） */
  void (*entity_kill)(int idx);
  /* 返回半径内最近的敌对实体下标，没有则 -1 */
  int  (*entity_nearest_hostile)(double x, double z, double radius);
  /* 该实体是否为敌对生物 */
  int  (*entity_is_hostile)(int idx);
  /* 把指定位置半径内的掉落物收进玩家背包，返回收走的数量 */
  int  (*entity_pickup)(double x, double z, double radius);
  /* 掉落物列表（用于脚本判断附近有什么） */
  int  (*item_count)(void);
  int  (*item_get)(int idx, int *kind, double *x, double *z);
  /* 设置某类生物的行动模式：0=冻结（不动不攻击） 1=默认 2=只游荡 */
  void (*creature_set_ai)(int kind, int mode);
  /* 用系统默认程序打开文件（例如脚本编辑器） */
  void (*open_file)(const char *path);

  /* 模组内部私有数据指针，游戏不读写 */
  void *reserved;
} WordAPI;

/* ---- 平台导出宏 ---- */
#if defined(_WIN32)
  #define WAPI_EXPORT __declspec(dllexport)
#else
  #define WAPI_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
}
#endif

#endif /* WORD_API_H */