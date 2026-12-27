
/* =========================================================================================================================
 * 案例 10-01：从 draw_vbo 到 DRM ioctl —— 手写一个 GPU命令流
 * =========================================================================================================================
 *
 *【目的】
 *  pipe_context.draw_vbo() 在硬件后端并不会立刻画像素，它只是
 *  “要画什么”翻译成 GPU 能懂到命令，写进一块命令蝗虫
 *  （batchbuffer / command stream / ring buffer），攒够一批再给内核提交
 *
 *【完整链路】：
 *   GL draw call
 *     ->  state_tracker 生成 Gallium 工单
 *     ->  驱动把工单编码成硬件命令（SET_STATE / BIND_BO / 3DPRIMITIVE）
 *     ->  写进 batchbuffer，同时记录 relocation（BO 地址待内核回填）
 *     ->  flush：winsys 调用 DRM ioctl 提交命令缓冲
 *     ->  内核校验 -> 调度 GPU -> 挂 dma_fence
 *     ->  GPU执行完发中断 -> fence signaled -> 用户态知道“画完了”
 *【步骤】
 *  1. 定义 4 种命令，逐条 emit 到 ring buffer
 *  2. 十六进制 dump 整个命令缓冲（真实调试时就是这么看命令流的）
 *  3. 构造一个“DRM ioctl 参数结构”并打印（模拟 execbuffer2）
 *  4. 模拟内核/GPU 执行与终端
 *  5. 演示 fence 状态从 unsignaled -> signaled，以及“提交 ≠ 完成”
 *
 *【涉及知识点】
 *  1. 命令缓冲 / ring buffer / batchbuffer 的区别
 *  2. relocation：命令里写的是 BO 句柄， GPU 地址由内核回填
 *  3. DRM_IOCTL_*_EXECBUFFER / CS 提交模型
 *  4. dma_fence 生命周期
 *  5. 驱动要“攒批”而不是每条命令都 ioctl
 *
 *【零依赖】只用 libc，不链接任何图形库
 * 
 *【编译】
 *   gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter10-01-command-stream.c -o build/ex10-01
 *
 *【运行】 ./build/ex10-01
 * 
 *【预期输出】
 *  4 条命令的 emit 日志 + 十六进制 dump + ioctl 参数 + GPU 执行日志
 *  + fence 状态变化时间线
 *=========================================================================================================================*/

#define POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#include <stdio.h>
#include <stdint.h>
#include <string.h>	// memset
#include <stdlib.h>	// NULL

/* -----------------------------------------------------------------------------------------------------------------------
 * 命令操作码
 * 真实驱动里这些是 GPU 手册定义的寄存器/指令编码（如 Intel MI_*命令、
 * AMD PM4 包、Mali 的 job descriptor），这里用自定义小整数代替。
 * -----------------------------------------------------------------------------------------------------------------------*/
#define CMD_NOP			0x0000u
#define CMD_SET_STATE		0x1001u		// 绑定一个 CSO / 状态字
#define CMD_BIND_RESOURCE	0x1002u		// 引用一块 BO（顶点缓冲、纹理）
#define CMD_DRAW		0x1003u		// 发起绘制，相当于 3DPRIMITIVE
#define CMD_FLUSH		0x1004u		// 命令缓冲结束标志

/* -----------------------------------------------------------------------------------------------------------------------
 * 一条命令：4 个 32 位字 = 16 字节。
 * 硬件命令格式是【按字编址】的，宽度必须与 GPU手册一直；
 * -----------------------------------------------------------------------------------------------------------------------*/
struct command {
	uint32_t op;
	uint32_t a;
	uint32_t b;
	uint32_t c;
};

/* -----------------------------------------------------------------------------------------------------------------------
 * ring buffer / batchbuffer: 一段连续内存，驱动顺序往里写命令
 * 真实驱动会有“写指针 + 环形回绕 + 空间检查”，这里简化成线性数组
 * -----------------------------------------------------------------------------------------------------------------------*/
#define RING_CAP 5
struct ring_buffer {
	struct command cmd[RING_CAP];
	int count;
	int head;		// 下一个写入槽
	int tail;		// 下一条未提交命令的槽
	unsigned submits;	// 累计 flush 计数
};

static inline const struct command *ring_at(const struct ring_buffer *r, int i) 
{
	return &r->cmd[(r->tail + i) % RING_CAP];
}

