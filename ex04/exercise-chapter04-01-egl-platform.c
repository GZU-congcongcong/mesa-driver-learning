


#define _POSIX_C_SOURCE 200809L

#include <EGL/egl.h>
#include <EGL/eglext.h>		// EGL_PLATFORM_* 常量、EGLDeviceEXT、扩展函数类型
#include <GLES2/gl2.h>		// 需要用到 GL_VERSION 查询，仍要连接 GLESv2
#include <gbm.h>		// gbm_create_device: EGL_PLATFORM_GBM_KHR 的 native_display
#include <stdio.h>
#include <stdlib.h>		// getenv
#include <string.h>		// strstr 在扩展字符串里找子串
#include <fcntl.h>		// open：打开 /dev/dri/renderD128
#include <unistd.h>		// close

/* 平台常量的兜底定义
 * 这些十六进制值 Khronos EGL registry 分配的官方enum
*/
#ifndef EGL_PLATFORM_X11_EXT
#define EGL_PLATFORM_X11_EXT		0x31D5
#endif
#ifndef EGL_PLATFORM_GBM_KHR
#define EGL_PLATFORM_GBM_KHR		0x31D7
#endif
#ifndef EGL_PLATFORM_WAYLAND_EXT	
#define EGL_PLATFORM_WAYLAND_EXT	0x31D8
#endif
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA	0x31DD
#endif
#ifndef EGL_PLATFORM_DEVICE_EXT
#define EGL_PLATFORM_DEVIDE_EXT		0x313F
#endif

/* 
 * 扩展函数指针类型
 * 此处的函数在eglext.h里定义过，再写一次了解真实签名
 *
 * EGLenum platform	: 平台枚举，即上面那些0x31Dx
 * void *native_display	: 平台相关的原生对象
 *			: surfaceless	-> EGL_DEFAULT_DISPLAY(NULL)
 *			  devide	-> EGLDeviceEXT
 *			  gbm		-> struct gbm_device*
 *			  x11		-> Display*
 *			  wayland	-> struct wl_display*
 * const EGLint *attribs: 平台属性，以EGL_NODE 结尾，可传NULL
 * */
typedef EGLDisplay (*PFN_GET_PLATFORM_DISPLAY)(EGLenum, void *, const EGLint *);
typedef EGLBoolean (*PFN_QUERY_DEVICE)(EGLint, EGLDeviceEXT *, EGLint *);

/*全局函数指针：由 main 通过 eglGetProcAddress 填充
 * 初始化为NULL，后面每次用之前都要判空，避免空指针调用崩溃*/
static PFN_GET_PLATFORM_DISPLAY g_get_platform_display = NULL;
static PFN_QUERY_DEVICE		g_query_devices	       = NULL;

/*-----------------------------------------------------------------
 * has_ext：判断扩展大字符串是否包含某个扩展名
 *
 * 易错：直接用strstr(exts, "EGL_EXT_platform_device")做子串匹配
 * 理论上可能把"EGL_EXT_platform_device_XXX"误判成支持
 * 严格的写法要按空格切词后逐个全等比较
 * ----------------------------------------------------------------*/
static int has_ext(const char *exts, const char *name)
{
	const char *p;
	size_t len;
	if (exts == NULL || name == NULL) { return 0;}
	len = strlen(name);
	p = exts;
	while ((p == strstr(p, name)) != NULL) {
		char next = p[len];
		if (next == '\0' || next == ' ') {
			return 1;
		}
		p += len;
	}
	return 0;
}

/*-----------------------------------------------------------------
 * probe_platform：对单个平台做一次完整探测
 * 参数：
 * 	label			平台名字（用于打印）
 * 	platform EGL_PLATFORM_*	枚举值
 * 	native	 native_display	(可能是NULL / gbm_device* / EGLDeviceEXT)
 * 	need_ext		该平台对应的扩展名，用于先判断“驱动是否宣称支持”
 * 	exts	 EGL_EXTENSIONS	字符串（从某个已初始化的display取得，可能为NULL）
 *
 * 返回：1 = 该平台可用，0 = 不可用
 * */
