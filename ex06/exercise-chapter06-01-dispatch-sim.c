
/*
 * ========================================================================================================
 * 案例 6-01：手写一个 GL dispatch table —— 彻底看懂 glClear 怎么走到驱动
 * ========================================================================================================
 *
 * 【该案例回答的关键问题】
 *    写下 glClear(...) 编译器只看到 libGLESv2 导出了一个同名符号
 *    可真正干活的是 llvmpipe / radeonsi / iris 里完全不同的实现。
 *    中间靠什么转接？答案是【函数指针表 dispatch table】。
 *
 *  本程序用零依赖的纯 c 把这套机制完整模拟出来：
 *     - 一张 struct gl_dispatch , 成员全是函数指针
 *     - 三个“驱动后端”，各自实现同一组函数
 *     - 一个 _Thread_local 的当前表指针（真实 GL 里 dispatch 是【每线程】的）
 *     - 一组和 GL 同名的宏， 让“应用代码”看起来像在调 glClear
 *     - 切换后端 -> 同一段应用代码立刻走到不同实现
 *     - 两个 pthread 线程各用不同后端， 证明 per-thread 的必要性
 *
 *【涉及的知识点】
 *   1.函数指针表 = C 语言版“接口 / 虚函数表”
 *   2._Thread_local（C11）：为什么 GL 状态/dispatch 必须是每线程的
 *   3.宏包装：让调用点看不到“查表”这个动作（chap06 讲 glvnd 的桩函数）
 *   4.pthread 创建/传参/回收，线程间互不干扰
 *   5.环境变量决定后端
 *   
 *【编译】
 *   gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter06-01-dispatch-sim.c -o build/ex06-01 -lpthread
 *
 *【运行】
 *   ./build/ex06-01 
 *   GALLIUM_DRIVER=radeonsi ./build/ex06-01
 *
 *【预期输出】
 *   同一段 application_code 依次打印 [llvmpipe] / [radeonsi] / [iris] 的日志：
 *   两个线程分别用 llvmpipe 与 iris 日志交错但互不串味。
 * =======================================================================================================
 * */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

/* ------------------------------------------------------------------------------------------------------
 * 模拟两个 GL 枚举常量 。真实值来自 GL/gl.h
 * ------------------------------------------------------------------------------------------------------*/
#define SIM_GL_VENDOR		0x1F00
#define SIM_GL_RENDERER		0x1F01
#define SIM_GL_TRIANGLES	0x0004

/* -----------------------------------------------------------------------------------------------------
 * 模拟 PCI VENDOR ID 各GPU厂商选择逻辑
 * -----------------------------------------------------------------------------------------------------*/
#define PCI_VENDOR_AMD		0x1002
#define PCI_VENDOR_INTEL	0x8086
#define PCI_VENDOR_NVIDIA	0x10de
#define PCI_VENDOR_VIRTIO	0x1af4


/* ------------------------------------------------------------------------------------------------------
 * 核心数据结构：GL dispatch table
 *
 * 真实 Mesa/glvnd 里这张表有上千个函数指针（每个 GL 函数一个槽位）
 * 由 XML 生成，这里只放 4 个，机制完全一样。
 *
 * 成员含义：
 *   Clear		对应 glClear，清屏
 *   DrawArrays		对应 glDrawArrays，一次 draw call
 *   GetString		对应 glGetString, 查询驱动信息
 *   Flush		对应 glFlush, 把命令推给驱动
 *   name		对应 后端名字
 * -----------------------------------------------------------------------------------------------------*/
struct gl_dispatch {
	void		(*Clear)(float, float, float, float);
	void		(*DrawArrays)(int, int, int);
	const char	*(*GetString)(int);
	void		(*Flush)(void);
	void		(*TexImage2D)(int, int, int, int, int, int, int, int, void*);
	const char	*name;
};

