# ex06 — GL dispatch 表与 dlsym 动态解析

> 打通了什么：GL dispatch table 的基本形态，以及运行时动态解析扩展函数的方法。

## 关键机制

- **GL dispatch table**：保存真实 GL 函数指针的跳转表，配合固定长度分发桩，按线程切换（与 ex04 的 `_mesa_glapi_tls_Dispatch` 衔接）。
- `dlsym` / `eglGetProcAddress` 用于在运行时解析扩展入口，而不是全部在链接期绑定。
- **为什么不直接导出 `glDrawArrays`**：一个 GL 入口要支持多线程、多 context、多后端，且扩展函数数量在运行时才确定；静态导出符号无法按「当前线程的当前 context」切换实现。`src/mapi/entry_x86-64_tls.h` 的分发桩用 `%fs` 取当前线程 dispatch 指针，再按固定 slot 间接跳转（`jmp *(8 * slot)(%r11)`），O(1)、无锁、按线程隔离。
- **`dlsym` 拦截后的调用链**：`dlsym("glDrawArrays")` 拿到的是 GLVND / libGLESv2 的**入口桩**（或 `eglGetProcAddress` 返回的分派入口），不是最终驱动函数。真正调用时：桩 → TLS dispatch → 当前 context 绑定的 `_mesa_DrawArrays` → state_tracker → `pipe->draw_vbo` → 具体后端（llvmpipe / iris）。**入口库相同 ≠ 后端相同**。

## 对应 Mesa 真实源码

- `src/mapi/shared-glapi/core.c` — 共享 GLAPI 分发核心
- `src/mapi/entry_x86-64_tls.h` — x86-64 TLS 分发桩

## 面试可讲点

能讲清「为什么 GL 需要一层 dispatch 而不是直接导出符号」、TLS 分发桩如何做到 O(1) 且线程隔离，以及 `dlsym` 拿到的为什么只是入口桩而非驱动实现。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H6 | 去掉 `_Thread_local` 后两线程共用同一全局指针，后绑定的覆盖前一个，T1 的下一次调用会跑到 T2 的后端（串味）。 |
| H7 | 真实 GL 不会直接解引用空指针：glvnd / Mesa 会挂 no-op 桩或报 `GL_INVALID_OPERATION` / unsupported，不会崩进程。 |
| H8 | `LIBGL_ALWAYS_SOFTWARE=1` 加载 `swrast_dri.so`（llvmpipe），不设时按设备加载如 `iris_dri.so` / `radeonsi_dri.so`；`/proc/self/maps` 是排查「用错驱动」的标准手法。 |

> 进度已同步。

> 进度已同步。
