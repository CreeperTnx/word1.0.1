/* =============================================================
 * model.hpp — 极简 OBJ 模型加载与绘制
 * 只在启动时加载 assets/models 下的 OBJ，顶点按“位置3+法线3”存放，
 * 按材质分批次绘制（每个材质一组 RGB 颜色）。
 * ============================================================= */
#pragma once

#include <vector>

struct ModelBatch {
  float r, g, b; /* 该批次的基础颜色 */
  int   start;   /* 起始顶点序号 */
  int   count;   /* 顶点数（三角形列表） */
};

struct Model {
  std::vector<float> v;       /* 每顶点 6 float: x,y,z,nx,ny,nz */
  std::vector<ModelBatch> b;
  float tint[3];              /* 整体色调（加载后按生物/物品设置） */
  int loaded;
};

/* 加载 OBJ；成功返回 1（缺失文件返回 0，游戏会自动回退到程序化几何体） */
int  mdl_load(const char *path, Model *m);
void mdl_free(Model *m);

/* 在世界坐标 (x,y,z) 处以 yaw 旋转、scale 缩放绘制；bright 为昼夜亮度 */
void mdl_draw(const Model *m, float x, float y, float z, float yaw, float scale, float bright);
