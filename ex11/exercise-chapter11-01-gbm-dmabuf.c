/*
 * ======================================================================================================
 * 案例 11-01：GBM BO -> dma-buf fd (无 GPU 时完整降级演示)
 * ======================================================================================================
 *
 *【目的】
 *   GEM BO handle 是从哪来的？
 *   在没有窗口系统的 headless 场景里，答案是 GBM：
 *
 *      /dev/dri/renderD128（render node）
 *       -> gbm_create_device(fd)
 *       -> gbm_bo_create(...)			分配一块 GPU 可访问的 buffer
 *object
 *       -> gbm_bo_get_fd(bo)			※  导出成 dma-buf 文件描述符
 *       -> 这个 fd 可以：mmap 到 CPU / 传给 EGL 建 EGLImage
 *       		  / 传给另外一个进程 / 交给 KMS 扫描输出
 *   dma-buf 就是 linux 上“一块GPU buffer”的通用身份证，
 *   是 Mesa、DRM、V4L2、CUDA 之间零拷贝共享的基石
 *【两条路径都有完整实现】
 *   路径 A（有 /dev/dri）:真实调用全部 GBM API，导出真 dma-buf fd 并mmap 写像素
 *   路径 B（无 /dev/dri）:用 memfd_create 造一块等价的“模拟 BO”，
 *   			   按【完全相同的字段和步骤】演示 fd / stride / offset
 *			  / modifier / mmap / 写像素 / 读回 / 释放
 *【涉及的关键概念】
 *   render node vs card0 、GBM_BO_USE_*、stride(pitch)、plane/offset、
 *   format modifier(linear / tiled)、dma-buf fd 的生命周期与引用计数
 *
 * 【依赖】
 *    路径 A 有 libgbm + libdrm；路径B 只用 libc
 *    注意 drm_fourcc.h 里的 DRM_FORMAT_MOD_* 来自 libdrm，不是 gbm 自带的
 *    所以pkg-config 要同时列 gbm 和 libdrm，却 libdrm 可能会出现
 *    "libdrm/drm_fourcc.h: NO such file or directory"的错误
 *【编译】
 *   gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter11-01-gbm-dma-buf.c \
 *   -o build/ex11-01 $(pkg-config --cflags --libs gbm libdrm)
 *
 *【运行】
 *   ./build/ex11-01
 *
 *【预期输出】
 *   无 /dev/dri：”路径A 不可用” 提示 + 路径 B 完整跑通，打印 BO
 *属性表与中心像素值 有 /dev/dri: "路径 A ：真实 GBM" + mmap(dma-buf, size =
 *xxx) 自动走真实 GBM 路径
 * ======================================================================================================
 * */

#define _GNU_SOURCE // memfd_create / MFD_CLOEXEC

#include <errno.h>
#include <fcntl.h>             // open / O_RDWR / O_CLOEXEC
#include <gbm.h>               // GBM 全部 API
#include <libdrm/drm_fourcc.h> // DRM_FORMAT_MOD_LINEAR 等 modifier 常量
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h> // mmap /munmap / MAP_SHARED / MFD_*
#include <sys/stat.h> // fstat
#include <unistd.h>   // close / ftruncate
#include <libdrm/i915_drm.h>

#include <sys/socket.h>
#include <sys/wait.h>

#define I915_FORMAT_MOD_Y_TILED      fourcc_mod_code(INTEL, 2)
#define I915_FORMAT_MOD_4_TILED      fourcc_mod_code(INTEL, 9)

/* 宽度故意取 60，使 width*bpp = 240 不是 64 的倍数
 * 这样 stride 会被对齐到256，能直观看到“stride ≠ width*bpp”这个驱动常识*/
#define BO_W 60
#define BO_H 48
#define BPP 4 // ARGB8888 = 4 字节/像素

/* -----------------------------------------------------------------------------------------------------
 * print_bo_table：把一块 BO 的关键字段打成统一格式的表
 * 真实路径与模拟路径都调用它 —— 这样初学者能逐字段对照。
 *
 * 字段含义：
 *   fd		dma-buf 文件描述符（可跨进程传递）
 *   size	总字节数
 *   stride	每行字节数（pitch），通常【大于】width*bpp，因为有对齐填充
 *   offset	plane 0 在该 fd 中的起始偏移（多平面格式才非 0）
 *   format	fourcc，GBM_FORMAT_ARGB8888 = 'AR24'
 *   modifier	描述内存布局：LINEAR=0（CPU 可直接按行读）
 *   		tiled/compressed 布局则不能简单 mmap 当线性图像看
 *   planes	平面数（ARGB8888 是 1， NV12 是 2）
 * -----------------------------------------------------------------------------------------------------
 **/