/* -----------------------------------------------------------------------------------------------------
 * 当前线程分发表指针。
 *
 * _Thread_local 是 C11 关键字：每个线程各有一份独立副本。
 * 这与真实 GL 完全一致 —— glClear 到底走哪个驱动，取决于
 * 【调用它那个线程】当前 makeCurrent 的是哪个 context
 * 如果这里用普通全局变量，两个线程就会互相踩，正是 glvnd 要解决的问题。
 *
 * 初始化为 NULL， 所有调用点都要判空
 * -----------------------------------------------------------------------------------------------------*/
static _Thread_local const struct gl_dispatch *tls_dispatch = NULL;

struct frame_counter {
	unsigned clear, draw_arrays, get_string, tex_image2d, flush;
};
static _Thread_local struct frame_counter frame_cnt;

static void frame_reset(void) { frame_cnt = (struct frame_counter){0}; }
static void frame_report(const char *tag) {
	printf("  [%s] 本帧调用统计：glClear=%u  glDrawArray=%u  glGetString=%u  glTexImage2D=%u  glFlush=%u\n",
		tag, frame_cnt.clear, frame_cnt.draw_arrays, frame_cnt.get_string, frame_cnt.tex_image2d, frame_cnt.flush);
}

/* -----------------------------------------------------------------------------------------------------
 * 用宏把“查表调用”伪装成普通 GL 函数调用。
 *
 * do {...} while(0) 是宏封装多语句的标准写法：
 * 保证它在 if/else 里使用时不会因为分号产生悬空 else
 * 每个宏都判空，避免“没选后端就调用”时直接错误
 * -----------------------------------------------------------------------------------------------------*/
/*
#define glClear(r, g, b, a) do {						\
	++frame_cnt.clear;							\
	if (tls_dispatch != NULL && tls_dispatch->Clear != NULL) {		\
		tls_dispatch->Clear(r, g, b, a);				\
	} else {								\
		printf("[错误] 当前线程尚未设置 dispatch table！\n");		\
	}									\
} while(0)									

#define glDrawArrays(mode, first, count) do {					\
	++frame_cnt.draw_arrays;						\
	if (tls_dispatch != NULL && tls_dispatch->DrawArrays != NULL) {		\
		tls_dispatch->DrawArrays(mode, first, count);			\
	} 									\
} while(0)					

#define glGetString(pname)							\
	(++frame_cnt.get_string,						\
	(tls_dispatch != NULL && tls_dispatch->GetString != NULL) ?		\
		tls_dispatch->GetString(pname) : "(无 dispatch table)")		

#define glFlush() do {								\
	++frame_cnt.flush;							\
	if (tls_dispatch != NULL && tls_dispatch->Flush != NULL) {		\
		tls_dispatch->Flush();						\
	}									\
} while(0)

#define glTexImage2D(target, level, internal, width, height, border, format, type, pixel) do {	\
	++frame_cnt.tex_image2d;						\
	if (tls_dispatch != NULL && tls_dispatch->TexImage2D != NULL) {		\
		tls_dispatch->TexImage2D(target, level, internal,		\
			       	width, height, border, format, type, pixel);	\
	}									\									
} while(0)				
*/

// 模拟 mesa 分发不判空
#define glClear(r, g, b, a) do {                                                \
        ++frame_cnt.clear;                                                      \
	tls_dispatch->Clear(r, g, b, a);                                        \                 
} while(0)

#define glDrawArrays(mode, first, count) do {                                   \
        ++frame_cnt.draw_arrays;                                                \
	tls_dispatch->DrawArrays(mode, first, count);				\                                                             
} while(0)

#define glGetString(pname)                                                      \
        (++frame_cnt.get_string,                                                \
        (tls_dispatch != NULL && tls_dispatch->GetString != NULL) ?             \
                tls_dispatch->GetString(pname) : "(无 dispatch table)")

#define glFlush() do {                                                          \
        ++frame_cnt.flush;                                                      \
        tls_dispatch->Flush();		                                        \
} while(0)

