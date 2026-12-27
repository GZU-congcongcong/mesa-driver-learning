/* 
 * ===================================================================================================
 * 案例 9-02：自己写一个分块光栅化器 —— llvmpipe 到底怎么把三角形变像素
 * ===================================================================================================
 *
 *【目的】
 *  不用 OpenGL、不用 Mesa，用纯 C 从零把【一个彩色三角形】画到内存里
 *  存成 PPM 图片，并打印“每个 16 * 16 tile 覆盖了多少像素”的统计网络。
 * 
 *  这正是软件渲染器（llvmpipe / softpipe）最核心的一段逻辑
 *    tile / bin（分块）、重心坐标（barycentric）、SIMD、cache 局部性、多线程人物划分
 *
 *【算法：边界函数 + 重心坐标】
 *   对三角形 v0,v1,v2 定义有向面积
 *      area = edge(v0, v1, v2)
 *      edge(a,b,p) = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x)
 *   对像素中心 p ，计算三个圈中：
 *      w0 = edge(v1, v2, p) / area
 *      w1 = edge(v2, v0, p) / area
 *      w2 = edge(v0, v1, p) / area
 *   若 w0,w1,w2 全部 >= 0, 则 p 在三角行内；
 *   而（w0, w1, w2）正好是【重心坐标】，可以直接插值顶点颜色、深度、纹理坐标：
 *      color = w0 * c0 + w1 * c1 + w2 * c2;
 *
 *【分 tile 渲染的原因】
 *  1.cache：同一个 tile 的像素在内存里连续，CPU cache 命中率高
 *  2.并行：每个 tile 是一个独立任务，可以直接丢给线程池
 *  3.SIMD：一个 tile 里像素整齐，方便一次算 4/8/16 个像素
 *  4.快速拒绝：整块 tile 都在三角形外时可以整块跳过
 *
 *【零依赖】 只用 libc
 * 
 *【编译】
 *   gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter09-02-tile-raster-sim.c -o build/ex09-02
 *【运行】
 *  ./build/ex09-02
 *
 *【预期输出】
 *  一张 tile 覆盖网络、若干 tile 的像素统计、
 *  总覆盖率约 10%-20%，并生成 build/chapter09-tiles.ppm.
 *  用图片查看器打开可以看到红/绿/蓝渐变三角形
 * ===================================================================================================
 * */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <time.h>

#define IMG_W	128		// 帧缓冲宽（像素）
#define IMG_H	96		// 帧缓冲高（像素）
#define TILE	16		// tile边长，llvmpipe 常用的量级是 16/32/64
#define TILES_X	(IMG_W / TILE)
#define TILES_Y	(IMG_H / TILE)
#define NO_THREAD 0		// 是否开启多线程

/* ---------------------------------------------------------------------------------------------------
 * 二维点 / RGB 颜色。用 float 是因为光栅化里大量插值需要小数
 * ---------------------------------------------------------------------------------------------------*/
struct vec2  { float x, y; };
struct vert {
	struct vec2 p;
	float w;	// w_clip ：近大远小
	float u;	// 要插值的属性（纹理坐标）
	float rhw;	// 1/W
	float u_rhw;	// u/W
};
struct color { float r, g, b; };

static const struct vert V[3] = {
		{ { 20.0f,  80.0f}, 1.0f, 0.0f, 1.0f,		0.0f},
		{ { 108.0f, 80.0f}, 1.0f, 0.0f, 1.0f,		0.0f},
		{ { 64.0f,  12.0f}, 6.0f, 1.0f, 1.0f / 6.0f,	1.0f / 6.0f}
	};

// 多线程
struct job {
	unsigned char *fb;
	int *tile_count;
	long local_covered;
	int tid, nt;		// thread id ,nt 是实际线程数
};

/* ---------------------------------------------------------------------------------------------------
 * edge：有向面积（2D 叉积）
 * 几何意义：以 a->b 为一条边，点 p 在边的哪一侧
 *   > 0 一侧，< 0 另一侧，= 0 正好在边上
 * 三个 edge 与 area 同号 -> p 在三角形内
 * ---------------------------------------------------------------------------------------------------*/
