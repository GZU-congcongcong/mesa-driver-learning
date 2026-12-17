


/*本程序用6个实验来说明context和surface的关系*/
/*
 * EGLDisplay	=	一条 EGL 实现/设备的“连接”
 * EGLConfig	=	画布的规格说明书（RGBA 位数、深度、采样数。。。）
 * EGLSurface	=	一块【具体的画布】，有宽高、有像素内容
 * EGLContext	=	一台【状态机】，存者 clear color / program / bound buffer。。。
 *  
 * 实验1：枚举所有 EGLConfig， 看清“规格说明书长什么样”
 * 实验2：在 surface A 上清成红色，读回验证
 * 实验3：切到 surface B 上清成蓝色，读回验证
 * 实验4：切回 A 再读， A 仍是红色->画布内容独立于 context 切换
 * 实验5：ctxA 里是实验2 设的红色 clear color， ctxB 是实验3里的蓝色
 * 	  两台状态机各自记住各自的那一份->证明【状态属于context，
 * 	  不随surface / makecurrent 切换而窜台】
 * 实验6：创建 “与ctxA 共享对象”的 ctxShared， 在 ctxA 创建 VBO，
 * 	  ctxShared 里能看到， ctxB 看不到-> 理解资源共吸纳更范围
 * 外加： 尝试 EGL_KHR_surfaceless_context (不带 surface 的 current)
 * */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------
 * read_center_pixel: 读回当前 draw surface 这中央的 1 个 像素
 * 用 glReadPixels 而不是 glClear 后就结束，是为了让每一步都有可验证的数据。
 *
 * 参数 w，h：当前 surface 的宽高 （用 eglQuerySurface 查完再传）
 * 输出 out[4] : R,G,B,A 四个字节
 * 返回：0 成功，-1 有 GL 错误
 * ------------------------------------------------------------------*/