static void print_bo_table(const char *title, int fd, size_t size,
                           uint32_t stride, uint32_t offset, uint32_t format,
                           uint64_t modifier, int planes, const char *source) {
  printf("\n ---- %s ----\n", title);
  printf("  来源		：%s\n", source);
  printf("  宽 x 高	：%d x %d 像素\n", BO_W, BO_H);
  printf("  dma-buf fd	: %d\n", fd);
  printf("  总大小	: %zu 字节\n", size);
  printf("  stride	: %u 字节/行（widt*bpp = %d，差值 = 对齐填充）\n",
         stride, BO_W * BPP);
  printf("  plane0 offset : %u\n", offset);
  printf("  format	：0x%08x（'AR24 = GBM_FORMAT_ARGB8888'）\n", format);
  printf("  modifier	: 0x%016llx(%s)\n", (unsigned long long)modifier,
         modifier == DRM_FORMAT_MOD_LINEAR ? "LINEAR 线性布局"
                                           : "非线性/压缩布局");
  printf("  plane 数量	：%d\n", planes);
}

/* -----------------------------------------------------------------------------------------------------
 * write_and_verify：往 mmap 出来的内存写渐变色，再读回中心像素验证
 * 两条路径公用这个函数，体现“dma-buf fd mmap 之后就是普通内存
 *
 * 参数：
 *   base   mmap  返回的起始地址
 *   stride 每行字节数（一定要用它算行地址，不能用 width*bpp）
 * -----------------------------------------------------------------------------------------------------*/
static void write_and_verify(unsigned char *base, uint32_t stride) {
  int x, y;
  unsigned char *center;

  /* 按 stride 逐行写：ARGB8888 在内存里是 B，G，R，A（小端）
   * 这里不纠结通道顺序，只要写入与读回一直就能证明“映射的是同一块内存”*/
  for (y = 0; y < BO_H; ++y) {
    unsigned char *row = base + (size_t)y * stride;
    for (x = 0; x < BO_W; ++x) {
      unsigned char *px = row + (size_t)x * BPP;
      px[0] = (unsigned char)(x * 4); // B
      px[1] = (unsigned char)(y * 5); // G
      px[2] = 200;                    // R
      px[3] = 255;                    // A
    }
  }

  center = base + (size_t)(BO_H / 2) * stride + (size_t)(BO_W / 2) * BPP;
  printf("  写入后读回中心像素（x=%d，y=%d）=（%u, %u, %u, %u）\n", BO_W / 2,
         BO_H / 2, center[0], center[1], center[2], center[3]);
  printf("  期望 B=%d G=%d R=200 A=255 -> %s\n",
			(BO_W / 2) * 4, (BO_H / 2) * 5,
			(center[0] == (unsigned char)((BO_W / 2) * 4) &&
			 center[1] == (unsigned char)((BO_H / 2) * 5) &&
			 (center[2] == 200 && center[3] == 255) ? "√ 一致" : "x 不一致"));
}

