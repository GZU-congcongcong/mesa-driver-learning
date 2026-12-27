
/* 
 * ===========================================================================================================================================
 * 案例 8-02: 手写一条迷你 NIR 流水线 —— SSA、常量折叠、代数化简、DCE
 * ===========================================================================================================================================
 *
 *
 *【目的】
 *   NIR 是 Mesa 的”世界语“：GLSL、SPIR-V、各类后端都需要用到它
 *   但直接读 src/compiler/nir/ 会被 nir_instr / nir_ssa_def / nir_builder
 *   这些结构体绕晕，本案例把 NIR 简化到只剩 5 个指令、4 个 pass。
 *   用纯 C 从头跑一遍，就能看懂”优化 pass 在做什么“
 *
 *【模拟的源程序】
 *  假设 GLSL 里有这么一句（编译器前段已经把它变成 IR）：
 * 	flost a = ...;				// 一个运行时变量
 * 	float c = (a + 0.0) * 1.0 + 2.0 * 3.0;
 * 	return c;
 *  初始 IR（SSA 形式：每个 %N 只被赋值一次）：
 *      %0 = CONST 2.0
 *      %1 = CONST 3.0
 *      %2 = MUL  %0,%1		<- 2.0 * 3.0
 *      %3 = LOAD  a		<- 运行时变量
 *      %4 = CONST 0.0
 *      %5 = ADD  %3,%4		<- a + 0.0
 *      %6 = CONST 1.0
 *      %7 = MUL  %5,%6		<- (a + 0.0) * 1.0
 *      %8 = ADD  %7,%2		<- 加上6.0
 *      %9 = CONST 99.0		<- 无用的死代码
 *      RET %8
 *
 *【四个优化 pass （每个 pass 前后都打印 IR）】
 *    1.常量折叠 constant folding：两个源都是常量 -> 直接算出结果
 *    2.代数化简 algebraic	 ：x + 0 -> x、x * 1 -> x
 *    3.复制传播 copy propagation：%7 = MOV %5 之类的转发直接替换掉
 *    4.死代码消除 DCE		 ：从 RET 反向标记活跃值，删掉没用的指令
 *
 *    最终 IR 会缩成 4 条左右 —— 这就是编译器优化后剩下的 GPU 指令
 *【涉及的 NIR 概念】
 *  SSA（静态单赋值）、def/use、pass 管理器、nir_validate_shader、
 *  lowering（把通用 IR 降到硬件能表达的形式）、后端代码生成
 *
 *【零依赖】只用libc
 *
 *【编译】
 *  gcc -std=c11 -Wall -Wextra -O0 -g exercise-chapter08-02-mini-nir.c -0 build/ex08-02
 *
 *【运行】
 *  ./build/ex08-02
 *
 *【预期输出】
 *   5 份 IR 快照、指令数 11 -> 11 -> 11 -> 9 -> 4，最后展示优化后的等价表达式
 * ===========================================================================================================================================
 * */


#include <stdio.h>
#include <string.h>

#define MAX_IR  64
#define MAX_SSA 64

/* ----------------------------------------------------------------------------------------
 * 指令操作码。真实 NIR 有上百种（nir_op_*），这里 6 种够用
 * OP_NOP 是“已删除”的内部标记，打印与压缩时会被跳过
 * ----------------------------------------------------------------------------------------*/
enum ir_op {
	OP_NOP = 0,
	OP_CONST,	// dst = imm  值不可改
	OP_LOAD,	// dst 运行时变量（如 uniform / attribute）
	OP_MOV,		// dst = a
	OP_ADD,		// dst = a + b
	OP_MUL,		// dst = a * b
	OP_RET		// return a
};

/* ----------------------------------------------------------------------------------------
 * 一条 SSA 指令
 *   dst 是它【定义】的新值（SSA 保证全局唯一，绝不重复赋值）
 *   a/b 时它【使用】的值编号
 *   imm 只给 OP_CONST 用
 *   note 是本案例的教学注释，不影响优化逻辑
 * ----------------------------------------------------------------------------------------*/
struct ir_instr {
	enum ir_op op;
	int dst;		// -1 表示该指令不定义值（OP_RET）
	int a, b;		// -1 表示这个源不存在
	float imm;
	char note[56];
};

struct ir_prog {
	struct ir_instr ins[MAX_IR];
	int n;
};

