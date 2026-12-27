# ex03 着色器编译与 IR

## 目标

看清一段 GLSL 从文本到 GPU 机器码中间经过了几个表示层次，
以及每一步分别由谁负责。

## 背景

Mesa 的着色器编译分两大阶段，分界线在 Gallium 层：

```
GLSL 源码
  ↓ glslang / Mesa 内置编译器
GLSL IR      (src/compiler/glsl/ast_to_hir.cpp 产出)
  ↓ lower_ 系列遍
优化后的 GLSL IR
  ↓ ir_to_mesa / st_glsl_to_tgsi
TGSI         (Gallium 的中间表示，驱动无关)
  ↓ 驱动后端（softpipe / llvmpipe 走 LLVM）
机器码 / JIT 后的可执行形式
```

**TGSI 是这套练习的关键**。它是纯文本可读的中间表示，
你只要打开一个环境变量就能把它打印出来，直接观察编译器做了什么。

## 动手

### 1. 打印 TGSI

```bash
export GALLIUM_DUMP_SHADER=1
./your_program
```

每个着色器编译时，TGSI 文本会完整打到 stderr。找一个最简单的
片元着色器开始，比如：

```glsl
#version 130
void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }
```

### 2. 读懂 TGSI 的结构

关注三块：

- **输入/输出声明**：`DCL IN[0]`、`DCL OUT[0].COLOR`，
  说明寄存器怎么分配。
- **立即数**：`IMM` 后面的浮点数，注意它和你源码里的常量
  是否一一对应。
- **指令流**：`MOV`、`ADD`、`MUL`、`TEX`、`CAL`。
  红色 `(1,0,0,1)` 应该对应一条 `MOV OUT[0], IMM[0]`。

### 3. 加一行无用代码，观察优化

改成：

```glsl
void main() {
    float x = 1.0;
    x = x * 2.0;   // 死代码
    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);
}
```

对比两次 TGSI 输出。**如果完全一样**，说明优化遍消掉了它；
**如果多了指令**，说明你这个版本的优化没有覆盖到。
两种结果都值得记录。

### 4. 观察 LLVM 阶段

```bash
export LP_DEBUG=vs,fs
```

llvmpipe 会把 JIT 后的着色器反汇编打出来。你会看到 SSE/AVX 指令——
这是着色器真正变成机器码的地方。

## 课后动手

1. 写一个 `texture2D(tex, uv)` 的着色器，对比 TGSI 里的 `TEX`
   指令和源码。找出 sampler 编号是怎么分配的。

2. 把一个 `vec4` 运算拆成四个 `float` 运算，观察编译器是否会
   重新合并。这能看出 vector 类型在 Mesa 里是语义还是实际优化。

3. 使用 `glsl_compiler`（Mesa 自带的独立编译器）离线编译同一个
   着色器，对比输出与运行时 TGSI 的差异。

4. 读 `src/gallium/auxiliary/tgsi/tgsi_opcode_tmp.h`，统计
   TGSI 一共有多少条指令。然后对照你的着色器输出，看实际用到
   的只占多大比例。

## 常见坑

- **`GALLIUM_DUMP_SHADER` 没有输出**：确认走的是 Gallium 路径
  （`GALLIUM_DRIVER=llvmpipe`）。传统 `swrast` 不输出 TGSI。
- **输出被日志淹没**：`2> shader.log` 重定向后单独看。
- **TGSI 里有看不懂的 SATURE 后缀**：那是 saturate 修饰符，
  表示结果钳位到 [0,1]，对应 GLSL 的 `clamp`。
