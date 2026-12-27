# ex08 纹理与采样

## 目标

搞清楚纹理对象在 Mesa 内部的真实形态，尤其是
**为什么 `GL_RGBA8` 和 `GL_RGB8` 在驱动里可能长得完全不一样**。

## 背景

纹理是 GL 里最容易产生“我以为”的对象。几个常见误解：

- 以为 `internalFormat` 和 `format` 是同一件事（前者是存储格式，
  后者是客户端数据类型）
- 以为调用 `glTexImage2D` 后数据在显存里是连续一行行的
  （实际上有 row stride 和 tiling）
- 以为格式不对会报错（实际上驱动可能内部重写格式）

Mesa 里纹理的核心对象是 `struct gl_texture_object`，它持有
一组 `struct gl_texture_image`。后者经过 `st_texture_image`
转换后变成 `pipe_resource`。

## 动手

### 1. 观察格式重写

```c
glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 64, 64, 0, GL_RGB, GL_UNSIGNED_BYTE, data);
```

断点 `st_texture_image_data`，打印最终的 `tmpl.format`。
你会发现它**不一定是 PIPE_FORMAT_R8G8B8_UNORM**——很多驱动
会直接升到 RGBA 变体，因为硬件不支持 3 通道格式。

### 2. 观察 swizzle

`pipe_sampler_view` 里有 `swizzle_r/g/b/a` 四个字段。
GL 的 `GL_TEXTURE_SWIZZLE_*` 最终落在那里。

```c
glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_GREEN);
```

跟踪它如何变成 `PIPE_SWIZZLE_G`。

### 3. 观察采样状态

```gdb
break st_atom_sampler.c
```

`st_atom_sampler.c` 把 GL 的 `TEXTURE_MIN_FILTER`、`WRAP_S` 等
打包成 `pipe_sampler_state`。注意 `wrap` 被压缩成了最多 4 个
模式——驱动只实现了一部分。

### 4. 观察 mipmap 存储

```c
glGenerateMipmap(GL_TEXTURE_2D);
```

断点 `st_GenerateMipmap`，看每一级 level 是否真的创建了独立的
`pipe_resource`。llvmpipe 会，但有些硬件用单一连续分配。

## 课后动手

1. 创建 64×64 的 `GL_RGB8` 纹理，用
   `glGetTexLevelParameteriv(GL_TEXTURE_INTERNAL_FORMAT)` 读回，
   对比你传入的值。解释差异。

2. 用 `GL_RED` + `GL_RED` 组合创建一个纹理，再采样 `.rgb`，
   观察 swizzle 怎么补出 GB 分量。写出完整的 swizzle 表。

3. 对比 `GL_NEAREST` 和 `GL_LINEAR` 在 TGSI 里 `TEX` 指令的
   差异（提示：没有差异——过滤模式不在指令里，在 sampler 状态里）。
   这个发现本身就很重要。

4. 读 `src/mesa/main/texformat.c`，找出
   `_mesa_choose_tex_format()` 里所有“降级重写”的分支。
   列出至少 5 个。

## 常见坑

- **格式读回和传入不一致**：见第 1 题，这是正常的驱动行为。
- **swizzle 设置后没效果**：确认 shader 里真的采样了纹理，
  未被使用的 sampler view 不会生成。
- **mipmap 生成后图像变黑**：检查第一个 level 的数据是否
  完整上传，GenerateMipmap 依赖 level 0。
