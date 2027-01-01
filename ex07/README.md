# ex07 — Gallium pipe-context 与 CSO 状态缓存

> 打通了什么：用 D3D11 经验类比理解 Mesa 的 Gallium 三层分工，以及状态对象缓存为什么存在。

## 关键机制

| Mesa | D3D11 类比 | 职责 |
|---|---|---|
| `pipe_screen` | `ID3D11Device` | 设备级能力查询与资源分配 |
| `pipe_context` | `ID3D11DeviceContext` | 状态绑定与绘制命令 |
| `st_context` | — | GL 状态机到 Gallium 的翻译层 |

- **CSO（Constant State Object）**：创建后不可变的状态句柄，涵盖 Blend / DSA / Rasterizer / Sampler / Shader / VertexElements。
- **cso_cache**：对状态参数做哈希去重并复用对象，避免 GL 高频细粒度 setter 导致反复 `create`/`destroy`；bind 只换指针。

## 对应 Mesa 真实源码

- `src/gallium/include/pipe/p_screen.h`
- `src/gallium/include/pipe/p_context.h`
- `src/gallium/auxiliary/cso_cache/cso_context.c`
- `src/mesa/state_tracker/st_context.h` / `st_atom_blend.c`

## 面试可讲点

这是已有 ANGLE/D3D11 经验迁移到 Mesa 的最佳支点：把 `pipe_screen`/`pipe_context`/CSO 讲成同行语言，而不是「读过源码」。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H9 | 去掉 `submit_cmd` 后上层仍收到的 fence 只是分配出的完成对象，命令压根没交给硬件 winsys——**提交 ≠ 完成，甚至没提交**。 |
| H10 | 去掉 `memset` 后结构体 padding 是栈上随机字节，参数相同的两份状态字节不等，`memcmp` 判未命中 → 重复创建 CSO；hash 前必须清零。 |

> 进度已同步。

> 进度已同步。