// GEM BO 地址回填
#define MAX_BO 8
struct reloc_entry {
	uint32_t cmd_offset;	// 命令缓冲区内字节偏移
	uint32_t bo_index;	// 索引 bo_handles[]
	uint32_t gpu_addr;	// 内核校验后回填
};

/* -----------------------------------------------------------------------------------------------------------------------
 * dma_fence：提交命令时挂上的“完成凭证”
 * signaled=0 只表示“还没画完”，不代表“没提交”
 * -----------------------------------------------------------------------------------------------------------------------*/
struct dma_fence {
	unsigned seq;		// 全局递增序号，对应内核的 fence seqno
	int signaled;
	const char *driver;	// 谁创建的这个 fence
};

/* -----------------------------------------------------------------------------------------------------------------------
 * 模拟 DRM ioctl 的参数结构
 * 真是内核里是 drm_i915_gem_execbuffer2 / drm_amdgpu_cs_in 等
 * 字段里由内核 uapi 头文件定义
 * -----------------------------------------------------------------------------------------------------------------------*/
struct submit_args {
	uint32_t ioctl_nr;		// ioctl 命令号
	uint32_t cmd_count;		// 命令条数
	uint32_t cmdbuf_gpu_addr;	// 命令缓冲区的 GPU 虚拟地址
	uint32_t bo_count;		// 本次引用了多少 BO
	uint32_t flags;			// 是否阻塞，是否走高级优先级队列
	int	 fence_fd;		// 显示同步输出 fd

	uint32_t bo_handles[MAX_BO];		// GEM BO ,可以是顶点缓冲区也可以是命令缓冲区
	struct reloc_entry reloc[MAX_BO];	// 地址回填
	uint32_t reloc_count;
};

// 全局时间线序号：真实内核每个 fence context 有自己的 seqno 序号
static unsigned g_timeline = 0;


static struct dma_fence *winsys_submit(const struct ring_buffer *r);

static struct dma_fence *flush_ring(struct ring_buffer *r) 
{
	struct dma_fence *f;
	if (r->count == 0) return NULL;
	printf("  [flush] 提交 %d 条命令（tail=%d  head=%d）\n", r->count, r->tail, r->head);
	f = winsys_submit(r);
	r->submits++;
	r->count = 0;
	r->tail = r->head;	// 内核已取走：tail 追上head
	return f;
}

/* -----------------------------------------------------------------------------------------------------------------------
 * emit_cmd：往 ring 里追加一条命令并打印
 * 真实驱动里这一步是 ’*batch++ = MI_LOAD_REGISTER_IMM(...)‘之类的写内存
 * 唯一的区别是它们写的是 mmap 出来的 GPU 可见内存
 * -----------------------------------------------------------------------------------------------------------------------*/
static void emit_cmd(struct ring_buffer *r, uint32_t op,
		    uint32_t a, uint32_t b, uint32_t c) 
{
	struct command *p;
	if (r->count >= RING_CAP) {
		printf(" x ring buffer 满了（count=%d  head=%d）-> 自动 flush 再继续\n", r->count, r->head);
		free(flush_ring(r));		// 此处产出 fence，没用到，得释放
	}
	p = &r->cmd[r->head];
	p->op = op; p->a = a; p->b = b; p->c = c;

	printf(" [emit #%02d] slot=%d op=0x%04x a=0x%08x b=0x%08x c=0x%08x",
		(int)(r->submits * RING_CAP + r->count), r->head, op, a, b, c);

	switch (op) {
		case CMD_SET_STATE:	printf("  <- SET_STATE (CSO #%u)\n", a); break;
		case CMD_BIND_RESOURCE:	printf("  <- BIND_BO (GEM handle %u)\n", a); break;
		case CMD_DRAW:		printf("  <- 3DPRIMITIVE (mode=%u start=%u count=%u)\n", a, b, c); break;
		case CMD_FLUSH:		printf("  <- MI_BATCH_BUFFER_END\n"); break;
		default:		printf("\n"); break;
	}
	r->head = (r->head + 1) % RING_CAP;
	r->count++;
}

/* -----------------------------------------------------------------------------------------------------------------------
 * hexdum_ring：按 32 位字打印整个命令缓冲
 * 真实调试手段：Intel 的 ’intel_gpu_dump‘、Mesa 的 ’INTEL_DEBUG=bat‘、
 * amdgpu 的 UMR，本质就是把这段内存 dump出来对照 GPU 手册
 * -----------------------------------------------------------------------------------------------------------------------*/
