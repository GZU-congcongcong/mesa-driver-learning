# Mesa 图形栈动手练习

一套围绕 Mesa 3D 图形栈的观察型练习。目标不是写出能跑的渲染器，
而是在每一层撕开一个口子，看清楚 GPU 驱动从 API 调用到硬件命令到底经历了什么。

## 练习清单

| 编号 | 主题 | 核心问题 |
|---|---|---|
| ex01 | 环境搭建与 debug 构建 | 怎么把一个 Mesa 构建跑起来并能单步 |
| ex02 | GLX/EGL 上下文创建 | 一个 OpenGL 上下文是怎么诞生的 |
| ex03 | 着色器编译与 IR | GLSL 经过几道转换才变成机器码 |
| ex04 | 状态跟踪与原子 | 为什么 glEnable 不是一个函数调用那么简单 |
| ex05 | 资源与内存管理 | buffer object 的生命周期与所有权 |
| ex06 | 绘制调用到命令缓冲 | 一次 draw 在驱动里留下什么痕迹 |
| ex07 | 瓦片化光栅化 | GPU 为什么把屏幕切成小块来画 |
| ex08 | 纹理与采样 | 格式、swizzle、采样器状态的真相 |
| ex09 | 三角形光栅化模拟 | 自己实现一个软光栅，理解重心坐标与剔除 |
| ex10 | 命令流与环形缓冲 | 驱动怎么攒批、怎么提交给 GPU |

## 通用约定

**目录结构**

```
exNN/
├── README.md        # 本练习说明
├── src/             # 源码
└── build/           # 构建产物（.gitignore 忽略）
```

**构建**

```bash
meson setup build -Dbuildtype=debug -Db_sanitize=address,undefined
ninja -C build
```

`-Db_sanitize=address,undefined` 强烈建议保留。图形代码里越界和未定义行为极常见，
不加 sanitizer 你看到的诡异现象会无从解释。

**调试**

```bash
export MESA_DEBUG=1
export LIBGL_DEBUG=verbose       # 传统 GL 路径
export GALLIUM_HUD=fps,gpu       # Gallium 前端的即时信息
gdb --args ./build/ex01
```

`MESA_DEBUG=1` 会让 Mesa 把内部警告打到 stderr，很多“画不出来”的问题
第一步就是看这些输出。

## 怎么使用这套练习

1. 先读 README 里的背景，不要跳过。
2. 动手前先预测一遍输出，再跑，再对比。预测错了才是真正学到东西的地方。
3. 每道题做完后回头改一个参数重跑，观察变化——单点验证没有观察变化有价值。
4. 卡住时优先查 Mesa 源码而不是搜索引擎。
   `src/mesa/`（核心）、`src/gallium/`（Gallium 框架）、
   `src/intel/`（Intel 驱动）、`src/amd/`（AMD 驱动）是最常去的四个目录。

## 关于难度

ex01–ex03 是环境与应用层，大约各 1–2 小时。
ex04–ex06 进入驱动内部，需要边读源码边做，每道 3–5 小时。
ex07–ex10 是算法与数据流模拟，可以脱离真实 Mesa 独立完成。

如果时间有限，优先级是 **ex09 → ex10 → ex06**。
这三个串起来正好是“一个三角形怎么变成 GPU 命令”的完整链路。
