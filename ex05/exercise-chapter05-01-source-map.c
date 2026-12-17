

/* ==================================================================
 * Mesa 源码树有上万个文件，要会自己
 * 【扫描目录、按层分类、量化规模】
 * 本程序用 C 递归便利一颗源码树，输出：
 *     顶层目录 | 文件树 | 文本文件数 | 代码行数 | 占比 | 这一层是干什么的
 *
 * 涉及知识：
 * 1、opendir / readdir / closedir 目录遍历
 * 2、lstat 与 S_ISDIR / S_ISREG，为什么用 lstat 而不是 stat（避免符号链接成环）
 * 3、递归与深度限制（防止目录环 / 超深目录把栈打爆）
 * 4、按扩展名过滤文本文件，避免把.so / .o 当文本数行数
 * 5、snprintf 拼接路径（比 strcat 安全）
 * 6、结构体数组做统计，最后统一打印表格
 * 7、Mesa 顶层目录 -> 架构分层的映射
 * ================================================================== */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>		// opendir / readdir / closedir / struct dirent
#include <sys/stat.h>		// lstat / S_ISDIR / S_ISREG
#include <stdio.h>		// printf / fopen / snprintf
#include <stdlib.h>		// getenv / qsort
#include <string.h>		// strcmp / strlen / strncpy / memset

#define MAX_TOP		128	// 最多统计 128 个顶层条目
#define MAX_DEPTH	8	// 递归深度上限，防止符号链接/超深目录
#define NAME_LEN	160	// 目录名缓冲区
#define PATH_LEN	1024	// 路径缓冲区

/* -------------------------------------------------------------------
 * 统计单元：一个顶层目录的汇总数据
 * 用 long 而不是 int，是因为源码树行数超过int上限
 * -------------------------------------------------------------------*/
struct dir_stat {
	char name[NAME_LEN];	// 顶层条目名
	long files;		// 该文件树下所有普通文件数（包含二进制）
	long text_files;	// 其中被识别位“源码/文本”的文件数
	long lines;		// 文本文件的总行数
	long bytes;		// 所有普通文件总字节数
};

/* ------------------------------------------------------------------
 * is_text_file：按扩展名判断“这个文件要不要数行数”。
 * 之所以不能无脑数所有文件的行数，是因为 build/ 目录里有编译产物、
 * .log、PPM图片，把它们按 '\n' 数一遍，即慢又会把统计结果带偏。
 * ------------------------------------------------------------------*/
static int is_text_file(const char *name)
{
	static const char *exts[] = {
		".c", ".h", ".cc", ".cpp", ".cxx", ".py", ".sh", ".md",
		".build", ".meson", ".txt", ".mk", ".glsl", ".vert", ".frag",
		".json", ".yaml", ".yml", NULL
	};
	size_t nlen = strlen(name);
	
	for (int i = 0; exts[i] != NULL; ++i) {
		size_t elen = strlen(exts[i]);
		if(nlen >= elen && strcmp(name + (nlen - elen),  exts[i])== 0) {
			return 1;		
		}
	}
	return 0;
}

/* ------------------------------------------------------------------
 * count_lines：数一个文本文件里有多少个换行符
 * 用 “rb” 二进制模式打开，跨平台行为一致
 * 最后一行没有 '\n' 时会被漏掉一行，严谨一点需判断最后一个字符是否为'\n'
 * -----------------------------------------------------------------*/
static long count_lines(const char *path)
{
	FILE *fp = fopen(path, "rb");
	long lines = 0;
	int ch;

	if (fp == NULL) { return 0; }	// 没权限/被删了：静默跳过，不当成错误
	while ((ch = fgetc(fp)) != EOF) {
		if (ch == '\n') { lines++; }
	}
	fclose(fp);
	return lines;
}

/* ------------------------------------------------------------------
 * scan_dir：递归统计一颗子目录，把结果累加到 *st。
 *
 * 参数：
 * 	path	当前目录绝对路径或相对路径
 * 	st	累加目标（一个顶层条目的统计单元）
 * 	depth	当前递归深度，超过 MAX_DEPTH 就不再往下钻
 *
 * 三个细节：
 * 	1、跳过 "." 和 ".."，否则无限递归
 * 	2、用 lstat 而不是 stat：符号链接不会被当成目录跟进，避免成环
 * 	3、限制深度：即便有环也不会把栈打爆
 * ------------------------------------------------------------------*/
static void scan_dir(const char *path, struct dir_stat *st, int depth)
{
	DIR *dir = opendir(path);
	struct dirent *ent;
	char child[PATH_LEN];

	if (dir == NULL) { return; }
	if (depth > MAX_DEPTH) { closedir(dir); return; }

	while ((ent = readdir(dir)) != NULL) {
		struct stat sb;

		if (strcmp(ent->d_name, ".") == 0 ||
		    strcmp(ent->d_name, "..") == 0) {
			continue;	
		}
		// 跳过版本控制目录：文件太庞大，且对理解架构毫无帮助
		if (strcmp(ent->d_name, ".git") == 0) {
			continue;
		}

		// snprintf 保证字符串以 \0 结尾，且不会越界写入 child
		snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);

		if (lstat(child, &sb) != 0) continue;

		if (S_ISDIR(sb.st_mode)) {
			scan_dir(child, st, depth + 1);		// 递归目录
		} else if(S_ISREG(sb.st_mode)) {
			st->files += 1;				// 普通文件计数
			st->bytes += (long)sb.st_mode;		// 体积统计
			if (is_text_file(ent->d_name)) {
				st->text_files += 1;
				st->lines += count_lines(child);// 只给文本文件数行数
			}
		}
	}
	closedir(dir);		//每个 opendir 都必须配对 closedir
}


