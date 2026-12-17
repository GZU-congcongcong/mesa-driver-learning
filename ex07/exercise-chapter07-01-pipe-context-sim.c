
/*
 * ==========================================================================================================
 * 案例 7-01：手写一套迷你 Gallium3D —— pipe_screen / pipe_context / winsys
 * 对应教程：chapter07.md《Gallium3D：Mesa 的硬件抽象层》
 * ==========================================================================================================
 *
 *【这是全书最重要的一次“模拟”】
 *   Gallium3D 是 Mesa 的“标准化车间”：上层（state_tracker）把 GL 状态机翻译成
 *   一套统一的工单，下层（【llvmpipe / iris / radeonsi）按工单干活。
 *   三层的边界由三组对象定义：
 *   	pipe_screen	—— 代表“一块 GPU / 一个驱动实例”，回答能力（cap）、创建资源
 *   	pipe_context	—— 代表“一条渲染线流水线”，全是回调：绑定状态、draw_vbo、flush
 *   	winsys		—— 代表“与内核/窗口系统的接缝”，负责提交命令缓冲、管理 BO
 *
 *   本程序用纯标准 C 把这三组对象、两个后端、一次完整 draw 全部实现出来。
 *   该程序目的：理解 Mesa 为何能用一份 GL 代码驱动完全不同的 GPU。
 *
 *【调用链（程序会把每一步打印出来）】
 *   应用代码
 *     -> st_draw_triangle()		(state_tracker：GL 状态 -> Gallium 工单)
 *        -> screen->resource_create()	(分配顶点/颜色 buffer)
 *        -> ctx->bind_*_state()	(绑定 CSO， chap07-02会展开)
 *        -> ctx->bind_vertex_buffers()	(告诉驱动顶点数据在哪)
 *        -> ctx->draw_vbo()		(* 一次 draw 的 Gallium 入口)
 *        -> ctx->flush()		(把命令交给 winsys)
 *          -> winsys->submit_cmd()	(硬件路径 = DRM ioctl；软件路径 = 直接算)
 *【涉及的知识点】
 *  1.用“全是函数指针的结构体”实现接口与现实分离（C 语言的多态）
 *  2.cap 查询：GL_MAX_* 在 Gallium 里对战 PIPE_CAP_*
 *  3.resource 与模拟（tmpl）创建模式
 *  4.draw_vbo 的参数：start / count / mode / instance_count
 *  5.flush 与 fence 的关系（chap12 会展开）
 *  6.software backend 与 hardware bakend 在同一接口下的行为差异
 *
 *【零依赖】只用 libc，不链接任何图形库
 * 
 *【编译】
 *  gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter07-01.c -o build/ex07-01
 *
 *【运行】
 *   ./build/ex07-01
 *
 *【预期输出】
 *   两套后端（llvmpipe 风格 / 硬件 GPU 风格）分别跑一遍 st_draw_triangle,
 *   打印出各自的调用链；最后一张对照表总结差异
 * ===========================================================================================================
 * */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -----------------------------------------------------------------------------------------------------------
 * 简化版的 Gallium 枚举常量（真实定义在 drc/gallium/include/pipe/p_defines.h）
 * -----------------------------------------------------------------------------------------------------------*/
enum pipe_cap {
	PIPE_CAP_MAX_TEXTURE_2D_LEVELS	= 1,
	PIPE_CAP_MAX_RENDER_TARGETS	= 2,
	PIPE_CAP_NPOT_TEXTURES		= 3
};
enum pipe_format {
	PIPE_FORMAT_R8G8B8A8_UNORM	= 1,
	PIPE_FORMAT_R32G32B32_FLOAT	= 2	
};
enum pipe_bind {
	PIPE_BIND_VERTEX_BUFFER		= 1,
	PIPE_BIND_RENDER_TARGET		= 2	
};

/* 前向声明：这几个结构体互相引用，必须先告诉编译器有这个类型 */
struct pipe_screen;
struct pipe_context;
struct pipe_winsys;