/* ----------------------------------------------------------------------------------------
 * print_ir：模拟 nir_print_shader（）的效果
 * 真实 Mesa 里 ‘NIR_PRINT=1’ 或’nir_print_shader（）‘会打印类似文本
 * 是调试着色器编译问题最重要的手段
 * ----------------------------------------------------------------------------------------*/
static void print_ir(const struct ir_prog *p, const char *stage)
{
	int i;
	printf("\n ----- IR 快照：%s（%d 条指令）-----\n", stage, p->n);
	for (i = 0; i < p->n; ++i) {
		const struct ir_instr *in = &p->ins[i];
		if (in->op == OP_NOP) continue;

		switch (in->op) {
			case OP_CONST:
				printf("	vec1 32 ssa_%d = load_const (/* %.6f */) ; %s\n", in->dst, in->imm, in->note);
				break;
			case OP_LOAD:
				printf("	vec1 32 ssa_%d = load_uniform(0) (base=%d, range=1) ; %s\n", in->dst, "a", in->note);
				break;
			case OP_MOV:
				printf("	vec1 32 ssa_%d = fmov ssa_%d ; %s\n", in->dst, in->a, in->note);
				break;
			case OP_ADD:
			case OP_MUL:{
				    	const char *opname = (in->op == OP_ADD) ? "ADD" : "MUL";
					printf("	vec1 32 ssa_%d = %s	ssa_%d, ssa_%d   ; %s\n",
							in->dst, opname, in->a, in->b, in->note);
					break;
				    }
			case OP_RET:
				    printf("	stage_output(0)	ssa_%d	   ; %s\n", in->a, in->note);
				    break;
			default:
				    break;
		}
	}
}

/* ----------------------------------------------------------------------------------------
 * find_const : 查某个 SSA 值是不是【编译器已知常量】
 * 真实 NIR 里常量有专门的 nir_load_const 指令与 nir_src 的 is_const 标记
 * 这里用线性扫描代替，逻辑登记：找到“定义该值且是 CONST”的那条指令
 *
 * 返回 1 表示是常量，值写入 *out； 返回 0 表示运行时值
 * ----------------------------------------------------------------------------------------*/
static int find_const(const struct ir_prog *p, int ssa, float *out)
{
	int i;
	if (ssa < 0) return 0;
	for (i = 0; i < p->n; ++i) {
		if (p->ins[i].dst == ssa && p->ins[i].op == OP_CONST) {
			*out = p->ins[i].imm;
			return 1;
		}
	}
	return 0;
}

/* ----------------------------------------------------------------------------------------
 * PASS 1：常量折叠（constant folding）
 *   若 ADD/MUL 的两个源都能求出常量，就把整条指令【改写】成 CONST
 *   注意是“改写”而不是“删除”：SSA 里 %%N 这个编号可能还被别的指令引用
 *   必须保留同一个 dst，否则 use-def 链就断了
 * ----------------------------------------------------------------------------------------*/
static int pass_constant_folding(struct ir_prog *p)
{
	int changed = 0, i;
	for (i = 0; i < p->n; ++i) {
		struct ir_instr *in = &p->ins[i];
		float va = 0.0f, vb = 0.0f;

		if (in->op != OP_ADD && in->op != OP_MUL) continue;
		if (!find_const(p, in->a, &va) || !find_const(p, in->b, &vb)) continue;

		{
			/* 必须把原始操作码保存下来：下面会把 in->op 改成 OP_CONST，
			 * 之后再判断“原来是 ADD 还是 MUL”就永远是错的
			 * 这是“改写结构体时把自己依赖的字段覆盖掉”的典型坑*/
			enum ir_op orig = in->op;
			float r = (orig == OP_ADD) ? (va + vb) : (va * vb);
			const char *opsym = (orig == OP_ADD) ? "+" : "*";

			in->op	= OP_CONST;		// dst 不变，只改操作
			in->imm = r;
			in->a = in->b = -1;		// 不再引用任何源
			snprintf(in->note, sizeof(in->note), " * 常量折叠：%.1f %s %.1f = %.1f",
					va, opsym, vb, r);
			changed++;
		}
	}
	return changed;
}