/*---------------------------------------------------------------------------------
 * explain_layer：把一个目录名翻译成“它在Mesa架构里的角色
 * 目录名不是随便起的，它对应图形栈的层，返回NULL表示没有预设解释”
 * --------------------------------------------------------------------------------*/
static const char *explain_layer(const char *name)
{
	/* Mesa 顶层目录（Mesa 25.x布局）*/
	if (strcmp(name, "src") == 0)		return "所有实现代码的入口，下面按子系统分层";
	if (strcmp(name, "include") == 0)	return "对外/内部公共头文件（GL/EGL/KHR规范头）";
	if (strcmp(name, "docs") == 0)		return "文档：驱动说明、环境、贡献指南";
	if (strcmp(name, "tests") == 0 || strcmp(name, "test") == 0)
						return "测试：piglit/deqp 风格用例与单元测试";
	if (strcmp(name, "bin") == 0)		return "构建/发布辅助脚本";
	if (strcmp(name, "build") == 0)		return "编译产物目录（不是源码，忽略它）";

	/* src/ 下的关键子系统（真实源码树里是嵌套的，这里按名字识别）*/
	if (strcmp(name, "gallium") == 0) 	return "* Gallium3D：pipe_screen/pipe_context 硬件抽象曾（chap07）";
	if (strcmp(name, "compiler") == 0) 	return "* NIR / GLSL 编译器栈（chap08）";
	if (strcmp(name, "mesa") == 0)		return "* 经典 GL 状态机 + 状态跟踪器 state_tracker（chap03/07）";
	if (strcmp(name, "egl") == 0) 		return "* EGL/WSL 实现：平台、display、surface（chap04）";
	if (strcmp(name, "gbm") == 0)		return "* GBM：无窗口系统的 buffer 分配（chap11）";
	if (strcmp(name, "loader") == 0)	return "驱动加载器：按PCI ID / 环境变量挑.so（chap01/06）";
	if (strcmp(name, "util") == 0)		return "通用工具：hash、ralloc、宏、位操作";
	if (strcmp(name, "vulkan") == 0)	return "Vulakn 层（本教程不涉及）";
	if (strcmp(name, "drm") == 0)		return "DRM/GBM 相关 helper";
	if (strcmp(name, "amd") == 0)		return "AMD 硬件驱动（radeonsi / RADV）";
	if (strcmp(name, "intel") == 0)		return "Inter 硬件驱动（iris / crocus / ANV）";
	if (strcmp(name, "nonveau") == 0)	return "NVIDIA 开源驱动";
	if (strcmp(name, "freedreno") == 0)	return "高通 Adreno 驱动";
	if (strcmp(name, "panfrost") == 0)	return "ARM Mali 驱动";
	if (strcmp(name, "llvmpipe") == 0)	return "*软件光栅化器（chap09）";
	if (strcmp(name, "softpipe") == 0)	return "参考级软件光栅化器（chap09）";
	if (strcmp(name, "glx") == 0)		return "GLX：X11 上的 GL 绑定（chap04 提到）";
	if (strcmp(name, "mapi") == 0)		return "*API 分发表生成：glapi / dispatch（chap06）";
	if (strcmp(name, "glsl") == 0)		return "GLSL 前端（老路径，现多归入 compiler）";

	// 本程序自己的目录
	if (strcmp(name, "exercise") == 0)	return "本教程的代码案例目录（你正在读的这些.c）";
	return NULL;
}

/* qsort 比较函数：按代码行数降序，让“最大的子系统”排在前面
 * qsort 要求比较函数 int (x)(const void*, const void*), 必须严格按签名写。*/
static int cmp_by_lines(const void *a, const void *b) {
	const struct dir_stat *x = (const struct dir_stat *)a;
	const struct dir_stat *y = (const struct dur_stat *)b;
	if (x->lines < y->lines) { return 1; }
       	if (x->lines > y->lines) { return -1; }	
	return 0;	
}


