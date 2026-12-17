




/*
 * hello mesa - 不打开窗口，让GPU画一屏纯色并读回来
在一块256*192的离屏pbuffer上 上纯蓝色，然后用glReadPixels
把像素从驱动里读回CPU，检查颜色对不对，最后保存成一张PPM图片
全程没有窗口、X11、Wayland，不需要显示器--这就是headless

eglGetDisplay  -> eglInitialize -> eglChooseConfig -> eglCreateContext
-> eglCreatePbufferSurface -> eglMakeCurrent -> glClearColor/glClear
->glFinish -> glReadPixels -> PPM


编译
 gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter-02-hello-egl.c -o \
 build /ex02-02 $(pkg-config --cflags --libs egl glesv2)

运行
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ./build/ex02-02

ppm用python3 转png
python3 -C "from PIL import Image; \
Image.open('build/chapter02-clear.ppm').save('build/chapter02-clear.png')"
*/

/*头文件*/
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>


// 画布尺寸
#define CANVAS_W 256
#define CANVAS_H 192

// 清屏颜色
#define CLEAR_R 0.12f
#define CLEAR_G 0.34f
#define CLEAR_B 0.56f
#define CLEAR_A 1.00f

// 把0.1～1.0浮点转成0～255整数
#define F2B(x) ((int)(x) * 255.0f + 0.5f)


/* -----------------------------------------------
 * 把glReadpixels 读回的RGBA 数据写成二进制PPM图片
 * 返回0 成功 ； -1 失败
 * */
static int save_ppm_rgba(const char *path, const unsigned char *rgba, 
			int w, int h, int flip_y)
{
	FILE *fp = NULL;
	int row, col;
	int ret = -1;

	/*"wb" window上不加 b 会把 0x0A 改成 0x0D0A， 图片直接坏掉*/
	fp = fopen(path, "wb");
	if(fp == NULL) {
		printf(" x 打开 %s 失败： %s\n", path, strerror(errno));
		return -1;
	}

	/* PPM P6文件爱你 ： 魔数 / 宽高 / 最大颜色值， 最后必须一个换行结束头部*/
	fprintf(fp, "P6\n%d %d\n255\n", w, h);

	// 逐行逐像素写 R、G、B（丢掉A， PPM不支持alpha）
	for (row = 0; row < h; row++) {
		/*src_row 是实际去rgba里取第几行
		 * flip_y=1时， 图片第0行取GL缓冲的最后一行，实现上下翻转*/
		int src_row = flip_y ? h - 1 - row : row;

		for (col = 0; col < w; ++col) {
			// 每像素 4 字节； +0/+1/+2 分别是 R / G / B
			const unsigned char *px = rgba + ((size_t)src_row * (size_t)w + (size_t)col) *4u;
			if (fwrite(px, 1, 3, fp) != 3) {	// 只写前 3 字节，跳过A
				printf(" x 写PPM中途失败\n");
				goto out;
			}
		}
	}
	ret = 0;

out:
	if(fp != NULL) {
		fclose(fp);
	}
	return ret;
}


