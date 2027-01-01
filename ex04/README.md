# ex04 — EGL platform 抽象与 context/surface 管理

> 打通了什么：Mesa 为什么需要 platform 抽象层，以及 `eglMakeCurrent` 之后「当前 context」存在哪。

## 关键机制

- **为什么有 platform 抽象**：隔离 Wayland / X11 / GBM / surfaceless 等窗口协议与驱动初始化，支持同一进程内多平台共存。
- **`eglGetDisplay()` 如何选 platform**：`eglGetPlatformDisplay*` 显式指定优先；否则 `_eglGetNativePlatform()` 先看 `EGL_PLATFORM` / `EGL_DISPLAY` 环境变量，再走 native 句柄探测。
- **当前 context 存在哪**：TLS（Per-Thread Storage）。每线程持有当前 context 指针与分发表指针 `_mesa_glapi_tls_Dispatch`；因此工作线程各自绑定，不会串用主线程的后端。

## 对应 Mesa 真实源码

- `src/egl/main/eglapi.c` — `eglGetDisplay` / `eglMakeCurrent`
- `src/egl/main/egldisplay.c` — platform 探测
- `src/egl/main/eglcurrent.c` / `eglcurrent.h` — 线程当前状态
- `src/egl/main/eglcontext.c` — context 对象
- `src/egl/drivers/dri2/egl_dri2.c` — DRI2 驱动表

## 卡点与解决

最初默写不出 ch04，是因为混淆了「EGL API 调用序列」（上层视角）与「Mesa 内部实现层」（platform 抽象 + 线程当前状态）这两层；按「为什么需要 platform → `eglGetDisplay` 怎么选 → 当前 context 存哪」三问重读后补上。

## 面试可讲点

用「上层只看到 `eglGetDisplay`，Mesa 内部要先选 platform 再选 driver」解释清 API 与实现层的距离；用 TLS 解释多线程 GL 上下文隔离。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H1 | 扩展名必须按词边界匹配，裸 `strstr` 会把 `GL_ARB_foobar` 误判成 `GL_ARB_foo`。 |
| H2 | 删 `glFinish()` 后 GL 调用只是入队/提交，未等执行完成就读回会拿到旧像素——引出隐式同步与 ch12 fence。 |
| H3 | `glClearColor` 是 context 状态，不随对象共享；EGL 共享 buffer/texture 等对象，不共享状态。 |

> 进度已同步。

> 进度已同步。
