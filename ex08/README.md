# ex08 — Shader 编译与 NIR 中间表示

> 打通了什么：GLSL 从源码到驱动 ISA 的三段管线，以及 ex08-02 在其中的位置。

## 关键机制

- **GLSL 前端**：词法/语法 → AST → GLSL IR；在链接期转换到 NIR（练习配套 Mesa 25.2.8）。
- **NIR 中端**：SSA 形式的优化与 lowering（常量折叠、DCE 等）。**ex08-02 落在这段**。
- **驱动后端**：指令选择、寄存器分配、指令调度，生成 GPU 私有 ISA（如 ACO / LLVM / BIR）。
- **NIR 相比 GLSL AST 好在哪**：GLSL AST 贴近语法、节点多、携带前端信息（精度限定、源码位置、复杂类型），不适合做通用优化；NIR 是 **SSA 形式的低层 IR**，指令少而规整、显式类型与位宽、统一 ALU / TEX / CF 节点，便于常量折叠、DCE、代数化简、peephole 等与源语言无关的优化。Mesa 中 GLSL 与 SPIR-V 都汇合到 NIR，后端只需面向一种 IR 做指令选择、寄存器分配与调度。

## 对应 Mesa 真实源码

- `src/mesa/main/shaderapi.c` — 编译/链接 API 入口
- `src/compiler/glsl/glsl_parser_extras.cpp` — 前端解析
- `src/compiler/glsl/gl_nir_linker.c` — 链接期转 NIR 与优化
- `src/compiler/nir/nir_opt_constant_folding.c` — NIR 常量折叠
- `src/mesa/state_tracker/st_glsl_to_nir.cpp` — GLSL 到 NIR 的转换入口

## 面试可讲点

能讲清「编译成功 ≠ 链接成功 ≠ 驱动拿到 ISA」、每类错误该读谁的日志，以及为什么 Mesa 要用 NIR 作为 GLSL / SPIR-V 与所有驱动后端之间的收敛点。

## 课后验证参考

> 由配套练习册答案区整理，用于自查；面试前需自行改代码跑一次、能复述。

| 题 | 结论 |
|---|---|
| H11 | `u_scale` 不再参与输出会被链接器 DCE 消除，`glGetUniformLocation` 返回 -1 且不在活动 uniform 列表；「已声明但未激活」与「未声明」返回值相同，仅凭 -1 区分不了。 |
| H12 | 两条 SSA 约束：① 每个 dst 编号只能定义一次；② 每个 use 的编号必须小于该指令下标（定义先于使用，无前向引用/环）。 |

> 进度已同步。

> 进度已同步。