// 同线程 fd 引用计数实验：dup 后 close ，验证另一个 fd 仍可用
static int dup_refcount_experiment(int dma_fd, uint32_t stride, size_t size, const char *tag)
{
	int alias;
	struct stat a, b;
	unsigned char *m, *c;
	off_t pos;
	printf("\n ----- %s -> dup 与 file 引用计数 ---\n", tag);
	alias = dup(dma_fd);
	if (alias < 0) {
		printf("  x dup 失败：%s\n", strerror(errno));
		return -1;
	}
	printf("  dup(%d) -> %d （fd 号不同，指向同一个 struct file)\n", dma_fd, alias);

	if (fstat(dma_fd, &a) == 0 && fstat(alias, &b) == 0)
	{
		printf("  fstat：st_dev=%llu st_ino=%llu /副本 st_dev=%llu st_ino=%llu -> %s\n",
			(unsigned long long)a.st_dev, (unsigned long long)a.st_ino,
			(unsigned long long)b.st_dev, (unsigned long long)b.st_ino,
			(a.st_dev == b.st_dev && a.st_ino == b.st_ino) ? "同一底层对象" : "不同");
	}

	// 共享 f_pos —— dup 是同一个 struct file ，不是重新打开同一文件
	// 仅 memfd 路径成立，真实 dma_buf 的 .llseek 是 noop_llseek
	if (strstr(tag, "模拟") != NULL) {
		pos = lseek(alias, 123, SEEK_SET);
		printf("   lseek(alias, 123, SEEK_SET) -> %lld; 原 fd 当前偏移 = %lld -> %s\n",
			(long long)pos, (long long)lseek(dma_fd, 0, SEEK_CUR),
			(pos == 123 && lseek(dma_fd, 0, SEEK_CUR) == 123) ?
		       	"√ 同一个struct file（共享f_pos）" : "× 异常");
		lseek(dma_fd, 0, SEEK_SET);
	}

	close(alias);
	printf("  close(%d) 之后，原 fd %d 仍可用\n", alias, dma_fd);
	m = (unsigned char *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, dma_fd, 0);
	if (m == MAP_FAILED) {
		printf(" × mmap 失败：%s\n", strerror(errno));
		return -1;
	}
	c = m + (size_t)(BO_H / 2) * stride + (size_t) (BO_W / 2) * BPP;
	printf("  mmap（原 fd） -> 中心像素=(%u,%u,%u,%u)期望 B=%d G=%d -> %s\n",
		c[0], c[1], c[2], c[3], (BO_W / 2) * 4, (BO_H / 2) * 5,
		(c[0] == (unsigned char)((BO_W / 2) * 4) &&
		 c[1] == (unsigned char)((BO_H / 2) * 5) &&
		 c[2] == 200 && c[3] == 255) ? "√ 仍可用" : "× 已被释放");
	munmap(m, size);
	return 0;
}

