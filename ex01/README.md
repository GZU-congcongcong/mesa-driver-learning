# ex01 — 环境与 GL 最小基线

> 打通了什么：在 Linux 上探测当前 EGL/GL 版本与扩展，分清「客户端扩展」和「驱动/硬件扩展」两个查询时机。

## 关键机制

- 命令行用 `eglinfo -B` / `glxinfo`；代码里用 `eglQueryString`（版本/厂商/扩展）+ `glGetString` / `glGetStringi`。
- `dpy == EGL_NO_DISPLAY` 时，`eglQueryString` 查的是 **EGL 客户端/分发层**的 Client Extensions。
- 在**已初始化的 dpy** 上查询，得到的是 **平台后端 + Mesa 驱动 + 硬件**三者的能力交集。
- 这两类扩展在规范上互斥，不能混为一谈——这是排查「明明报了扩展却用不了」的第一分界线。

## 对应 Mesa 真实源码

- `src/egl/main/eglapi.c` — `eglQueryString` 入口与两分支处理
- `src/mesa/main/getstring.c` — `glGetString` / `glGetStringi`

## 面试可讲点

能解释「同一个 `eglQueryString(EGL_EXTENSIONS)` 在 `eglInitialize` 前后结果为什么不同」，以及为什么客户端扩展不能证明底层驱动支持。

> 进度已同步。

> 进度已同步。

> 进度已同步。