static void hexdump_ring(const struct ring_buffer *r)
{
	int total_words = r->count * 4;
	int i;

	printf("\n --- 命令缓冲十六进制 dump（%d 条命令 = %d 字节）---\n",
			r->count, total_words * 4);
	for (i = 0; i < total_words; ++i) {
		const uint32_t *w = (const uint32_t *)ring_at(r, i / 4);
		if (i % 4 == 0) 
			printf(" [%04x] ", (unsigned)(i * 4));
		
		printf("%08x ", w[i % 4]);
		
		if (i % 4 == 3) 
			printf("\n");
	}
	if (total_words % 4 != 0) {
		printf("\n");
	}
	printf(" --- dump 结束 ---\n");
}

/* -----------------------------------------------------------------------------------------------------------------------
 * winsys_submit：模拟 “把命令缓冲交给内核”。
 * 真是代码大概长这样“
 * 	drm_i915_gem_execbuffer2 exec = { .buffers_ptr = ..., .buffer_count = ...};
 * 	ioctl(drm_fd, DRM_IOCTL_I915_GEM_EXECBUFFER2, &exec);
 * 本案例不真的发 ioctl（因为需要 /dev/dri），只把参数完整打印出来
 * 保证无 GPU 的机器也能跑通并看懂流程
 * -----------------------------------------------------------------------------------------------------------------------*/
static struct dma_fence *winsys_submit(const struct ring_buffer *r)
{
	struct submit_args args;
	struct dma_fence *f;

	memset(&args, 0, sizeof(args));
	args.ioctl_nr		= 0x4040694u;			// 示意值：真实值由内核 uapi 计算
	args.cmd_count		= (uint32_t)r->count;
	args.cmdbuf_gpu_addr	= 0x0000700000001000ULL;	// 假想的 GPU 虚拟地址
	args.bo_count		= 2;				// 顶点 BO + 颜色/渲染目标 BO
	args.flags		= 0;				// 0 = 非阻塞提交
	args.fence_fd		= -1;				// 隐式同步时不导出 fd
	
	args.bo_handles[0] = 42;
	args.bo_handles[1] = 43;
	args.reloc[0] = (struct reloc_entry){ 20, 0, 0x0000700000002000ULL };
	args.reloc[1] = (struct reloc_entry){ 0,  1, 0x0000700000003000ULL };
	args.reloc_count = 2;
	
	printf("\n  [winsys] 构造 ioctl 参数：\n");
	printf("    ioctl_nr		= 0x%08x (DRM_IOCTL_..._EXECBUFFER2)\n", args.ioctl_nr);
	printf("    cmd_count		= %u\n", args.cmd_count);
	printf("    cmdbuf_gpu_addr	= 0x%016llx\n", (unsigned long long)args.cmdbuf_gpu_addr);
	printf("    bo_count		= %u <- 内核回校验这些 BO 的访问权限\n", args.bo_count);
	printf("    flags		= 0x%x\n", args.flags);
	printf("    fence_fd		= %d  <- -1 表示隐式同步，不导出到用户态\n", args.fence_fd);
	printf("   [winsys] relocation：命令里的 GEM handle 会被内核替换成真实 GPU 地址\n");
	
	unsigned k;
	printf("   [winsys] bo_handles[] (GEM handle 表，bo_count=%u):\n", args.bo_count);
	for (k = 0; k < args.bo_count && k < MAX_BO; ++k) {
		printf("        handle[%u] = %u\n", k, args.bo_handles[k]);
	}
	printf("   [winsys] relocation 表（%u 项）：\n", args.reloc_count);
	for (k = 0; k < args.reloc_count; ++k) {
		printf("   reloc[%u]: cmd_offset=%2u -> bo_handle[%u] -> 回填 0x%016llx\n",
			k, args.reloc[k].cmd_offset, args.reloc[k].bo_index, 
			(unsigned long long)args.reloc[k].gpu_addr);
	}

	printf("   [winsys] ioctl(fd, 0x%08x, &args) -> 返回 0 （成功）\n", args.ioctl_nr);

