/* =============================================================
 * mac_window.m — Cocoa + OpenGL 窗口实现（Objective-C，启用 ARC）
 * 编译进游戏（不用单独动态库）。所有回调转发给 C++ 游戏逻辑。
 * ============================================================= */
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#import <QuartzCore/QuartzCore.h>
#import <CoreGraphics/CoreGraphics.h>
#include "mac_window.h"
#include "word_api.h"

static WinCallbacks g_cb;
static NSWindow *g_win = nil;
static NSTimer *g_timer = nil;
static double g_last_time = 0;
static BOOL g_running = NO;
static BOOL g_capture = NO;   /* 第一人称光标捕获状态 */

/* ------------------------------------------------ GL 视图 ---- */
@interface GLView : NSOpenGLView
@end

@implementation GLView {
  CFTimeInterval _last;
}

- (BOOL)isFlipped { return YES; } /* y 轴向下，与游戏坐标一致 */

- (instancetype)initWithFrame:(NSRect)frame {
  NSOpenGLPixelFormatAttribute attrs[] = {
    NSOpenGLPFADoubleBuffer,
    NSOpenGLPFAColorSize, 24,
    NSOpenGLPFAAlphaSize, 8,
    NSOpenGLPFADepthSize, 24,   /* 3D 需要深度缓冲 */
    NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersionLegacy, /* 传统管线，支持 glBegin */
    0
  };
  NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
  if (!pf) { NSLog(@"[word] 创建 OpenGL 像素格式失败"); return nil; }
  self = [super initWithFrame:frame pixelFormat:pf];
  if (self) {
    /* 用逻辑像素分辨率渲染：与游戏 UI 坐标直接对齐 */
    self.wantsBestResolutionOpenGLSurface = NO;
    _last = CACurrentMediaTime();
  }
  return self;
}

- (BOOL)acceptsFirstResponder { return YES; }

- (void)drawRect:(NSRect)dirty {
  [[self openGLContext] makeCurrentContext];
  if (g_cb.on_render) g_cb.on_render();
  [[self openGLContext] flushBuffer];
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  for (NSTrackingArea *a in self.trackingAreas) [self removeTrackingArea:a];
  NSTrackingArea *ta = [[NSTrackingArea alloc]
      initWithRect:self.bounds
      options:(NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect)
      owner:self userInfo:nil];
  [self addTrackingArea:ta];
}

/* 把 keyCode 翻译成游戏键码 */
- (int)translateKey:(NSEvent *)ev {
  switch (ev.keyCode) {
    case 123: return VK_LEFT;
    case 124: return VK_RIGHT;
    case 125: return VK_DOWN;
    case 126: return VK_UP;
    case 53:  return VK_ESC;
    case 36:  return VK_ENTER;
    case 48:  return VK_TAB;
    case 51:  return 8;     /* delete */
    case 49:  return VK_SPACE;
    default: break;
  }
  NSString *s = ev.charactersIgnoringModifiers;
  if (s.length > 0) {
    unichar c = [s characterAtIndex:0];
    if (c < 0x80) return (int)c;   /* ASCII，字母在按住 Shift 时为对应大写 */
  }
  return 0;
}

- (void)keyDown:(NSEvent *)ev { if (g_cb.on_key) g_cb.on_key([self translateKey:ev], 1); }
- (void)keyUp:(NSEvent *)ev  { if (g_cb.on_key) g_cb.on_key([self translateKey:ev], 0); }

- (NSPoint)toGamePoint:(NSEvent *)ev {
  /* 视图已 isFlipped（左上为原点、y 向下），convertPoint 得到的
   * 坐标直接就是游戏坐标，禁止再次翻转（否则 Y 轴镜像，按钮点不中） */
  return [self convertPoint:ev.locationInWindow fromView:nil];
}

- (void)mouseDown:(NSEvent *)ev {
  NSPoint p = [self toGamePoint:ev];
  if (g_cb.on_mouse) g_cb.on_mouse((int)p.x, (int)p.y, 0, 1);
}
- (void)mouseUp:(NSEvent *)ev {
  NSPoint p = [self toGamePoint:ev];
  if (g_cb.on_mouse) g_cb.on_mouse((int)p.x, (int)p.y, 0, 0);
}
- (void)rightMouseDown:(NSEvent *)ev {
  NSPoint p = [self toGamePoint:ev];
  if (g_cb.on_mouse) g_cb.on_mouse((int)p.x, (int)p.y, 1, 1);
}
- (void)mouseMoved:(NSEvent *)ev {
  if (g_capture) {
    if (g_cb.on_mouse_delta) g_cb.on_mouse_delta(ev.deltaX, ev.deltaY);
    return;
  }
  NSPoint p = [self toGamePoint:ev];
  if (g_cb.on_move) g_cb.on_move((int)p.x, (int)p.y);
}
- (void)mouseDragged:(NSEvent *)ev {
  if (g_capture) {
    if (g_cb.on_mouse_delta) g_cb.on_mouse_delta(ev.deltaX, ev.deltaY);
    return;
  }
  NSPoint p = [self toGamePoint:ev];
  if (g_cb.on_move) g_cb.on_move((int)p.x, (int)p.y);
}
- (void)scrollWheel:(NSEvent *)ev {
  if (g_cb.on_scroll) g_cb.on_scroll(ev.scrollingDeltaY);
}
@end

