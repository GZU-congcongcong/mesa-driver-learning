# ex02 GLX/EGL 上下文创建

## 目标

追踪一个 OpenGL 上下文从 `glXCreateContextAttribsARB` 到驱动内部
真正分配资源的完整路径，搞清楚“上下文”到底是什么。

## 背景

很多人以为上下文就是几个函数指针。实际上它是一个包含以下内容的大结构体：

- 当前所有 GL 状态（纹理绑定、混合函数、视口……）
- 一个命令缓冲（st_context 里的 draw buffer）
- 驱动侧的硬件状态对象
- 与显示服务器的连接（GLX）或原生平台层（EGL）

 Mesa 里这条链路大致是：

```
glXCreateContextAttribsARB
  → dri3_create_context
    → driCreateNewScreen2 / driCreateContextAttribs
      → st_api_create_context        (Gallium 状态跟踪器)
        → pipe->create_context       (驱动具体实现)
```

关键中间层是 **st（state tracker）**：它把 GL 语义翻译成 Gallium 的
`pipe_context` 接口。理解这一层，后面 ex04 的状态跟踪才好读。

## 动手

### 1. 最小 GLX 程序

写一个只创建上下文、不发任何绘制命令的程序：

```c
Display *dpy = XOpenDisplay(NULL);
int attr[] = { GLX_CONTEXT_MAJOR_VERSION_ARB, 3,
               GLX_CONTEXT_MINOR_VERSION_ARB, 3, None };
GLXContext ctx = glXCreateContextAttribsARB(dpy, fbconfig, NULL, True, attr);
```

**成功标志**：`ctx != NULL`，且 `glXMakeCurrent` 返回 True。

### 2. 加追踪断点

```gdb
break driCreateContextAttribs
break st_create_context
break softpipe_create_context
```

跑起来，观察调用顺序。**注意参数**：`api` 字段会告诉你请求的是
GL、GLES1 还是 GLES2，对应 Mesa 里三套不同的 API 表。

### 3. 观察上下文内容

在 `st_create_context` 返回后打印：

```gdb
p *st
p st->pipe
```

`st_context` 里的 `pipe` 指针就是驱动实例。你可以在这里看到
`st->const_data`、`st->defaults` 等初始状态。

### 4. 对比 EGL

同样的事情用 EGL 再做一遍，把断点换成：

```gdb
break dri2_create_context
```

注意它和 GLX 路径在 `driCreateContextAttribs` 处汇合——说明上层差异
在进入 DRI 之后就消失了。

## 课后动手

1. 请求一个不存在的版本（比如 4.9），记录驱动返回什么、错误码是什么。
   理解版本协商的实际行为。

2. 在程序里连续创建两个上下文，用 `glXMakeCurrent` 在两者间切换，
   观察 `st_context` 指针是否变化。解释为什么 GL 状态是
   per-context 而不是全局的。

3. 用 `strace -e trace=openat,ioctl ./a.out` 找出上下文创建过程中
   打开了哪些设备节点（通常是 `/dev/dri/renderD128`）。这关系到
   ex10 里 ioctl 的真实形态。

4. 读 `src/gallium/auxiliary/dril/` 或直接看
   `src/gallium/state_trackers/dri/dri_context.c`，找出
   `st_create_context` 里对 `pipe_screen->get_param` 的调用，
   列出它查询了哪些能力位。

## 常见坑

- **X server 没起**：在纯 SSH 会话里 GLX 会失败。用 EGL 的
  surfaceless 平台（`EGL_PLATFORM_SURFACELESS_MESA`）绕过。
- **驱动报 "failed to create context"**：多半是 LLVM 版本不匹配，
  回 ex01 检查软件驱动是否真的构建成功。
