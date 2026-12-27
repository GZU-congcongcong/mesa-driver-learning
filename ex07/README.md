# ex07 瓦片化光栅化

## 目标

理解为什么 GPU 把屏幕切成小块（tile）来处理，
以及 llvmpipe 是怎么做并行分块的。

## 背景

现代 GPU 几乎全是 tile-based 的，原因有两个：

1. **缓存局部性**。三角形覆盖范围内的像素和深度值能放进
   L1 缓存，不需要反复访问显存。
2. **并行粒度**。tile 是天然的并行单元，每个线程组处理一块，
   互不干扰，不需要锁。

llvmpipe 的做法是：

```
屏幕 → 划分为 64×64 的 tile（由 TILE_SIZE 决定）
  → 每个 tile 独立跑完整条光栅化流水线
    → 线程按 tile 分发，按行扫描
```

这个过程在 `src/gallium/auxiliary/draw/draw_pt.c` 和
`lp_rast.c` 里。

## 动手

### 1. 确认 tile 尺寸

```bash
grep -rn "TILE_SIZE\|TILE_WIDTH" src/gallium/drivers/llvmpipe/ | head -20
```

你会看到 64 和 16 两个数字反复出现。理解 16 是“小块”粒度
（用于 SIMD 对齐），64 是“大块”粒度。

### 2. 观察线程分发

```gdb
break lp_rast_create
break lp_rast_queue_cmd
```

在 `lp_rast_create` 里查看 `nr_threads` 是怎么算出来的——
它通常等于 CPU 核心数。

### 3. 观察 tile 遍历

在 `lp_rast_begin` 或 tile 循环处打断点，打印 tile 坐标。
你会看到遍历顺序是**行优先**但线程间是交错的。

### 4. 肉眼观察 tile 边界

写一个画渐变全屏三角形的程序，然后在光栅化回写后
把 `fb` 的内容按 tile 边界着色。

```c
int tx = x / 64, ty = y / 64;
int checker = ((tx & 1) ^ (ty & 1));

if (checker) fb[x + y * W] = 0x808080;
```

**看到棋盘格就说明你的 tile 划分和真实驱动一致**。
这是验证理解的最直接手段。

## 课后动手

1. 把 tile 尺寸改成 32 和 128 重新构建，测量同一个
   全屏三角形的耗时。找出你机器上的最优值，解释原因。

2. 统计一个覆盖 100×100 像素的三角形实际触碰了多少个 tile。
   除以 screen 面积，得到“过绘制因子”（overdraw factor）。

3. llvmpipe 用 `TILE_SIZE=64` 而软件渲染的常见教科书值是 8 或 16。
   解释这个差异从何而来（提示：SIMD 宽度和线程调度开销）。

4. 读 `lp_rast_shade_quads_all()`，理解为什么它一次处理
   4 个像素（2×2 quad）——这和导数的计算方式直接相关。

## 常见坑

- **改了 TILE_SIZE 后崩溃**：有些地方硬编码了位移运算
  （比如 `x >> 6`），改成非 2 的幂会直接炸。
- **棋盘格对不齐**：检查你的 y 轴方向。Mesa 的 framebuffer
  原点在左下，而图像文件通常在左上。
- **多线程输出顺序乱**：llvmpipe 的 tile 完成顺序不确定，
  这是正常的。用 fence 保证最终一致性。
