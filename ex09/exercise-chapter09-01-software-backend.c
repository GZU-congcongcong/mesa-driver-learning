

/* 
 * =======================================================================================================================
 * 案例 09-01：给软件渲染“跑个分”  —— 量化 llvmpipe 的像素吞吐
 * =======================================================================================================================*
 *
 *【目的】
 *   在同一个 EGL 环境里，用不同视口尺寸反复进行
 *    『glClear + glDrawArrays(全屏三角形) + glFinish + 1 像素读回』，
 *    测出每帧耗时与每秒像素吞吐，打印成表
 *
 *【预期】
 *   软件渲染的耗时与【像素数量】成正比，因为每一个像素都是 CPU 算出来的，与 GPU 行为很不一样
 *
 *【用 glFinish 计时的目的】
 *   glDrawArrays 只是“提交命令”，立刻返回，不等待就测时间
 *   测到的是“发命令的速度”，不是“渲染的速度”，所以得用 glFinish
 *
 *【llvmpipe 渲染还算快的原因】
 *  1.按 tile 分块遍历，提高 GPU cache 局部性
 *  2.用 LLVM JIT 把着色器编译成本地机器码，而不是解释器
 *  3.SIMD：一次处理 4/8/16 个像素（本机的 GL_RENDERER 会写 256 bits）
 *  4.多线程：默认按 CPU 核数开线程，LP_NUM_THREADS 可覆盖
 *  5.softpipe 是“参考实现”，更慢但已读，用来对照验证正确性
 *
 *【涉及的知识点】
 *  clock_gettime(CLOCK_MONOTONIC)做单调计时
 *  glFinish vs glFlush 
 *  glViewport / 全屏三角形 / glUniform4f
 *  环境变量对后端与线程数的影响
 *
 *【依赖】 libEGL、libGLESv2
 *  
 *【编译】
 *  gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter09-01-software-backend.c -o build/ex09-01 $(pkg-config --cflags --libs egl glesv2)
 *
 *【运行】
 *  EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ./build/ex09-01
 *  LP_NUM_THREADS=1 EGL_PLATFORM=surfaceless ./build/ex09-01  # 对比单线程
 *
 *【预期输出】
 *  64 * 64最快，512 * 512 最慢；MPix/s 随面积【上升】；
 *  GL_RENDERER = llvmpipe（LLVM 20.1.2，256 bits）
 * =======================================================================================================================*
 * */

// clock_gettime 需要这个特性宏，且必须在所有 include 之前
#define _POSIX_C_SOURCE 199309L

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>	// clock_gettime / struct timespec

#define MAX_SIDE	512
#define ITERATIONS	100

/* ------------------------------------------------------------------------------------------------------------------------
 * 全屏三角形：三个顶点覆盖整个裁剪空间[-1, 1] * [-1, 1]
 * 为什么是 （3， -1）/（-1， 3）这种“超出屏幕”的坐标
 * 因为一个覆盖整个屏幕的三角形比两个三角形（举行）少一次图元装配
 * 超出部分会被裁剪器自动切掉，是 GPU 基准测试的常用技巧
 * ------------------------------------------------------------------------------------------------------------------------*/
static const GLfloat g_fullscreen_tri[] = {
	-1.0f, -1.0f,
	 3.0f, -1.0f,
	-1.0f,  3.0f
};

static const char *g_vs = 
	"attribute vec2 a_pos;\n"
	"void main(void) { gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

static const char *g_fs = 
	"precision mediump float;\n"
	"uniform vec4 u_color;\n"
	"void main(void) { gl_FragColor = u_color; }\n";

/* ------------------------------------------------------------------------------------------------------------------------
 * now_ns：返回单调时钟的纳秒数
 * CLOCK_MONOTONIC 不受系统时间调整影响，是做耗时测量的正确选择
 * （CLOCK_REALTIME 会被 NTP 校时一会快一会慢，测出来的数据不可信）
 * ------------------------------------------------------------------------------------------------------------------------*/
static double now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* ------------------------------------------------------------------------------------------------------------------------
 * build_program：编译 + 链接
 * 返回 program 句柄，失败返回 0
 * ------------------------------------------------------------------------------------------------------------------------*/