/* ----------------------------------------------------------------------------------------------------------
 * pipe_resource：一块“GPU 可见”的资源（buffer 或 texture）
 * 真实 Mesa 里它是 struct pipe_resource，由驱动分配显存/GBM BO;
 * 这里用一块 malloc 出来的内存模拟，重点看接口而不是存储
 * ----------------------------------------------------------------------------------------------------------*/
struct pipe_resource {
	unsigned width, height;		// 尺寸（buffer 时 height = 1）
	enum pipe_format format;	// 像素/顶点格式
	unsigned bind;			// 用途位掩码：顶点缓冲 / 渲染目标
	void *data;			// 模拟的底层存储
	size_t size;			// 字节数
	const char *owner;		// 谁分配的，打印时方便区分后端
};

/* ---------------------------------------------------------------------------------------------------------
 * CSO（Constant State Object）：不可变的状态对象
 * 真实 Gallium 里 blend/depth/rasterizer/sampler 都是 CSO
 * 创建一次、反复 bind，chap07-02 则是它的缓存与引用计数
 * 这里指用一个极简结构占位，让调用链完整
 * ---------------------------------------------------------------------------------------------------------*/
struct pipe_cso {
	unsigned id;
	char desc[64];
};

/* --------------------------------------------------------------------------------------------------------
 * draw_info：一次 draw_vbo 的 工单
 * 真实 Gallium 叫 struct pipe_draw_info（新内核里叫 pipe_draw_start_count_bisa）
 * 字段很多，这里保留最核心的 4 个
 * --------------------------------------------------------------------------------------------------------*/
struct pipe_draw_info {
	unsigned mode;		// 图元类型：这里 4 = GL_TRIANGLES
	unsigned start;		// 从第几个顶点开始
	unsigned count;		// 取几个顶点 （3 = 一个三角形）
	unsigned instance_count;// 实例化数量，1 = 非实例化绘制
};

/* --------------------------------------------------------------------------------------------------------
 * pipe_fence：提交命令后拿到的“完成完成”（chap12 的主角）
 * 这里只记一个序号和名字，用来演示 flush 会顺带产出 fence
 * --------------------------------------------------------------------------------------------------------*/
struct pipe_fence {
	unsigned seq;
	char name[64];
};

/* -------------------------------------------------------------------------------------------------------
 * *** pipe_screen：驱动实例的能力查询 + 资源工厂 ***
 * 每个函数指针就是一个“接口方法”，真实 Mesa 里这张表叫 struct pipe_screen
 * 由 llvmpipe_create_screen() / iris_screen_create() 填充
 * -------------------------------------------------------------------------------------------------------*/
struct pipe_screen {
	const char *driver_name;
	const char *backend_tag;		// "sw" / "hw" 创建 context 时用来选实现
	struct pipe_winsys *winsys;		// 该 screen 绑定的 winsys
	
	/* get_param：查询能力，GL 层的 glGetIntegerv(GL_MAX_*) 最终会落到这里*/
	int  (*get_param)(struct pipe_screen *screen, enum pipe_cap cap);

	/* resource_create：按模版创建资源，templ 里的字段由调用者填*/
	struct pipe_resource *(*resource_create)(struct pipe_screen *screen, const struct pipe_resource *templ);
	
	void (*resource_destroy)(struct pipe_screen *screen, struct pipe_resource *res);

	/* context_create：一条新的渲染流水线（可多条，对应多线程/多 context）
	 * 真实 Gallium 里签名是 context_create(screen, void *priv, unsigned flags)
	 * 这里简化只传 screen。调用者【必须通过这个回调】创建 context，
	 * 不能自己 new —— 否则就绕过了驱动选择实现的机会。*/
	struct pipe_context *(*context_create)(struct pipe_screen *screen);
	void (*destroy)(struct pipe_screen *screen);
};

/* ------------------------------------------------------------------------------------------------------
 * *** pipe_context：一条渲染流水线，成员【几乎全是回调】
 * 这是 Gallium 的重点，真实表里有上百个回调函数，这里只有7个
 * ------------------------------------------------------------------------------------------------------*/
