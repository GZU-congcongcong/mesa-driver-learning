# ex05 — 源码定位与符号解析

> 打通了什么：在大型源码树中做目录统计与按符号分层定位的基础工具（`ex05-01` / `ex05-02`）。

## 关键机制

- 递归目录遍历（`ex05-01`）的三个防御点：跳过 `.` / `..`、用 `lstat` 而非 `stat` 避免跟进符号链接成环、限制递归深度。
- 符号定位（`ex05-02`）：按符号所属目录把 `pipe_context` / `nir_shader` / `eglMakeCurrent` / `gbm_bo` / `glDrawArrays` 归类到对应层。
- **从调用反查实现**：以 `glTexImage2D` 为例，先 `grep -rn "_mesa_TexImage2D" src/mesa/main/`（Mesa 内部实现通常带 `_mesa_` 前缀），再顺调用链 `_mesa_TexImage2D` → `st_TexImage`（`src/mesa/state_tracker/`）→ `pipe_context->resource_create` / `transfer_map`。
- **`nm` vs `readelf`**：`nm -D libGL.so` 只看动态导出符号，`nm` 看全部符号（含 local），用于确认「某函数是不是由这个 `.so` 导出」；`readelf -Ws` 看符号绑定（GLOBAL/LOCAL）、类型与版本，`readelf -d` 看 `DT_NEEDED` 动态依赖。
- **关键衔接**：`glTexImage2D` 在 `nm -D` 里常找不到实现符号，因为它走 TLS dispatch 桩（见 ex06），不是普通导出符号。

## 对应 Mesa 真实源码（作为定位练习的目标）

- `src/egl/main/eglapi.c`
- `src/mapi/shared-glapi/core.c`
- `src/gallium/include/pipe/p_context.h`

## 面试可讲点

能在面试中演示「给一个 GL API 调用，怎么一步步定位到 Mesa 实现与 Gallium 回调」，并说清 `nm`/`readelf` 各自解决什么问题、为什么直接查导出符号会落空。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H4 | `stat` 会跟进符号链接，指向父目录的链接会让递归无限深入直至爆栈/路径超长；`lstat` + 深度限制是两道防线。 |
| H5 | `pipe_context` → Gallium；`nir_shader` → compiler/NIR；`eglMakeCurrent` → EGL 核心；`gbm_bo` → GBM；`glDrawArrays` → Mesa GL API / mapi。 |

> 进度已同步。

> 进度已同步。
