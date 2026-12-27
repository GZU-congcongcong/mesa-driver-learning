# ex04 状态跟踪与原子

## 目标

理解 Mesa 的原子（atom）机制：为什么每次 draw 之前都要做一遍
“状态提交”，以及它怎么避免重复工作。

## 背景

GL 是一个巨大的状态机。`glEnable(GL_BLEND)` 只是把某个 bool 置位，
但硬件需要的是一连串寄存器的具体值。Mesa 的解法是 **atom**：

```
st 层记录 GL 状态（脏标记）
  → draw 时遍历脏的 atom 列表
    → 每个 atom 的 emit 函数把状态翻译成 Gallium 调用
      → pipe->bind_* / pipe->set_*
```

`struct st_atom` 的核心就两个字段：`check` 判断是否需要更新，
`emit` 执行更新。这是整个状态跟踪的心脏。

这一层解释了为什么“只是设了个状态”却可能导致性能骤降——
某些 atom 的 emit 会把一整套着色器常量重新上传。

## 动手

### 1. 找到 atom 列表

打开 `src/mesa/state_tracker/st_atom.c`，你会看到
`const struct st_tracked_state *atoms[]` 数组——这是一个
**有序列表**，顺序即是提交顺序。

把它完整读一遍。注意哪些 atom 靠前、哪些靠后，想想为什么
（比如顶点缓冲为什么要在着色器之后）。

### 2. 加断点观察

```gdb
break st_validate_state
```

在 `st_validate_state` 里对着 `atoms` 数组单步，或者用：

```gdb
break st_atom_rasterizer.c:123
```

具体行号你自己查。重点看 `check` 函数里那个 `if (st->xxx != pipe->xxx)`
的比较逻辑。

### 3. 验证脏标记确实生效

写一段程序，连续调用两次完全相同的 `glDisable(GL_BLEND)` 再 draw，
在 `emit` 函数里打断点。**第二次应该不会走进去**。

然后把两次之间插入一次 `glEnable(GL_BLEND)`，观察断点命中次数变化。

### 4. 打印状态差异

在 `st_validate_state` 里加临时代码：

```c
if (st->dirty.mesa & NEW_RASTERIZER)
    debug_printf("rasterizer dirty\n");
```

`st->dirty.mesa` 是位掩码，每个位对应一类状态。把它十六进制
打出来，你会看到一次 draw 里到底哪几位是脏的。

## 课后动手

1. 统计一次最简单的 `glClear` 到底触发了多少个 atom 的 emit。
   这个数字会让你重新理解“clear 为什么不是免费的”。

2. 找出哪个 atom 的 emit 函数最长，读一遍，解释它为什么复杂。

3. 故意把 `st_atom.c` 里两个 atom 的顺序对调，重新构建，
   观察输出图像是否变化。如果不变，说明顺序在这个场景下不重要——
   但找出一个顺序对调后会出错的场景。

4. 读 `src/mesa/state_tracker/st_atom_constbuf.c`，理解
   着色器常量是怎么从 GL 的 uniform 变成 Gallium 的
   `pipe_constant_buffer` 的。这直接关系到 ex06 的命令缓冲内容。

## 常见坑

- **断点命中次数远超预期**：正常。一帧里会有多次
  `st_validate_state`（clear、draw、查询等都会触发）。
- **改了 atom 顺序导致崩溃**：说明有依赖关系。这个崩溃本身
  就是最好的教材，别急着回退，先看看崩在哪。
- **状态“看起来”没变化但仍被重新 emit**：多半是浮点比较
  或者指针比较出了问题，打印两边的实际值。
