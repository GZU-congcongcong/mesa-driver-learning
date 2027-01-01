# ex10 — 命令流与驱动能力查询

> 打通了什么：command stream 与 DX12 command list 的对应关系及关键差异（`ex10-01` 手敲；`ex10-02` 为打印/caps 查询，按「三行预测 + 真跑对照」验收）。

## 关键机制

- **对应关系**：command stream 近似 DX12 的 `CommandAllocator` + 驱动侧命令录制 + `ExecuteCommandLists`。
- **关键差异**：Mesa 这层是驱动私有的隐式状态机与 dirty 追踪；DX12 是显式 PSO、多线程录制、显式 barrier/fence。
- **caps 查询**：`pipe_screen->get_param(PIPE_CAP_*)` 是 Gallium 能力查询入口，驱动据此决定支持哪些 format / feature / 扩展，上层据此走不同路径。
- **caps 决定路径的具体例子**：`PIPE_CAP_INDEP_BLEND_ENABLE`（或 `PIPE_CAP_MAX_RENDER_TARGETS`）为 0 时，驱动不支持对每个 render target 独立开关混合，GL 侧必须回退到全局混合状态或禁用 `GL_EXT_draw_buffers2` 路径；为 1 时才能分别下发每个 RT 的混合状态。另一个例子：`PIPE_CAP_MAX_TEXTURE_IMAGE_UNITS` 决定片元着色器采样器上限，超出时链接阶段直接失败。
- **扩展串匹配的坑**：`has_ext_strict` 若用 `strstr` 近似匹配，会把 `GL_ARB_foo_bar` 误判成 `GL_ARB_foo`，进而调用本不存在的扩展路径；另外部分分支只打印编译条件、并未真正发出能力查询，不能据此断定机器能力。

## 对应 Mesa 真实源码

- `src/gallium/include/pipe/p_context.h` — 命令与状态回调
- `src/gallium/include/pipe/p_screen.h` — `get_param` / caps 能力查询
- `src/gallium/drivers/iris/iris_batch.c` — 命令批处理与提交

## 面试可讲点

以 DX12 command list / PSO 为锚点讲清 Mesa 命令流的「更裸、更隐式」，能举出 caps 查询改变驱动路径的具体例子，说明为什么 ch11/ch12 的 dma-buf 与 fence 必须踩在这层之上。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H15 | 用户态释放的是 GEM handle（名字），内核 `drm_gem_object` 有引用计数；命令提交时内核会对引用的 BO 取引用（relocation / `drm_gem_object_get`），GPU 作业期间对象不会被真正释放，直到 fence 完成才放回引用。 |

> 进度已同步。

> 进度已同步。