static int probe_platform(const char *label, EGLenum platform, void *native,
			 const char *need_ext, const char *exts)
{
	EGLDisplay dpy = EGL_NO_DISPLAY;
	EGLint major = 0, minor = 0;
	EGLint n_cfg = 0;
	EGLConfig cfg = 0;
	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_NONE
	};
	
	printf("\n  ---- 平台：%s（enum=0x%04x）----\n", label, (unsigned)platform);

	/* 先问扩展支持情况，注意exts 可能为NULL（还没有任何display 可用），
	 * 这时只打印提示，不直接否决 —— 有些实现扩展串没写全但仍能工作。*/
	if(exts != NULL && need_ext != NULL) {
		printf("   扩展 %-34s：%s\n", need_ext, 
			has_ext(exts, need_ext) ? "已声明支持" : "未声明（不一定真的不能用）");
	}

	/*调用运行时取得的扩展函数，传NULL属性表（等价于“无额外属性”）*/
	dpy = g_get_platform_display(platform, native, NULL);
	if (dpy == EGL_NO_DISPLAY) {
		printf("  x GetPlatformDisplay返回 EGL_NO_DISPLAY, 错误码0x%x\n", eglGetError());
		return 0;
	}
	printf("  EGLDisplay = %p\n", (void *)dpy);

	if(eglInitialize(dpy, &major, &minor) != EGL_TRUE) {
		printf("  x eglInitialize 失败 0x%x（常见：没有显示服务 / 设备节点）\n", eglGetError());
		return 0;
	}
	printf("  eglInitialize: EGL %d.%d, vendor=%s\n", (int)major, (int)minor, eglQueryString(dpy, EGL_VENDOR));
	printf("  CLIENT_APIS = %s\n", eglQueryString(dpy, EGL_CLIENT_APIS));

	/*能否挑到 config 是“这个 display 真的能创建渲染目标”的硬指标*/
	if (eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n_cfg) == EGL_TRUE) {
		printf("  匹配到 EGLConfig 数量 = %d\n", (int)n_cfg);
	}
	else {
		printf("  x eglChooseConfig 失败 0x%x\n", eglGetError());
	}

	eglTerminate(dpy);
	printf("  已 eglTerminate\n");
	return 1;
}


