
/*
 * ==========================================================================================================================
 * 案例 6-02：dlopen / dlsym 真实拆解一条 EGL 调用链
 * ==========================================================================================================================
 * 
 * 6-01 是“模拟器”，6-02则是真实动手
 * 不链接 libEGL/libGLESv2,而是运行时用 dlopen 把库装进来
 * 用 dlsym 一个一个函数地址取出来，再用这些地址真正跑通一次
 * EGL 初始化 + surfaceless context + glGetString(GL_RENDERER)
 *
 * [目的]
 *  1.每个 EGL 函数地址属于哪个 .so (dladdr 打印真实路径)
 *  2.glGetString 的地址可能只想 glvnd 的 stub，而不是 Mesa 驱动本身
 *  3.eglGetProcAddress（扩展函数）能拿到地址，
 *    而 dlsym（同一个名字）往往返回 NULL —— 扩展函数不走静态符号表
 *  4./proc/self/maps 里进程实际加载了哪些图形相关.so
 *
 * [完整链路]
 *   dlopen(libEGL.so.1) -> dlsym 10 个 EGL 函数 -> dladdr 打印来源
 *   dlopen(libGLESv2.so.2) -> dlsym glGetString -> dladdr
 *   通过函数指针：eglGetDisplay -> eglInitialize -> eglChooseConfig
 *   		   -> glCreateContext -> eglMakeCurrent(NO_SURFACE)
 *   		   -> glGetString(GL_RENDERER) -> 反向释放
 *   eglGetProcAddress vs dlsym 对比
 *   /proc/self/maps 扫描 -> dlclose
 *
 * [涉及知识点】
 *  1.dlopen / dlsym / dlclose / dlerror / dladdr
 *  2.函数指针 typedef 的正确写法（EGL的函数签名各不相同）
 *  3.eglGetProcAddress 为什么是扩展函数的唯一正规入口
 *  4.glvnd 架构：libEGL.so.1 是分法器，真正的实现在 libEGL_mesa.so.0
 *  5./proc/self/maps 是排查“到底加载了哪个驱动”的终极证据
 *
 * 【依赖】libEGL、libGLESv2；链接期只需 -ldl
 *
 * 【编译】
 *    gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter06-02-dlsym-real.c -o \
 *    build/ex06-02 $(pkg-config --cflags --libs egl glesv2) -ldl
 *
 * 【运行】
 *   EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ./build/ex06-02
 *
 * 【预期输出】
 *   eglGetDisplay  0x.... <- /lib/x86-64-linux-gpu/libEGL.so.1
 *   glGetString    0x.... <- /lib/x86-64-linux-gpu/libGLESv2.so.2
 *   GL_RENDERER = llvmpipe（LLVM 20.1.2， 256 bits）
 *   dlsym("eglGetPlatformDisplayEXT") = NULL（扩展不走符号表）
 *   maps 里能看到 libEGL_mesa_so.0 / swrast_dri.so 等
 *
 * ！注意：_GNU_SOURCE 必须放在所有 include 之前，否则 dladdr / DL_info 不可见
 * */

#deinfe _GNU_SOURCE			// 暴露 dladdr / Dl_info / RTLD_* 的 GNU 扩展

#include <dlfcn.h>			// dlopen / dlsym / dlclose /  dlerror / dladdr
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------------------------------------------------------
 * 为每一个要用到的 EGL 函数定义【精确的函数指针类型】
 *    dlsym 返回 void*, 必须 cast 成完全匹配的签名
 *    参数或返回值写错会导致调用时栈错位
 *    真实项目里这些 typedef 直接抄 egl.h / eglext.h 的声明即可
 * ---------------------------------------------------------------------------------------------------------------------*/
typedef EGLDisplay	(*eglGetDisplay_fn)(EGLNativeDisplayType);
typedef EGLBoolean	(*eglInitialize_fn)(EGLDisplay, EGlint *, EGLint *);
typedef const char *	(*eglQueryString_fn)(EGLDisplay, EGLint);
typedef EGLBoolean	(*eglChooseConfig_fn)(EGLDisplay, const EGLint *,
						EGLConfig *, EGLint, EGLint *);
typedef EGLContext	(*eglCreateContext_fn)(EGLDisplay, EGLConfig,
						EGLContext, const EGLint *);
typedef EGLBoolean	(*eglMakeCurrent_fn)(EGLDisplay, EGLSurface,
	       					EGLSurface, EGLContext);
typedef EGLBoolean	(*eglDestoryContext_fn)(EGLDisplay, EGLContext);
typedef EGLBoolean	(*eglTerminate_fn)(EGLDisplay);
typedef EGLint		(*eglGetError_fn)(void);

/* eglGetProcAddress 的返回类型是“通用函数指针”，不是 void*
 * EGL 头里叫 __eglMustCastToProperFunctionPointerType, 等价于 void(*)(void).
 * 所以这里的 typedef 是“返回函数指针的函数指针”。*/
typedef void (*generic_fn_t)(void);
typedef generic_fn_t (*eglGetProcAddress_fn)(const char *);

/* GLES 侧只需要一个函数*/
typedef const GLubyte *(*glGetString_fn)(Glenum);

/* ----------------------------------------------------------------------------------------------------------------------
 * 把取到的所有函数指针打包成一个机构体，模拟“一个 vendor 的入口表”。
 * 这和 6-01 的struct gl_dispatch 是同一个思想，只不过 6-02 是真实调用的api
 * ----------------------------------------------------------------------------------------------------------------------*/
struct read_api {
	eglGetDisplay_fn	GetDisplay;
	eglInitialize_fn	Initialize;
	eglQueryString_fn	QueryString;
	eglChooseConfig_fn	ChooseConfig;
	eglCreateContext_fn	CreateContext;
	eglMakeCurrent_fn	MakeCurrent;
	eglDestroyContxt_fn	DestroyContext;
	eglTerminate_fn		Terminate;
	eglGetError_fn		GetError;
	eglGetProcAddress_fn	GetProcAddress;
	glGetString_fn		GetString;
};

/* ---------------------------------------------------------------------------------------------------------------------
 * show_addr：打印一个函数地址 + 它属于哪个 .so
 *
 * dladdr(addr, &info) 会回填：
 *   dli_fname：包含该地址的共享路径
 *   dli_fbase：库加载基址
 *   dli_sname：符号名（可能为NULL）
 *   dli_saddr：符号地址
 *
 *   把函数指针强转为 void* 在 ISO C 里严格说是实现定义行为，
 *   但在 linux/glibc + gcc 上是标准做法， POSIX 也认可 dlsym 的用法
 * ---------------------------------------------------------------------------------------------------------------------*/
static void show_addr(const char *label, void *fn)
{
	Dl_info info;
	if (fn == NULL) {
		printf("  %-26s = (NULL)\n", label);
		return;
	}
	memset(&info, 0, sizeof(info));
	if (dladdr(fn, &info) != 0 && info.dli_fname != NULL) {
		printf("  %-26s = %p <- %s\n", label, fn, info.dli_fname);
	} else {
		printf("  %-26s = %p <- (dladdr 查不到来源)\n", label, fn);
	}
}











