/* ----------------------------------------------------------------------------------------
 * PASS 2：代数化简（algebraic simplification）
 *   x + 0 -> x		x * 1 -> x	x * 0 -> 0
 *   同样用“改写成 MOV / CONST”的方式保持 SSA 编号不变
 * ----------------------------------------------------------------------------------------*/
static int pass_algebraic(struct ir_prog *p)
{
	int changed = 0, i;
	for (i = 0; i < p->n; ++i) {
		struct ir_instr *in = &p->ins[i];
		float va = 0.0f, vb = 0.0f;
		int ca, cb;

		if (in->op != OP_ADD && in->op != OP_MUL) continue;
		ca = find_const(p, in->a, &va);
		cb = find_const(p, in->b, &vb);

		if (in->op == OP_ADD) {
			if (cb && vb == 0.0f) {
				// a 保留 b 置空
				snprintf(in->note, sizeof(in->note), "* 代数化简：x + 0 -> x");
				in->op = OP_MOV;
				in->b = -1;
				changed++;
			} else if(ca && va == 0.0f) {
				snprintf(in->note, sizeof(in->note), "* 代数化简：0 + x -> x");
				in->op = OP_MOV;
				in->a = in->b;
				in->b = -1;
				changed++;
			}
		} else {	//OP_MUL
			if ((ca && va == 0.0f) || (cb && vb == 0.0f)) {
				snprintf(in->note, sizeof(in->note), "* 代数化简：x * 0 -> x");
				in->op = OP_CONST;
				in->imm = 0.0f;
				in->a = in->b;
				in->b = -1;
				changed++;
			} else if (cb && vb == 1.0f) {
				snprintf(in->note, sizeof(in->note), "* 代数化简：x * 1 -> x");
				in->op = OP_MOV;
				in->b = -1;
				changed++;
			} else if (ca && va == 1.0f) {
				snprintf(in->note, sizeof(in->note), "* 代数化简： 1 * x -> x");
				in->op = OP_MOV;
				in->a = in->b;
				in->b = -1;
				changed++;
			}
		}
	}
	return changed;
}	


/* ----------------------------------------------------------------------------------------
 * copy propagation 的辅助：沿着 map 链一直追到最终代表值
 * 例如 %7->%5、%5->%3、resolve(7) 应该得到3
 * ----------------------------------------------------------------------------------------*/
static int resolve(int map[], int s)
{
	int guard = 0;
	while (s >= 0 && s < MAX_SSA && map[s] != s && guard++ < MAX_SSA) {
		s = map[s];
	}
	return s;
}


/* ----------------------------------------------------------------------------------------
 * PASS 3：复制传播（copy propagation）
 *   把 "%d = MOV %s" 这类纯转发指令消掉：
 *      1.记录映射 map[dst] = 源
 *      2.把所有 use 里的 dst 替换成源（用resolve 处理链式映射）
 *      3.把 MOV 指令标记为 OP_NOP，最后压缩数组
 *   真实 NIR 里对应 nir_opt_copy_prop / nir_opt_dce 等组合
 * ----------------------------------------------------------------------------------------*/
static int pass_copy_propagation(struct ir_prog *p)
{
	int map[MAX_SSA];
	int removed = 0, i, w = 0;

	for (i = 0; i < MAX_SSA; ++i) map[i] = i;

	for (i = 0; i < p->n; ++i) {
		struct ir_instr *in = &p->ins[i];
		if (in->op == OP_MOV && in->dst >= 0 && in->a >= 0) {
			map[in->dst] = resolve(map, in->a);
			in->op = OP_NOP;		// 标记删除
			removed++;
			continue;
		}
		// 其他指令的两个源都做一次替换
		if (in->a >= 0) in->a = resolve(map, in->a);
		if (in->b >= 0) in->b = resolve(map, in->b);
	}

	// 压缩：丢掉所有 OP_NOP
	for (i = 0; i < p->n; ++i) {
		if (p->ins[i].op != OP_NOP) p->ins[w++] = p->ins[i];
	}
	p->n = w;
	return removed;
}

/*----------------------------------------------------------------------------------------
 * PASS 4：死代码消除（DCE，Dead Code Elimination）
 *   从 RET 开始【反向】标记活跃值：
 *     某条指令的 dst 是活跃的 -> 它的两个源也变成活跃
 *   最后只保留“dst 活跃”的指令和 RET
 *
 *  为什么必须从后往前？因为 SSA 里定义总是在使用的前面
 *  反向遍历一次就能把整条 use-def 链传播完（本案例的链是单项无环的）
 * ----------------------------------------------------------------------------------------*/
