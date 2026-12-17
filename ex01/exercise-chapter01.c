






#include<EGL/egl.h>	/*EGL全部API*/
#include<GLES2/gl2.h>	/*GLES2 API 与常量：glGeStrring/GL_VENDOR等*/
#include<stdio.h>	/*printf/snprintf; 打印输出*/
#include<stdlib.h>	/*getenv：读取影响Mesa的环境变量*/
#include<string.h>	/*strlen：处理扩展字符串时备用*/
#include<sys/stat.h>	/*stat：检查/dev/dri设备节点是否存在*/
#include<stdint.h>	/*uint16_t/uint8_t:检测字节时序用*/

/*打印一个；环境变量*/
static void print_env(const char* name)
{
	const char* value = getenv(name);	/*取值，为设置时返回NULL*/
	
	/*左对齐，终端输出一张表，用于对比*/
	if(value != NULL) {
		printf(" %-34s = %s\n", name, value);
	}
	else {
		printf(" %-34s = (未设置，Mesa将用默认值)\n", name);
	}
}


/* 打印空格分隔的扩展列表
 * glGetString(GL_EXTENSIONS)返回的是驱动内部的只读字符串
 *
 * label 打印在前面的名字，例如 "GL_EXTENSIONS"
 * list  扩展大字符串，可能为NULL（驱动没给）
 * max_show 最多可列出多少条， 避免刷屏（0表示只统计不列明细）
 * */
static void print_ext_list(const char* label, const char *list, int max_show)
{
	const char* p;	//只读游标，永不写入，遇到空格就切下一段
	int count = 0;	//统计到的扩展总数

	if(list == NULL) {
		/*没makeurrent、驱动不支持时可能走到这里*/
		printf(" %-24s: (驱动返回NULL)\n", label);
		return;
	}

	printf(" %-24s:\n", label);
	p = list;
	while(*p != '\0') {
		const char *start;
		int len;

		while(*p == ' ') p++;
		if(*p == '\0') break;
		start = p;
		while(*p !='\0' && *p != ' ') p++;
		len = (int)(p - start);
		count++;

		if(max_show > 0 && count <= max_show) {
			/*%.*s 的星号表示精度由参数给出，只打印len个字符*/
			/*该方法可以不修改原字符串就能切词的常用技巧*/
			printf("  [%3d]%.s\n", count, len, start);
		}
	}
	printf("   -----共%d个扩展%s-----\n", 
			count, (max_show > 0 && max_show < count) ? "(上面只列出前若干条)" : "");
}


/*打印EGLConfig的关键属性，
 * eglGetConfigAttrib把属性值写进最后一个参数（EGLint*）， 失败返回EGL_FALSE*/
static void print_cfg_attrib(EGLDisplay dpy, EGLConfig cfg, EGLint attrib, const char* name)
{
	EGLint value = 0; // 一定要初始化：查询失败时也能打印出确定的0

	if(eglGetConfigAttrib(dpy, cfg, attrib, &value) ==  EGL_TRUE) {
		printf("  %-22s = %d\n", name, (int)value);
	}
	else {
		printf("  %-22s = (查询失败0x%x)\n", name, eglGetError());
	}
}