static GLuint build_program(void)
{
	GLuint vs = glCreateShader(GL_VERTEX_SHADER);
	GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
	GLuint p = 0;
	GLuint st = 0;
	char log[512];

	glShaderSource(vs, 1, &g_vs, NULL);
	glCompileShader(vs);
	glGetShaderiv(vs, GL_COMPILE_STATUS, &st);
	if (st != GL_TRUE) {
		log[0] = '\0';
		glGetShaderInfoLog(vs, (GLsizei)sizeof(log) - 1, NULL, log);
		printf(" x VS 编译失败：%s\n", log);
		goto fail;
	}
	glShaderSource(fs, 1, &g_fs, NULL);
	glCompileShader(fs);
	glGetShaderiv(fs, GL_COMPILE_STATUS, &st);
	if (st != GL_TRUE) {
		log[0] = '\0';
		glGetShaderInfoLog(fs, (GLsizei)sizeof(log) - 1, NULL, log);
		printf(" x FS 编译失败：%s\n", log);
		goto fail;
	}
	p = glCreateProgram();
	glAttachShader(p, vs);
	glAttachShader(p, fs);
	glLinkProgram(p);
	glGetProgramiv(p, GL_LINK_STATUS, &st);
	if (st != GL_TRUE) {
		log[0] = '\0';
		glGetProgramInfoLog(p, (GLsizei)sizeof(log) - 1, NULL, log);
		printf(" x 链接失败：%s\n", log);
		glDeleteProgram(p);
		p = 0;
		goto fail;
	}
fail:
	glDeleteShader(vs);
	glDeleteShader(fs);
	return p;
}

/* ------------------------------------------------------------------------------------------------------------------------
 * print_env：打印一个群影响软件渲染的环境变量
 * ------------------------------------------------------------------------------------------------------------------------*/
static void print_env(const char *name)
{
	const char *v = getenv(name);
	printf("  %-34s = %s\n", name, v ? v : "(未设置，用默认值)");
}

/* ------------------------------------------------------------------------------------------------------------------------
 * main
 * ------------------------------------------------------------------------------------------------------------------------*/