static int pass_dce(struct ir_prog *p)
{
	int live[MAX_SSA];
	int i, w = 0, before;

	memset(live, 0, sizeof(live));
	for (i = p->n; i >= 0; --i) {
		const struct ir_instr *in = &p->ins[i];
		if (in->op == OP_RET) {
			if (in->a >= 0 && in->a < MAX_SSA) {
				live[in->a] = 1;
			}
			continue;
		}
		if (in->dst >= 0 && in->dst < MAX_SSA && live[in->dst]) {
			if (in->a >= 0 && in->a < MAX_SSA) live[in->a] = 1;
			if (in->b >= 0 && in->b < MAX_SSA) live[in->b] = 1;
		}
	}
	
	before = p->n;
	for (i = 0; i < p->n; ++i) {
		struct ir_instr *in = &p->ins[i];
		if (in->op == OP_RET || 
		   (in->dst >= 0 && in->dst < MAX_SSA && live[in->dst])) {
			p->ins[w++] = *in;
		} else {
			printf("	[DCE] 删除死指令 %%%d (%s)\n", in->dst, in->note);
		}
	}
	p->n = w;
	return before - w;
}

/* ----------------------------------------------------------------------------------------
 * 迷你 nir_validate_shader —— 两趟：先建 def 索引，再查 use
 * ----------------------------------------------------------------------------------------*/
static int validate_ir(const struct ir_prog *p, const char *stage)
{
	int def_index[MAX_SSA];
	int errs = 0, i;
	for (i = 0; i < MAX_SSA; ++i) def_index[i] = -1;
	for (i = 0; i < p->n; ++i) {
		const struct ir_instr *in = &p->ins[i];
		if (in->op == OP_NOP || in->dst < 0) continue;
		if (in->dst >= MAX_SSA) {
			printf("	[validate] %s : %%%d 编号越界\n", stage, in->dst);
			errs++;
			continue;
		}
		if (def_index[in->dst] != -1) {
			printf("	[validate] %s : %%%d 被重复定义（下标 %d 与 %d）\n",
					stage, in->dst, def_index[in->dst], i);
			errs++;
			continue;
		} else {
			def_index[in->dst] = i;
		}
	}
	for (i = 0; i < p->n; ++i) {
		const struct ir_instr *in = &p->ins[i];
		int u[2], k;
		if (in->op == OP_NOP) continue;
		u[0] = in->a; u[1] = in->b;
		for (k = 0; k < 2; ++k) {
			if (u[k] < 0) continue;
			if (u[k] >= MAX_SSA) {
				printf("	[validate] %s : 下标 %d 的 use %%%d 越界", stage, i, u[k]);
				errs++;
			} else if (def_index[u[k]] == -1) {
				printf("	[validate] %s : 下标 %d 的 use %%%d 没有定义\n", stage, i, u[k]);
				errs++;
			} else if (def_index[u[k]] >= i) {
				printf("	[validate] %s : 下标 %d 的 use %%%d 定义于 %d （还没定义就使用）\n", 
						stage, i, u[k], def_index[u[k]]);
				errs++;
			}
		}
	}
	if (errs == 0) printf("	[validate] %s : SSA 合法（%d条）\n", stage, p->n);
	return errs;
}

/* ----------------------------------------------------------------------------------------
 * buukd_initiali_ir:构造初始 IR
 *
 * 真实编译器里这一步由 GLSL 前端（AST -> NIR lowering）自动生成
 * 需要词分析、语法分析、类型检查等上千行代码
 * 本案例【手工写出前端的输出】，目的是把注意力集中在“IR 与 pass”上
 * 用 C99 符合字面量逐条 push，读起来和上面的 IR 文本一一对应
 * ----------------------------------------------------------------------------------------*/