// fork + SCM_RIGHTS 跨进程零拷贝,子线程 mmap 后读父线程写的像素
static int scm_rights_experiment(int dma_fd, uint32_t stride, size_t size, const char *tag)
{
	int sv[2], st = 0, rc = -1;
	pid_t pid;
	char dummy = 'F';		// SCM_RIGHTS 必须搭至少 1 字节真实数据
	struct iovec iov = { &dummy, sizeof(dummy) };
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct msghdr msg;		// 普通 send 只能发字节，sendmsg 可以多带一个【随包附件】通道

	printf("\n ---- %s -> fork + SCM_RIGHTS ----\n",tag);
	// 两个进程间的对讲机，得到 sv[0]、sv[1] 两个 fd，往一个写，另一个就能读
	// AF_UNIX（也叫 AF_LOCAL）本机进程间通信
	// SOCK_DGRAM 一次sendmsg = 一条完整消息，保边界
	// sv[2]，一对已连接好的 socket
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) < 0) {
		printf("  x socketpair 失败：%s\n", strerror(errno));
		return -1;
	}
	// printf 不是直接写屏幕
	// _IONBF 立刻写出；_IOLBF 遇到\n,sdout连终端；_IOFBF 缓冲区满/fflush/正常退出，stdout重定向到文件或管道
	// 防止 fork 复制 stdio 缓冲导致输出重复/丢失，关缓冲，每条 printf 立刻 write
	setvbuf(stdout, NULL, _IONBF, 0);
	fflush(NULL);
	
	pid = fork();
	if (pid == 0) {		// 子进程进 if
		int rfd = -1;
		char buf[1];
		struct iovec riov = { buf, sizeof(buf) };
		// CMSG_SPACE(n) 「头 + n 字节数据 + 尾部对齐填充」，用来开缓冲区
		char rcbuf[CMSG_SPACE(sizeof(int))];  
		struct msghdr rmsg;	// sendmsg 的随包附件	
		struct cmsghdr *cmsg;	// 附件的信封
		unsigned char *m, *c;

		close(sv[0]);
		close(dma_fd);	// 不关闭就会变成 fork 继承的零拷贝，而不是SCM_RIGHTS的零拷贝
		memset(rcbuf, 0, sizeof(rcbuf));
		memset(&rmsg, 0, sizeof(rmsg));
		// 告诉内核，正常数据放 riov；附件放 rcbuf，
		rmsg.msg_iov = &riov;
		rmsg.msg_iovlen = 1;
		rmsg.msg_control = rcbuf;
		rmsg.msg_controllen = sizeof(rcbuf);
		// 从 socket 接收数据，并把 rmsg 还原>为cmsghdr
		// 在此阻塞等待，父线程没发之前 子线程停在这
		if (recvmsg(sv[1], &rmsg, 0) < 0) {
			printf("  [child] recvmsg 失败\n");
			_exit(2);
		}
		// 拆信封附件，拿附件头->确认类型对->取出整数，就是新的fd（rfd）
		cmsg = CMSG_FIRSTHDR(&rmsg);
		if (cmsg == NULL || cmsg->cmsg_level != SOL_SOCKET || 
			cmsg->cmsg_type != SCM_RIGHTS) {
			printf("  [child] 没收到 SCM_RIGHTS\n");
			_exit(3);
		}
		memcpy(&rfd, CMSG_DATA(cmsg), sizeof(rfd));
		printf("  [child] 已 close 继承的 fd=%d; recvmsh 收到新 fd=%d\n", dma_fd, rfd);

		m = (unsigned char *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0);
		if (m == MAP_FAILED) {
			printf("  [child] mmap 失败：%s\n", strerror(errno));
			_exit(4);
		}
		c = m + (size_t)(BO_H / 2) * stride + (size_t)(BO_W / 2) * BPP;
		printf("  [child] mmap(收到的 fd) -> %p, 中心像素=(%u,%u,%u,%u)\n",
			(void *)m, c[0], c[1], c[2], c[3]);
		printf("  [child] 期望 B=%d G=%d R=200 A=255 -> %s\n",
			(BO_W / 2) * 4, (BO_H / 2) * 5,
			(c[0] == (unsigned char)((BO_W / 2) * 4) &&
			 c[1] == (unsigned char)((BO_H / 2) * 5) &&
			 c[2] == 200 && c[3] == 255) ? "√ 跨进程零拷贝成立" : "× 不一致");
		{
			int ok = (c[0] == (unsigned char)((BO_W / 2) * 4) &&
				  c[1] == (unsigned char)((BO_H / 2) * 5) &&
				  c[2] == 200 && c[3] == 255);
			munmap(m, size);
			close(rfd);
			close(sv[1]);
			fflush(NULL);
			_exit(ok ? 0 : 5);	// 用 _exit, 别跑父进程的清理流程
		}
	}
	if (pid < 0) {
		printf("  x fork 失败\n");
		close(sv[0]);
		close(sv[1]);
		return -1;
	}
	close(sv[1]);	// 关闭子进程那边的对讲机
	memset(cbuf, 0, sizeof(cbuf));
	memset(&msg, 0, sizeof(msg));
	// sendmsg 随包附件
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);
	{
		// 附件里的信封
		struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &dma_fd, sizeof(int));
	}
	printf("  [parent] sendmsg(SCM_RIGHTS, dma_fd=%d) + 1字节 dummy '%c'\n", dma_fd, dummy);
	if (sendmsg(sv[0], &msg, 0) < 0) {
		printf("  x sendmsg 失败：%s\n", strerror(errno));
	}
	else printf("  [parent] 已发送 —— 内核给 file 引用 + 1 并挂进子进程 fdtable \n");

	{
		pid_t w = waitpid(pid, &st, 0);
		(void)w;
		printf("  [parent] 子进程退出吗 = %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
	}

	rc = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
	close(sv[0]);
	return rc;

}

// 检测“按行线性访问”和“非线性（tile）访问”像素差异
static void dump_probe(unsigned char *base, uint32_t stride)
{
    int i;
    printf("  竖直线探：\n");
    for (i = 0; i < 4; ++i) {
        unsigned char *p = base + (size_t)(i + 1) * stride;
        printf("    (0,%d) = %02x%02x%02x%02x  线性期望 B=%d\n",
               i + 1, p[0], p[1], p[2], p[3],
               (unsigned char)((i + 1) * 5));
    }
    printf("  前 16 像素 B 通道：");
    for (i = 0; i < 16; ++i)
        printf("%02x ", base[i * BPP]);
    printf("\n");
}

/* -----------------------------------------------------------------------------------------------------
 * 路径 A：真是 GBM / dma-buf
 * 返回 0 成功，-1 表示“本机不可用，需走路径 B”
 * -----------------------------------------------------------------------------------------------------*/
