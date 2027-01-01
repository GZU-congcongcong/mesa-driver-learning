# ex03 — triangle：一次绘制的完整管线与 shader 排错

> 打通了什么：从 `glDrawArrays` 到屏幕显示的跨层路径，以及编译/链接失败时的分层定位顺序。

## 关键机制

- 调用链：`_mesa_glapi_tls_Dispatch` → `src/mesa/main/` → state_tracker / Gallium → CSO 与资源绑定、shader 编译 → 光栅化/片元/混合 → `eglSwapBuffers`（GBM page flip / Wayland 缓冲提交）。
- shader 排错顺序：
  1. `glGetShaderiv` + `glGetShaderInfoLog`（单个 shader 能否编译）
  2. `glGetProgramiv` + `glGetProgramInfoLog`（两阶段能否链接）
  3. `KHR_debug` 回调
  4. 仍不明确再开 `MESA_GLSL=errors,dump,cache_info`、`MESA_SHADER_DUMP_PATH` 或 `NIR_PRINT=1` 看 IR

## 对应 Mesa 真实源码

- `src/mapi/shared-glapi/core.c` — 分发入口
- `src/mesa/main/draw.c` — `glDrawArrays` 核心实现
- `src/mesa/state_tracker/st_draw.c` — GL draw 翻译到 Gallium `draw_vbo`
- `src/mesa/main/shaderapi.c` — shader 编译/链接入口

## 面试可讲点

能把「一次 draw 经过哪几层」讲成面试可画的分层图，而不是只说「调用 OpenGL 画三角形」。

> 进度已同步。

> 进度已同步。