static float edge(const struct vec2 *a, const struct vec2 *b,
		const struct vec2 *p)
{
	return (b->x - a->x) * (p->y - a->y) - (b->y - a->y) * (p->x - a->x);
}

/* ---------------------------------------------------------------------------------------------------
 * save_ppm：把 R8G8B8 帧缓冲写成 P6 格式 PPM
 * ---------------------------------------------------------------------------------------------------*/
static int save_ppm(const char *path, const unsigned char *rgb, int w, int h)
{
	FILE *fp = fopen(path, "wb");
	if (fp == NULL) {
		printf("  x 打开 %s 失败：%s\n", path, strerror(errno));
		return -1;
	}
	fprintf(fp, "P6\n%d %d\n255\n", w, h);
	// 整块一次写出：fb 就是连续的 RGBRGB... 数据，无需逐像素 fwrite
	if (fwrite(rgb, 1, (size_t)w * (size_t)h * 3u, fp)
			!= (size_t)w * (size_t)h * 3u)
	{
		printf("  x 写文件失败\n");
		fclose(fp);
		return -1;
	}
	fclose(fp);
	return 0;
}

// 独立成一个工作流，用以多线程
static void *raster_worker(void *arg)
{
	struct job *j = (struct job *)arg;
	float area = edge(&V[0].p, &V[1].p, &V[2].p);
	int idx;

	const struct color c0 = { 1.0f, 0.0f, 0.0f };
        const struct color c1 = { 0.0f, 1.0f, 0.0f };
        const struct color c2 = { 0.0f, 0.0f, 1.0f };
	
	for (idx = 0; idx < TILES_X * TILES_Y; idx++) {
		int ty, tx, y, x, tile_hits = 0;
		if (idx % j->nt != j->tid) continue;
		ty = idx / TILES_X; tx = idx % TILES_X;

		for (y = ty * TILE; y < (ty + 1) * TILE; ++y) {
			for (x = tx * TILE; x < (tx + 1) * TILE; ++x) {
				// 采样点取像【中心】（x+0.5， y+0.5），
				// 这是光栅化的标准约定
				struct vec2 p = { (float)x + 0.5f, (float)y + 0.5f };
				float b0, b1, b2;

				b0 = edge(&V[1].p, &V[2].p, &p) / area;
				b1 = edge(&V[2].p, &V[0].p, &p) / area;
				b2 = edge(&V[0].p, &V[1].p, &p) / area;

				/* 全部 >= 0 -> 在三角形内
				 * 加一个 epsilon 是为了处理“正好落在边上”的浮点误差
				 * 避免边缘出现随机空洞（真是驱动也有类似的 fill rule）*/
				if (b0 >= -1e-5f && b1 >= -1e-5f && b2 >= -1e-5f) {
					/* 屏幕空间线性*/
					float r = b0 * c0.r + b1 * c1.r + b2 * c2.r;
					float g = b0 * c0.g + b1 * c1.g + b2 * c2.g;
					float b = b0 * c0.b + b1 * c1.b + b2 * c2.b;
				
					unsigned char *fb = j->fb;	
					size_t off = ((size_t)y * IMG_W + (size_t)x) * 3u;
					// float 0 ~ 1 -> unsigned char 0 ~ 255 + 0.5 做四舍五入
					fb[off + 0] = (unsigned char)(r * 255.0f + 0.5f);
					fb[off + 1] = (unsigned char)(g * 255.0f + 0.5f);
					fb[off + 2] = (unsigned char)(b * 255.0f + 0.5f);

					tile_hits++;
				}

			}
		}
		j->tile_count[idx] = tile_hits;
		j->local_covered += tile_hits;
	}
}

/* ==========================================================================================
 * main
 * ==========================================================================================**/