#define glTexImage2D(target, level, internal, width, height, border, format, type, pixel) do {  \
        ++frame_cnt.tex_image2d;                                                \
        tls_dispatch->TexImage2D(target, level, internal,              		\
             width, height, border, format, type, pixel);    			\
} while(0)


/* ======================================================================================================
 * 后端1：llvmpipe （软件渲染）
 * 每个函数都打印自己的名字，看看时谁被执行了
 * ======================================================================================================*/
static void llvmpipe_clear(float r, float g, float b, float a) {
	printf("   [llvmpipe] Clear(%.2f, %.2f, %.2f, %.2f) -> GPU 按 tile 填像素（LLVM JIT + SIMD）\n",
		r, g, b, a);
}

static void llvmpipe_draw(int mode, int first, int count) {
	printf("   [llvmpipe] DrawArray(mode=0x%x, %d, %d) -> 软件光栅化，多线程分块\n",
		(unsigned)mode, first, count);
}

static const char *llvmpipe_get_string(int pname) {
	if (pname == SIM_GL_VENDOR) { return "Mesa/x.org（模拟）"; }
	if (pname == SIM_GL_RENDERER) { return "llvmpipe（LLVM 20.1.2， 256 bits）"; }
	return "(未知 pname)";
}

static void llvmpipe_flush(void) {
	printf("   [llvmpipe] Flush() -> 命令本来就在 CPU 上执行，无需提交到内核\n");
}

static void llvmpipe_texImage2D(int, int, int, int, int, int, int, int, void*) {
	printf("   [llvmpipe] TexImage2D()\n");
}

/* ======================================================================================================
 * 后端2：radeonsi （AMD 硬件驱动风格）
 * ======================================================================================================*/
static void radeonsi_clear(float r, float g, float b, float a) {
	printf("   [radeonsi] Clear(%.2f, %.2f, %.2f, %.2f) -> 生成 PM4 清屏命令包\n");
}

static void radeonsi_draw(int mode, int first, int count) {
	printf("   [radeonsi] DrawArrays(mode=0x%x, %d, %d) -> 写 command stream， 准备 ioctl 提交\n",
		(unsigned)mode, first, count);
}

static const char *radeonsi_get_string(int pname) {
	if (pname == SIM_GL_VENDOR) { return "AMD（模拟）"; }
	if (pname == SIM_GL_RENDERER) { return "AMD Radeonsi RX（radeonsi, LLVM）"; }
	return "(未知 pname)";
}

static void radeonsi_flush(void) {
	printf("   [radeonsi] Flush() -> winsys 调用 DRM ioctl 把命令缓冲交给内核\n");
}

static void radeonsi_texImage2D(int, int, int, int, int, int, int, int, void*) {
	printf("   [radeonsi] TexImage2D() -> Amd texImage2D");
}

/* =====================================================================================================
 * 后端3：iris（Intel 硬件驱动风格）
 * =====================================================================================================*/
static void iris_clear(float r, float g, float b, float a) {
	printf("   [iris] Clear(%.2f, %.2f, %.2f, %.2f) -> 填 BLIT/COLOR 指令\n",
		r, g, b, a);
}

static void iris_draw(int mode, int first, int count) {
	printf("   [iris] DrawArrays(mode=0x%x, %d, %d) -> 写 batchbuffer，绑定 pipe_state\n",
			(unsigned)mode, first, count);
}

static const char *iris_get_string(int pname) {
	if (pname == SIM_GL_VENDOR) { return "Intel（模拟）"; }
	if (pname == SIM_GL_RENDERER) { return "Inte; Xe （iris, Gallium）"; }
	return "（未知 pname）";
}

static void iris_flush(void) {
	printf("   [iris] Flush() -> execbuffer2 提交， 附带 dma_fence(chap12)\n");
}

static void iris_texImage2D(int, int, int, int, int, int, int, int, void*) {
	printf("   [iris] TexImage2D() -> texImage2D()");
}