int main(void)
{
	EGLDisplay dpy = EGL_NO_DISPLAY;
	EGLConfig cfg = NULL;
	EGLContext ctx = EGL_NO_CONTEXT;
	EGLSurface surf = EGL_NO_SURFACE;
	EGLint mj = 0, mn = 0, n = 0;
	GLuint prog = 0, vbo = 0;
	GLint loc_pos = -1, loc_color = -1;
	int rc = 1;

	// 待测视口边长：从小到大，观察耗时随像素数量的增长
	const int sizes[] = { 64, 128, 256, 512 };
	const int nsizes = (int)(sizeof(sizes) / sizeof(sizes[0]));

	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
		EGL_NONE
	};
	EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLint pb_attr[] = {EGL_WIDTH, MAX_SIDE, EGL_HEIGHT, MAX_SIDE, EGL_NONE };

	printf("===============================================================\n");
	printf(" 案例 09-01：软件渲染基准（llvmpipe 像素吞吐）\n");
	printf("===============================================================\n");

	// ===== 环境信息：先看清楚“到底是谁在画=====”
	printf("\n--- 运行环境 ---\n");
	print_env("EGL_PLATFORM");
	print_env("LIBGL_ALWAYS_SOFTWARE");
	print_env("GALLIUM_DRIVER");
	print_env("MESA_LOADER_DRIVER_OVERRIDE");
	print_env("LP_NUM_THREADS");

	// ===== EGL 初始化 =====
	dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (dpy == EGL_NO_DISPLAY) {
		printf(" x eglGetDisplay\n");
		return 1;
	}
	if (eglInitialize(dpy, &mj, &mn) != EGL_TRUE) {
		printf(" x eglInitialize 0x%x\n", eglGetError());
		return 1;
	}
	if(eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) != EGL_TRUE || n < 1) {
		printf(" x eglChooseConfig\n");
		goto clearup;
	}
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
	if (ctx == EGL_NO_CONTEXT || surf == EGL_NO_SURFACE) {
		printf(" x 创建对象失败\n");
		goto clearup;
	}
	if (eglMakeCurrent(dpy, surf, surf, ctx) != EGL_TRUE) {
		printf(" x makeCurrent\n");
		goto clearup;
	}

	printf("\n  GL_VENDOR	= %s\n", (const char *)glGetString(GL_VENDOR));
	printf("  GL_RENDERER	= %s\n", (const char *)glGetString(GL_RENDERER));
	printf("  GL_VERSION	= %s\n", (const char *)glGetString(GL_VERSION));
	printf("  说明：RENDERER 里的 \"256 bits \" 指 SIMD 向量宽度（AVX2/AVX-512 级别）,\n");
	printf("	llvmpipe 一次能并行处理多个像素，这是它比 softpipe 快的关键");

	/* ====== 准备一次最小 draw call 所需的全部状态 ======
	 * 这些状态只需设置一次，循环里只改 viewport 和 uniform
	 * 这就是所讲的状态机：设置好开关，别重复设置*/
	prog = build_program();
	if (prog == 0) goto clearup;
	loc_pos   = glGetAttribLocation(prog, "a_pos");
	loc_color = glGetUniformLocation(prog, "u_color");
	if (loc_pos < 0 || loc_color < 0) {
		printf(" x 找不到属性/uniform\n");
		goto clearup;
	}

	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(g_fullscreen_tri),
			g_fullscreen_tri, GL_STATIC_DRAW);
	glVertexAttribPointer((GLuint)loc_pos, 2, GL_FLOAT, GL_FALSE,
			2 * (GLint)sizeof(GLfloat), (const void *)0);
	glEnableVertexAttribArray((GLuint)loc_pos);
	glUseProgram(prog);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);

	// ===== 基准循环 ====
	printf("\n --- 开始基准测试（每档 %d 振：clear + 全屏三角形 + glFinish + 1 像素读回）---\n",
			ITERATIONS);
	printf("\n%10s	%14s	%14s	%14s	%14s\n",
			"视口", "像素数/帧", "总耗时(ms)", "每帧(ms)", "吞吐(MPix/s)");
	printf("%s\n", "------------------------------------------------------------------------------------");

	{
		int s;
		for (s = 0; s < nsizes; ++s) {
			int side = sizes[s];
			int i;
			double t0, t1, total_ms, per_frame_ms, mpix_s;

			glViewport(0, 0, side, side);

			/* 先跑 1 帧“热身”，让 JIT 编译，cache 预热完成
			 * 否则第一帧会把着色器编译时间算进去，数据严重偏高*/
			glClear(GL_COLOR_BUFFER_BIT);
			glUniform4f((GLint)loc_color, 0.1f, 0.1f, 0.1f, 1.0f);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			glFinish();

			t0 = now_ns();
			for (i = 0; i < ITERATIONS; ++i) {
				// 每帧换一种颜色，防止驱动把“完全相同的 draw优化掉”
				float c = (float)(i % 5) * 0.15f + 0.1f;
				unsigned char px[4];		// 强制同步用的读回缓冲

				glClear(GL_COLOR_BUFFER_BIT);
				glUniform4f((GLint)loc_color, c, 1.0f - c, 0.5f, 1.0f);
				glDrawArrays(GL_TRIANGLES, 0, 3);
				glFinish();			// 必须等待，否则测的不是渲染耗时
				
				/* 再读回 1 个像素：Mesa 有可能把“没人看的帧”延迟执行
				 * glReadPixels 会强制驱动保证整块 framebuffer 已落地，
				 * 测到的才是真正的像素填充成本
				 * 这也是排查：命令发了但画面空白/旧数据的常用手法
				 * 注意读回本身也有开销，但对所有案例都一样对比，不影响最后的结果*/
				glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);				
			}
			t1 = now_ns();

			total_ms	= (t1 - t0) / 1e6;
			per_frame_ms	= total_ms / (double)ITERATIONS;
			/* MPix/s = 每帧像素数 * 帧率
			 * 帧率 = 1000 / per_frame_ms, 所以 MPix/s = pixels * 1000 / ms / 1e6
			 * 					   = pixels / ms / 1000 */
			{
				double pixels_per_frame = (double)side * (double)side;
				mpix_s = (per_frame_ms > 0.0) ? (pixels_per_frame / per_frame_ms / 1000.0) : 0.0;
				printf("%6dx%-4d %14.0f %14.2f %14.3f %14.2f\n",
					side, side, pixels_per_frame, total_ms, per_frame_ms, mpix_s);
			}
		}
	}

	printf("\n------------------------------------\n");
	printf("   1) 大尺寸的每帧消耗应明显高于小尺寸档 -> 像素是 CPU 算出来的.\n");
	printf("      若小尺寸之间出现「倒挂」，那是命令提交/状态切换的固定开销与\n");
	printf("      测量噪声主导（每帧只有零点几毫秒）， 真实基准要看趋势而不是单点。\n");
	printf("   2) 本案例每帧额外做了 1 个像素 glReadPixels, 用来强制驱动把整帧算完;\n");
	printf("     不加它 llvmpipe 可能延迟执行，测出来会『快得很假」\n");
	printf("   3）真实 GPU 的表会完全不同：它有固定启动开销\n");
	printf("     但像素填充由成百上千个着色器核心并行完成，吞吐高几个数量级.\n");

	rc = 0;

clearup:
	printf("\n--- 释放 ---\n");
	if (loc_pos >= 0) { 
		glDisableVertexAttribArray((GLuint)loc_pos);
	}
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glUseProgram(0);
	if (vbo != 0) glDeleteBuffers(1, &vbo);
	if (prog != 0) glDeleteProgram(prog);
	if (dpy != EGL_NO_DISPLAY) {
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
		if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
		eglTerminate(dpy);
	}
	printf("返回码 = %d\n", rc);
	return rc;
}




































