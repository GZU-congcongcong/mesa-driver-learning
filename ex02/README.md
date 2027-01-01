# ex02 — hello-egl：display / context / surface 创建顺序

> 打通了什么：EGL 从 display 到 makeCurrent 的完整初始化链，以及无表面上下文与 config 选择的语义。

## 关键机制

- EGL 1.4 以前语义上需要默认帧缓冲载体才能绑定上下文；**无表面绑定**依赖 `EGL_KHR_surfaceless_context`（EGL 1.5 已进入核心；GLES 侧还需 `GL_OES_surfaceless_context`）。
- Pbuffer 本质仍是 surface；GBM 平台下常不支持 Pbuffer。
- `eglChooseConfig` 按 `EGL_RENDERABLE_TYPE`、`EGL_SURFACE_TYPE`、色深/采样等属性过滤，再按 **caveat → color buffer type → 位深降序**排序。

## 对应 Mesa 真实源码

- `src/egl/main/eglapi.c` — `eglChooseConfig` / `eglCreateContext` / `eglMakeCurrent`
- `src/egl/main/egldisplay.c` — 配置表与平台能力
- `src/egl/drivers/dri2/platform_surfaceless.c` — surfaceless 平台实现

## 面试可讲点

能讲清「为什么 surfaceless 不是『不需要 surface』，而是靠扩展把默认帧缓冲语义改掉」，以及 ANGLE/D3D11 侧 MakeCurrent 与 EGL 这层的对应差异。

> 进度已同步。

> 进度已同步。