	/* 提交成功 -> 内核给这次作业挂一个 dma_fence.
	 * 此刻【命令还未执行】,所以 signaled = 0*/
	f = (struct dma_fence *)calloc(1, sizeof(*f));
	if (f != NULL) {
		f->seq = ++g_timeline;
		atomic_store(&f->signaled, 0);
		f->driver = "i915 / amdgpu（模拟）";
		printf("   [winsys] 创建 dma_fence #%u (driver=%s, signaled=%d)\n",
				f->seq, f->driver, atomic_load(&f->signaled));
	}
	return f;
}

/* -----------------------------------------------------------------------------------------------------------------------
 * kernel_schedule + gpu_execute + irq_handle：模拟内核与 GPU 的行为
 * 真实硬件这三步是【异步】发生的，可能晚于 ioctl 返回很多毫秒
 * -----------------------------------------------------------------------------------------------------------------------*/
static void kernel_schedule(void)
{
	printf("\n  [kernel] DRM scheduler 把作业放进硬件队列（可能要排队）\n");
	printf("  [kernel] 做 BO 权限校验、GPU MUU 映射、优先级排序\n");
}

static void gpu_execute(const struct ring_buffer *r)
{
	int i;
	printf("\n  [GPU  ] 开始执行 batchbuffer：\n");
	for (i = 0; i < r->count; ++i) {
		const struct command *c = &r->cmd[i];
		// 模拟 GPU 执行，没调命令停顿 2ms，异步执行才看得到效果
		struct timespec d = { 0, 2000000L };
	        nanosleep(&d, NULL);

		switch (c->op) {
			case CMD_SET_STATE:
				printf("	①  载入状态字 CSO #%u 到流水线寄存器\n", c->a);
				break;
			case CMD_BIND_RESOURCE:
				printf("	②  把 BO handle %u 的地址填进顶点缓冲区寄存器\n", c->a);
				break;
			case CMD_DRAW:
				printf("	③  顶点取出 -> 光栅化 -> 片元着色（%u 个顶点）\n", c->c);
				break;
			case CMD_FLUSH:
				printf("	④  结束标记，刷新内部缓存\n");
				break;
		}
	}
	printf("   [GPU  ] 全部命令执行完毕\n");
}

static void irq_handle(struct dma_fence *f)
{
	printf("\n  [IRQ  ] GPU 发出完成中断 -> 内核 ISR/现成话处理\n");
	if (f != NULL) {
		atomic_store(&f->signaled, 1);
		printf ("  [IRQ  ] dma_fence #%u signaled=1 -> 唤醒所有等待者\n", f->seq);
	}
	printf("  [IRQ   ] 注意：fence signaled 只代表【命令执行完】，\n");
	printf("                 像素真正显示到屏幕还要等 KMS page flip\n");
}

/* -----------------------------------------------------------------------------------------------------------------------
 * check_fence：打印“用户态此刻看到的 fence 状态”
 * -----------------------------------------------------------------------------------------------------------------------*/
static void check_fence(const struct dma_fence *f, const char *moment)
{
	printf("  [app   ] %-18s -> fence #%u signaled=%d（%s）\n",
		moment, f ? f->seq : 0, f ? atomic_load(&f->signaled) : -1,
		(f && atomic_load(&f->signaled)) ? "已完成" : "还没画完");
}

// 多线程 wordker
struct gpu_job {
	const struct ring_buffer *ring;
	struct dma_fence *fence;
};

static void *gpu_thread(void *arg) {
	struct gpu_job *j = (struct gpu_job *)arg;
	struct timespec d = { 0, 3000000L };
	nanosleep(&d, NULL);
	kernel_schedule();
	gpu_execute(j->ring);
	irq_handle(j->fence);
	return NULL;
}

static void nap_ms(long ms)
{
	struct timespec d = { 0, ms * 1000000L };
	nanosleep(&d, NULL);
}

/* -----------------------------------------------------------------------------------------------------------------------
 * main
 * -----------------------------------------------------------------------------------------------------------------------*/
