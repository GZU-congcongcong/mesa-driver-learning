# ex09 — 软渲染后端与 Tile 光栅化

> 打通了什么：llvmpipe 的 CPU 渲染管线，以及它与真实 TBDR 硬件的异同。

## 关键机制

- llvmpipe 管线：LLVM JIT 顶点/裁剪 → 分块 binning（常见 64×64 量级）→ 多线程回放 + SIMD 光栅化/着色/混合 → 写回内存帧缓冲。
- **与 TBDR 最像**：Tile binning + 逐 tile 独立处理。
- **与 TBDR 最不同**：无专用光栅化/ROP 硬件、无片上 Tile SRAM，全靠 CPU 缓存层级与 LLVM JIT SIMD。

## 对应 Mesa 真实源码

- `src/gallium/drivers/llvmpipe/lp_draw_arrays.c` — `llvmpipe_draw_vbo`
- `src/gallium/drivers/llvmpipe/lp_setup.c` — 分块/binning
- `src/gallium/drivers/llvmpipe/lp_rast.c` — 多线程 tile 回放与光栅化
- `src/gallium/drivers/llvmpipe/lp_state_fs.c` — 片元着色 JIT
- `src/gallium/drivers/llvmpipe/lp_flush.c` / `lp_screen.c`

## 面试可讲点

能用「同一份 Gallium `draw_vbo` 契约分别落到 llvmpipe 与 iris」解释硬件抽象层的价值；也能说明软渲染与移动 tile 硬件的性能边界。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H13 | 注释 `glFinish()` 后测到的是「发命令 + 入队」的时间，不是「画完」的时间；真正的等待被推迟到后续读回或 swap，所以耗时骤降。 |
| H14 | 某条 edge 在 tile 的 4 个角上全为负 → 三角形整体在该边外侧，整个 tile 不可能被覆盖，可直接跳过内层逐像素循环（空白 tile 快速拒绝）。 |

> 进度已同步。

> 进度已同步。
