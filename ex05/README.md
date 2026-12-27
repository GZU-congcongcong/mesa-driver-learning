# ex05 资源与内存管理

## 目标

搞清楚 buffer object、texture 在 Mesa 和驱动两侧分别是什么对象，
它们的生命周期由谁管理，以及什么时候真正占用显存。

## 背景

GL 侧你拿到的是一个 `GLuint` 名字。但这个名字背后有五层对象：

```
GLuint name
  → struct gl_buffer_object   (Mesa 核心，src/mesa/main/bufferobj.c)
    → struct pipe_resource    (Gallium 抽象，src/gallium/include/pipe/p_screen.h)
      → 驱动私有结构          (比如 softpipe 的 pipe_resource 衍生)
        → 实际内存            (系统内存 / GEM BO / VRAM)
```

关键概念是**引用计数**。`glDeleteBuffers` 不会立即释放内存——
如果 GPU 还在用它，释放必须延后。这就是 ex10 里 fence 存在的意义。

## 动手

### 1. 追踪一次分配

```c
glGenBuffers(1, &buf);
glBindBuffer(GL_ARRAY_BUFFER, buf);
glBufferData(GL_ARRAY_BUFFER, 4096, NULL, GL_STATIC_DRAW);
```

断点：

```gdb
break _mesa_BufferData
break st_bufferobj_data
break softpipe_resource_create
```

在 `softpipe_resource_create` 里看 `tmpl->width0` —— 4096 字节的
缓冲在这里就是宽度为 4096 的一维资源。

### 2. 观察引用计数

`pipe_resource` 里有 `reference.count`。在 `pipe_resource_reference()`
（`src/gallium/auxiliary/util/u_inlines.h`）上打断点：

```gdb
break util/u_inlines.h:pipe_resource_reference
```

单步执行一个 draw，观察 count 怎么涨怎么落。你会看到
**上下文持有一次、命令缓冲持有一次**这两个典型持有者。

### 3. 观察延迟释放

```c
glDeleteBuffers(1, &buf);
```

在 `softpipe_resource_destroy` 上打断点。**如果断点没命中**，
说明释放被推迟了——查 `util/u_resource.c` 里的
`texture_reference()` 或 flush 路径。

### 4. 对比持久化映射

```c
void *p = glMapBufferRange(GL_ARRAY_BUFFER, 0, 4096,
                           GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT);
```

跟踪它和一次性 `glMapBuffer` 在驱动侧的资源创建数量差异。
持久映射会多出一份额外内存来避免同步。

## 课后动手

1. 连续 `glBufferData` 同一缓冲 100 次，用 `valgrind --tool=massif`
   观察峰值内存。解释为什么它不是 100 × 4096。

2. 找一个 `pipe_resource` 的 `bind` 位（PIPE_BIND_VERTEX_BUFFER 等），
   解释为什么 Mesa 要在创建时就知道它被怎么使用。

3. 读 `src/gallium/drivers/softpipe/sp_buffer.c`，写出
   `buffer_map` 里对 `flush_explicit` 的处理逻辑。这解释了
   为什么 MAP_UNSYNCHRONIZED 快但不安全。

4. 创建一个 100MB 的缓冲，用 `/proc/self/status` 的 `VmRSS`
   观察它何时真正占用物理内存（提示：第一 touch 时才发生）。

## 常见坑

- **`glBufferData` 传 NULL 就报错**：确认指针类型，NULL 需要
  显式 `(void*)0` 在某些编译器下。
- **massif 显示的内存远小于预期**：软件驱动用的是 malloc，
  分配器会保留空闲块。看峰值而不是当前值。
- **引用计数断点太吵**：条件断点
  `condition N count == 1` 能过滤掉大部分。