struct pipe_context {
	struct pipe_screen *screen;

	/* CSO 创建（通常带缓存，见07-02）*/
	struct pipe_cso *(*create_blend_state)(struct pipe_context *ctx, const char *desc);
	void (*delete_blend_state)(struct pipe_context *ctx, struct pipe_cso *cso);
	void (*bind_blend_state)(struct pipe_context *ctx, struct pipe_cso *cso);

	/* 绑定顶点缓冲*/
	void (*bind_vertex_buffers)(struct pipe_context *ctx, struct pipe_resource *vb);

	/* * 一次 draw：所有状态都绑好后才调用*/
	void (*draw_vbo)(struct pipe_context *ctx, const struct pipe_draw_info *info);
	/* *flush : 把攒下的命令推给 winsys，顺便产出 fence*/
	void (*flush)(struct pipe_context *ctx, struct pipe_fence **out_fence);
	
	void (*destroy)(struct pipe_context *ctx);

	/* 每个 context 自己的一点“状态”， 模拟真实驱动的私有数据 */
	unsigned cso_next_id;
	unsigned cmd_count;		// 攒了多少条命令还没 flush
	struct pipe_cso *bound_blend;
	struct pipe_resource *bound_vb;
	unsigned fence_seq;
	char backend_tag[32];		// 打印日志时标明是哪个后端
};

/* -------------------------------------------------------------------------------------------------------
 * *** winsys：与操作系统/内核的接缝 ***
 * 硬件驱动在这里调用 DRM ioctl 提交命令缓冲、创建/导入 BO；
 * 软件后端则直接在本进程算，不需要内核
 * -------------------------------------------------------------------------------------------------------*/
struct pipe_winsys {
	const char *name;
	void (*submit_cmd)(struct pipe_winsys *ws, unsigned cmd_count,
			  struct pipe_fence **out_fence);
	void (*destroy)(struct pipe_winsys *ws);
};

/* ======================================================================================================
 * 后端 A：软件渲染（llvmpipe 风格）
 * ======================================================================================================*/
static int sw_get_param(struct pipe_screen *s, enum pipe_cap cap) 
{
	(void)s;
	/* 软件后端的“能力”通常由 CPU 实现决定，这里故意给保守值*/
	if (cap == PIPE_CAP_MAX_TEXTURE_2D_LEVELS) 	{ return 15; }
	if (cap == PIPE_CAP_MAX_RENDER_TARGETS)		{ return 8; }
	if (cap == PIPE_CAP_NPOT_TEXTURES)		{ return 1; }
	return 0;
}

static struct pipe_resource *sw_resource_create(struct pipe_screen *s, const struct pipe_resource *t) {
	struct pipe_resource *r = (struct pipe_resource *)calloc(1, sizeof(*r));
	if (r == NULL) { return NULL; }
	*r = *t;
	r->owner = "sw";
	r->size = (size_t)t->width * (size_t)(t->height > 0 ? t->height : 1) * 16u;
	r->data = calloc(1, r->size);	// 软件后端的“显存”就是普通堆内存
	printf("	[sw/resource_create] 分配 %zu 子节堆内存（format=%d，bind=%u）\n",
			r->size, (int)t->format, t->bind);
	(void)s;
	return r;
}

static void sw_resource_destroy(struct pipe_screen *s, struct pipe_resource *r) {
	(void)s;
	if (r == NULL) return;
	free(r->data);
	free(r);
	printf("	[sw/resource_destroy] 释放堆内存\n");
}

static struct pipe_cso *sw_create_blend(struct pipe_context *ctx, const char *desc) 
{
	struct pipe_cso *c = (struct pipe_cso *)calloc(1, sizeof(*c));
	if (c == NULL) return NULL;
	c->id = ++ctx->cso_next_id;
	snprintf(c->desc, sizeof(c->desc), "%s", desc);
	printf("	[sw/create_blend_state] 新建CSO #%u：%s\n", c->id, c->desc);
	return c;
}