int main(void)
{
	// 帧缓冲：每像素 3 字节 R，G，B，calloc 保证清零（全黑）
	unsigned char *fb = (unsigned char *)calloc((size_t)IMG_W * IMG_H * 3u, 1);
	unsigned char *fb_old = (unsigned char *)calloc((size_t)IMG_W * IMG_H * 3u, 1);
	unsigned char *fb_new = (unsigned char *)calloc((size_t)IMG_W * IMG_H * 3u, 1);
	int tile_count[TILES_Y][TILES_X];	// 每个 tile 覆盖的像素数
	long covered_total = 0;
	int ty, tx;

	// 三角形三个顶点（图片坐标，y向下）
	/*const struct vec2 v0 = { 20.0f, 80.0f };
	  const struct vec2 v1 = { 108.0f, 80.0f };
	  const struct vec2 v2 = { 64.0f, 12.0f };*/
	

	// 三个顶点的颜色：红、绿、蓝 
	// 下面模拟 GPU 算出插值
	const struct color c0 = { 1.0f, 0.0f, 0.0f };
	const struct color c1 = { 0.0f, 1.0f, 0.0f };
	const struct color c2 = { 0.0f, 0.0f, 1.0f };

	if (fb == NULL || fb_old == NULL || fb_new == NULL) {
		printf(" x calloc 帧缓冲失败\n");
		return 1;
	}
	memset(tile_count, 0, sizeof(tile_count));

	printf("==============================================================================\n");
	printf(" 案例 9-02：分块光栅化器（tile-based rasterizer）\n");
	printf(" 画布 %dx%d, tile %dx%d, 共%d x %d = %d 个 tile\n",
			IMG_W, IMG_H, TILE, TILE, TILES_X, TILES_Y, TILES_X * TILES_Y);
	printf("==============================================================================\n");

	// ---- 背景：模拟 glClear ----
	//  GL 里清屏也是”对每个像素写同一个颜色”
	{
		int i;
		for (i = 0; i < IMG_W * IMG_H; ++i) {
			fb[i * 3 + 0] = 20; fb_old[i * 3 + 0] = 20; fb_new[i * 3 + 0] = 20;
			fb[i * 3 + 1] = 20; fb_old[i * 3 + 1] = 20; fb_new[i * 3 + 1] = 20;
			fb[i * 3 + 2] = 26; fb_old[i * 3 + 2] = 26; fb_new[i * 3 + 2] = 26;
		}
		printf("   背景已清成（20，20，26）\n");
	}

	/* ---- 预先计算有向面积 ----
	 * area 的符号取决于顶点绕序（顺时针/逆时针）
	 * area == 0 表示三角形退化（三点共线），必须避免除零
	 * 真实驱动会在图元装配阶段直接丢弃退化三角形
	 * */
	{
		float area = edge(&V[0].p, &V[1].p, &V[2].p);
		printf("  三角形有向面积 area = %.1f（负值表明是顺时针绕序）\n\n", area);
		if (area > -0.001f && area < 0.001f) {
			printf(" x 退化三角形，无法光栅化\n");
			free(fb); free(fb_old); free(fb_new);
			return 1;
		}

		if (NO_THREAD) {

			// ===== 核心：按 tile 双层循环 =====
			// 外层便利 tile，内层遍历 tile 内的像素
			// 这就是 llvmpipe 的 binning/tile 遍历结构
			for (ty = 0; ty < TILES_Y; ty++) {
				for(tx = 0; tx < TILES_X; ++tx) {
					int y, x;
					int tile_hits = 0;

					// ===== 判断 4 个角是否在三角形内，不在直接不遍历该 tile =====
					int i, num = 0;
					struct vec2 pList[4] = { {tx * TILE, ty * TILE}, 
						{tx * TILE, (ty + 1) * TILE}, 
						{(tx + 1) * TILE, ty * TILE}, 
						{(tx + 1) * TILE, (ty + 1) * TILE}};
					for(i = 0; i < 4; ++i) {
						struct vec2 p = pList[i];
						float b0, b1, b2;
						b0 = edge(&V[1].p, &V[2].p, &p) / area;
						b1 = edge(&V[2].p, &V[0].p, &p) / area;
						b2 = edge(&V[0].p, &V[1].p, &p) / area;
						/* 加一个 epsilon 是为了处理“正好落在边上”的浮点误差
						 * 避免边缘出现随机空洞（真是驱动也有类似的 fill rule）*/
						if (b0 >= -1e-5f && b1 >= -1e-5f && b2 >= -1e-5f) {
							num++;	 
						}
					}
					printf("该 tile 有 %d 个顶点在三角形内\n", num);
					if (num == 0) continue;
					// ===== 判断 4 个角是否在三角形内，不在直接不遍历该 tile =====

					for (y = ty * TILE; y < (ty + 1) * TILE; ++y) {
						for(x = tx * TILE; x < (tx + 1) * TILE; ++x) {
							// 采样点取像【中心】（x+0.5， y+0.5），
							// 这是光栅化的标准约定
							struct vec2 p = { (float)x + 0.5f, (float)y + 0.5f };
							float b0, b1, b2;

							b0 = edge(&V[1].p, &V[2].p, &p) / area;
							b1 = edge(&V[2].p, &V[0].p, &p) / area;
							b2 = edge(&V[0].p, &V[1].p, &p) / area;

							/* 全部 >= 0 -> 在三角形内
							 * 加一个 epsilon 是为了处理“正好落在边上”的浮点误差
							 * 避免边缘出现随机空洞（真是驱动也有类似的 fill rule）*/
							if (b0 >= -1e-5f && b1 >= -1e-5f && b2 >= -1e-5f) {

								// 屏幕空间线性（错误，仅当做打印对比）
								float u_old = b0 * V[0].u + b1 * V[1].u + b2 * V[2].u;

								// 透视矫正，整个像素只做一次除法
								float invw = b0 * V[0].rhw + b1 * V[1].rhw + b2 * V[2].rhw;
								float u_new = (b0 * V[0].u_rhw + b1 * V[1].u_rhw + b2 * V[2].u_rhw) / invw;

								// 把连续 u 变成 8 段黑白条纹，容易分辨
								unsigned char s_old = ((int)(u_old * 8.0f) & 1) ? 230 : 40;
								unsigned char s_new = ((int)(u_new * 8.0f) & 1) ? 230 : 40;
								size_t off = ((size_t)y * IMG_W + (size_t)x) * 3u;

								fb_old[off] = fb_old[off + 1] = fb_old[off + 2] = s_old;	// 屏幕空间线性（错误的结果）
								fb_new[off] = fb_new[off + 1] = fb_new[off + 2] = s_new;	// 透视校正后（正确的结果）

								/* 屏幕空间线性*/
								float r = b0 * c0.r + b1 * c1.r + b2 * c2.r;
								float g = b0 * c0.g + b1 * c1.g + b2 * c2.g;
								float b = b0 * c0.b + b1 * c1.b + b2 * c2.b;

								// float 0 ~ 1 -> unsigned char 0 ~ 255 + 0.5 做四舍五入
								fb[off + 0] = (unsigned char)(r * 255.0f + 0.5f);
								fb[off + 1] = (unsigned char)(g * 255.0f + 0.5f);
								fb[off + 2] = (unsigned char)(b * 255.0f + 0.5f);

								tile_hits++;
							}
						}
					}
					tile_count[ty][tx] = tile_hits;
					covered_total += tile_hits;
				}
			}
		} 
		else {
			pthread_t th[8];
			struct job jb[8];
			int nt = 4, k;
			covered_total = 0;

			for (k = 0; k < nt; ++k) {
				jb[k] = (struct job) { fb, &tile_count[0][0], 0, k, nt };
				pthread_create(&th[k], NULL, raster_worker, &jb[k]);
			} 
			for (k = 0; k < nt; ++k) {
				pthread_join(th[k], NULL);
				covered_total += jb[k].local_covered;
			}
			
		}
	}

	// ---- 打印 tile 覆盖网络 ----
	// 用字符画把“哪些 tile 被三角形覆盖”可视化出来
	// 一眼就能理解为何驱动可以整块跳过空白 tile
	printf("--- tile 覆盖网格（' '=0  '.'=<25%%  '+'=<75%%  '#'=>=75%%）---\n");
	printf("     ");
	for (tx = 0; tx < TILES_X; tx++) { printf("%d", tx % 10); }
	printf("\n");
	for (ty = 0; ty < TILES_Y; ty++) {
		printf("  %2d  ", ty);
		for (tx = 0; tx < TILES_X; tx++) {
			int c = tile_count[ty][tx];
			int maxc = TILE * TILE;
			char ch;
			if (c == 0)               { ch = ' '; }
			else if (c * 4 < maxc)    { ch = '.'; }
			else if (c * 4 < maxc*3)  { ch = '+'; }
			else                      { ch = '#'; }
			putchar(ch);
		}
		printf("\n");
	}
	// ---- 打印若干具体 tile 的覆盖像素数 ----
	printf("\n--- 部分 tile 的覆盖像素数（每 tile 最多 %d 像素）---\n", TILE * TILE);	
	{
		int shown = 0;
		for (ty = 0; ty < TILES_Y && shown < 10; ++ty) {
			for (tx = 0; tx < TILES_X && shown < 10; tx++) {
				if (tile_count[ty][tx] > 0) {
					printf("  tile(%d, %d) = %3d 像素（%.0f%%）\n",
							tx, ty, tile_count[ty][tx],
							(double)tile_count[ty][tx] * 100.0 / (TILE * TILE));
					shown++;
				}
			}
		}
	}

	{
		long total_px = (long)IMG_W * (long)IMG_H;
		int empty_tiles = 0;
		for (ty = 0; ty < TILES_Y; ty++) {
			for (tx = 0; tx < TILES_X; tx++) {
				if (tile_count[ty][tx] == 0) { empty_tiles++; }
			}
		}
		printf("\n--- 汇总 ---\n");
		printf("  覆盖像素总数 = %ld / %ld (%.1f%%)\n",
				covered_total, total_px,
				(double)covered_total * 100.0 / (double)total_px);
		printf("  完全空白的 tile = %d / %d（这些 tile 可以直接整块跳过）\n",
				empty_tiles, TILES_X * TILES_Y);
		if (covered_total <= 0) {
			printf("  ✗ 一个像素都没画出来，检查 edge() 与绕序\n");
			free(fb);
			return 1;
		}
	}

	if (save_ppm("build/chapter09-tiles.ppm", fb, IMG_W, IMG_H) != 0 ||
			save_ppm("build/chapter09-tiles-old.ppm", fb_old, IMG_W, IMG_H) != 0 ||
			save_ppm("build/chapter09-tiles-new.ppm", fb_new, IMG_W, IMG_H) != 0) {
		free(fb);
		free(fb_old);
		free(fb_new);
		return 1;
	}
	printf("   已写出 build/chapter09-tiles.ppm\n");

	/* ---- 与真实 Mesa 对照 ---- */
	printf("\n--- 对照 llvmpipe（chap09 结论）---\n");
	printf("  本案例的 tile 循环       ≈ lp_rast_triangle / lp_setup_tri 的分块遍历\n");
	printf("  本案例的 w0/w1/w2        ≈ 驱动里用 SIMD 向量一次算 8/16 个像素的权重\n(w0+w1+w2=1，w2可以用减法获得。w0/w1/w2是算出一段公式，而 SIMD 则是批量用这些公式计算)\n");
	printf("  本案例的颜色插值         ≈ 顶点着色器输出的 varying 被光栅化器插值（chap03）\n");
	printf("  本案例的静态 GLSL        ≈ llvmpipe 用 LLVM JIT 把片元着色器编成本地函数\n");
	printf("  本案例单线程逐像素       ≈ 真实 llvmpipe 会把不同 tile 丢给线程池并行\n");
	printf("  下一步 chap10：看硬件驱动怎么把同样的 draw 变成 GPU 命令流。\n");

	free(fb);
	printf("\n返回码 = 0\n");
	return 0;
}


























