int main(int argc, char **argv)
{
	const char *root;
	DIR *dir;
	struct dirent *ent;
	struct dir_stat stats[MAX_TOP];
	int n = 0;		// 实际用到的 stats 条目数
	long total_lines = 0;
	int i;

	/* ---- 决定扫描哪棵树：命令行参数 > MESA_SRC 环境变量 > 默认 ".." ----
	 * 默认值设成 ".."是有意的：不配置任何东西运行本程序也能看到真实输出*/
	if (argc > 1) {
		root = argv[1];
	} else if (getenv("MESA_SRC") != NULL) {
		root = getenv("MESA_SRC");
	} else {
		root = "..";
	}

	printf("==============================================================\n");
	printf(" 案例 5-01：Mesa 源码地图生成器\n");
	printf(" 扫描根目录：%s\n", root);
	printf("==============================================================\n");
	
	memset(stats, 0, sizeof(stats));

	dir = opendir(root);
	if(dir == NULL) {
		printf(" x 打不开目录 %s（路径写错了？）\n", root);
		return 1;
	}


	/* ----- 第一遍：遍历顶层条目，为每个子目录建立一个统计单元 -----*/
	while ((ent = readdir(dir)) != NULL) {
		char child[PATH_LEN];
		struct stat sb;
		// todo : 前面两个continue，没有重新定义dir，那不是无限循环了？
		if (strcmp(ent->d_name, ".") == 0 ||
		    strcmp(ent->d_name, "..") == 0 ||
		    strcmp(ent->d_name, ".git") == 0) {
			continue;
		}
		if (n >= MAX_TOP) break;		// 避免超出数组容量
		
		snprintf(child, sizeof(child), "%s/%s", root, ent->d_name);
		if (lstat(child, &sb) != 0) continue;		
		
		if (S_ISDIR(sb.st_mode)) {	// 名字就是顶层目录名
			// 用 "%.*s" 把拷贝长度显示限制在 NAME_LEN - 1;
			// 这样gcc 的  -Wformat-truncation 才不会警告“可能截断”
			snprintf(stats[n].name, NAME_LEN, "%.*s", NAME_LEN - 1, ent->d_name);
			scan_dir(child, &stats[n], 1);		// 递归把整颗树累加到这个条目
			n++;
		} else if (S_ISREG(sb.st_mode)) {
			// 顶层散文件统一归到一个虚拟条目里
			int idx = -1;
			for (i = 0; i < n; ++i) {
				if (strcmp(stats[i].name, "(根目录散文件)") == 0) {
					idx = i;
					break;
				}
			}
			if (idx < 0 && n < MAX_TOP) 
			{
				idx = n;
				snprintf(stats[idx].name, NAME_LEN, "(根目录散文件)");
				n++;
			}
			if (idx >= 0) {
				stats[idx].files++;
				stats[idx].bytes += (long)sb.st_size;
				if (is_text_file(ent->d_name)) {
					stats[idx].text_files++;
					stats[idx].lines += count_lines(child);
				}
			}
		}
	}
	closedir(dir);

	/* ----- 第二遍：排序 + 打印 ---- */
	qsort(stats, (size_t)n, sizeof(struct dir_stat), cmp_by_lines);
	for (i = 0; i < n; ++i) {
		total_lines += stats[i].lines;
	}
	if (total_lines == 0) { total_lines = 1; }

	printf("\n%-24%s %9s %11s %7s\n", "顶层条目",  "文件数",  "文本文件", "代码行数", "占比");
	printf("------------------------------------------------------------------------------\n");
	for (i = 0; i < n; ++i) {
		printf("%-24s %9ld %9ld %11ld %6.1f%%\n",
			stats[i].name, stats[i].files, stats[i].text_files,
			stats[i].lines, (double)stats[i].lines * 100.0 / (double)total_lines);
	}
	printf("------------------------------------------------------------------------------\n");
	printf("合计代码行数：%ld\n", total_lines);

	/* ---- 第三遍：把目录名翻译成架构层--------*/
	printf("\n--- 目录 -> 架构层 映射（只列出认识的名字）---\n");
	{
		int explained = 0;
		for (i = 0; i < n; ++i) {
			const char *e = explain_layer(stats[i].name);
			if (e != NULL) {
				printf("  %-22s -> %s\n", stats[i].name, e);
				explained++;
			}
		}
		if (explained == 0) {
			printf(" （当前目录里没有 Mesa 标准子目录名）\n");
			printf("  把 MESA_SRC 指向 Mesa 源码树，或把源码树路径作为第 1 个参数：\n");
			printf("    ./build/ex05-01 /path/to/mesa\n");
			printf("  就能看到 src/gallium、 src/compiler、src/mesa、src/egl 等分层。\n");
		}
	}

	printf("\n--- 读源码的正确顺序（chap05 结论）---\n");
	printf("  include/ + src/loader/	-> 接口驱动选择\n");
	printf("  src/egl/			-> 平台与上下文（chap04）\n");
	printf("  src/mapi/			-> 分发表（chap06）\n");
	printf("  src/mesa/state_tracker	-> GL 状态机 -> Gallium 调用（chap03/07）\n");
	printf("  src/compiler/nir/		-> 着色器 IR 与优化（chap08）\n");
	printf("  src/gallium/drivers/		-> 具体后端：llvmpipe / iris / radeonsi（chap09/10）\n");
	printf("  src/gallium/winsys/		-> 与内核 DRM 的接缝（chap11～13会打通）\n");
	printf("\n返回码 = 0\n");
	return 0;
}





