static void sw_delete_blend(struct pipe_context *ctx, struct pipe_cso *c) 
{
	(void)ctx;
	printf("	[sw/delete_blend_state] 删除 CSO #%u\n", c ? c->id : 0);
	free(c);
}

static void sw_bind_blend(struct pipe_context *ctx, struct pipe_cso *c) 
{
	ctx->bound_blend = c;
	printf("	[sw/bind_blend_state] 绑定 CSO #%u （仅记录状态，不下命令）\n",
			c ? c->id : 0);
}

static void sw_bind_vb(struct pipe_context *ctx, struct pipe_resource *vb)
{
	ctx->bound_vb = vb;
	ctx->cmd_count++;
	printf("	[sw/bind_vertex_buffers] 绑定 VB(%u 顶点) -> 记 1 条命令\n",
			vb ? vb->width : 0);
}

static void sw_draw_vbo(struct pipe_context *ctx, const struct pipe_draw_info *info) 
{
	ctx->cmd_count++;
	printf("	[sw/draw_vbo] mode=%u, start=%u, count=%u, inst=%u",
		info->mode, info->start, info->count, info->instance_count);
	printf("	[sw/draw_vbo] -> 直接调用 CPU 光栅化器按 tile 算像素（chap09）\n");
	printf("	[sw/draw_vbo] -> 不写命令缓冲，也不进内核\n");
}

static void sw_flush(struct pipe_context *ctx, struct pipe_fence **out_fence)
{
	struct pipe_fence *f = (struct pipe_fence *)calloc(1, sizeof(*f));
	printf("	[sw/flush] 攒了 %u 条命令：CPU 已同步执行完，无需 ioctl\n",
		ctx->cmd_count);
	if (f != NULL) {
		f->seq = ++ctx->fence_seq;
		snprintf(f->name, sizeof(f->name), "sw-fence-%u", f->seq);
	}
	ctx->cmd_count = 0;
	if (out_fence != NULL) *out_fence = f;
}

static void sw_ctx_destroy(struct pipe_context *ctx) {
	free(ctx);
}

static void sw_screen_destroy(struct pipe_screen *s) {
	free(s);
}

static void sw_ws_submit(struct pipe_winsys *ws, unsigned cmds, struct pipe_fence **out_fence)
{
	(void)ws; (void)cmds;
	printf("     [sw/winsys] 空实现；软件路径根本没有内核提交命令\n");
	if (out_fence != NULL && *out_fence != NULL) {
		printf("      [sw/winsys] fence  '%s' 在 CPU 侧即可 singal\n",
				(*out_fence)->name);
	}
}

static void sw_ws_destroy(struct pipe_winsys *ws) {
	free(ws);
}

/* ==================================================================================================
 * 后端 B：硬件 GPU 风格（iris / radeonsi 风格）
 * 接口一模一样，但每一步都翻译成“写命令缓冲 + 提交给内核”
 * =================================================================================================*/
static int hw_get_param(struct pipe_screen *s, enum pipe_cap cap)
{
	(void)s;
	if (cap == PIPE_CAP_MAX_TEXTURE_2D_LEVELS) { return 15; }
	if (cap == PIPE_CAP_MAX_RENDER_TARGETS)    { return 8; }
	if (cap == PIPE_CAP_NPOT_TEXTURES)	   { return 1; }
	return 0;
}

static struct pipe_resource *hw_resource_create(struct pipe_screen *s, const struct pipe_resource *t)
{
	struct pipe_resource *r = (struct pipe_resource *)calloc(1, sizeof(*r));
	if (r == NULL) return NULL;
	*r = *t;
	r->owner = "hw";
	r->size = (size_t)t->width * (t->width > 0 ? t->width : 1) * 16u;
	r->data = NULL;			// 硬件路径：显存有内核 GEM 管理，驱动这里只持有句柄， CPU不直接摸
	printf("	[hw/resource_create] 向 winsys 申请 GEM BO %zu 子节（返回句柄，非指针）\n", r->size);
	(void)s;
	return r;
}

static void hw_resource_destroy(struct pipe_screen *s, struct pipe_resource *r)
{
	(void)s;
	printf("	[hw/resource_destroy] 释放 GEM BO 句柄\n");
	free(r);
}

