# ex10 命令流与环形缓冲

## 目标

模拟驱动如何把渲染操作编码成命令流、攒批后提交给 GPU，
以及 fence 如何体现“提交 ≠ 完成”。

这是 ex06 的延续——ex06 看真实驱动里 draw 发生了什么，
这一章把那个过程抽象成可观察的模型。

## 背景

真实 GPU 不认识 OpenGL。它只认识一串二进制命令。
驱动的工作就是把 GL 调用翻译成命令流，塞进一个**环形缓冲区**：
ring buffer。

```
GL 调用
  → 编码成定长/变长命令（Intel 是 dword 编址，AMD PM4 也是）
    → 写入 ring buffer
      → 攒够一批再 ioctl 提交（execbuffer2）
        → GPU 异步执行
          → 完成后触发中断，fence signaled
```

**关键机制有三个**：

1. **攒批（batching）**。每次 ioctl 都有内核开销，
   所以驱动会把多次 draw 攒成一次提交。
2. **relocation**。命令里存的是“引用了哪个 BO + 偏移”，
   不是 GPU 地址。真实 GPU 虚拟地址由内核在提交时回填。
3. **fence**。提交返回时 GPU 大概率还没开始跑。
   fence 是“这件事做完了”的唯一凭据。

## 动手

### 1. 编码命令流

定义 `struct command`，四个 `uint32_t` 共 16 字节，
正好 16B 对齐，可以直接 `memcpy` 进 ring：

```c
struct command {
    uint32_t op;    /* CMD_SET_STATE / CMD_BIND_RESOURCE / CMD_DRAW / CMD_FLUSH */
    uint32_t a, b, c;
};
```

**注意 feature test macro 的位置**：

```c
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
```

`#define` 必须在任何 `#include` 之前，否则 pthread 相关声明不展开。

### 2. 实现环形缓冲

```c
struct ring_buffer {
    struct command cmd[RING_CAP];
    uint32_t head, tail;
    uint32_t wrap_count;
};
```

`head` 是写指针，`tail` 是内核已取走的位置。写满就提交、回绕。
注意 ring 里的内容在提交后**不能立刻复用**——GPU 可能还在读。

### 3. 实现 relocation

```c
struct reloc {
    uint32_t batch_offset;      /* batch 内哪个 dword 要被改 */
    uint32_t bo_handle;         /* 引用哪个 BO */
    uint64_t presumed_offset;   /* 驱动"以为"的地址 */
};
```

提交时内核把 handle 换成真实 GPU 地址。**这一步必须在 dump 前后
各打一次**，让对比出现在输出里——这是本章最核心的知识点。

### 4. fence 时间线

```c
struct dma_fence {
    _Atomic int signaled;
    const char *driver;
};
```

提交成功后创建 fence，`signaled=0`。用 pthread 起一个后台线程
模拟 GPU 执行，完成后置 1。主线程轮询 observe 状态变化。

**为了输出可复现**，用 `pthread_mutex` 保证后台线程真的跑起来后
主线程才开始轮询——不要靠 `sleep()` 竞速，那样每次输出都不一样。

## 课后动手

1. **攒批收益**。把同样 3 次 draw 分别用“每次提交”和
   “攒批一次提交”跑，统计 `winsys_submit` 调用次数。
   真实驱动里这个比例直接决定 CPU 开销。

2. **环形缓冲回绕**。把 `RING_CAP` 调到小于命令总数，
   观察它自动 flush 几次。理解为什么 ring 不能太小
   （太频繁提交）也不能太大（浪费内存）。

3. **relocation 回滚**。提交后故意修改 BO 的 GPU 地址，
   观察 fence 未 signaled 时不能释放 BO——这就是
   “隐式引用计数”，也是 `close(fd)` 不等于“显存立即释放”
   的原因。

4. **思考题：GEM handle 与引用计数**。
   用户态 `close()` 一个 BO 句柄后，GPU 仍在使用它，为什么
   不会读到野指针？请从 `dma_fence` 的隐式引用角度作答。

5. **思考题：命令顺序依赖性**。
   `CMD_FLUSH` 之后写入的命令为什么不会被 GPU 执行？
   真实硬件里对应的 `MI_BATCH_BUFFER_END` 是一条硬边界，
   驱动必须在 flush 处停止追加。

## 编译

```bash
mkdir -p build && gcc -std=c11 -Wall -Wextra -O0 -g \
    ex10-command-stream.c -o build/ex10 -lpthread && ./build/ex10
```

**必须加 `-lpthread`**，本章用了线程。

## 常见坑

- **`cmdbuf_gpu_addr` 被截断**：GPU 地址是 64 位，字段必须
  用 `uint64_t`，配 `%016llx` 打印。用 `uint32_t` 会被静默
  截断成低 32 位，看起来“好像能跑”。
- **`undefined reference to checl_fence`**：函数名拼错。
  `-Wall -Wextra` 抓不到这类错误，链接时才报。
- **GPU 一条命令都没执行**：通常是 flush 里把 `count` 清零后
  又传给执行函数。执行前要先做一份快照。
- **printf 交错乱码**：多线程并发写 stdout。glibc 内部有锁
  不会崩，但顺序会乱。调试完删掉。