int main(void) {

	/*----------1 、所有EGL对象先设为无效值-----------*/
	EGLDisplay dpy = EGL_NO_DISPLAY;
	EGLConfig cfg = NULL;
	EGLContext ctx = EGL_NO_CONTEXT;
	EGLSurface surf = EGL_NO_SURFACE;
	EGLint major = 0, minor = 0, num_cfg = 0;
	unsigned char *pixels = NULL;		// glReadPixels 的目标内存
	size_t pixels_bytes = 0;		// 缓冲区字节数，单独避免重复算错
	int rc = 1;
	
	/*----------2、EGLConfig 请求：RGBA8888 + PBuffer + GLES2-----
	 * 以EGL_NONE收尾
	 * */
	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE,	EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE,	EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE,		8,
		EGL_GREEN_SIZE,		8,
		EGL_BLUE_SIZE,		8,
		EGL_ALPHA_SIZE,		8,
		EGL_NONE
	};

	/*----------3、Context 属性：申请 ES 2.0 上下文--------*/
	EGLint ctx_attr[] = {
		EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE
	};

	/*----------4、PBuffer 属性： 画布尺寸--------------*/
	EGLint pb_attr[] = {
		EGL_WIDTH, CANVAS_W,
		EGL_HEIGHT, CANVAS_H,
		EGL_NONE
	};

	printf("============================================================\n");
	printf("案例 2：Hello Mesa（surfaceless 离屏清屏 + 读回 + 存图）\n");
	printf("画布：%d x %d， 目标颜色：（%.2f, %.2f, %.2f, %.2f）\n",
			CANVAS_W, CANVAS_H, CLEAR_R, CLEAR_G, CLEAR_B, CLEAR_A);
	printf("============================================================\n");

	/* ===== 步骤1：那Display句柄 =====
	 * EGL_DEFAULT_DISPLAY 在surfaceless 平台下映射到Mesa的软件后端
	 * 注意：此时还没加载驱动， 只拿到一个句柄*/
	dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if(dpy == EGL_NO_DISPLAY) {
		printf(" x 步骤1：eglGetDisplay 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	printf(" 步骤1  eglGetDisplay -> %p\n", (void*) dpy);

	/* ===== 步骤2：初始化EGL，真正加载驱动=====*/
	if(eglInitialize(dpy, &major, &minor) != EGL_TRUE) {
		printf(" x 步骤2 eglIntialize 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	printf(" 步骤2 eglInitialize  -> EGL %d , %d, vendor = %s\n", 
			(int)major, (int)minor, eglQueryString(dpy, EGL_VENDOR));

	/* ===== 步骤3 ： 挑一个符合要求的EGLConfig =====
	 * 通常应该先传NULL 查询数量、再分配数组取全部config逐个比较；
	 * 而本案例只要1个，直接传&cfg即可
	 * */
	if(eglChooseConfig(dpy, cfg_attr, & cfg, 1, &num_cfg) != EGL_TRUE || num_cfg < 1) {
		printf(" x 步骤3 eglChooseConfig 失败 0x%x， 匹配数 = %d\n", eglGetError(), (int)num_cfg);
		goto clearup;
	}
	printf(" 步骤3 eglChooseConfig	-> 匹配 %d 个 config\n", (int)num_cfg);

	/*======步骤4：创建Context(GL 状态机）======
	 * EGL_NO_CONTEXT 表示不与别的context共享资源*/
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if(ctx == EGL_NO_CONTEXT) {
		printf("x 步骤4 eglCreateContext 失败 0x%x\n", eglGetError());
		goto clearup;
	}

	/*=====步骤5 eglCreatePbufferSurface 创建离屏Surface(真正的画布)*/
	surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
	if(surf == EGL_NO_SURFACE) {
		printf(" 步骤5 eglCreatePbufferSurface 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	printf(" 步骤5 eglCreatePbufferSurface -> %p\n", (void*)surf);

	/*=====步骤6：绑定当前上下文=====
	 * 之后所有gl*调用都作用在这个线程 + 这个ctx + 这个surf上*/
	if(eglMakeCurrent(dpy, surf, surf, ctx) != EGL_TRUE) {
		printf("x 步骤6 eglMakeCurrent 失败 0x%x\n", eglGetError());
		goto clearup;
	}
	printf("步骤6 eglMakeCurrent	-> %s | %s\n",
		(const char *)glGetString(GL_VERSION),
		(const char *)glGetString(GL_RENDERER));

	/*=====步骤7 设置视口=====
	 * gViewport定义 归一化设备坐标映射到窗口的哪块区域*/
	glViewport(0, 0, CANVAS_W, CANVAS_H);
	printf("步骤7 glViewport(0, 0, %d, %d)\n", CANVAS_W, CANVAS_H);

	/*=====步骤8 设置清屏颜色（这一步只改状态，不画东西）=====
	 * 理解“状态机”的关键：glClearColor只是把4个float存进GL状态i里*/
	glClearColor(CLEAR_R, CLEAR_G, CLEAR_B, CLEAR_A);
	printf("步骤8 glClearColor(...)		-> 仅设置状态\n");

	/*=====步骤9 真正下达清屏命令=====
	 * GL_COLOR_BUFFER_BIT表示只清颜色缓冲；有深度/木板时还要按位或上别的bit*/
	glClear(GL_COLOR_BUFFER_BIT);
	printf("步骤9 glClear(COLOR_BUFFER_BIT -> 已提交绘制命令\n");
	
	/*=====步骤10 等待GPU/驱动把命令执行完=====
	 * glFinsh是阻塞，返回时所有此前命令一定已完成
	 * glFlush 只是把命令发出去，不等待*/
	glFinish();
	printf("步骤10 glFinish()		-> 命令已执行完毕\n");
	
	/*=====步骤11：检查有没有GL错误=====*/
	{
		GLenum err = glGetError();
		if(err != GL_NO_ERROR) {
			printf("步骤11 检测到 GL 错误0x%x\n", (unsigned)err);
			goto clearup;
		}
	}
	printf("步骤11 glGetError()	-> GL_NO_ERROR\n");

	/*=====步骤12 分配GPU内存，准备读回像素=====
	 * 每像素4字节（R，G，B，A），用size_t防止大图时int溢出*/
	pixels_bytes = (size_t)CANVAS_W * (size_t)CANVAS_H * 4u;
	pixels = (unsigned char*)malloc(pixels_bytes);
	if(pixels == NULL) {
		printf("步骤12 malloc(%zu字节) 失败\n", pixels_bytes);
		goto clearup;
	}
	/*先清零：如果glReadPixels 因为某种原因没写满，可以从全位0里看出来
	 * 而不是读到一堆随即的栈/堆垃圾，误以为是像素值*/
	memset(pixels, 0, pixels_bytes);
	printf("步骤12 malloc + memset		-> %zu 字节\n", pixels_bytes);

	/*=====步骤13 glReadPixels把像素从驱动读回GPU=====
	 GL_RGBA + GL_UNSIGNED_BYTE 表示每像素4个 unsigned char*/
	glReadPixels(0, 0, CANVAS_W, CANVAS_H, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	{
		GLenum err = glGetError();
		if(err != GL_NO_ERROR) {
			printf("步骤13 glReadPixels 报错 0x%x\n");
			goto clearup;
		}
	}
	printf("步骤13 glReadPixels 		-> 读回 %d x %d 像素\n", CANVAS_W, CANVAS_H);

	/*=====步骤14 : 抽查几个像素，验证颜色对不对=====
	 * PIX(x, y) 算出该像素在数组里的起始下标。
	 * 坐标(0, 0)是左下角，(w-1, h-1)是右上角*/
#define PIX(x, y) (pixels + ((size_t)(y) * (size_t)CANVAS_W + (size_t)(x)) * 4u)
	{
		const unsigned char *p = PIX(CANVAS_W / 2, CANVAS_H / 2);
		printf(" 中心像素(%d, %d) = (%u, %u, %u, %u)\n",
				CANVAS_W / 2, CANVAS_H / 2, p[0], p[1], p[2], p[3]);
		printf(" 期望近似值	 = (%d, %d, %d, %d)\n",
				F2B(CLEAR_R), F2B(CLEAR_G), F2B(CLEAR_B), F2B(CLEAR_A));
		{
			const unsigned char *c = PIX(0, 0);	//左下角
			printf("左下角(0,0)	= (%u, %u, %u, %u)\n", c[0], c[1], c[2], c[3]);
		}
		{
			const unsigned char *c = PIX(CANVAS_W - 1, CANVAS_H - 1);	//右上角
			printf("右上角(%d, %d)  = (%u, %u, %u, %u)\n", CANVAS_W - 1, CANVAS_H - 1, c[0], c[1], c[2], c[3]);
		}
	}
#undef PIX

	/*=====步骤15：统计“非黑像素比例=====”*/
	{
		size_t total = (size_t)CANVAS_W * (size_t)CANVAS_H;
		size_t non_black = 0;
		size_t i;
		for(i = 0; i < total; i++) {
			const unsigned char *p = pixels + i * 4u;
			if(p[0] != 0 || p[1] != 0 || p[2] != 0) {
				non_black++;
			}
		}
		printf("步骤15 非黑像素比例		-> %.2f %% (%zu / %zu)\n",
				(double)non_black * 100.0 / (double)total, non_black, total);
	}
	
	/*======步骤16 存成PPM图片=====
	 * flip_y = 1 GL 左下原点 -> PPM 左上原点*/
	if(save_ppm_rgba("build/chapter02-clear.ppm", pixels, CANVAS_W, CANVAS_H, 1) != 0) {
		printf("步骤16 保存PPM失败 (build/ 目录存在吗？\n");
		goto clearup;
	}
	printf("步骤16 已写出 build/chapter01-clear.ppm\n");

	rc = 0;	// 标记完成。

clearup:
	/*=====步骤17：反向释放（顺序与创建相反）=====*/
	printf("-----释放资源------");
	free(pixels);
	printf(" free 像素缓冲区");

	if(dpy != EGL_NO_DISPLAY) {
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		printf(" 已解绑 context\n");
	}
	if(surf != EGL_NO_SURFACE) {
		eglDestroySurface(dpy, surf);
		printf(" 已销毁surface\n");
	}
	if(ctx != EGL_NO_CONTEXT) {
		eglDestroyContext(dpy, ctx);
		printf(" 已销毁context\n");
	}
	if(dpy != EGL_NO_DISPLAY) {
		eglTerminate(dpy);
		printf(" 已eglTeriminate\n");
	}

	printf("===========================================\n");
	printf(" 结束， 返回码 = %d（0 = 成功）\n", rc);
	printf("===========================================\n");
	return rc;
}












