/* ---------------------------------------------------------------------------------------------------
 * 三张表：把每个后端的函数地址填进同一个接口
 * 声明为 const static， 运行时只读，和真实 Mesa 里的静态 dispatch 表一致
 * ---------------------------------------------------------------------------------------------------*/
/*static const struct gl_dispatch g_llvmpipe_table = {
	llvmpipe_clear, llvmpipe_draw, llvmpipe_get_string, llvmpipe_flush, llvmpipe_texImage2D, "llvmpipe"
};

static const struct gl_dispatch g_radeonsi_table = {
	radeonsi_clear, radeonsi_draw, radeonsi_get_string, radeonsi_flush, radeonsi_texImage2D, "radeonsi"
};

static const struct gl_dispatch g_iris_table = {
	iris_clear, iris_draw, iris_get_string, iris_flush, iris_texImage2D, "iris"
};*/

// 模拟 mesa 分发不判空
static struct gl_dispatch g_llvmpipe_table = {
        llvmpipe_clear, llvmpipe_draw, llvmpipe_get_string, llvmpipe_flush, llvmpipe_texImage2D, "llvmpipe"
};

static struct gl_dispatch g_radeonsi_table = {
        radeonsi_clear, radeonsi_draw, radeonsi_get_string, radeonsi_flush, radeonsi_texImage2D, "radeonsi"
};

static struct gl_dispatch g_iris_table = {
        iris_clear, iris_draw, iris_get_string, iris_flush, iris_texImage2D, "iris"
};

// 空实现gl api
static void nop_flush(void) {
	if (tls_dispatch != NULL) {
		printf("   [GL错误] glFlush(invalid call) -> GL_INVALID_OPERATION(0x0502)\n");
	}
}

static void nop_drawArrays(int, int, int) {
	if (tls_dispatch != NULL) {
		printf("    [GL错误] glDrawArrays(invalid call) -> GL_INVALID_OPERATION(0x0502)\n");
	}
}

static void nop_clear(float, float, float, float) {
	if (tls_dispatch != NULL) {
		printf("    [GL错误] glClear(invalid call) -> GL_INVALID_OPERATION(0x0502)\n");
	}
}

static void nop_texImage2D(int, int, int, int, int, int, int, int, void*) {
	if (tls_dispatch != NULL) {
                printf("    [GL错误] glTexImage2D(invalid call) -> GL_INVALID_OPERATION(0x0502)\n");
        }
}

static const char *nop_get_string(int pname) {
	(void)pname;
	return "(无 dispatch table)";
}

static struct gl_dispatch g_noop_table = {
        nop_clear, nop_drawArrays, nop_get_string, nop_flush, nop_texImage2D,
        "(无 context / noop 表)"
};

/* --------------------------------------------------------------------------------------------------
 * set_backend：切换【当前线程】的分发表。
 * 真实 GL 里等价动作是 eglMakeurrent / glvnd 的 _glapi_set_dispatch
 * --------------------------------------------------------------------------------------------------*/
static void set_backend(struct gl_dispatch *d) {
	if (d == NULL) d = &g_noop_table;
	tls_dispatch = d; 
	if (d != NULL && d->Flush == NULL) {
		printf("  [loader] %s 未实现 Flush -> 槽位填入 noop 桩\n", d->name);
		d->Flush = nop_flush;
	}
	if (d != NULL && d->DrawArrays == NULL) {
		printf("  [loader] %s 未实现 DrawArrays -> 槽位填入 noop 桩\n", d->name);
		d->DrawArrays = nop_drawArrays;
	}
	if (d != NULL && d->Clear == NULL) {
                printf("  [loader] %s 未实现 Clear -> 槽位填入 noop 桩\n", d->name);
                d->Clear = nop_clear;
        }
	if (d != NULL && d->TexImage2D == NULL) {
                printf("  [loader] %s 未实现 TexImage2D -> 槽位填入 noop 桩\n", d->name);
                d->TexImage2D = nop_texImage2D;
        }
	printf("  [切换] 当前线程 dispatch -> %s (表地址=%p)\n",
		(d != NULL) ? d->name : 'NULL', (const void *)d);
}