static int real_gbm_path(const char *node) {
  int drm_fd = -1, dma_fd = -1;
  struct gbm_device *gbm = NULL;
  struct gbm_bo *bo = NULL;
  unsigned char *mapped = NULL;
  uint32_t stride = 0, offset = 0, format = 0;
  uint64_t modifier = 0;
  int planes = 1;
  size_t size = 0;
  int rc = -1;

  /* 1 打开 render node。
   * renderD128 是“渲染专用节点”，只做计算/渲染，不能设置显示模式；
   * card0 是“主节点”，能做 KMS modeset*/
  drm_fd = open(node, O_RDWR | O_CLOEXEC);
  if (drm_fd < 0) {
    printf("  x 打不开 %s：%s\n", node, strerror(errno));
    printf("    ->没有 GPU 设备节点， 路径 A 不可用，自动降级到路径 B\n");
    return -1;
  }
  printf("  √ 打开 %s -> drm_fd=%d\n", node, drm_fd);

  // 2 由 DRM fd 创建 GBM 设备（相当于 这个 GPU 的 buffer 分配器）
  gbm = gbm_create_device(drm_fd);
  if (gbm == NULL) {
    printf("  x gbm_create_device 失败\n");
    goto out;
  }
  printf("  √ gbm_create_device -> %p\n", (void *)gbm);

  /* 3 分配一块BO
   * GBM_BO_USE_RENDERING	: 这块 BO 会被 GPU 渲染
   * GBM_NO_USE_LINEAR	：要求线性布局（CPU 才好按行读，教学用）
   * 真实项目通常【不】强制 LINEAR，而是让驱动挑最优 tiling
   * 然后用 modifier 把布局信息一路传给 KMS(AddFB2WithModifiers)*/
  //bo = gbm_bo_create(gbm, BO_W, BO_H, GBM_FORMAT_ARGB8888,
  //                   GBM_BO_USE_RENDERING | GBM_BO_USE_LINEAR);
  uint64_t mods[] = {
  	I915_FORMAT_MOD_4_TILED,
	I915_FORMAT_MOD_Y_TILED,
	DRM_FORMAT_MOD_LINEAR,
  };
  const char *mod_name[] = { "4_TIED", "Y_TILED", "LINEAR" };
  int n_mods = 3, i = 0;
  for (; i < n_mods; ++i) {
  	 bo = gbm_bo_create_with_modifiers(gbm, BO_W, BO_H, GBM_FORMAT_ARGB8888,
			  &mods[i], 1);	
  	if (bo != NULL) break;
  }
  
  if (bo == NULL) {
    printf("  x gbm_bo_create 失败\n");
    goto out;
  }
  printf("  √ gbm_bo_create -> %p\n", (void *)bo);
  printf("  modifier:mod_name 是 %s, gbm_bo_get_modifier\n", mod_name[i]);

  /* 4 ※ 导出dma-buf fd —— 本案例最重要的一步
   * 这个 fd 才是可以 sendmsg（SCM_RIGHTS）传给别的进程的“身份证”*/
  dma_fd = gbm_bo_get_fd(bo);
  if (dma_fd < 0) {
    printf("  × gbm_bo_get_fd 失败\n");
    goto out;
  }

  stride = gbm_bo_get_stride(bo);
  offset = (uint32_t)gbm_bo_get_offset(bo, 0);
  format = gbm_bo_get_format(bo);
  modifier = gbm_bo_get_modifier(bo);
  planes = (int)gbm_bo_get_plane_count(bo);
  size = (size_t)stride * (size_t)BO_H;
  print_bo_table("路径 A：真实 GBM / dma-buf", dma_fd, size, stride, offset,
                 format, modifier, planes, "gbm_bo_create() + gbm_bo_get_fd()");

  /* 5 通过 dma-buf fd 直接 mmap 到 cpu 地址空间。
   * 这只对 LINEAR 布局（或驱动允许 CPU 访问的布局）成立*/
  mapped = (unsigned char *)mmap(NULL, size, PROT_READ | PROT_WRITE,
		  		  MAP_SHARED, dma_fd, 0);
  if (mapped == MAP_FAILED) {
  	printf("  x mmap(dma-buf) 失败：%s\n", strerror(errno));
	mapped = NULL;
	goto out;
  }
  printf("  √ mmap(dma_fd, size=%zu) -> %p\n", size, (void *)mapped);
  write_and_verify(mapped, stride);
  dump_probe(mapped, stride);

  {
  	// 演示 fd 是可传递的：同一个 fd 再 mmap 一次得到另一个虚拟地址，
	// 但写入的内容在两边都可见 —— 这就是零拷贝的本质（同一块物理内存）
  	unsigned char *mapped2 = (unsigned char *)mmap(NULL, size, PROT_READ | PROT_WRITE,
						       MAP_SHARED, dma_fd, 0);
	if (mapped2 != MAP_FAILED) {
		unsigned char *c2 = mapped2 + (size_t)(BO_H / 2) * stride
			            + (size_t)(BO_W / 2) * BPP;
		printf("  ※ 同一个 fd 第二次 mmap -> %p, 读到中心像素=(%u,%u,%u,%u)\n",
			(void *)mapped2, c2[0], c2[1], c2[2], c2[3]);
		printf("    两个虚拟地址不同，但内容一致 -> 没有发生任何像素拷贝\n");
		munmap(mapped2, size);
	}
  }	

  // 同线程 fd 引用计数实验
  const char *tag = "路径A:真实 dma-buf";
  (void)dup_refcount_experiment(dma_fd, stride, size, tag);
  
  // 跨线程零拷贝实验
  (void)scm_rights_experiment(dma_fd, stride, size, tag);
  rc = 0;
  
out:
  // 6 严格按创建顺序反向释放，一个都不能漏
  if (mapped != NULL) { munmap(mapped, size);   printf("  已 munmap\n"); }
  if (dma_fd >= 0)    { close(dma_fd);		printf("  已 close(dma-buf fd)\n"); }
  if (bo != NULL)     { gbm_bo_destroy(bo);	printf("  已 gbm_bo_destroy\n"); }
  if (gbm != NULL)    { gbm_device_destroy(gbm);printf("  已 gbm_device_destroy\n"); }
  if (drm_fd >= 0)    { close(drm_fd);		printf("  已 close(drm fd)\n"); } 
  return rc;
}

