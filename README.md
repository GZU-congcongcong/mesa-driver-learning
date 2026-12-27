# Mesa 图形驱动学习记录

3 年图形上层（ANGLE / D3D11 / PAG）工程师转 Linux 图形驱动的学习实践。
从 EGL 调用层逐层下探到 Mesa 用户态驱动、Gallium 中间层与 DRM/KMS 内核接口。

## 进度

| Chapter | 主题 | 状态 |
|---|---|---|
| 01 | 环境与 GL 最小基线 | done |
| 02 | hello-egl | done |
| 03 | triangle | done |
| 04 | EGL platform / context | done |
| 05 | 源码定位 / 符号解析 | done |
| 06 | dispatch / dlsym | done |
| 07 | Gallium pipe-context / CSO | done |
| 08 | Shader 编译 / NIR | done |
| 09 | 软渲染后端 | done |
| 10 | 命令流 / caps | done |
| 11–15 | gbm / dmabuf、fence、offscreen / debug / unittest & build | 待推进 |

## 每章结构

`exNN/` 目录含源码（`.c` / `.sh`）与 `README.md`。每章 README 统一组织为：

- **打通了什么** — 本章目标与结论
- **关键机制** — 面试可讲的机理与易错点
- **对应 Mesa 真实源码** — 具体文件路径与函数（基于 Mesa 25.2.8）
- **面试可讲点** — 能用自己话复述的考察点
- **课后验证参考** — 配套练习册答案区整理的自查结论，需自行改代码跑一次验证

## 说明

- 构建产物与临时文件已由 `.gitignore` 排除。
- 各章「课后验证参考」为配套学习材料的自查结论，面试前需自行复述并配合真实运行结果。
