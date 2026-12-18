/* =============================================================
 * render — OpenGL 2D 渲染层 + 运行时字体图集（CoreText 光栅化）
 * 无任何外部贴图资产：字形在启动时从系统字体（苹方）现场生成。
 * 坐标系：逻辑像素，左上为原点，y 向下。色彩只用灰阶。
 * ============================================================= */
#ifndef RENDER_HPP
#define RENDER_HPP

#ifdef __cplusplus
extern "C" {
#endif

void r_init(int fb_w, int fb_h, int logic_w, int logic_h, float scale);
void r_resize(int logic_w, int logic_h); /* 窗口逻辑尺寸变化 */
void r_begin_frame(void);          /* 清屏为背景灰 */
void r_set_bg(float gray);         /* 设置清屏背景色（供昼夜变化） */
void r_end_frame(void);            /* 交换缓冲由窗口层负责 */

/* 绘制纯色矩形（填充 / 描边 / 圆角 / 带透明度填充） */
void r_fill_rect(float x, float y, float w, float h, float gray);
void r_fill_rect_a(float x, float y, float w, float h, float gray, float alpha);
void r_fill_rect_rgb(float x, float y, float w, float h, float r, float g, float b);
void r_fill_rect_rgba(float x, float y, float w, float h, float r, float g, float b, float a);
void r_outline_rect(float x, float y, float w, float h, float gray, float lw);
void r_fill_round(float x, float y, float w, float h, float r, float gray);
void r_outline_round(float x, float y, float w, float h, float r, float gray, float lw);

/* 实心圆 / 线段 */
void r_fill_circle(float cx, float cy, float rad, float gray);
void r_line(float x1, float y1, float x2, float y2, float gray, float lw);
void r_line_rgb(float x1, float y1, float x2, float y2,
                float r, float g, float b, float lw);

/* 文字（UTF-8）。size 字号(逻辑像素)。返回占宽。centerX=1 水平居中于 x */
float r_text(float x, float y, float size_px, const char *utf8, float gray, int center_x);
float r_text_rgb(float x, float y, float size_px, const char *utf8,
                 float r, float g, float b, int center_x);
float r_text_width(float size_px, const char *utf8);

/* 图片占位：加载 PNG/JPG，返回图片 id（1 起），0 = 读取失败 */
int  r_image_load(const char *path);
void r_image_draw(int id, float x, float y, float w, float h);

/* ============================ 3D 渲染 ============================
 * 传统管线透视投影 + 程序化几何体（零模型资产）。
 * 世界坐标：x 向右、y 向上、z 向后；yaw=0 时朝 -z 看，pitch>0 抬头。
 * 所有 3D 函数内部做软件朗伯着色（固定方向光），只需给基础灰度。 */

typedef struct R3DCamera {
  float x, y, z;      /* 眼睛位置 */
  float yaw, pitch;   /* 弧度 */
  float fov;          /* 垂直视角（度），常用 70 */
} R3DCamera;

/* 天空渐变（在 r3d_begin 之前调用，覆盖整屏） */
void r3d_sky(float gray_top, float gray_horizon);
void r3d_sky_rgb(float tr, float tg, float tb, float hr, float hg, float hb);

/* 开始/结束 3D 帧：前者设置透视投影、相机、清深度、开深度测试；
 * 后者恢复 2D 正交投影（之后可继续用 openGUI 绘制 UI） */
void r3d_begin(const R3DCamera *cam, float aspect);
void r3d_end(void);

/* 雾（颜色一般取地平线灰，营造远景消散） */
void r3d_fog(float gray, float start, float end);
void r3d_fog_rgb(float r, float g, float b, float start, float end);

/* 地形单元格（四角高度不同，按坡度自动着色） */
void r3d_cell(float x0, float z0, float x1, float z1,
              float h00, float h10, float h11, float h01, float gray);
void r3d_cell_rgb(float x0, float z0, float x1, float z1,
                  float h00, float h10, float h11, float h01,
                  float r, float g, float b);

/* 水平面片（水面等，alpha 用预乘混合） */
void r3d_quad_xz(float x0, float z0, float x1, float z1, float y, float gray, float alpha);
void r3d_quad_xz_rgb(float x0, float z0, float x1, float z1, float y,
                     float r, float g, float b, float alpha);

/* 程序化几何体 */
void r3d_box(float cx, float cy, float cz, float sx, float sy, float sz, float gray);
void r3d_cyl(float cx, float base_y, float cz, float radius, float height, float gray, int seg);
void r3d_cone(float cx, float base_y, float cz, float radius, float height, float gray, int seg);
void r3d_sphere(float cx, float cy, float cz, float radius, float gray, int seg);

/* 面向相机的矩形（血条、标记等，alpha 用预乘混合） */
void r3d_billboard(float cx, float cy, float cz, float w, float h, float gray, float alpha);

/* 绘制一批带法线的顶点（每顶点 6 float：x,y,z,nx,ny,nz），用于 OBJ 模型 */
void r3d_verts(const float *data, int vert_count, float gray);
void r3d_verts_rgb(const float *data, int vert_count, float r, float g, float b);

/* 调试用：把当前帧保存为 PNG（--render-test 模式） */
void r_screenshot(const char *path);
/* 调试用：打印字形包围盒统计 */
void r_dump_glyph_stats(unsigned cp);
/* 调试用：读取像素灰度 */
float r_pixel_gray(int x, int y);

#ifdef __cplusplus
}
#endif

#endif /* RENDER_HPP */