int main(void) {
	
	EGLDisplay dpy = EGL_NO_DISPLAY;
	EGLConfig cfg = NULL;
	EGLContext ctx = EGL_NO_CONTEXT;
	EGLSurface surf = EGL_NO_SURFACE;
	EGLint major = 0, minor = 0;		/*eglinitialize回填的EGL版本号*/
	EGLint num_cfg = 0;			/*eglChooseConfig回填的匹配数量*/
	int rc = 1;				/*进程返回码，默认1表示失败*/

	/*EGLConfig选择条件：我要怎么样的画布。
	 * 最后的EGL_NODE是必须的，少了它EGL会一直往后读内存，后果随机*/
	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,	//离屏用PBuffer,不需要窗口
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, // 这个config能创建GLES2 context
		EGL_RED_SIZE, 8,	// R通道8位
		EGL_GREEN_SIZE, 8, 	// G通道8位
		EGL_BLUE_SIZE, 8, 	// B通道8位
		EGL_ALPHA_SIZE, 8, 	// A通道8位
		EGL_NONE		// 结束标志
	};

	/*GLES2 Context属性：2 表示OPENGL ES2.0兼容上下文
	 * Mesa实际会给到ES3.2， 但接口是向下兼容的*/
	EGLint ctx_attr[] = {
		EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE
	};

	/*PBuffer尺寸：64*64，此处只需要一个合法的渲染目标，不显示它*/
	EGLint pb_attr[] = {
		EGL_WIDTH, 64,
		EGL_HEIGHT, 64,
		EGL_NONE
	};


	//==========1:编译期信息，跟Mesa入关，但能理解： 编译 vs 运行==========
	printf("\n=====1:编译期信息==========");
	printf("编译器：	GCC %d.%d.%d\n",
		__GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__);
	printf("编译时间：	%s %s\n", __DATE__, __TIME__);
	printf("指针宽度：	%d位\n", (int)(sizeof(void*)*8));
	
	/*用union检测字节序： 给16位赋0x0102，看低地址放的是01还是02
	 * GPU/驱动里寄存器和命令流对极其敏感，chap01讲过这个基础*/
	{
		union{
			uint16_t word;
			uint8_t bytes[2];
		}endian;
		endian.word = 0x0102;
		printf("本机字节序	：%s\n", (endian.bytes[0] == 0x02) ? "小端(Little Endian)" : "大端(Big Endian)");
	}

	// ================2:进程环境 Mesa就是靠这些变量被遥控的============
	printf("\n====== 第2层：影响Mesa的环境变量=====\n");
	print_env("EGL_PLATFORM");		// 选EGL平台： surfaceless/x11/wayland/device
	print_env("LIBGL_ALWAYS_SOFTWARE");	// 强制走软件渲染
	print_env("GALLIUM_DRIVER");		// 制定Gallium驱动名，如llvmpipe
	print_env("MESA_LOADER_DRIVER_OVERRIDE");	// 更底层的驱动覆盖，优先级很高
	print_env("LP_NUM_THREADS");		// llvmpipe线程数，0=自动
	print_env("MESA_DEBUG");		// 打开Mesa内部调试输出
	printf("提示：改变这些变量再运行一次本程序，对比GL_RENDERER一行即可理解分层");

	//================第3层、EGL加载器================
	printf("\n========第3层：EGL加载器/libEGL======");
	printf("\n  这一层回答：谁提供了EGL？支持哪些客户端API？有哪些扩展？\n");

	/* eglGetDisplay(EGL_DEFAULT_DISPLAY):拿一个“默认显示设备”的句柄
	 * 注意它只是拿句柄，此时还没真正连到驱动；真正初始化在eglinitialize
	 * EGL_DEFAULT_DISPLAY 在surfaceless平台下会被映射到软件后端
	 * */
	dpy = eglGetDisplay(EGL_NO_DISPLAY);
	if(dpy == EGL_NO_DISPLAY) {
		printf(" X eglGetDisplay失败，错误码0x%x\n", eglGetError());
		goto clearup;
	}
	printf("EGLDisplay句柄 = %p\n", (void*)dpy);

	/*eglInitialize : 真正加载驱动、建立与后端的连接
	 * major/minor是传出参数，回填EGL规范版本
	 * */
	if(eglInitialize(dpy, &major, &minor) != EGL_TRUE) {
		printf(" X eglInitialize失败，错误码0x%x\n", eglGetError());
		goto clearup;
	}
	printf(" EGL版本  = %d.%d\n", (int)major, (int)minor);

	/*
	 *eglQueryString的第二个参数决定“问什么“：
	 EGL_VENDOR  		// 实现厂商
	 EGL_VERSION		// EGL版本+驱动信息
	 EGL_CLIENT_APIS	// 支持创建哪些API的context
	 EGL_EXTENSIONS		// 支持的EGL扩展（空格分隔大字符串）
	 * */
	printf(" EGL_VENDOR	= %s\n", eglQueryString(dpy, EGL_VENDOR));
	printf(" EGL_VERSION	= %s\n", eglQueryString(dpy, EGL_VERSION));
	printf(" EGL_CLIENT_APIS= %s\n", eglQueryString(dpy, EGL_CLIENT_APIS));
	print_ext_list(" EGL_EXTENSIONS", eglQueryString(dpy, EGL_EXTENSIONS), 8);

	// ============4、EGLConfig 画布格式===============
	printf("\n=====4、EGLConfig 能申请到什么格式的画布=======\n");
	
	/*eglChooseConfig : 按cfg_attr的条件筛选，把结果写进&cfg，数量写进nul_cfg
	 * 第三个参数是数组，第四个参数是最多要几个， 这里只要1个即可*/
	if(eglChooseConfig(dpy, cfg_attr, &cfg, 1, &num_cfg) != EGL_TRUE || num_cfg < 1) {
		printf("  X eglChooseConfig 没找到匹配的config， 错误码0x%x， 数量%d\n",
				eglGetError(), (int)num_cfg);
		goto clearup;
	}
	printf(" 匹配的config数量 = %d（本程序只取第1个\n", (int)num_cfg);
	print_cfg_attrib(dpy, cfg, EGL_BUFFER_SIZE, "EGL_BUFFER_SIZE");
	print_cfg_attrib(dpy, cfg, EGL_RED_SIZE, "EGL_RED_SIZE");
	print_cfg_attrib(dpy, cfg, EGL_GREEN_SIZE, "EGL_GREEN_SIZE");
	print_cfg_attrib(dpy, cfg, EGL_BLUE_SIZE, "EGL_BLUE_SIZE");
	print_cfg_attrib(dpy, cfg, EGL_ALPHA_SIZE, "EGL_ALPHA_SIZE");
	print_cfg_attrib(dpy, cfg, EGL_DEPTH_SIZE, "EGL_DEPTH_SIZE");
	print_cfg_attrib(dpy, cfg, EGL_SAMPLES, "EGL_SAMPLES");
	print_cfg_attrib(dpy, cfg, EGL_SURFACE_TYPE, "EGL_SURFACE_TYPE(位掩码)");
	print_cfg_attrib(dpy, cfg, EGL_RENDERABLE_TYPE, "EGL_RENDERABLE_TYPE(位掩码)");

	// =============5、创建Context与Surface, 并接上电流
	printf("\n======5:Context/Surface/MakeCurrent======");
	printf("\n  (只有Makeurrent之后，glGetString才有意义)");

	// 创建GLES Context: 它保存了全部GL状态机（当前绑定文理、program、blend...)
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if(ctx == EGL_NO_CONTEXT) {
		printf(" X eglCreateContext失败，错误码0x%x\n", eglGetError());
		goto clearup;
	}
	printf(" EGLContext	= %p\n", (void*)ctx);

	/*创建PBuffer Surface: 一块离屏画布， 不需要X11/Wayland窗口
	 * 这正式headless（无头）渲染的关键，chap01/chap13会反复用到*/
	surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
	if(surf == EGL_NO_SURFACE) {
		printf("  X eglCreatePbufferSurface失败， 错误码0x%x\n", eglGetError());
		goto clearup;
	}
	printf(" EGLSurface(PBuffer)=%p(64x64)\n", (void*)surf);

	/* eglMakeCurrent:把这个线程+这个context+这块surface三者绑定
	 * 一个线程对应一个GL状态
	 * */
	if(eglMakeCurrent(dpy, surf, surf, ctx) != EGL_TRUE) {
		printf(" X eglMakeCurrent失败，错误码0x%x\n", eglGetError());
		goto clearup;
	}
	printf("  eglMakeCurrent	= 成功 GL调用现在有归属了\n");

	// ==============6、真正的GL驱动信息================
	printf("\n========6：GL/Mesa驱动（谁在真正画像素）======\n");
	// glGetString 返回const GLubytes, 用%s打印时强转const char*更稳妥
	printf("  GL_VENDOR	= %s\n", (const char*)glGetString(GL_VENDOR));
	printf("  GL_RENDERER	= %s\n", (const char*)glGetString(GL_RENDERER));
	printf("  GL_VERSION	= %s\n", (const char*)glGetString(GL_VERSION));
	printf("  GLSL_VERSION	= %s\n", (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));
	// 扩展列表通常很多，只列10条，其余统计数量
	print_ext_list("GL_EXTENSIONS", (const char*)glGetString(GL_EXTENSIONS), 10);

	// GL还能打印硬件/驱动上限
	{
		GLint max_tex = 0;
		glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
		printf(" GL_MAX_TEXTURE_SIZE= %d\n", (int)max_tex);
	}
	
	// ==============7、内核DRM设备节点
	printf("\n=======7：内核DRM（硬件路径是否存在）====\n");
	{
		struct stat st;	//stat 把文件元数据填进这个结构
		const char *node = "/dev/dri/renderD128";	// render node, chap11 会用到
		if(stat(node, &st) == 0) {
			printf("  %s 存在-> 有GPU、Mesa可以走硬件驱动\n", node);
		}
		else {
			printf(" %s 不存在-> 本机没有可用的DRM设备\n", node);
			printf(" 因此当前GL_RENDERER只能是软件渲染(llmpipe/sodtpipe).\n");
			printf(" 这正本教程选择surfaceess + llvmpipe的原因：无需GPU也能学.\n");
		}
	}
	printf("\n========探测完成：从上到下7层全部走通=========\n");
	rc = 0;		// 走到这里才算成功

clearup:
	/* 统一释放：顺序与创建顺序相反
	 * 这是C语言资源管理的铁律，Mesa/内核驱动源码里随处可见同样的模式
	 * 每个if判断都不能省：对象可能压根没创建成功
	 * */
	printf("\n----------资源释放（顺序：解绑->Surface->Context->Display）-----\n");

	/*先解绑当前上下文，否则销毁一个仍在使用中的context是不安全的*/
	if(dpy != EGL_NO_DISPLAY) {
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		printf(" 已绑定当前context\n");
	}
	if(surf != EGL_NO_SURFACE) {
		eglDestroySurface(dpy, surf);
		printf(" 已销毁EGLSurface\n");
	}
	if(ctx != EGL_NO_CONTEXT) {
		eglDestroyContext(dpy, ctx);
		printf(" 已销毁EGLContext\n");	
	}
	if(dpy != EGL_NO_DISPLAY) {
		eglTerminate(dpy);
		printf(" 已eglTerminate\n");
	}

	printf("返回码 = %d(0 表示成功)\n", rc);
	return rc;

}
























































