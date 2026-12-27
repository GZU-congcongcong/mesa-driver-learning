# ex01 环境搭建与 debug 构建

## 目标

拿到一个**能单步调试**的 Mesa 构建，并确认你的程序真的在用自建的
`libGL.so`，而不是系统的那一份。

这是整套练习的地基。后面每一章都要进去看内部状态，地基不牢会浪费大量时间。

## 背景

Linux 上同时存在多份 Mesa：

- 发行版预装的 `/usr/lib/x86_64-linux-gnu/dri/*.so`
- 你用包管理器装的 `mesa-vulkan-drivers`、`libgl1-mesa-dri`
- 你自己 meson 构建的 build 目录

`LD_LIBRARY_PATH` 和 `LIBGL_DRIVERS_PATH` 决定谁被加载。加载错了不会报错，
只会默默跑在你没改过的那份代码上——然后在调试器里发现断点永远打不中。

## 动手

### 1. 安装依赖

```bash
sudo apt build-dep mesa
sudo apt install meson ninja-build pkg-config \
    libdrm-dev libx11-xcb-dev libxcb-dri3-dev \
    wayland-protocols valgrind gdb
```

`build-dep mesa` 会按你当前发行版版本把编译依赖一次装齐，比手工一个个猜靠谱。

### 2. 配置并构建

```bash
git clone https://gitlab.freedesktop.org/mesa/mesa.git
cd mesa
meson setup build \
    -Dbuildtype=debug \
    -Dgallium-drivers=softpipe,llvmpipe \
    -Dvulkan-drivers=swrast
ninja -C build
```

只开 `softpipe` 和 `llvmpipe` 两个软件驱动：编译快（约 3–5 分钟），
而且完全不依赖你的真实 GPU，行为可复现。这对做练习是优势。

### 3. 确认加载的是自己构建的那份

```bash
export LD_LIBRARY_PATH=$PWD/build/src/mesa:$LD_LIBRARY_PATH
export LIBGL_DRIVERS_PATH=$PWD/build/src/gallium/targets/dri
export GALLIUM_DRIVER=llvmpipe

LIBGL_DEBUG=verbose glxinfo | grep -i "opengl renderer"
```

期望看到 `llvmpipe` 字样，且 `LIBGL_DEBUG` 的输出里出现的 `.so` 路径
指向你的 build 目录。

### 4. 单步验证

```bash
gdb --args glxinfo
```

```gdb
break st_DrawArrays
run
```

能在 `st_DrawArrays` 停下，说明环境通了。

## 课后动手

1. 把 `-Dbuildtype=debug` 改成 `debugoptimized` 重新构建，对比
   单步时变量能否正常打印、断点是否还打得中。理解 debug 和
   debugoptimized 的实际差异（`-O0` vs `-O2 -g`）。

2. 故意不设 `LIBGL_DRIVERS_PATH`，跑 `LIBGL_DEBUG=verbose glxinfo`，
   记录它实际加载了哪个驱动路径。把这个输出保存下来，后面几章
   遇到“改了代码没效果”时回来看。

3. 用 `LD_DEBUG=libs glxinfo 2>&1 | grep -i "libGL"` 追踪动态库
   搜索顺序，写出你系统上完整的查找路径链。

4. 尝试关掉 `GALLIUM_DRIVER` 环境变量，再跑一次，观察它默认选了
   哪个驱动，并解释原因。

## 常见坑

- **meson 报找不到 llvm**：软件驱动需要 LLVM，装 `llvm-dev` 后再
  重新 `meson setup`，注意是重新 setup 而不是 ninja。
- **`ninja` 编译到一半 OOM**：并行度太高，用 `ninja -C build -j4`。
- **断点打不中且提示 "Make breakpoint pending"**：多半是加载了
  系统库，回到第 3 步确认路径。