int main(void) 
{
	int usable = 0;				// 成功平台计数
	const char *exts = NULL;		// 从一个“探针” display“拿到的扩展字符串
	EGLDisplay boot = EGL_NO_DISPLAY;	// 只为读取扩展串而临时建立的display
	EGLint mj = 0, mn = 0;

	printf("====================================================================\n");
	printf(" 案例 4-01：EGL Platform / WSI 注意探测\n");
	printf("====================================================================\n");

	/* ===== 步骤1：通过eglGetProcAddress 取得扩展函数地址 =====
	 * eglGetProcAddress 的函数签名返回 "void(*)(void)"风格的函数指针，
	 * 需要强转成我们上面定义的具体类型。必须判空
	 * */
	g_get_platform_display = (PFN_GET_PLATFORM_DISPLAY)eglGetProcAddress("eglGetPlatformDisplayEXT");
	g_query_devices = (PFN_QUERY_DEVICE)eglGetProcAddress("eglQueryDevicesEXT");
	printf("\n[1]扩展函数地址：\n");
	printf("	eglGetPlatformDisplayEXT = %p\n", (void *)g_get_platform_display);
	printf("	eglQueryDevicesEXT	 = %p\n", (void *)g_query_devices);
	if(g_get_platform_display == NULL) {
		printf("  x 连平台扩展函数都没有， 后续测试无法继续进行\n");
		return 1;
	}

	/* ===== 步骤2：先建一个”探针 display“读取 EGL_EXTERSIONS ======
	 * 之所以不用 eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS)?
	 * 因为EGL 规范 EGL_NO_DISPLAY 上查询依赖 EGL_EXT_Client_extensions,
	 * 不是所有实现都支持，用真实 display 最稳妥。这里用surfaceless为探针总能成功
	 * */
	printf("\n[2] 建立探针 display 读取扩展列表：\n");
	boot = g_get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if(boot != EGL_NO_DISPLAY && eglInitialize(boot, &mj, &mn) == EGL_TRUE) {
		exts = eglQueryString(boot, EGL_EXTENSIONS);
		printf("   EGL_EXTERSIONS 前240字符：\n   %s\n", exts ? exts : "(NULL)");
	}
	else {
		printf("  探针 display 建立失败 0x%x，扩展检查降级为跳过\n", eglGetError());
	}

	/* ====== 步骤3：surfaceless =====
	 * native_display 传 EGL_DEFAULT_DISPLAY(即NULL)：不需要任何原生窗口对象
	 * 这就是headless渲染能在容器/CI/服务器上的根本原因*/
	printf("\n[3] 逐个平台测试：");
	usable += probe_platform("surfaceless（MESA）",
				 EGL_PLATFORM_SURFACELESS_MESA,
				 EGL_DEFAULT_DISPLAY,
				 "EGL_MESA_platform_surfaceless", exts);
	
	/* ===== 步骤4：device 平台 =====
	 * EGL_EXT_platform_device 允许“直接对一个 EGLDevice建display
	 * 在GPU直通、多GPU选择、离屏计算场景很有用。
	 * 具体流程：先eglQueryDeviceEXT 枚举设备->取第0个-> 传给GetPlatformDisplay.
	 * 无GPU 的 llvmpipe 通常返回 0 个设备，此时打印说明并跳过*/
	printf("\n[4] device平台（EGL_EXT_platform_device）:\n");
	if(g_query_devices == NULL) {
		printf("   x 没有 eglQueryDeviceEXT, 跳过\n");
	} else {
		EGLint ndev = 0;
		if(g_query_devices(0, NULL, &ndev) == GL_TRUE && ndev > 0) {
			EGLDeviceEXT *devs = (EGLDeviceEXT*)calloc((size_t)ndev, sizeof(EGLDeviceEXT));
			printf("   枚举到 %d 个 EGLDeviceEXT\n", (int)ndev);
			if(devs != NULL) {
				EGLint got = 0;
				if(g_query_devices(ndev, devs, &got) == EGL_TRUE && got > 0) {
					usable += probe_platform("device #0（EXT）",
								EGL_PLATFORM_DEVICE_EXT,
								devs[0],
								"EGL_EXT_platform_device", exts);
				}
				free(devs);
			}
		} else {
			printf("   枚举到 0 个设备（软件渲染后端不暴露EGLDevice），跳过\n");
			printf("   真实 GPU 机器上这一步会列出/dev/dri 对应的设备。\n");
		}
	}

	/* ===== 步骤5：GBM平台 =====
	 * GBM 是没有窗口系统时怎么分配GPU buffer。
	 * EGL_PLATFORM_GBM_KHR 要求 native_display 是 struct gbm_device*
	 * 而gbm_create_device 又需要一个DRM render node 的fd
	 * 如果没有/dev/dri就会直接跳过*/
	printf("\n[5] gbm平台（EGL_KHR_platform_gbm）:\n");
	const char *node = "/dev/dri/renderD128";
	int fd = open(node, O_RDWR | O_CLOEXEC);	//O_CLOEXEC : exec时不泄露fd
	if(fd > 0) {
		struct gbm_device *gbm = gbm_create_device(fd);
		if(gbm == NULL) {
			printf("   x gbm_create_device 失败\n");
		} else {
			usable += probe_platform("gbm（KHR）", EGL_PLATFORM_GBM_KHR,
						 gbm, "EGL_KHR_platform_gbm", exts);
			gbm_device_destroy(gbm);
		}
		close(fd);
	}
	else{
		printf("    %s 打不开（无GPU / 无权限），跳过 GBM 平台\n", node);
	}

	/* ===== 步骤6：X11 / Wayland 平台 =====
	 * 这两个需要真正的显示服务（DISPLAY / WAYLAND_DISPLAY）,
	 * 而且 native_display 必须是 Display* / wl_display*。
	 * 此处没有引入libX11/wl_client依赖，只用 getenv 判断环境是否存在*/
	printf("\n[6] 窗口系统平台：\n");
	if (getenv("DISPLAY") != NULL) {
		printf("   DISPLAY = %s, 未链接libX11，跳过X11平台\n", getenv("DISPLAY"));		
	}
	else {
		printf("   没有DISPLAY， 跳过EGL_PLATFORM_X11_EXT（需要X Server + libX11）\n");
	}
	if (getenv("WAYLAND_DISPLAY") != NULL) {
		printf("   WAYLAND_DISPLAY = %s, 未链接 wayland-client，跳过\n");
	}
	else {
		printf("   没有WAYLAND_DISPLAY, 跳过 EGL_PLATFORM_WAYLAND_EXT\n");
	}
	printf("   这两个平台的native_display 分别是Display* 和 wl_display*, \n");
	printf("   和surfaceless 传 NULL 形成鲜明对比 —— 这就是 WSI 的本质。\n");

	/* =====步骤7：EGL 1.4 老接口兜底演示 =====
	 * eglGetDisplay(EGL_DEFAULT_DISPLAY)是老办法，平台有环境变量猜
	 * 在没有 EGL_PLATFORM 的服务器上大概率失败*/
	printf("\n[7] 老接口 eglGetDisplay(EGL_DEFAULT_DISPLAY)对照：\n");
	EGLDisplay old = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (old == EGL_NO_DISPLAY || eglInitialize(old, &mj, &mn) != EGL_TRUE) {
		printf("   x 失败 0x%x —— 因为没制定平台时 EGL 会去连 X11 \n", eglGetError());
		printf("     这就是必须写 EGL_PLATFORM = surfaceless 的原因\n");
		if(old != EGL_NO_DISPLAY) eglTerminate(old);
	}
	else {
		printf("     成功：EGL %d.%d（可能设了 EGL_PLATFORM\n）", (int)mj, (int)mn);
		eglTerminate(old);
		usable++;
	}

	/* ===== 步骤8：清理探针 display =====*/
	if(boot != EGL_NO_DISPLAY) {
		eglTerminate(boot);
	}

	printf("\n===========================================================================\n");
	printf(" 可用平台数 = %d（>= 1就够用）\n", usable);
	printf(" 结论：surfaceless 是唯一不依赖窗口系统/设备的平台\n");
	printf("\n===========================================================================\n");
	return (usable >= 1) ? 0 : 1;

	

}











