/* -----------------------------------------------------------------------------------------------------
 * 路径 B：无 GPU 时的“模拟 BO”
 * 用 memfd_create 造一个匿名文件当 dma-buf，按真实 BO 的字段完整走一遍
 * 所有步骤与路径 A --对应，注释里标出真是 API 的名字
 * -----------------------------------------------------------------------------------------------------*/
static int simulated_bo_path(void)
{
	int dma_fd = -1;
	unsigned char *mapped = NULL;
	uint32_t stride;
	uint32_t offset = 0;
	uint32_t modifier = DRM_FORMAT_MOD_LINEAR;	// 线性布局，值就是0
	size_t size;
	int rc = -1;
	
	/* 对应gbm_create_device + gbm_bo_create：
	 * memfd_create 创建一个“只存在与内存、由 fd 引用”的文件，
	 * 语义上和 dma-buf 一样：fd 只是句柄，底层是一块可以被 mmap 的内存*/
	dma_fd = memfd_create("pixu-sim-bo", MFD_CLOEXEC);
	if (dma_fd < 0) {
		printf("  x memfd_create 失败：%s\n", strerror(errno));
		return -1;
	}
	printf("  √ memfd_create(\"pixu-sim-bo\") -> 模拟 dma-buf fd=%d\n", dma_fd);

	/* 对应 BO 的stride：真实驱动会按硬件要求对齐（常见 64/128/256 字节）
	 * 故意留点padding，更清楚地体验 stride ≠ width*bpp 的效果*/
	stride = (uint32_t)(((BO_W * BPP) + 63u) & ~63u);
	size = (size_t) stride * (size_t)BO_H;
	if (ftruncate(dma_fd, (off_t)size) != 0) {
		printf("  x frtuncate 失败：%s\n", strerror(errno));
		goto out;
	}
	printf("  √ ftruncate -> %zu 字节（stride 按 64 字节对齐）\n", size);

	print_bo_table("路径 B：模拟 BO（无 GPU 时的等价演示）", dma_fd, size, stride,
			offset, (uint32_t)GBM_FORMAT_ARGB8888, modifier, 1,
			"memfd_create() + ftruncate(), 对应 gbm_bo_create()");

	// 对应 dma-buf 的mmap(DMA_BUF_IOCTL_SYNC)之后
	mapped = (unsigned char *)mmap(NULL, size, PROT_READ | PROT_WRITE,
					MAP_SHARED, dma_fd, 0);
	if (mapped == MAP_FAILED) {
		printf("  x mmap 失败：%s\n", strerror(errno));
		mapped = NULL;
		goto out;
	}
	printf("  √ mmap -> %p\n", (void *)mapped);
	write_and_verify(mapped, stride);

	// 演示“fd 是可传递的”：同一个 fd 再 mmap 一次得到另一个虚拟地址
	// 但写入的内容在两边都可见 —— 这就是零拷贝的本质（同一块物理内存）
	{
		unsigned char *mapped2 = (unsigned char *)mmap(NULL, size, PROT_READ | PROT_WRITE, 
								MAP_SHARED, dma_fd, 0);
		if (mapped2 != MAP_FAILED) {
			unsigned char *c2 = mapped2 + (size_t)(BO_H / 2) * stride 
					    + (size_t)(BO_W / 2) * BPP;
			printf("  ※ 同一个 fd 第二次 mmap -> %p, 读到中心像素=(%u,%u,%u,%u)\n",
					(void *)mapped2, c2[0], c2[1], c2[2], c2[3]);
			printf("    两个虚拟地址不同，但内容一致 -> 没有发生任何像素拷贝\n");
			munmap(mapped2, size);
		}
	}

	// 同线程 fd 引用计数实验
	const char *tag = "路径B:模拟 dma-buf";
	dup_refcount_experiment(dma_fd, stride, size, tag);

	// 跨进程零拷贝实验
	(void)scm_rights_experiment(dma_fd, stride, size, tag);	
	rc = 0;
out:
	if (mapped != NULL)	{ munmap(mapped, size); printf("  已 munmap\n"); }
	if (dma_fd >= 0) 	{ close(dma_fd);	printf("  已 close(模拟 dma-buf fd)\n"); }
	return rc;
}