static struct pipe_cso *hw_create_blend(struct pipe_context *ctx, const char *desc)
{
	struct pipe_cso *c = (struct pipe_cso *)calloc(1, sizeof(*c));
	if (c == NULL) return NULL;
	c->id = ++ctx->cso_next_id;
	snprintf(c->desc, sizeof(c->desc), "%s", desc);
	printf("	[hw/create_blend_state] 把 %s 编码成硬件状态字 CSO #%u\n", desc, c->id);
	return c;
}

static void hw_delete_blend(struct pipe_context *ctx, struct pipe_cso *c)
{
	(void)ctx;
	printf("	[hw/delete_blend_state] 释放 CSO #%u的硬件状态对象\n", c ? c->id : 0);
	free(c);
}

static void hw_bind_blend(struct pipe_context *ctx, struct pipe_cso *c)
{
	ctx->bound_blend = c;
	ctx->cmd_count++;
	printf("	[hw/bind_blend_state] 生成 SET_BLEND_STATE 命令 （CSO #%u）\n", c ? c->id : 0);
}

static void hw_bind_vb(struct pipe_context *ctx, struct pipe_resource *vb)
{
	ctx->bound_vb = vb;
	ctx->cmd_count++;
	printf("	[hw/bind_vb_state] 生成 SET_VERTEX_BUFFERS 命令，引用 GEM BO\n");
}

static void hw_draw_vbo(struct pipe_context *ctx, struct pipe_draw_info *info)
{
	ctx->cmd_count += 2;
	printf("	[hw/draw_vbo] mode=%u, start=%u, count=%u\n",
		info->mode, info->start, info->count);
	printf("	[hw/draw_vbo] -> 生成 3DSTATE_VERTEX_BUFFERS + 3DPRIMITIVE 命令写入 batchbuffer\n");
}

static void hw_flush(struct pipe_context *ctx, struct pipe_fence **out_fence)
{
	struct pipe_fence *f = (struct pipe_fence *)calloc(1, sizeof(*f));
	printf("	[hw/flush] 命令缓冲攒了 %u 条，交给 winsys 提交\n", ctx->cmd_count);
	if (f != NULL) {
		f->seq = ++ctx->fence_seq;
		snprintf(f->name, sizeof(f->name), "he-dma-fence-%u", f->seq);
	}
	// 真正的提交动作在 winsys 层，这里把 fence 指针先传进去
	ctx->screen->winsys->submit_cmd(ctx->screen->winsys, ctx->cmd_count, &f);
	ctx->cmd_count = 0;
	if (out_fence != NULL) { 
		*out_fence = f; 
	}
}

static void hw_ctx_destroy(struct pipe_context *ctx)
{
	free(ctx);
}

static void hw_screen_destroy(struct pipe_screen *s)
{
	free(s);
}

static void hw_ws_submit(struct pipe_winsys *ws, unsigned cmds, struct pipe_fence **out_fence)
{
	(void)ws;
	printf("	[hw/winsys] 提交 %u 条命令 -> DRM_IOCTL_I915_GEM_EXECBUFFER2 / AMDGPU_CS\n", cmds);
	printf("	[hw/winsys] 内核校验 BO、调度 GPU、挂上 dma_fence（chap12）\n");
	if (out_fence != NULL && *out_fence != NULL) {
		printf("	[hw/winsys] 返回 fence '%s'，此刻 GPU 【可能还没画完】\n",
			(*out_fence)->name);
	}
}

static void hw_ws_destroy(struct pipe_winsys *ws) {
	free(ws);
}


/* 前向声明：create_context 要给 screen->context_create 赋这个函数的地址，
 * 而函数本体在后面，这里先声明*/
static struct pipe_context *common_context_create(struct pipe_screen *s);

/* ---------------------------------------------------------------------------------------------------
 * 两个后端的“构造函数”：把函数指针填进三张表
 * 真实 Mesa 里这里就是 llvmpipe_create_screen() / iris_screen_create() 干的事*/
