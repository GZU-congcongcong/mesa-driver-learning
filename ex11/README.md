# 案例 11-01：GBM BO → dma-buf fd

> 实验环境：Intel 核显（HP Pavilion 笔记本），`/dev/dri/renderD128` 可用；libgbm 21.2.6，内核 i915 驱动
> 代码：`exercise-chapter11-01-gbm-dmabuf.c`
> 本文件按仓库 `exNN/README.md` 统一结构组织，并补入「课后动手 4、5」涉及的知识点与自查结论。

## 目录

- [一、打通了什么](#一打通了什么)
- [二、关键机制](#二关键机制)
- [三、对应 Mesa 真实源码](#三对应-mesa-真实源码)
- [四、面试可讲点](#四面试可讲点)
- [五、课后验证参考](#五课后验证参考)

---

## 一、打通了什么

### 本章目标

GBM BO handle 从哪来？headless 场景下的答案是 GBM：

```
/dev/dri/renderD128（render node）
  → gbm_create_device(fd)
  → gbm_bo_create(...)          分配一块 GPU 可访问的 buffer object
  → gbm_bo_get_fd(bo)           ※ 导出成 dma-buf 文件描述符
  → fd 可：mmap 到 CPU / 建 EGLImage / 传给别的进程 / 交给 KMS 扫描输出
```

dma-buf 是 Linux 上「一块 GPU buffer」的通用身份证，是 Mesa、DRM、V4L2、CUDA 之间零拷贝共享的基石。

**两条路径**：

| 路径 | 条件 | 实现 |
|------|------|------|
| A | 有 `/dev/dri` | 真实 GBM API，导出真 dma-buf fd 并 mmap |
| B | 无 `/dev/dri` | `memfd_create` 造等价「模拟 BO」，字段与步骤完全对齐 |

**编译**：

```bash
gcc -std=gnu11 -Wall -Wextra -O0 -g exercise-chapter11-01-gbm-dmabuf.c \
    -o build/ex11-01 $(pkg-config --cflags --libs gbm libdrm)
```

`-std=gnu11`（或保留 `#define _GNU_SOURCE`）必须，`O_CLOEXEC` / `MFD_CLOEXEC` / `memfd_create` 属 GNU 扩展。`pkg-config` 要同时列 `gbm` 和 `libdrm`——`DRM_FORMAT_MOD_*` 来自 `libdrm` 不是 gbm。

### 可复现的稳定事实

- `GBM_BO_USE_RENDERING` 下请求任何 tiling modifier，CPU 侧 mmap 都是线性
- stride 会被对齐到 64 字节倍数（240 → 256）
- 同一 fd 多次 mmap 得到不同虚拟地址、内容一致（零拷贝成立）
- 路径 A 关键输出：`dma-buf fd = 7`、`总大小 12288`、`stride = 256`、`plane0 offset = 0`、`format = 0x34325241 ('AR24')`、`modifier = 0x0100000000000002 (Y_TILED)`；竖直线探 `(0,1)=0005c8ff … (0,4)=0014c8ff` 全部命中，前 16 像素 B 通道 `00 04 08 0c … 3c` 连续

### 本章结论（可直接作为结论）

1. **modifier 是协商结果，不是下单结果**。传入列表语义是「我能接受哪些布局」，驱动挑选并通过 `gbm_bo_get_modifier()` 返回最终决定；请求值永远不作数，只有返回值是事实。
2. **三种结局必须区分**：返回 == 请求（照办）；返回 == `LINEAR`（`0x00...00`，tiling 被降级）；返回 == `INVALID`（`0x00ff...ff`，驱动未表态，按线性处理）。
3. **Intel RENDERING 用途只给线性布局**。去掉 `GBM_BO_USE_LINEAR` 无变化，因为该用途本就隐含线性；想观察 tiling 需 `SCANOUT` + 显示引擎可接受的尺寸（60×48 会被直接拒绝）。
4. **modifier 声明的布局 ≠ CPU 侧 mmap 视图**。i915 通过 GTT fence（硬件 detiler）为 CPU 提供线性视图，物理内存仍可是 tiled。这是硬件机制，不是驱动 bug。
5. **「用 mmap 读回验证 tiling」在 Intel 上不可行**。无论 BO 真 tiled 还是被降级，CPU 侧都可能呈现线性，该验证方法在本平台不成立。
6. **跨进程零拷贝与引用计数**：`fork` 继承、`dup`、`SCM_RIGHTS` 三者做的是同一件事——在（本进程或另一个进程的）fdtable 里多插一项指向同一个 `struct file`，`f_count + 1`；`close` 只摘掉自己那一项，归零才真释放。fd 是「目录项」，`struct file` 是「inode」。

> 本章有三项**未能确定**的内容不宜写入结论，见 [5.4 仍待查证](#54-仍待查证)。

---

## 二、关键机制

### 2.1 GBM → dma-buf 一条链

`open(/dev/dri/renderD128)` 拿 render node fd（只做渲染/计算，不能 modeset）→ `gbm_create_device` 建分配器 → `gbm_bo_create` / `..._with_modifiers` 分配 BO → **`gbm_bo_get_fd` 是题眼**：内核侧对应 `dma_buf_export() + dma_buf_fd()`，把一个内核 buffer 对象包装成可被任意进程持有的 fd。

### 2.2 modifier 协商与编码速查

| 值 | 名称 | 性质 |
|----|------|------|
| `0x0000000000000000` | DRM_FORMAT_MOD_LINEAR | 明确线性 |
| `0x0100000000000001` | I915_FORMAT_MOD_X_TILED | tiling |
| `0x0100000000000002` | I915_FORMAT_MOD_Y_TILED | tiling |
| `0x0100000000000009` | I915_FORMAT_MOD_4_TILED | tiling（Xe/gen12+） |
| `0x00ffffffffffffff` | DRM_FORMAT_MOD_INVALID | 未指定，**不是 tiling** |

> ⚠️ `0x...002`（Y_TILED）与 `0x00ff...ff`（INVALID）外观相近但含义相反，极易误判。

真正影响布局的是 **usage 与 modifier 列表的组合**，不是 `GBM_BO_USE_LINEAR` 标志。路径 A 日志里出现 `XX: unsupported modifier, resource creation failed.` / `XXX: resource creation failed`，说明请求 4_TILED 时驱动拒绝了 tiling。

### 2.3 驱动声明布局 vs CPU 侧 mmap 视图（本章最硬的收获）

**先分清两件事**：`gbm_bo_get_modifier()` 返回的是 GPU 硬件内部真实使用的排布；CPU 通过 mmap 看到的是 CPU 侧映射呈现的字节流。二者可以不一致，这不是驱动出错。

**机制一：GTT Fenced Region（主因）**。i915 里 "fence" **不是**执行栅栏（同步 GPU 命令完成），而是**硬件 detiler 对象**，包裹一段 global GTT（Graphics Translation Table）地址范围。内核源码注释原文（`i915_gem_tiling.c`）：

> For X and Y tiling the hardware provides detilers for CPU access, so called fences. Since there's only a limited amount of them the kernel must manage these.

libdrm 行为印证：`tiled` 对象走 GTT mmap（借助 fence 做 detile），`linear` 对象走 CPU mmap（直接映射物理页）。

```c
/* libdrm intel_bufmgr_gem.c */
if (bo_gem->tiling_mode == I915_TILING_NONE)
    ret = map_cpu(bo);   // 线性：直接映射
else
    ret = map_gtt(bo);   // tiled：走 GTT，硬件 detile
```

**局限**：fence 只支持 X/Y tiling，不支持 W/Ys/Yf 等新布局。

**机制二：bit-6 swizzle 的澄清**。它**不是**「CPU 据此计算偏移访问 tiled 数据」的机制，而是 gen3/gen4 时代内存通道交织导致 GPU 与 CPU 对同一物理页地址位解释不一致，内核记录一个 swizzle 模式（bit 6/9/10/11/17 的 XOR 组合）来修正。**BDW（gen8）+ 与 VLV/CHV 已不使用 GPU swizzling**，现代 Intel 平台上这条基本不构成「线性视图」的原因。

```c
/* i915 内核：检测 bit 6 swizzle */
if (INTEL_INFO(dev)->gen >= 8 || IS_VALLEYVIEW(dev)) {
    /* On BDW+, swizzling is not used. */
    swizzle_x = I915_BIT_6_SWIZZLE_NONE;
    swizzle_y = I915_BIT_6_SWIZZLE_NONE;
}
```

**「实时翻译」到底翻译了什么**（两条 mmap 路径必须区分）：

| 映射方式 | 看到的字节流 | 物理内存里的排布 |
|---------|------------|----------------|
| **GTT mmap（经 fence）** | 线性 | **仍然是 tiled**，硬件在访问路径上实时 detile |
| **CPU mmap（直接映射 shmem 页）** | **tiled 原始数据** | tiled，CPU 自己按 tile 公式算地址 |

`mmap(dma_fd, ...)` 走哪条取决于驱动导出时选的 `vm_ops`；本实验观察到线性，说明拿到的是 GTT+fence 的线性视图（或 BO 在 RENDERING 下直接被降级成线性，见下）。

**还有一种可能：BO 本来就被降级成线性**。若 BO 实际是线性，mmap 出来线性是理所当然，根本不涉及 fence detile，而 `gbm_bo_get_modifier()` 返回的 Y_TILED 只是驱动「声明」值。**本实验无法区分**：(a) 真 Y-tiled + GTT fence 线性视图；(b) 降级成线性但修饰符仍报 Y_TILED。两种都成立，数据不能判定是哪一种。

**额外发现：内存可能根本不连续**。同一个 fd 第二次 mmap 得到 `0x7f0082221000`（首次 `0x7f0082224000`），差 `0x3000 = 12288 =` 整个 BO 大小，说明两个映射各有独立页表项、指向同一组物理页——印证零拷贝，也说明 CPU 侧看到的是重映射后的视图。

### 2.4 fd / fdtable / struct file / f_count

`int dma_fd = 3` 不是一块内存、不是全局 ID，而是**本进程 fdtable 里的下标**：

```
本进程 fdtable         内核
  [3] -----------------> struct file  { f_count = 1, f_pos, f_op }
                              |
                              +-----> 那块 12288 字节的内存
```

`close(fd)` = 摘掉 fdtable 项 → `fput()` → `f_count--` → **只有减到 0 才真释放**。这就是 chap10 题 5 那个 GEM `kref` 的同一套思路换了层壳。

⚠️ **fd 号会复用**（实测）：`a=3` → `close(a)` → 新建 `b=3`（复用同一个号）→ 再 `close(a)` 其实关掉了 `b`，查 `b` 得 `errno=9 (Bad file descriptor)`。所以「关完补 `dma_fd = -1;`」不是洁癖。

`dup` / `fork` 继承 / `SCM_RIGHTS` 三者**同构**，区别只在「插到谁的 fdtable」：本进程 / 子进程 / 另一个进程。

### 2.5 fork / exec / CLOEXEC

`fork()` **复制整个进程**：虚拟地址空间（COW 写时复制）、寄存器、stdio 缓冲、**fdtable 整张表**；复制的是**表项**不是档案，父子两个 `3` 都指向同一个 `struct file`，`f_count` 从 1 变 2。

`CLOEXEC`（`MFD_CLOEXEC` / `O_CLOEXEC` / `fcntl(F_SETFD, FD_CLOEXEC)` 三条路最终都设同一个 `FD_CLOEXEC` 位）= **close-on-exec**：进程调 `execve()` 换掉程序映像时，内核自动关掉带标志的 fd。

**关键别混**：`fork` **不触发** CLOEXEC，fd 照样继承；**exec 才触发**（`exec` 只换程序映像，fdtable 保留，内核换完程序后扫描一遍把带标志的 fd 挨个关掉）。日常 `system()` / `posix_spawn()` 是 `fork` + `exec` 连着做，容易把「fd 没了」误归到 fork 头上。

实测对照（两个 memfd：`a=3` 带 `MFD_CLOEXEC`、`b=4` 不带）：

```
=== 场景 1：fork（复制进程，不换程序映像）===
  [fork 子] 继承到 a=3 (F_GETFD=0x1, FD_CLOEXEC=有), b=4 (0x0, 无)
  [fork 子] 读 a 得到 "我是带 CLOEXEC 的内" -> ★ 带 CLOEXEC 的 fd 照样活着

=== 场景 2：fork + execve（内核执行 close-on-exec 扫描）===
    [exec 后] fcntl(3) = -1, errno=9(Bad file descriptor) -> ★ fd 已被自动关闭
    [exec 后] fcntl(4) = 0x0 -> fd 泄漏进新程序了
    [exec 后] 还能从这个 fd 读出: "我是不带 CLOEXEC 的..." (26 字节)
```

注意 `F_GETFD=0x1`：**标志位本身也被 fork 复制了**，只是还没到触发时机。默认带 CLOEXEC 的三个理由：占着 `f_count` 拖到子程序结束才释放、被误用、privileged fd 随 `fork+exec` 降权漏出去。

与题 4 的漂亮对照：题 4 是**只 fork、不 exec**，所以必须手动 `close(dma_fd)` 丢掉继承份；若改成 `fork + execve` helper，父那份带 `MFD_CLOEXEC` 的 fd 会被 exec 自动清掉，而 `SCM_RIGHTS` 传过去的新 fd 默认不带 `FD_CLOEXEC`（要设得给 `recvmsg` 加 `MSG_CMSG_CLOEXEC`），照样能 mmap 读像素——同一个 `struct file` 的两份引用，一份被 exec 清掉、一份留下来。

### 2.6 socketpair + SCM_RIGHTS + cmsg 宏族

`socketpair(AF_UNIX, SOCK_DGRAM, 0, sv)` 得到一对**已连好**的 fd，往一个写另一个能收。`AF_UNIX` 是本机进程间通信、不走网络协议栈；`SOCK_DGRAM` 保消息边界。**为什么非得 Unix domain socket**：`SCM_RIGHTS` 是内核在 AF_UNIX 的 ancillary data 通道里实现的特权，只有这条路内核才肯把 `struct file` 引用「过户」给另一个进程。普通 socket / 管道 / 普通文件都没这个通道。

普通 `send` 只能发字节，`sendmsg` 多带一条「随包附件」通道：

```c
struct msghdr msg;
msg.msg_iov        = &iov;      /* 正常数据（struct iovec = 起始地址 + 长度） */
msg.msg_iovlen     = 1;
msg.msg_control    = cbuf;      /* ★ 附件（ancillary data / control message） */
msg.msg_controllen = sizeof(cbuf);
```

`struct cmsghdr` 是附件的信封，靠 `SOL_SOCKET` + `SCM_RIGHTS` 两个常量告诉内核「我附的是文件描述符」：

| 宏 / 字段 | 作用 |
|---|---|
| `CMSG_FIRSTHDR` | 拿到控制缓冲区里第一个附件头 |
| `CMSG_DATA(c)` | 信封**里面**的数据区（这里塞 `int dma_fd`） |
| `CMSG_LEN(n)` | 「头 + n 字节数据」的长度，填 `cmsg_len` |
| `CMSG_SPACE(n)` | 「头 + n 字节数据 + 尾部对齐填充」，用来**开缓冲区** |
| `CMSG_ALIGN` | 按 `sizeof(size_t)` 对齐（64 位上是 8） |

实测 64 位：`sizeof(int)=4`、`CMSG_LEN(4)=20`、`CMSG_SPACE(4)=24`、`CMSG_ALIGN(1)=8`。**开缓冲区用 24、填长度用 20**。

最有用的视角是「**同一张快递单，父填、子拆**」：`struct msghdr` 两边字段一一对应，父用 `CMSG_FIRSTHDR` 写入 `&dma_fd`、子用 `CMSG_FIRSTHDR` 读出 `rfd` 并校验 `cmsg_level/type`。⚠️ **至少要发 1 字节真实数据**（`dummy='F'`）：不少实现下「只有附件、没有正常数据」的消息不投递；`memset` 清零 `msghdr` / 控制缓冲区也不能省，否则内核读到栈上残留的 `msg_flags` / 脏字节。

**`SCM_RIGHTS` 传的不是整数**：内核按发送进程 fdtable 查 `3` → 找到 `struct file` → `get_file()`（`f_count +1`）→ 在接收 socket 的 pending 队列里挂住这份引用 → `recvmsg` 时给接收进程 fdtable 插新项指向同一个 file。这正是 chap10 题 3 的升级版：**GEM handle 是 per-`drm_fd` 的局部整数，dma-buf fd 是 per-process 的局部下标，两者都不能跨进程直接把整数抄过去，但内核能替它们把底层对象接过去**。

### 2.7 mmap / MAP_SHARED / stride / 零拷贝

```c
mapped = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, dma_fd, 0);
```

`MAP_SHARED` 是关键词：改动对共享同一对象的所有人可见（若 `MAP_PRIVATE` 则是写时复制，父看不到子写的）。它把那 12288 字节的物理页**挂进本进程虚拟地址空间**，返回的是虚拟地址。实测同一 fd 映射两次：`p=0x7f706199a000`、`q=0x7f706195b000` 地址不同，`p[100]=0xAB` 后 `q[100]=0xab`——**两个虚拟地址、一份物理内存、中间零 `memcpy`**，这就是零拷贝。

- **stride / pitch**：一行占多少字节，真实驱动要对齐（60×4=240 → 256），算行地址必须用 `base + y*stride`，绝不能用 `y*width*BPP`；`BPP=4` 是 ARGB8888 每像素 4 字节。
- **`munmap(m, size)` 后再读 `c[0]` 就是悬空指针**（实测 `sig=11`）：对象得活到最后一个使用者放手，和 chap10 题 4「`pthread_join` 防后台线程读悬空 fence」、题 5「kref 保活到 retire」是同一条纪律。
- `ftruncate(fd, size)` 给 memfd 定大小，否则 mmap 越界 SIGBUS。

### 2.8 stdio 缓冲 / _exit / waitpid / errno（题 4 的护栏）

glibc 的 `printf` 先写用户态 stdio 缓冲区，攒够了才 `write(1, ...)`：`_IONBF` 立刻写（stderr 默认）、`_IOLBF` 遇 `\n`（stdout 连终端）、`_IOFBF` 满/flush/正常退出（**stdout 重定向到文件或管道**）。

`fork` 会连缓冲区一起复制，于是出两种事故（stdout 重定向到文件实测）：子用 `_exit` 时 `[before-fork]` 出现 **1** 次（缓冲副本被丢弃）；子用 `exit` 时出现 **2** 次（子 flush 了复制来的副本）；还有第三种——`_exit` 不 flush，子那几行打印**整段消失**。所以fork 前 `setvbuf(stdout, NULL, _IONBF, 0)` + `fflush(NULL)`、`_exit` 前再 `fflush(NULL)` 一起上。⚠️ `setvbuf` 必须在任何 I/O 之前调。

配套的一套小词：

| | 干嘛 |
|---|---|
| `_exit(n)` | 直接进内核退出，**不 flush stdio、不跑 atexit** |
| `waitpid(pid, &st, 0)` | 父等子结束、回收僵尸、拿退出状态 |
| `WIFEXITED` / `WEXITSTATUS` | 「是正常退出的吗」/「退出码几」；`code=0` = 像素一致 |
| `WIFSIGNALED` / `WTERMSIG` | 「是被信号杀的吗」/「哪个信号」；`sig=11` 即段错误 |
| `errno` / `strerror(errno)` | 上次系统调用失败的原因码 / 转成人话；线程局部，只在调用刚返回 -1/NULL 时有效 |

### 2.9 与后续章节的衔接

- **`DMA_BUF_IOCTL_SYNC`**（`<linux/dma-buf.h>`）：GPU 写完交给 CPU 读（或反过来）前后各发一次 `DMA_BUF_SYNC_START/END`，做 cache 一致性。GPU 与 CPU 各有 cache，不显式同步可能读到旧数据。路径 B 的 memfd 完全不需要。
- **dma_resv / implicit sync**：BO 上挂读写 fence，KMS 要显示这块 buffer 得等前一个写 fence signaled，否则内存没被释放但内容还是旧的（chap12）。
- **render node vs card0**：`renderD128` 只渲染/计算，`card0` 才能 KMS modeset。
- `<sys/socket.h>` / `<sys/wait.h>` / `<sys/mman.h>` 全是 **libc 自带**头文件，跟 gbm/libdrm 无关，所以加题 4/5 的实验**编译命令一个字不用改**。

---

## 三、对应 Mesa 真实源码

> 路径基于 Mesa 25.2.8 源码树布局；若本地版本目录不同，用文末的 `grep` 命令按函数名定位。

| 本案例动作 | Mesa 25.2.8 / libdrm / 内核 |
|---|---|
| `open("/dev/dri/renderD128")` | DRM render node fd；内核 `drivers/gpu/drm/drm_drv.c` |
| `gbm_create_device` | `src/gbm/main/gbm.c` → `gbm_create_device()`；DRI backend 在 `src/gbm/backends/dri/gbm_dri.c` |
| `gbm_bo_create` / `..._with_modifiers` | `src/gbm/main/gbm.c`；`src/gbm/backends/dri/gbm_dri.c` 的 `bo_create` / `bo_create_with_modifiers` |
| **※ `gbm_bo_get_fd`** | `src/gbm/main/gbm.c` → `gbm_bo_get_fd()` → backend `gbm_dri_bo_get_fd()`；内核 `dma_buf_export()` + `dma_buf_fd()`（`drivers/dma-buf/dma-buf.c`），或 `drm_gem_dmabuf_export()`（`drivers/gpu/drm/drm_prime.c`） |
| `gbm_bo_get_modifier` / `gbm_bo_get_stride` | `src/gbm/main/gbm.c`；backend `src/gbm/backends/dri/gbm_dri.c` |
| `resource_get_handle(WINSYS_HANDLE_TYPE_FD)` | 钩子定义在 `src/gallium/include/state_tracker/drm_driver.h`；iris winsys `src/gallium/winsys/iris/drm/iris_bufmgr.c` → `iris_bo_export_dmabuf()` |
| `eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT, ...)` | `src/egl/drivers/dri2/egl_dri2.c` → `dri2_create_image_dma_buf()` |
| `drmModeAddFB2WithModifiers()` | libdrm `xf86drmMode.c`；内核 `drivers/gpu/drm/drm_framebuffer.c` |
| stride / offset / modifier → KMS | `struct drm_mode_fb_cmd2`；`DRM_IOCTL_MODE_ADDFB2` |
| `mmap(dma_fd)` | 内核 `dma_buf_mmap()`（`drivers/dma-buf/dma-buf.c`），i915 侧 `drivers/gpu/drm/i915/gem/i915_gem_dmabuf.c` |
| GTT fence / detiler 注释 | `drivers/gpu/drm/i915/gem/i915_gem_tiling.c`；libdrm `intel/intel_bufmgr_gem.c` 的 `map_cpu` / `map_gtt` |
| `close(fd)` → `dma_buf_put()` | `drivers/dma-buf/dma-buf.c`；GEM 侧 `drm_prime_handle_to_fd_ioctl` / `drm_prime_fd_to_handle_ioctl`（`drivers/gpu/drm/drm_prime.c`） |

本地定位命令：

```bash
grep -rn 'gbm_bo_get_fd\|gbm_dri_bo_get_fd' src/gbm/
grep -rn 'WINSYS_HANDLE_TYPE_FD\|resource_get_handle' src/gallium/
grep -rn 'dma_buf_export\|DMA_BUF_IOCTL_SYNC' /usr/include/linux/
nm -D /usr/lib/x86_64-linux-gnu/libgbm.so.1 | grep modifier
```

**真实 API 对照表**：

| 本案例 | 真实世界 |
|--------|---------|
| `open(/dev/dri/renderD128)` | DRM render node fd |
| `gbm_create_device` | 创建 GBM buffer 分配器 |
| `gbm_bo_create` / `..._with_modifiers` | 内核 GEM/TTM 分配 BO |
| **※ `gbm_bo_get_fd`** | `dma_buf_export()` + `dma_buf_fd()` |
| stride / offset / modifier | `AddFB2WithModifiers` 的参数（KMS） |
| `mmap(dma_fd)` | CPU 访问：`dma_buf_mmap` + `DMA_BUF_IOCTL_SYNC` |
| fd 传给别的进程 | `SCM_RIGHTS` / `EGL_EXT_image_dma_buf_import` |
| `close(fd)` | `dma_buf_put()`，引用计数归零才释放 |

Mesa 侧对应点：winsys 的 `resource_get_handle(TYPE_FD)`、EGL 侧 `eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT, ...)`、KMS 侧 `drmModeAddFB2WithModifiers()`。

---

## 四、面试可讲点

以下每条都要能用**自己的话**复述，括号内是一句话版本。

1. **GBM 在图形栈里的位置**（headless 下 `render node → gbm_create_device → gbm_bo_create → gbm_bo_get_fd`，把 GPU BO 变成通用 fd）
2. **dma-buf 为什么能跨设备零拷贝**（导出的是 `struct dma_buf` + fd，不是内存副本；importer 各自 mmap 同一批物理页）
3. **modifier 是协商结果**（传列表 = 「我能接受哪些」，只有 `gbm_bo_get_modifier()` 返回值是事实；三种结局：照办 / 降级 LINEAR / INVALID）
4. **`0x...002` 与 `0x00ff...ff` 的区别**（Y_TILED 是 tiling，INVALID 是「没表态」，按线性处理）
5. **Intel RENDERING 隐含线性**（去掉 `GBM_BO_USE_LINEAR` 无变化；tiling 主要给 SCANOUT / 显示引擎用）
6. **modifier 声明布局 ≠ CPU mmap 视图**（GTT fence 是硬件 detiler，不是执行栅栏；物理内存仍可 tiled，CPU 看到线性）
7. **两条 mmap 路径**（GTT+fence 实时 detile 见线性；CPU 直接映射 shmem 页见 tiled 原始字节，要自己算 tile 地址）
8. **为什么不能用 mmap 读回验证 tiling**（真 tiled 与被降级两种情形在 Intel 上都可能呈现线性，实验数据无法区分）
9. **fd / fdtable / struct file / f_count 三层模型**（fd 是局部下标 = 目录项，file 是 inode，`close` 只减引用，归零才释放）
10. **`dup` / `fork` 继承 / `SCM_RIGHTS` 是同一件事**（都是给同一个 `struct file` 的 `f_count +1`，区别在插到谁的 fdtable）
11. **`CLOEXEC` 只对 exec 生效**（fork 复制 fdtable 连标志位一起复制；exec 换程序映像后内核扫描关带标志的 fd；`system()` 是两步连着跑容易误判）
12. **`SCM_RIGHTS` 为什么必须走 AF_UNIX socketpair**（ancillary data 通道是内核过户 `struct file` 引用的唯一合法路径，传的不是整数）
13. **`CMSG_SPACE` 与 `CMSG_LEN`**（开缓冲区用带对齐填充的 SPACE=24，填 `cmsg_len` 用 LEN=20；至少要搭 1 字节真实数据）
14. **`MAP_SHARED` 与零拷贝**（两个虚拟地址、一份物理页、零 `memcpy`；`stride` 算行地址，`munmap` 后别再读）
15. **stdio 缓冲 + `_exit` + `waitpid`**（fork 复制缓冲，`exit` 会重打、`_exit` 会丢输出，用 `_IONBF` + `fflush` 三件套；退出码是判定出口）
16. **与 fence / 隐式同步的衔接**（`DMA_BUF_IOCTL_SYNC` 管 cache 一致性，`dma_resv` 挂读写 fence 管执行顺序；chap12 展开）

---

## 五、课后验证参考

> 本节为配套练习册答案区整理的自查结论，**需自行改代码跑一次验证**。已补入「课后动手 4：fork + SCM_RIGHTS 跨进程零拷贝」「课后动手 5：fd 引用计数」的知识点与实测结论。

### 5.0 运行前先修的代码项

| 项 | 问题 | 改法 |
|---|---|---|
| 第 88 行笔误 | `printf("...（widt*bpp = %d，...）")` | `width*bpp` |
| modifier 打印 | `mod_name[i]` 是**请求值**下标，且 `gbm_bo_get_modifier` 是函数名不是调用 | 拆成「请求 modifier : %s (0x%016llx)」+「实际 modifier : 0x%016llx (%s)」，用 `mod_desc()` 区分 LINEAR / Y_TILED / INVALID |
| 请求循环变量类型 | `const char* mod = mods[i];`（把 `uint64_t` 赋给 `const char*`），且 `count` 传了下标 `i` | `uint64_t mod[1] = { mods[i] };` + `gbm_bo_create_with_modifiers(..., mod, 1)` |
| libgbm 版本降级 | 21.2.6 的 `.so` 可能没有 `gbm_bo_create_with_modifiers2` | `nm -D /usr/lib/x86_64-linux-gnu/libgbm.so.1 \| grep modifier`；只有 5 参版本就去掉 usage 参数：`gbm_bo_create_with_modifiers(gbm, BO_W, BO_H, GBM_FORMAT_ARGB8888, &mods[i], 1)` |

| libgbm 版本 | 可用接口 | 能否指定 usage |
|------------|---------|--------------|
| ≥ 21.2 | `gbm_bo_create_with_modifiers2` | 能 |
| 18.1 ~ 21.1 | `gbm_bo_create_with_modifiers` | 不能 |
| < 18.1 | 只有 `gbm_bo_create` | 不能 |

无 modifiers 接口时，用 `GBM_BO_USE_SCANOUT` 代替 `LINEAR`，让驱动自己挑 tiling。

### 5.1 课后动手 4：fork + SCM_RIGHTS 把 dma-buf fd 发给子进程

**改动点**（两题都做成公共函数，插在 `write_and_verify(mapped, stride);` 之后各调一次，`dma_fd` / `stride` / `size` 全在作用域里，不用改 main、不用改函数签名、不用动 `out:` 释放逻辑）：

```c
#include <sys/socket.h>   /* socketpair / sendmsg / recvmsg / SCM_RIGHTS / CMSG_* */
#include <sys/wait.h>     /* waitpid / WIFEXITED / WEXITSTATUS */

(void)scm_rights_experiment(dma_fd, stride, size, "路径 A：真实 GBM / dma-buf");
(void)scm_rights_experiment(dma_fd, stride, size, "路径 B：模拟 BO");
```

函数骨架（父发 / 子收，注意 `fork` 返回两次，是**同一份 .c 被两个进程同时跑**）：

```c
pid = fork();
if (pid == 0) {                       /* 子 */
    close(sv[0]);
    close(dma_fd);                    /* ★ 丢掉 fork 继承来的那份 */
    recvmsg(sv[1], &rmsg, 0);
    cmsg = CMSG_FIRSTHDR(&rmsg);      /* 校验 SOL_SOCKET / SCM_RIGHTS */
    memcpy(&rfd, CMSG_DATA(cmsg), sizeof(rfd));
    m = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, rfd, 0);
    ...                               /* 读中心像素比对 */
    _exit(ok ? 0 : 5);
}
close(sv[1]);                         /* 父 */
... CMSG_FIRSTHDR(&msg); c->cmsg_type = SCM_RIGHTS; ...
sendmsg(sv[0], &msg, 0);
waitpid(pid, &st, 0);
```

**实测输出**（走路径 B，无 render node）：

```
memfd fd=3 stride=256 size=12288
  写入后读回中心像素（x=30，y=24）=（120, 120, 200, 255）
  [parent] sendmsg(SCM_RIGHTS, dma_fd=3) + 1 字节 dummy 'F'
  [child] 已 close 继承的 fd；recvmsg 收到新 fd=3
  [child] mmap(收到的 fd) -> 0x7f9088472000，中心像素=(120,120,200,255)
  [child] 期望 B=120 G=120 R=200 A=255 -> √ 跨进程零拷贝成立
  [parent] 子进程退出码 = 0
```

**自查结论**：

- `sendmsg` 的 `msg_control` 里塞的是 `int dma_fd`，但内核**不会把 3 这个数字抄给子进程**；它按发送进程 fdtable 查到 `struct file` → `get_file()` → 在 recvmsg 时给接收进程 fdtable 插一项指向同一个 file。**传的是引用，不是整数**。
- `f_count` 时间线：`memfd_create`(1) → `fork` 继承(2) → 子 `close` 继承份(1) → 父 `sendmsg` 内核代持(2) → 父若立刻 `close` 自己那份(1，仍活着) → 子 `close(rfd)`(0，**此时才释放**)。
- **零拷贝的证据**是「两个虚拟地址、同一批物理页」：父 `mapped` 与子 `m` 地址不同，但中心像素都是 `(120,120,200,255)`（B=30×4=120、G=24×5=120、R=200、A=255），中间没有任何 `memcpy`。源码里「同一个 fd 第二次 mmap」是同进程版，这题是跨进程版。

**四个必讲点**：

1. **子必须 `close(dma_fd)` 继承份**。不关的话 fork 本身就把 fd 复制过去了，实验退化成「验证 fork 继承」。实测变体：保留继承份时收到 `fd=4`（号换了），关掉时内核把空出的 `3` 又填回去——**号码相同或不同都不重要**，它只是接收进程 fdtable 的局部下标。
2. **至少要发 1 字节真实数据**（`dummy='F'`）。纯 ancillary data、没有 `msg_iov` 的消息在部分实现上不投递；`CMSG_SPACE` 开缓冲区、`CMSG_LEN` 填 `cmsg_len`。
3. **三个生命周期坑**：`munmap` 后别再读 `c[...]`（先算 `int ok` 再 unmap，否则 `WIFSIGNALED=1 sig=11`）；子用 `_exit` 而非 `exit`，但 `_exit` 不 flush stdio，需 `setvbuf(_IONBF)` + `fflush(NULL)` 三件套；`waitpid` 的退出码当判定用（0 = 像素一致）。
4. **各关一端 socket**：fork 后父子各有两根，都留着就是两台对讲机互相开着；各关一端形成父 `sv[0]` ↔ 子 `sv[1]` 单向。

**路径 A 上的两个口径修正**：

- `mods[]` 顺序是 `4_TILED → Y_TILED → LINEAR`，真机上大概率第一个就成功，BO 是 tiled 布局；这时按 `stride` 当线性图像读，父自己 `write_and_verify` 就已经对不上了（`dump_probe` 是为检测这个写的）。想干净看零拷贝，实验时把 `mods[]` 只留 `DRM_FORMAT_MOD_LINEAR`，或按 `modifier != DRM_FORMAT_MOD_LINEAR` 跳过线性像素判定。
- CPU 访问前后建议做 `DMA_BUF_IOCTL_SYNC`（`<linux/dma-buf.h>`，`DMA_BUF_SYNC_START/END`）；真实 dma-buf 在 GPU 写过之后交给 CPU 读需要显式 cache 同步，路径 B 的 memfd 完全不需要。

### 5.2 课后动手 5：dup 后 close 一次，看另一份 fd 是否仍可用

**改动点**：公共函数 `dup_refcount_experiment(dma_fd, stride, size, tag)`，同样挂在两条路径的 `write_and_verify` 之后，编译命令不变。

```c
alias = dup(dma_fd);
fstat(dma_fd, &a); fstat(alias, &b);        /* 证据1：同一底层对象 */
lseek(alias, 123, SEEK_SET);                 /* 证据2：共享 f_pos（仅 memfd 路径） */
close(alias);
m = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, dma_fd, 0);
...                                          /* 证据3：仍读到原像素 */
```

**实测输出**：

```
  dup(3) -> 4（fd 号不同，指向同一个 struct file）
  fstat: st_dev 相同 st_ino 相同 -> 同一底层对象
  lseek(alias, 123, SEEK_SET) -> 123；原 fd 当前偏移 = 123 -> √ 同一个 struct file（共享 f_pos）
  close(4) 之后，原 fd 3 仍应可用
  mmap(原 fd) -> 中心像素=(120,120,200,255) √ 仍可用
```

**自查结论**：

- 这题和 chap10 题 5「BO 被用户态释放了内核靠什么兜底」是**同一套思路换了层壳**：

| chap10 题 5（GEM） | 本题（dma-buf） |
|---|---|
| GEM handle = per-`drm_fd` 的 idr 键 | dma-buf fd = per-process 的 fdtable 下标 |
| `drm_gem_object` + `kref` | `struct dma_buf` + `struct file` 的 `f_count` |
| `drm_gem_close()` → 删 idr + `put()` | `close(fd)` → 删 fdtable 项 + `fput()` |
| job retire 才 `put` 归零释放 | 最后一个 importer / fd 放手才 `dma_buf_put()` 释放 |

- `lseek` 这条最值钱：区分「**`dup` 同一个 `struct file`（共享 `f_pos`）」和「**`open` 同一路径两次得到两个独立 `struct file`（f_pos 各管各的）**」。类比文件系统：`dup` 加硬链接，`close` 是 unlink，链接数归零才删 inode。
- ⚠️ **真机口径**：dma-buf 的 `file_operations` 里 `.llseek = noop_llseek`，`lseek` 返回 0 且不维护偏移，所以这条证据**只在 memfd 路径成立**（代码里用 `strstr(tag, "模拟")` 限住）。别看到这个差异以为引用计数不成立——`fstat` 和 `mmap` 读像素两条在两种路径上都成立。
- **反向版本**（题目字面那种）：把 `close(alias)` 换成 `close(dma_fd)`、后面全用 `alias`，语义完全对称，而且正是题 4「父 sendmsg 后 close 自己那份、子照样能用」的同款。⚠️ 关完要补 `dma_fd = -1;`，否则路径函数 `out:` 里那句 `if (dma_fd >= 0) close(dma_fd);` 会重复 close（见 2.4 的 fd 号复用坑）。

### 5.3 两题概念速查（必须懂 vs 记一句）

| 必须真正懂（否则两题读不通） | 只需记一句 |
|---|---|
| fd → fdtable → `struct file` → `f_count` | `socketpair` = 本机对讲机，是 SCM_RIGHTS 唯一合法通道 |
| `fork` 复制 fdtable、**COW**、子必须 close 继承份 | `iovec` = 一段内存的「地址 + 长度」 |
| `SCM_RIGHTS` 是**内核过户引用**，不是抄整数 | `CMSG_SPACE` 开缓冲 / `CMSG_LEN` 填长度（实测 24 / 20） |
| `MAP_SHARED` + mmap = 同一物理页、零 `memcpy` | `SOL_SOCKET` + `SCM_RIGHTS` 是两个识别常量 |
| `stride` 算行地址、`munmap` 后别再读 | `setvbuf(_IONBF)` / `fflush` / `_exit` 三件套只为输出不丢不重 |
| `dup` 共享 `f_pos`、`close` 只减引用 | `noop_llseek`：真 dma-buf 上 lseek 不动偏移 |
| `errno` / `strerror`、退出状态宏 | `MFD_CLOEXEC`：只对 exec 生效，对 fork 不生效 |

**一条主线**：两题从头到尾只做了一件事——让另一个进程的 fdtable 里多出一项，指向同一个 `struct file`；`fork`、`socketpair`、`sendmsg`、`cmsg`、`SCM_RIGHTS` 全是「怎么合法地把这张号牌递过去」，`dup` 是同进程简写，`mmap` 是拿到号牌后「给同一间仓库开一扇新门」，`stdio` / `_exit` / `waitpid` / `errno` 全是这趟路上别把输出和对象搞丢的护栏。

### 5.4 仍待查证

以下三项本实验**未能确定**，不宜作为结论写入，需查对应平台驱动文档或内核源码：

1. **本实验的 BO 到底是真 Y-tiled 还是被降级成线性**（2.3 的 (a)/(b) 二选一）。验证方法：查 `drmModeGetFB2` 或 `/sys/class/drm/card0/` 下 modifier 信息，或用 `intel_gpu_top` / `i915_gem_objects` debugfs 看实际 tiling。
2. **4_TILED 请求被拒的具体原因**：平台代际不支持？用途限制？还是尺寸 60×48 太小？
3. **dma-buf mmap 在本平台走的是 GTT 路径还是 CPU 直接映射**（2.3 表格里那条）。需查 Mesa winsys 的 `resource_get_handle` 与 i915 的 `gem_mmap_offset` 实现。

### 5.5 建议动手顺序

**先只跑题 5**（没有 fork、没有 socket，只验证 2.4 / 2.7 / 5.2 三层）、看懂 `dup(3)→4`、`fstat st_ino 相同`、`close(4)` 后仍可用；**再跑题 4**，那时只是在已经懂的地基上多加了「把号牌递给另一个进程」一层，不会一次被八个词砸晕。

> 下一步：用纯 C 模拟 dma-buf 完整的 exporter / importer / sg_table / refcount / fence 生命周期。