/* -----------------------------------------------------------------------------------------------------
 * main
 * -----------------------------------------------------------------------------------------------------*/
int main(void)
{
	const char *node = "/dev/dri/renderD128";
	int used_real;

	printf("=========================================================================================\n");
	printf(" 案例 11-01：GBM BO -> dma-buf fd （含无 GPU 降级路径）\n");
	printf("=========================================================================================\n");

	printf("\n--- 尝试路径 A：真实 GBM ---\n");
	used_real = (real_gbm_path(node) == 0);

	if (!used_real) {
		printf("\n--- 路径 B：模拟 BO（保证本案例一定能跑完）---\n");
		if (simulated_bo_path() != 0) {
			printf(" x 模拟路径也失败了\n");
			return 1;
		}
	}

	// 真实 Mesa / 内核 API 对照表
	printf("\n--- 真实 API 对照表 ---\n");
	printf("  %-40s | %s\n", "本案例", "真实世界");
	printf("  %-40s | %s\n", "open(/dev/dri/rnederD128)", "DRM render node fd");
	printf("  %-40s | %s\n", "gbm_create_device", "创建 GBM buffer 分配器");
	printf("  %-40s | %s\n", "gbm_bo_create", "内核 GEM/TTM 分配 BO");
	printf("  %-40s | %s\n", "※gbm_bo_get_fd", "dma_buf_export() + dma_buf_fd()");
	printf("  %-40s | %s\n", "stride / offser/ modifier", "AddFB2WithModifiers 的参数（KMS）");
	printf("  %-40s | %s\n", "mmap(dma_fd)", "CPU 访问：dma_buf_mmap + DMA_BUF_IOCTL_SYNC");
	printf("  %-40s | %s\n", "fd 传给别的进程", "SCM_RIGHTS / EGL_EXT_image_dma_buf_import");
	printf("  %-40s | %s\n", "close(fd)", "dma_buf_put(), 引用计数归零才释放");
	printf("\n Mesa 侧对应点：winsys 的 resource_get_handle(TYPE_FD)、\n");
	printf(" EGL 侧 eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT, ...)、\n");
	printf(" KMS 侧 drmModeAddFB2WidthModifiers() \n");
	printf("\n 下一步 用纯 c 模拟 dma-buf 完整的 exporter / importer / sg_table / refcount / fence 生命周期\n");

	printf("\n返回码 = 0\n");
	return 0;
}





