static struct pipe_screen *create_screen(const char *which)
{
	struct pipe_winsys *ws = (struct pipe_winsys *)calloc(1, sizeof(*ws));
	struct pipe_screen *s  = (struct pipe_screen *)calloc(1, sizeof(*s));
	if (ws == NULL || s == NULL) { 
		free(ws);
		free(s);
		return NULL;	
	}

	s->backend_tag = which;
	s->winsys = ws;
	/* 两个后端共同用一个 context 工厂， 工厂内部再按 backend_tag 选实现。
	 * 真实 Mesa 里每个驱动会有各自的 xxx_create_context(), 这里合并演示*/
	s->context_create = common_context_create;

	if (strcmp(which, "sw") == 0) {
		ws->name = "sw/winsys（无内核）";
		ws->submit_cmd = sw_ws_submit;
		ws->destroy = sw_ws_destroy;
		
		s->driver_name = "llvmpipe（模拟）";
		s->get_param = sw_get_param;
		s->resource_create = sw_resource_create;
		s->resource_destroy = sw_resource_destroy;
		s->destroy = sw_screen_destroy;
	}
	else {
		ws->name = "hw/winsys(DRM ioctl)";
		ws->submit_cmd = hw_ws_submit;
		ws->destroy = hw_ws_destroy;
		
		s->driver_name = "iris/radeonsi（模拟）";
		s->get_param = hw_get_param;
		s->resource_create = hw_resource_create;
		s->resource_destroy = hw_resource_destroy;
		s->destroy = hw_screen_destroy;
	}
	return s;
}

/* context_create 的本体：给ctx 填一张回调表
 * 用 screen->backend_tag 决定填软件实现还是硬件实现。*/
static struct pipe_context *common_context_create(struct pipe_screen *s)
{
	struct pipe_context *c = (struct pipe_context *)calloc(1, sizeof(*c));
	if (c == NULL) { return NULL; }
	c->screen = s;
	
	const char *which = s->backend_tag;	
	snprintf(c->backend_tag, sizeof(c->backend_tag), "%s", which);

	if (strcmp(which, "sw") == 0) {
		c->create_blend_state	= sw_create_blend;
		c->delete_blend_state	= sw_delete_blend;
		c->bind_blend_state	= sw_bind_blend;
		c->bind_vertex_buffers	= sw_bind_vb;
		c->draw_vbo		= sw_draw_vbo;
		c->flush		= sw_flush;
		c->destroy		= sw_ctx_destroy;
	} else {
		c->create_blend_state	= hw_create_blend;
		c->delete_blend_state	= hw_delete_blend;
		c->bind_blend_state	= hw_bind_blend;
		c->bind_vertex_buffers	= hw_bind_vb;
		c->draw_vbo		= hw_draw_vbo;
		c->flush		= hw_flush;
		c->destroy		= hw_ctx_destroy;
	}
	return c;
}

/* -------------------------------------------------------------------------------------------------
 * 关键：这个函数【完全不知道】底下是软件还是硬件，它只认 pipe_context 接口
 * 这正是 Gallium 的价值，GL/Vulkan/视频解码等前段共用一套后端驱动
 * -------------------------------------------------------------------------------------------------*/