static void build_initial_ir(struct ir_prog *p)
{
	memset(p, 0, sizeof(*p));
#define PUSH(op_, dst_, a_, b_, imm_, note_) \
	do { p->ins[p->n++] = (struct ir_instr){ (op_), (dst_), (a_), (b_), (imm_), (note_)}; } while(0)

	PUSH(OP_CONST, 0, -1, -1, 2.0f, "字面量 2.0");
	PUSH(OP_CONST, 1, -1, -1, 3.0f, "字面量 3.0");
	PUSH(OP_MUL,   2,  0,  1, 0.0f, "2.0f * 3.0");
	PUSH(OP_LOAD,  3, -1, -1, 0.0f, "运行时变量 a");
	PUSH(OP_CONST, 4, -1, -1, 0.0f, "字面量 0.0");
	PUSH(OP_ADD,   5,  3,  4, 0.0f, "a + 0.0");
	PUSH(OP_CONST, 6, -1, -1, 1.0f, "字面量 1.0");
	PUSH(OP_MUL,   7,  5,  6, 0.0f, "(a + 0.0) * 1.0");
	PUSH(OP_ADD,   8,  7,  2, 0.0f, "前面结果 + 6.0");
	PUSH(OP_CONST, 9, -1, -1, 99.0f, "完全没用的死代码");
	PUSH(OP_RET,  -1,  8, -1, 0.0f, "返回 %8");

#undef PUSH
}

/* ============================================================================================
 * main
 * ============================================================================================*/
int main(void) 
{
	struct ir_prog p;
	int start_count;
	int c1, c2, c3, c4;

	printf("=============================================================================\n");
	printf(" 案例 8-02：迷你 NIR —— SSA + 4 个优化 pass\n");
	printf("=============================================================================\n");
	printf(" 模拟源码：float c = (a + 0.0) * 1.0 + 2.0 * 3.0; return c;\n");

	build_initial_ir(&p);
	start_count = p.n;
	print_ir(&p, "1. GLSL前端生成的初始 NIR");
	validate_ir(&p, "1.GLSL前端生成的初始 NIR");

	/* ----- PASS 1 -----*/
	c1 = pass_constant_folding(&p);
	print_ir(&p, "2.常来折叠之后");
	validate_ir(&p, "2.常量折叠之后");
	printf(" -> 改写 %d 条指令（2.0 * 3.0 直接算成 6.0）\n", c1);

	/* ----- PASS 2 -----*/
	c2 = pass_algebraic(&p);
	print_ir(&p, "3. 代数简化之后");
	validate_ir(&p, "3.代数简化之后");
	printf(" -> 改写 %d 条指令（+0 / *1 变成 MOV）\n", c2);

	/* ----- PASS 3 ------*/
	c3 = pass_copy_propagation(&p);
	print_ir(&p, "4.复制传播之后");
	validate_ir(&p, "4.复制传播之后");
	printf(" -> 删除 %d 条纯 转发 MOV\n", c3);

	/* ----- PASS 4 ------*/
	c4 = pass_dce(&p);
	print_ir(&p, "5.死代码消除之后（最终 IR）");
	validate_ir(&p, "5.死代码消除之后（最终 IR）");
	printf(" -> 删除 %d 条死指令\n", c4);
	
	/* ------汇总------*/
	printf("\n----- 优化效果 -----\n");
	printf("  指令数：%d -> %d（减少 %d 条， %.0f%%）\n",
		start_count, p.n, start_count - p.n, 
		(double)(start_count - p.n) * 100.0 / (double)start_count);
	printf(" 最终等价表达式：c = a + 6.0 （GPU 只需 1 条 ADD + 1 个常量）\n");

	printf("\n---- 对照真实 NIR（chap08）----\n");
	printf(" 本案例的 struct ir_instr = nir_instr / nir_alu_instr\n");
	printf(" 本案例的 %%N 值编号	  = nir_ssa_def（每个 def 唯一）\n");
	printf(" 本案例的 find_const	  = nir_src_is_const()\n");
	printf(" 本案例的 4 个 pass       = nir_opt_constant_folding /\n");
	printf(" 			  = nir_opt_algebraic / nir_opt_dce /\n");
	printf(" 			  = nir_opt_copy_prop_vars 等\n");
	printf(" pass 之间会跑 nir_validate_shader() 检查 SSA 合法性，\n");
	printf(" 再经 nir_lower * 系列把通用 IR 降到具体硬件能表达的形式，\n");
	printf(" 最后交给 llvmpipe（LLVM JIT） 或 iris / radeonsi 生成机器码\n");
	printf("\n 返回码 = 0 \n");
	return 0;
}

























