/* -------------------------------------------------------------------------------------------------
 * pick_backend_by_env：模拟 chap01 的“loader 按环境变量挑驱动”
 * 返回一张表; 不认识的名字回退到 llvmpipe（真实 loader 也是这个逻辑）
 * -------------------------------------------------------------------------------------------------*/
static const struct gl_dispatch *pick_backend_by_env(int pci_vendor_id)
{

	unsigned id = (unsigned)(pci_vendor_id & 0xffff);

	printf("  [loader] 探测 PCI Vendor id = 0x%04x\n", id);
	switch (pci_vendor_id) {
		case PCI_VENDOR_AMD:
			printf("  [loader] 0x1002 AMD -> radeonsi\n");
			return &g_radeonsi_table;
		case PCI_VENDOR_INTEL:
			printf("  [loader] 0x8086 Intel -> iris\n");
			return &g_iris_table;
		case PCI_VENDOR_VIRTIO:
			printf("  [loader] 0x1af4 虚拟设备，无硬件驱动 -> llvmpipe\n");
			return &g_llvmpipe_table;
		case PCI_VENDOR_NVIDIA:
			printf("  [loader] 0x10de NVIDIA -> 本案例无 nouveau 后端，转环境变量\n");
			break;
		default:
			printf("  [loader] 0x%04x 未命中驱动表\n", id);
	}

	const char *v = getenv("GALLIUM_DRIVER");
	if (v == NULL)		{ printf("  [loader] 未设置  GALLIUM_DRIVER -> 默认 llvmpipe\n"); return &g_llvmpipe_table; }
	if (strcmp(v, "radeonsi") == 0) { printf("  [loader] GALLIUM_DRIVER=%s -> radeonsi\n", v); return &g_radeonsi_table; }
	if (strcmp(v, "iris") == 0) 	{ printf("  [loader] GALLIUM_DRIVER=%s -> iris\n", v); return &g_iris_table; }
	if (strcmp(v, "llvmpipe") == 0) { printf("  [loader] GALLIUM_DRIVER=%s -> llvmpipe\n", v); return &g_llvmpipe_table; }
	printf("  [loader] 未知驱动 '%s' -> 回退 llvmpipe\n ", v);
}

/* -------------------------------------------------------------------------------------------------
 * application_code：一段完全“不知道后端是谁”的应用代码。
 * 它只调用 gl* 宏，就像真实 App 只 include<GLES2/gl2.h> 一样
 * 后面我们会用不同后端反复调用【同一个函数】，观察输出变化
 * ------------------------------------------------------------------------------------------------*/
static void application_code(const char *frame_tag) {
	frame_reset();
	printf("  [%s] 应用开始一帧\n", frame_tag);
	printf("  [%s] glGetString(VENDOR)   = %s\n", frame_tag, glGetString(SIM_GL_VENDOR));
	printf("  [%s] glGetString(RENDERER) = %s\n", frame_tag, glGetString(SIM_GL_RENDERER));
	glClear(0.12f, 0.34f, 0.56f, 1.0f);
	glTexImage2D(1, 1, 1, 1, 1, 1, 1, 1, NULL);
	glDrawArrays(SIM_GL_TRIANGLES, 0, 3);
	glFlush();
	frame_report(frame_tag);
	printf("  [%s] 应用结束一帧\n", frame_tag);
 }

struct thread_arg {
	const struct gl_dispatch *table;
	const char *tag;
};

static void *thread_entry(void *opaque)
{
	struct thread_arg *arg = (struct thread_arg *)opaque;

	/* 关键：set_backend 只影响【本教程】的 tls_dispatch.
	 * 另一个线程同时设置成别的表，不会互相覆盖*/
	printf("  [线程 %s] 启动，pthread_self=%lu\n", arg->tag,
		(unsigned long)pthread_self());
	set_backend(arg->table);
	application_code(arg->tag);
	printf("  [线程 %s] 结束前确认 dispatch 仍是 %s\n",
		arg->tag, tls_dispatch->name);
	return NULL;
}