/* ------------------------------------------------ 应用委托 ---- */
@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end
@implementation AppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return YES; }
- (void)applicationWillTerminate:(NSNotification *)n {
  win_capture_cursor(0);
  g_running = NO;
}
- (void)windowDidResignKey:(NSNotification *)n {
  if (g_capture) win_capture_cursor(0);
  if (g_cb.on_focus) g_cb.on_focus(0);
}
- (void)windowDidBecomeKey:(NSNotification *)n {
  if (g_cb.on_focus) g_cb.on_focus(1);
}
- (void)windowDidResize:(NSNotification *)n {
  /* 跟随窗口尺寸变化，通知游戏重新设置视口与逻辑坐标 */
  NSRect b = g_win.contentView.bounds;
  if (g_cb.on_resize) g_cb.on_resize((int)(b.size.width + 0.5), (int)(b.size.height + 0.5));
}
- (void)windowDidEndLiveResize:(NSNotification *)n {
  [self windowDidResize:n];
}
@end

/* ------------------------------------------------ 帧驱动 ---- */
static void frame_tick(NSTimer *t) {
  (void)t;
  double now = CACurrentMediaTime();
  double dt = g_last_time > 0 ? (now - g_last_time) : 0.016;
  g_last_time = now;
  if (dt > 0.1) dt = 0.1;
  if (g_cb.on_frame) g_cb.on_frame(dt);
}

/* ------------------------------------------------ C 接口 ---- */

/* 第一人称光标捕获：隐藏光标、断开系统光标与鼠标的联动，
 * 之后鼠标移动只产生相对位移（NSEvent.deltaX/deltaY） */
void win_capture_cursor(int capture) {
  BOOL want = capture ? YES : NO;
  if (want == g_capture) return;
  g_capture = want;
  if (g_capture) {
    CGDisplayHideCursor(kCGDirectMainDisplay);
    CGAssociateMouseAndMouseCursorPosition(false);
  } else {
    CGAssociateMouseAndMouseCursorPosition(true);
    CGDisplayShowCursor(kCGDirectMainDisplay);
  }
}

int win_open(int w, int h, const char *title, const WinCallbacks *cb) {
  g_cb = *cb;
  NSApplication *app = [NSApplication sharedApplication];
  [app setActivationPolicy:NSApplicationActivationPolicyRegular];

  AppDelegate *delegate = [[AppDelegate alloc] init];
  app.delegate = delegate;

  /* 初始尺寸不超过屏幕可用区域，避免窗口被系统裁剪导致坐标错位 */
  NSScreen *scr = [NSScreen mainScreen];
  if (scr) {
    NSRect vis = scr.visibleFrame;
    int maxw = (int)(vis.size.width - 40);
    int maxh = (int)(vis.size.height - 40);
    if (maxw > 0 && w > maxw) w = maxw;
    if (maxh > 0 && h > maxh) h = maxh;
  }
  if (w < 1000) w = 1000;
  if (h < 700) h = 700;

  NSRect rect = NSMakeRect(0, 0, w, h);
  NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                     NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
  g_win = [[NSWindow alloc] initWithContentRect:rect styleMask:style
                                        backing:NSBackingStoreBuffered defer:NO];
  g_win.title = [NSString stringWithUTF8String:title];
  g_win.delegate = delegate;
  g_win.contentMinSize = NSMakeSize(1000, 700);
  [g_win center];

  GLView *view = [[GLView alloc] initWithFrame:rect];
  if (!view) return 0;
  g_win.contentView = view;
  [g_win makeFirstResponder:view];
  g_win.acceptsMouseMovedEvents = YES;   /* 第一人称视角依赖鼠标相对位移 */
  [g_win makeKeyAndOrderFront:nil];
  [app activateIgnoringOtherApps:YES];

  g_last_time = CACurrentMediaTime();
  g_timer = [NSTimer timerWithTimeInterval:1.0 / 60.0 repeats:YES block:^(NSTimer *t) {
    frame_tick(t);
    [view setNeedsDisplay:YES];
  }];
  [[NSRunLoop mainRunLoop] addTimer:g_timer forMode:NSRunLoopCommonModes];

  if (g_cb.on_resize) {
    /* 用实际内容尺寸通知（系统可能对窗口做了约束/缩放） */
    NSRect b = g_win.contentView.bounds;
    g_cb.on_resize((int)(b.size.width + 0.5), (int)(b.size.height + 0.5));
  }
  g_running = YES;
  return 1;
}

void win_run(void) {
  if (g_running) [NSApp run];
}

void win_close(void) {
  win_capture_cursor(0);
  [g_win close];
}

void win_set_title(const char *t) {
  g_win.title = [NSString stringWithUTF8String:t];
}