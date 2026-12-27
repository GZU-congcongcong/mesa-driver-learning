# ex06 绘制调用到命令缓冲

## 目标

追踪一次 `glDrawArrays` 如何变成驱动里的命令序列，
理解“攒批”在哪里发生、为什么重要。

## 背景

这是整套练习里最关键的一章。链路是：

```
glDrawArrays
  → _mesa_validate_and_draw           (核心 API 层，参数校验)
    → st_draw_vbo                     (状态跟踪器入口)
      → st_validate_state             (见 ex04，提交所有脏状态)
        → pipe->draw_vbo              (驱动接口)
          → softpipe 把命令塞进队列
```

**核心洞察**：`glDrawArrays` 不会立刻画到屏幕上。它只是在驱动里
构造并排队一批命令，真正的执行要么等到缓冲满、要么等到 flush。
这个“攒批”是 GPU 驱动性能的第一支柱。

## 动手

### 1. 一次 draw 的完整足迹

```c
glDrawArrays(GL_TRIANGLES, 0, 3);
```

断点：

```gdb
break _mesa_validate_and_draw
break st_draw_vbo
break st_validate_state
break softpipe_draw_vbo
```

单步走完，记录每个函数里发生了什么。你会看到
`st_draw_vbo` 里大量的查询与状态准备代码——**这才是
真实驱动里 draw 的绝大部分开销所在**。

### 2. 观察 draw 信息结构

在 `st_draw_vbo` 里打印：

```gdb
p info
```

`struct pipe_draw_info` 包含顶点数、起始位置、实例数、索引偏移等。
这是 GL 语义到驱动语义的转换终点。

### 3. 观察命令被排队

softpipe 不模拟硬件异步，它直接执行。要看排队，需要换思路——
在 `softpipe_draw_vbo` 里加计数：

```c
static int draw_count = 0;
debug_printf("draw #%d, count=%u\n", ++draw_count, info->count);
```

连续发 100 次 draw，看它们是连续执行还是被合并。

### 4. 找到 flush 的触发点

```gdb
break softpipe_flush
break st_flush
```

在程序里画完后调 `glFinish()`，观察 flush 被调用的位置和时机。

## 课后动手

1. 把 100 次 `glDrawArrays(GL_TRIANGLES, 0, 3)` 合并成
   1 次 `glDrawArrays(GL_TRIANGLES, 0, 300)`，用 `perf stat`
   对比指令数。这个数字就是批处理价值的最直观体现。

2. 找出 `st_draw_vbo` 里哪一段代码在每次 draw 时都会执行
   却期望上可以缓存。这是实际优化中最常见的热点。

3. 读 `src/gallium/auxiliary/draw/draw_pt.c`，理解
   llvmpipe 在顶点处理之后、光栅化之前的并行分块策略。
   这直接连到 ex07。

4. 在 draw 之间插入 `glGetError()`，观察它是否触发 flush。
   很多“莫名变慢”的根源是查询打断了批处理。

## 常见坑

- **`st_draw_vbo` 里断点命中两次**：正常，情况包括索引缓冲
  与顶点缓冲分别处理等路径。看清是哪条。
- **`info->count` 和你传的数字不一样**：可能被
  `st->draw` 做过变换，比如退化三角形处理。
- **perf 数据不稳定**：软件驱动受频率影响大，用
  `taskset -c 0` 绑核后测量。