static int read_center_pixel(int w, int h, unsigned char out[4]) 
{
	GLenum err;
	memset(out, 0, 4);
	glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	err = glGetError();
	if(err != GL_NO_ERROR) {
		printf("	x glReadPixels 出错 0x%x\n", (unsigned)err);
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------
 * paint_current：把当前绑定的 surface 清成指定颜色并读回中心像素
 * 这里把“设状态 -> 下命令 -> 等完成 -> 读回”四步打包
 * ------------------------------------------------------------------*/
static void paint_current(int w, int h, float r, float g, float b, const char *tag)
{
	unsigned char px[4];
	glViewport(0, 0, w, h);
	glClearColor(r, g, b, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glFinish();
	if (read_center_pixel(w, h, px) == 0) {
		printf("	%s 中心像素 = (%u, %u, %u, %u)\n",
				tag, px[0], px[1], px[2], px[3]);
	}
}

/* -----------------------------------------------------------------
 * paint_current_binding：打印当前线程绑定的 EGL 三元组
 * eglGetCurrent* 是排查“我到底画到哪里去了”的第一手工具
 * -----------------------------------------------------------------*/
static void print_current_binding(const char *tag)
{
	EGLContext c = eglGetCurrentContext();
	EGLSurface d = eglGetCurrentSurface(EGL_DRAW);	// 绘制目标
	EGLSurface r = eglGetCurrentSurface(EGL_READ);	// glReadPixel 来源
	EGLDisplay p = eglGetCurrentDisplay();
	printf("	%s： context=%p draw=%p read=%p display=%p\n",
			tag, (void *)c, (void *)d, (void *)r, (void *)p);
}

int main(void)
{
	EGLDisplay dpy = EGL_NO_DISPLAY;
	EGLConfig  cfg = NULL;		// 最终选用的 config
	EGLConfig *cfgs = NULL;		// 全部config 数组
	EGLContext ctxA = EGL_NO_CONTEXT;
	EGLContext ctxB = EGL_NO_CONTEXT;
	EGLContext ctxShared = EGL_NO_CONTEXT;
	EGLSurface surfA = EGL_NO_SURFACE;
	EGLSurface surfB = EGL_NO_SURFACE;
	EGLint major = 0, minor = 0, n_cfg = 0;
	GLuint vbo = 0;
	int rc = 1;

	/* 两个 surface 不同尺寸：切换后必须重设 viewport
	 * 否则会画到错误的区域*/
	const int WA = 64, HA = 64;
	const int WB = 48, HB = 32;

	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};
	EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLint pb_attrA[] = { EGL_WIDTH, WA, EGL_HEIGHT, HA, EGL_NONE };
	EGLint pb_attrB[] = { EGL_WIDTH, WB, EGL_HEIGHT, HB, EGL_NONE };

	printf("====================================================================\n");
	printf(" 案例 4-02 : Context / Surface / 共享 Context 拆解实验\n");
	printf("====================================================================\n");

	// ========= 建立 display ========
	// 沿用最简单的 eglGetDisplay;运行请设置 EGL_PLATFORM=surfacelesss.
	dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (dpy == EGL_NO_DISPLAY) { printf(" x eglGetDisplay\n"); goto clearup; }
	if (eglInitialize(dpy, &major, &minor) != EGL_TRUE) {
		printf("x eglInitialize 0x%x （记得 eport EGL_PLATFORM=surfaceless）\n", eglGetError());
		goto clearup;
	}
	printf("  EGL %d.%d | %s\n\n", (int)major, (int)minor, eglQueryString(dpy, EGL_VERSION));

	/* =========实验1：枚举全部 EGLConfig =======
	 * 先传 NULL/0 只问“有多少个”config，然后在分配数组，把全部config取出来
	 * 这是 EGL 里非常典型的“查询数量 -> 分配 -> 取数据”的模式*/
	printf(" --- 实验1：枚举 EGLConfig（画布规格说明书）---\n");
	if (eglChooseConfig(dpy, cfg_attr, NULL, 0, &n_cfg) != EGL_TRUE || n_cfg < 1) {
		printf("    x 没有匹配的 config 0x%x\n", eglGetError());
		goto clearup;
	}
	printf("  满足条件的 config 共%d 个\n", (int)n_cfg);
	cfgs = (EGLConfig *)calloc((size_t)n_cfg, sizeof(EGLConfig));
	if(cfgs == NULL) { printf(" x calloc 失败\n"); goto clearup; }
	if(eglChooseConfig(dpy, cfg_attr, cfgs, n_cfg, &n_cfg) != EGL_TRUE) {
		printf(" x 二次 eglChooseConfig 失败\n");
		goto clearup;
	}
	{
		int show = (n_cfg < 10) ? (int)n_cfg : 10;
		for(int i = 0; i < show; ++i) {
			EGLint v = 0;
			printf("\n   config[%d]: ", i);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_RED_SIZE, 		&v); printf("R%d ", (int)v);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_GREEN_SIZE, 	&v); printf("G%d ", (int)v);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_BLUE_SIZE,		&v); printf("B%d ", (int)v);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_ALPHA_SIZE,	&v); printf("A%d ", (int)v);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_DEPTH_SIZE,	&v); printf("D%d ", (int)v);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_SAMPLES,		&v); printf("MSAA%d ", (int)v);
			eglGetConfigAttrib(dpy, cfgs[i], EGL_CONFIG_ID,		&v); printf("id=%d ", (int)v);
		}
	}
	cfg = cfgs[0];

	/* ======= 创建两块画布与三台状态机 ======*/
	printf("\n ----准备对象：2个surface + 3个Context ---\n");
	surfA = eglCreatePbufferSurface(dpy, cfg, pb_attrA);
	surfB = eglCreatePbufferSurface(dpy, cfg, pb_attrB);
	if (surfA == EGL_NO_SURFACE || surfB == EGL_NO_SURFACE) {
		printf("  x 创建 PBuffer 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	{
		EGLint w = 0, h = 0;
		eglQuerySurface(dpy, surfA, EGL_WIDTH, &w);
		eglQuerySurface(dpy, surfA, EGL_HEIGHT, &h);
		printf("  surfA = %p (%dx%d)\n", (void *)surfA, (int)w, (int)h);
		eglQuerySurface(dpy, surfB, EGL_WIDTH, &w);
		eglQuerySurface(dpy, surfB, EGL_HEIGHT, &h);
		printf("  surfB = %p (%dx%d)\n", (void *)surfB, (int)w, (int)h);
	}

	ctxA = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	ctxB = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	/* 第三个参数传 ctxA 相当于 与 ctxA 共享对象命名空间
	 * 共享的是 texture / buffer / renderbuffer / sync 等【对象】
	 * 不共享 clear color、绑定点、enable位等【状态】*/
	ctxShared = eglCreateContext(dpy, cfg, ctxA, ctx_attr);
	if (ctxA == EGL_NO_CONTEXT || ctxB == EGL_NO_CONTEXT || ctxShared == EGL_NO_CONTEXT)
	{
		printf("  x 创建 Context 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	printf("  ctxA=%p, ctxB=%p, ctxShared(共享 ctxA 的对象)=%p\n",
		(void *)ctxA, (void *)ctxB, (void *)ctxShared);

	/* ===== 实验2：绑 A， 清成红色 =====*/
	printf("\n--- 实验2：makeurrent(surfA, ctxA)清成红色 ---\n");
	if (eglMakeCurrent(dpy, surfA, surfA, ctxA) != EGL_TRUE) {
		printf("  x makeCurrent A 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	print_current_binding("绑定后");
	paint_current(WA, HA, 1.0f, 0.0f, 0.0f, "surfA");

	/* ===== 实验3：绑B：清成蓝色 =====*/
	printf("\n--- 实验3：makecurrent(surfB, ctxB)清成蓝色 ---\n");
	if (eglMakeCurrent(dpy, surfB, surfB, ctxB) != EGL_TRUE) {
		printf("  x makeCurrent B 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	print_current_binding("绑定后");
	paint_current(WB, HB, 0.0f, 0.0f, 1.0f, "surfB");

	/* ===== 实验4：切回 A，内容还在吗？ =====
	 * 只 makeCurrent + glReadPixels， 不重新clear
	 * 如果是红色，说明surface的像素内容一直存在，与context切换无关*/
	printf("\n--- 实验4：切回 surfA，不重画，直接读 ---\n");
	if (eglMakeCurrent(dpy, surfA, surfA, ctxA) != EGL_TRUE) {
		printf("  x makeCurrent A 失败\n");
		goto clearup;
	}
	unsigned char px[4];
	glFinish();
	if(read_center_pixel(WA, HA, px) == 0) {
		printf("    surfA中心像素 = (%u, %u, %u, %u) <- 仍是红色？\n",
				px[0], px[1], px[2], px[3]);
		if(px[0] > 200 && px[2] < 60) {
			printf("   画布内容持久，独立于 context 切换\n");
		}
		else {
			printf("   与预期不同（某些实现会丢弃 pbuffer 年日哦嗯，属于正常现象）\n");
		}
	}

	/* ===== 实验5：状态属于 context， 不属于surface =====
	 * 现在 ctxA 的 clear color 是 【实验2 设的红色】，
	 * ctxB 的clear color 是【实验3 设的蓝色】
	 * 如果GL状态是全局的，那切换并不会影响值；
	 * 如果切换后值不同，则说明每个context都有自己独立的状态表*/
	printf("\n--- 实验 5：clear color 到底存在哪？ ---\n");
	{
		GLfloat cc[4] = {0};
		glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
		printf("    ctxA 的 clear color = (%.2f, %.2f, %.2f, %.2f)\n",
			cc[0], cc[1], cc[2], cc[3]);
	}
	if (eglMakeCurrent(dpy, surfB, surfB, ctxB) != EGL_TRUE) {
		goto clearup;
	}
	{
		GLfloat cc[4] = {0};
		glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
		printf("    ctxB 的 clear color = (%.2f, %.2f, %.2f, %.2f)\n",
			cc[0], cc[1], cc[2], cc[3]);
		printf("	-> ctxA 仍是红色，ctxB 仍是蓝色，即 GL  状态存在与 context里，\n");
		printf("	   切换 Surface 不会把状态带过去，共享 context 也不共享状态。\n");
	}

	/* ===== 实验6：共享context 的对象可见性 =====*/
	printf("\n--- 实验6：共享context 能看到什么？----\n");
	if(eglMakeCurrent(dpy, surfA, surfA, ctxA) != EGL_TRUE) {
		goto clearup;
	}
	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, 16, NULL, GL_STATIC_DRAW);
	printf("	在 crxA 里创建 vbo=%u, glIsBuffer=%d\n",
		(unsigned)vbo, (int)glIsBuffer(vbo));

	if(eglMakeCurrent(dpy, surfA, surfA, ctxShared) == EGL_TRUE) {
		printf("	切到 ctxShared：glIsBuffer(%u)=%d <- 共享命名空间，能看见\n",
				(unsigned)vbo, (int)glIsBuffer(vbo));
	}
	if(eglMakeCurrent(dpy, surfB, surfB, ctxB) == EGL_TRUE) {
		printf("	切到 ctxB：glIsBuffer(%u)=%d <- 不共享，看不见\n",
				(unsigned)vbo, (int)glIsBuffer(vbo));
	}
	
	/* ==== 附加实验：surfaceless context =====
	 * EGL_KHR_surfaceless_context 允许 有context 但没有 surface
	 * 用于只想编译着色器/查询能力，不想分配的场合。
	 * GLES2 传统上要求 draw/read surface 非空， mesa则支持这个扩展*/
	printf("\n--- 附加：尝试 EGL_NO_SURFACE 的 current( surfaceless context)----\n");
	if(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctxA) == EGL_TRUE) {
		printf("    支持！当前 context 仍可用：GL_VERSION=%s\n",
			(const char *)glGetString(GL_VERSION));
		printf("    但此时不能 glClear/glDraw(没有 framebuffer)，只能查询/编译\n");
		eglMakeCurrent(dpy, surfA, surfA, ctxA);
	}
	else {
		printf("    x 不支持， 错误码 0x%x（GLES2 老实现常见，属正常）\n",
			eglGetError());
		eglMakeCurrent(dpy, surfA, surfA, ctxA);
	}
	
	rc = 0;

clearup:
	printf("\n--- 释放（解绑 -> 对象 -> 连接）---\n");
	if(vbo != 0 && eglGetCurrentContext() != EGL_NO_CONTEXT) {
		glDeleteBuffers(1, &vbo);
	}
	if(dpy != EGL_NO_DISPLAY) {
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (surfA != EGL_NO_SURFACE) { eglDestroySurface(dpy, surfA); }
		if (surfB != EGL_NO_SURFACE) { eglDestroySurface(dpy, surfB); }
		if (ctxA != EGL_NO_CONTEXT) { eglDestroyContext(dpy, ctxA); }
		if (ctxB != EGL_NO_CONTEXT) { eglDestroyContext(dpy, ctxB); }
		if (ctxShared != EGL_NO_CONTEXT) { eglDestroyContext(dpy, ctxShared); }
		eglTerminate(dpy);
		printf("  EGL 对象全部销毁\n");
	}
	free(cfgs);
	printf(" 返回码 = %d\n", rc);
	return rc;

}
