static void st_draw_triangle(struct pipe_screen *screen, struct pipe_context *ctx)
{
	struct pipe_resource templ;
	struct pipe_resource *vb;
	struct pipe_cso *blend;
	struct pipe_draw_info info;
	struct pipe_fence *fence = NULL;

	printf("	[state_tracker] 收到一次 GL draw call ，开始翻译成 Gallium 工单\n");

	/* 1.查询能力：GL 层 glGetIntegerv(GL_MAX_*)最终落到 screen->get_param*/
	printf("	[state_tracker] 查 cap：MAX_RENDER_TARGETS=%d\n", 
			screen->get_param(screen, PIPE_CAP_MAX_RENDER_TARGETS));
	/* 2.按模板创建顶点缓冲资源。
	 * 注意调用者填的是“要求”，实际怎么分配由后端决定（堆内存 / GEM BO）。*/
	memset(&templ, 0, sizeof(templ));
	templ.width  = 3;
	templ.height = 3;
	templ.format = PIPE_FORMAT_R32G32B32_FLOAT;
	templ.bind   = PIPE_BIND_VERTEX_BUFFER;
	vb = screen->resource_create(screen, &templ);
	if (vb == NULL) {
		printf(" x 资源创建失败\n");
		return;
	}

	/* 3.创建并绑定 CSO（不可变对象）*/
	blend = ctx->create_blend_state(ctx, "bleld:SRC_ALPHA/ONE_MINUS_SRC_ALPHA");
	ctx->bind_blend_state(ctx, blend);

	/* 4.绑定顶点缓冲*/
	ctx->bind_vertex_buffers(ctx, vb);

	/* 5.真正的 draw ：把 draw_info 交给驱动*/
	memset(&info, 0, sizeof(info));
	info.mode = 4;
	info.start = 0;
	info.count = 3;
	info.instance_count = 1;
	ctx->draw_vbo(ctx, &info);

	/* 6.flush：把命令推到 winsys，拿回 fence
	 * 拿到 fence ≠ 画完了，chap12 解释*/
	ctx->flush(ctx, &fence);
	if (fence != NULL) {
		printf("	[state_tracker] 收到 fence '%s'（只代表命令已提交）\n", fence->name);
		free(fence);		// 不等待，直接释放。
	}

	/* 7. 反向释放：CSO -> resource -> 都由各自的创建者销毁*/
	ctx->delete_blend_state(ctx, blend);
	screen->resource_destroy(screen, vb);
	printf("	[state_tracker] 一次 draw 翻译完成，资源已回收\n");
}

/* ===================================================================================================
 * main
 * ===================================================================================================*/
int main(void)
{
	const char *backends[] = {"sw", "hw"};
	int i;

	printf("==================================================================\n");
	printf(" 案例 7-01：迷你 Gallium3D（pipe_screen / pipe_context / winsys）\n");
	printf("==================================================================\n");

	for (int i = 0; i < 2; ++i) {
		struct pipe_screen *screen = create_screen(backends[i]);
		struct pipe_context *ctx;
		if (screen == NULL) {
			printf(" x  创建 screen 失败\n");
			return 1;
		}
		ctx = screen->context_create(screen);
		if(ctx == NULL) {
			printf(" x  创建 context 失败\n");
			return 1;
		}
		
		printf("\n================ 后端 %d：%s ｜ winsys=%s =============\n",
			i + 1, screen->driver_name, screen->winsys->name);
		printf(" ger_param(MAX_TEXTURE_2D_LEVELS) = %d\n",
			screen->get_param(screen, PIPE_CAP_MAX_TEXTURE_2D_LEVELS));

		st_draw_triangle(screen, ctx);

		/* 释放顺序：context -> winsys -> screen ,与创建相反*/
		ctx->destroy(ctx);
		screen->winsys->destroy(screen->winsys);
		screen->destroy(screen);
		printf("  后端 %d 全部对象已释放\n", i + 1);
	}
	printf("\n--- 两个后端的差异总结（chap07 核心）---\n");
   	printf("  %-22s | %-30s | %s\n", "", "llvmpipe 风格 (sw)", "硬件 GPU 风格 (hw)");
   	printf("  %-22s | %-30s | %s\n", "resource_create", "malloc 堆内存", "向内核申请 GEM BO 句柄");
   	printf("  %-22s | %-30s | %s\n", "bind/draw", "记录状态后直接 CPU 计算", "生成硬件命令写 batchbuffer");
    	printf("  %-22s | %-30s | %s\n", "flush", "几乎空操作（已同步算完）", "winsys 提交 DRM ioctl");
    	printf("  %-22s | %-30s | %s\n", "fence 含义", "CPU 侧立即完成", "GPU 异步，需等待 signal");
    	printf("  共同点：上层 state_tracker 的 st_draw_triangle 一个字都不用改。\n");
    	printf("\n返回码 = 0\n");
	return 0;
}

