int main(void)
{
	struct ring_buffer ring;
	struct dma_fence *fence = NULL;

	memset(&ring, 0, sizeof(ring));

	printf("================================================================================\n");
	printf(" 案例 10-01：GPU 命令流 -> DRM ioctl -> dma_fence 完整链路\n");
	printf("================================================================================\n");

	/* ===== 步骤1：驱动把一次 draw_vbo 编码成硬件命令 =====
	 * 对应 chap07 里 hw_draw_vbo() 的“生成 3DSTATE / 3DPRIMITIVE 命令”*/
	printf("\n --- 步骤1 ： 驱动编码命令（对应 pipe_context, draw_vbo）---\n");
	emit_cmd(&ring, CMD_SET_STATE,	   7,  0, 0);	// 绑定 blend CSO #7
	emit_cmd(&ring, CMD_SET_STATE,	   8,  0, 0);   // 绑定 blend CSO #8
	emit_cmd(&ring, CMD_SET_STATE,	   9,  0, 0);	// 绑定 blend CSO #9
	emit_cmd(&ring, CMD_SET_STATE,	   10, 0, 0);	// 绑定 blend CSO #10
	emit_cmd(&ring, CMD_BIND_RESOURCE, 42, 0, 0);	// 引用 GEM BO handle 42
	emit_cmd(&ring, CMD_DRAW,	   4,  0, 0);	// GL_TRIANGLES， 3 顶点
	emit_cmd(&ring, CMD_FLUSH,	   0,  0, 0);	// batch 结束

	// ==== 步骤2：dump 命令缓冲 =====
	hexdump_ring(&ring);

	/* ===== 步骤3：flush -> winsys 提交 =====
	   真实驱动不会每 4 条命令就 submit 一次，会攒到一定量或
	   遇到 glFinsih/glFlush/换渲染目标时才会提交因为系统调度很贵*/
	printf("\n --- 步骤2：ctx->flush() -> winsys 提交命令缓冲 ---\n");
	printf("  [driver] 本批共 %d 条命令，决定现在提交\n", ring.count);
	
	struct ring_buffer snap = ring;		// 为了不让 GPU 空转，且 flush_ring 会把 ring.count = 0

	fence = flush_ring(&ring);
	if (fence == NULL) {
		printf(" x fence 创建失败\n");
		return 1;
	}

	/* ===== 步骤4：提交返回后立刻检查 =====*/
	printf("\n--- 步骤3：ioctl 返回后，用户态立刻检查 ---\n");
	check_fence(fence, "ioctl 刚返回");
	printf("  ※  【关键】：\n");
	printf("      【提交成功 ≠ 已经画完】，此时若直接把 buffer 拿去显示/读回，\n");
	printf("       就可能看到就内容或空白 —— 正是【渲染执行了但缩略图空白】的一类根因。\n");

	/* ===== 步骤5：内核调度 + GPU 执行 + 中断 =====*/
	/*kernel_schedule();
	gpu_execute(&ring);
	irq_handle(fence);*/
	pthread_t tid;
	struct gpu_job j = { &snap, fence };
      	int polls = 0;
	printf("\n--- 步骤4：后台 GPU 线程启动，主线程轮询 fence ---\n");
	pthread_create(&tid, NULL, gpu_thread, &j);
	while (atomic_load(&fence->signaled) == 0) {
		printf("  [app  ] 轮询 #%02d -> signaled=0,主线程可以继续干别的\n", polls++);
		nap_ms(2);
	}	
	pthread_join(tid, NULL);
	printf("  [app  ] 共轮询 %d 次，期间主线程没被阻塞\n", polls);

	/* ===== 步骤6：再次检查 =====*/
	printf("\n--- 步骤5：中断处理完再检查 ---\n");
	check_fence(fence, "fence signaled 后");
	printf("  -> 现在才可以安全读回像素 / 把 buffer 交给 KMS 显示\n");

	/* ===== 对照表 =====*/
	printf("\n--- 对照真实 Mesa / DRM ---\n");
	printf("  %-24s | %s\n", "本案例", "真实世界");
	printf("  %-24s | %s\n", "struct command", "Intel MI_* / AMD PM4 包 / Mail job");
	printf("  %-24s | %s\n", "ring_buffer", "batchbuffer / command stream（GPU课件内存）");
	printf("  %-24s | %s\n", "winsys_submit", "drmIoctl(DRM_IOCTL_*_EXECBUFFER2)");
	printf("  %-24s | %s\n", "BIND_RESOURCE 的 handle", "relocation：内核回填 GPU 地址");
	printf("  %-24s | %s\n", "dma_fence", "内核 struct dma_fnece");
	printf("  %-24s | %s\n", "irq_handle", "GPU MSI-X 中断 -> 内核 -> 唤醒等待者");
	printf("  下一步 chap11：这些 BO 是怎么来的、怎么在进程间零拷贝共享。\n");

	free(fence);
	printf("\n 返回码 = 0\n");
	return 0;
	
}


















