/* ================================================================================================
 * main
 * ================================================================================================*/
int main(void)
{
	pthread_t t1, t2;
	struct thread_arg a1, a2;

	printf("=======================================================================\n");
	printf(" 案例 6-01：dispatch table 模拟器（glvnd 的最小模型）\n");
	printf("=======================================================================\n");

	/* ----- 实验0：没选后端就调用会怎样 -----
	 * 宏里做了判空，所以不会崩溃，只会打印一条清晰的错误。
	 * 真实 GL 里没 makeCurrent 就 gl* 调用，行为是 GL_INVALID_OPERATION
	 * 或段错误（取决于实现），这也是 chap02 反复强调 makeCurrent 的原因*/
	printf("\n--- 实验0：未设置 dispatch 时调用 ---\n");
	set_backend(NULL);
	application_code("未绑定");

	/* ----- 实验1：统一段代码，切换三个后端-----*/
	printf("\n--- 实验1：同一段 application_code * 3 个后端 ---\n");
	set_backend(&g_llvmpipe_table);
	application_code("帧A");
	set_backend(&g_radeonsi_table);
	application_code("帧B");
	set_backend(&g_iris_table);
	application_code("帧C");
	printf("  -> 应用代码一个字都没改，执行路径完全不同：这就是分发的意义。\n");

	/* ----- 实验2：模拟 loader 按环境变量选驱动 -----*/
	printf("\n--- 实验2：loader 按环境变量挑后端 ---\n");
	/*set_backend(pick_backend_by_env());
	application_code("env帧");*/
	const int ids[] = { 0x1002, 0x8086, 0x10de, 0x1aff, 0x9999 };
	for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
		set_backend(pick_backend_by_env(ids[i]));
		application_code("env帧");
	}

	/* ----- 实验3：两个线程各用不同后端 -----
	 * 如果 tls_dispatch 是普通全局变量，线程2 的 set_backend 会把
	 * 线程1 的表覆盖掉，帧输出会串味。用_Thread_local 就不会。*/
	printf("\n--- 实验3：多线程 per-thread dispatch ---\n");
	a1.table = &g_llvmpipe_table; a1.tag = "T1-llvmpipe";
	a2.table = &g_iris_table; a2.tag = "T2-iris";
	if (pthread_create(&t1, NULL, thread_entry, &a1) != 0) {
		printf(" x 创建线程 1 失败\n");
		return 1;
	}
	if (pthread_create(&t2, NULL, thread_entry, &a2) != 0) {
		printf(" x 创建线程 2 失败\n");
		return 1;
	}
	// join 等待线程结束，并回收资源
	pthread_join(t1, NULL);
	pthread_join(t2, NULL);
	printf(" -> 两线程日志可能交错，但各自的 renderer 从没串台。\n");
	printf(" -> 真实 GL 规定：一个 context 同一时刻只能被一个线程 current. \n");
	printf("  想多线程渲染就要多个 context + shader_context（chap04/12）\n");

	/* ----- 总结：对照真实 Mesa -----*/
	printf("\n--- 对照真实 Mesa/glvnd（chap06 结论）---\n");
	printf(" 本案例的 struct gl_dispatch		= src/mapi/ 的 _glapi_table\n");
	printf(" 本案例的 tls_dispatch			= glvnd 每线程 _GLdispatchTable*\n");
	printf(" 本案例的 gl* 宏			= libGLESv2 是由 XML 生成的 entrypoint 桩\n");
	printf(" 本案例的 set_backend			= eglMakeCurrent 时 glvnd 切换 vendor 表\n");
	printf(" 本案例的 pick_backend_by_env		= src/loader/ 按 PCI ID / 环境变量选 .so\n");
	printf(" 下一章 chap07 会顺着 Clear/DrawArrays 的实现，走进 Gallium 的 pipe_context.\n");
	printf("\n返回码 = 0\n");
	return 0;
}




























