


/* 
 * ==============================================================================================================
 * 案例 07-02；CSO 状态对象缓存 —— 驱动为什么不重复造轮子
 * ==============================================================================================================
 *
 * 【背景】
 *    GL 允许你每帧写 glBlendFunc(...)、glDepthFunc(...)几百次
 *    如何驱动每次都把这些参数翻译成一份新的“硬件状态”、再往命令缓冲里
 *    塞一条 SET_STATE 命令，命令流会爆炸、GPU 也会被无意义的切换拖慢
 *
 * Gallium 的解法叫 CSO（COnstant State Object，常量状态对象）：
 *   —— 状态对象【创建后不可变】， 因此可以安全共享
 *   —— 驱动维护一个 cache：相同参数 -> 返回【同一个对象】（哈希去重）
 *   —— 用【引用计数】管理生命周期，谁 bind 谁持有
 *   —— bind 只是“换个指针”，硬件状态 早已生成好
 *
 * 【本程序完整实现】
 *   hash_state()		-> 对状态结构体算哈希
 *   cache_get_blend()		-> 查 cache：命中返回旧对象（refcount++），未命中新建
 *   cache_delete_blend()	-> refcount —— 归零才真正释放（防止过早释放）
 *   bind_blend()		-> 模拟 Gallium 的 bind_blend_state
 *   6 组参数里故意让 3 组重复，打印命中/未命中、refcount、cache 大小
 *   最后逐个delete 验证所有对象都释放、无泄漏
 *
 * 【涉及的知识点】
 *   1.结构体哈希 + memcmp 全等比较（hash 只是加速，相等必须逐字节比对）
 *   2.结构体 padding 陷阱：hash 前必须 memset，否则填充字节是随机值
 *   3.引用计数的 acquire / release 对成型
 *   4.先行探测式 cache（真实 Mesa 用哈希表 + cao_hash）
 *   5.与 chap07-01 的 creata_blend_state / bind_blend_state --对应
 * 
 * 【依赖】只用 libc
 *
 * 【编译】
 *   gcc -std=c11 -Wall -Wextra -Oo -g exercose-chap07-02-cso-cache.c -o build/ex07-02
 *
 * 【运行】
 *   ./build/ex07-02
 *
 * 【预期输出】
 *   6 次请求里 2 次命中缓存，实际只创建 4 个 CSO（alpha 混合被复用 3 次）；
 *   引用计数演示显示 “delete 一次对象仍存活”；
 *   结束时 created == destroyed 无泄漏
 * ==============================================================================================================
 *    */

#include <stdio.h>
#include <stdlib.h>		// calloc / free
#include <string.h>		// memset / memcmp

#define CACHE_CAP 64

/* ------------------------------------------------------------------------------------------------------------
 * 一个简化的 blend 状态描述
 * 真实 Gallium 里是 struct pipe_blend_state（还含 per-RT、alpha 分支、逻辑操作等）
 * 字段顺序会影响内存布局，但不影响逻辑
 * ------------------------------------------------------------------------------------------------------------*/
struct blend_state {
	int	 enable;	// 是否开启混合
	int	 src_rgb;	// RGB 源因子
	int	 dst_rgb;	// RGB 目标因子
	int	 eq_rgb;	// RGB 混合方程
	int	 src_alpha;	// Alpha 源因子
	int 	 dst_alpha;	// Alpha 目标因子
	int	 eq_alpha;	// Alpha 混合方程
	unsigned colormask;	// 允许写哪些通道等位源码
};

/* ------------------------------------------------------------------------------------------------------------
 * CSO 对象：状态描述 + 哈希 + 引用计数 + 编号
 *
 * state 是【只读】的：一旦放进 cache，任何人都不能再改它
 *   否则 “两个用户共享一个对象”的前提就被破坏了
 *   真实 Mesa 里 CSO 由驱动私有，前段只拿到一个不透明 void*
 * ------------------------------------------------------------------------------------------------------------*/
struct cso {
	struct blend_state state;
	unsigned hash;
	int refcount;
	unsigned id;
};

/* ------------------------------------------------------------------------------------------------------------
 * CSO cache : 一个简单的数据 + 统计量
 * 真实 Mesa 的cao_cache 用哈希表（cao_hash） + 每种状态一个模版
 * 这里用线性数组，逻辑完全一致
 * ------------------------------------------------------------------------------------------------------------*/
struct cso_cache {
	struct cso *slots[CACHE_CAP];	// 当前存活的 CSO 指针
	int count;			// slots 里有效元素个数
	unsigned next_id;		// 自增编号，打印时方便追踪
	int hits;			// 缓存命中次数
	int misses;			// 未命中（新建）次数
	int created;			// 实际创建的对象总数
	int destroyed;			// 实际释放的对象总数
};

/* ------------------------------------------------------------------------------------------------------------
 * has_state：djb2 风格的字节串哈希
 *
 * 注意点：
 *   C 结构体例编译器会插入 padding（对其填充字节），这些字节【不会被
 *   普通赋值初始化】，内容时随机的，如果直接对 sizeof(struct) 个字节算哈希，
 *   两次“逻辑上完全相同”的状态可能是因为 padding 不同得到不同哈希
 *   缓存就会莫名其妙地实效
 *
 *   解决办法：
 *    1.创建状态前先 memset 整块（简单可靠）
 *    2.只哈希逐个有意义的字段（真实 Mesa 也是这么做的）
 *    这条写驱动、协议、序列化时会反复遇到
 * ------------------------------------------------------------------------------------------------------------*/
static unsigned hash_state(const struct blend_state *s)
{
	const unsigned char *p = (const unsigned char *)s;
	unsigned long h = 5381UL;
	size_t i;

	for (i = 0; i < sizeof(*s); ++i) {
		h = ((h << 5) + h) + p[i];
	}
	return (unsigned)(h & 0xFFFFFFFFUL);
}

/* ------------------------------------------------------------------------------------------------------------
 * cache_lookup：在 cache 里找“逻辑上完全相同”的状态对象
 *
 * 只比 hash 不够！不同内容可能碰撞在同一个 hash
 * 所以必须 hash 相等后再 mencmp 逐字节确认。
 * 这是所有哈希缓存的通用铁律：“hash 加速，比较定生死“
 * ------------------------------------------------------------------------------------------------------------*/
static struct cso *cache_lookup(struct cso_cache *cache, unsigned hash, 
				const struct blend_state *s)
{
	int i;
	for (i = 0; i < cache->count; ++i) {
		struct cso *c = cache->slots[i];
		if (c->hash == hash && 
		    memcmp(&c->state, s, sizeof(*s)) == 0) {
			return c;		// 命中：返回已存在的对象
		}
	}
	return NULL;
}


/* ------------------------------------------------------------------------------------------------------------
 * cache_get_blend：对应 Gallium 的 ctx->create_blend_state()
 *
 * 语义：
 *  —— 命中 -> 不创建新对象，refcount++，返回同一个指针
 *  —— 未命中 -> calloc 一个新 CSO，放进 slots，refcount = 1
 *  ------------------------------------------------------------------------------------------------------------*/
static struct cso *cache_get_blend(struct cso_cache *cache,
				   const struct blend_state *state,
				   const char *label)
{
	unsigned h = hash_state(state);
	struct cso *c = cache_lookup(cache, h, state);

	if (c != NULL) {
		c->refcount++;
		cache->hits++;
		printf("  [get ] %-26s -> * 命中 CSO #%u (hash=%08x, refcount=%d)\n", 
			label, c->id, h, c->refcount);
		return c;
	}

	if (cache->count >= CACHE_CAP) {
		printf("  [get ] cache 已满，无法创建新 CSO\n");
		return NULL;
	}

	c = (struct cso *)calloc(1, sizeof(*c));	// calloc 会把整块清零，含 padding
	if (c == NULL) return NULL;
	c->state = *state;
	c->hash = h;
	c->refcount = 1;
	c->id = ++cache->next_id;
	cache->slots[cache->count++] = c;
	cache->misses++;
	cache->created++;
	printf("  [get ] %-26s -> + 新建 CSO #%u （hash=%08x，refcount=1， cache=%d）\n",
		label, c->id, h, cache->count);
	return c;
}

/* ------------------------------------------------------------------------------------------------------------
 * cache_delete_blend：对应 Gallium 的 ctx->delete_blend_state()
 * refcount 减到 0 才真正 free，并从 slots 数组移除（用最后一个元素补洞）
 *
 * 引用计数的意义：两个调用点可能拿到同一个 CSO，
 * 第一个 delete 时绝不能释放， 否则第二个还在用 -> 悬空指针，
 * ------------------------------------------------------------------------------------------------------------*/
static void cache_delete_blend(struct cso_cache *cache, struct cso *c, const char *label)
{
	  int i;
	  if (c == NULL) return;

	  c->refcount--;
	  printf("  [del ] %-26s -> CSO #%u refcount 降为 %d\n", label, c->id, c->refcount);

	  if (c->refcount > 0) {
	  	printf("仍然存活，不能释放\n");
		return;
	  }
	  if (c->refcount < 0) {
	  	printf(" x 引用计数为负！delete 次数多于 get\n");
		return;
	  }

	  /* 从 slots 中删除：找到下标后用末尾元素覆盖，count-- */
	  for (i = 0; i < cache->count; ++i) {
	  	if (cache->slots[i] == c) {
			cache->slots[i] = cache->slots[cache->count - 1];
			cache->slots[cache->count - 1] = NULL;
			cache->count--;
			break;
		}
	  }
	  free(c);
	  cache->destroyed++;
	  printf(" -> 已释放（cache=%d\n", cache->count);
}


/* ------------------------------------------------------------------------------------------------------------
 * bing_blend：对应 Gallium 的 ctx->bind_blend_state()
 * 注意它【不生成硬件状态】
 * 只是把当前流水线指向某个 CSO —— 所以切换状态非常便宜
 * ------------------------------------------------------------------------------------------------------------*/
static void bind_blend(struct CSO **current, struct cso *c, const char *label)
{
	if (*current == c) {
		printf("  [bind] %-26s -> 与当前相同，驱动可直接跳过（冗余状态消除）\n", label);
		return;
	}
	*current = c;
	printf("  [bind] %-26s -> 当前 CSO #%u （硬件状态已就绪，仅换指针）\n",
		label, c ? c->id : 0);
}

/* ------------------------------------------------------------------------------------------------------------
 * make_state：构造一个状态描述的辅助函数
 *   第一句 memset 是必须的（原因见 hash_state 的注释），
 *   它保证 padding 字节也是确定的 0， 哈希才稳定。
 * ------------------------------------------------------------------------------------------------------------*/
static struct blend_state make_state(int enable, int src, int dst, int eq, unsigned mask)
{
	struct blend_state s;
	memset(&s, 0, sizeof(s));	// padding一起清零
	s.enable	= enable;
	s.src_rgb	= src;
	s.dst_rgb	= dst;
	s.eq_rgb	= eq;
	s.src_alpha	= src;
	s.dst_alpha	= dst;
	s.eq_alpha	= eq;
	s.colormask	= mask;
	return s;
}

/* ------------------------------------------------------------------------------------------------------------
 * main
 * ------------------------------------------------------------------------------------------------------------*/
int main(void)
{
	struct cso_cache cache;
	struct cso *current = NULL;
	struct cso *refs[8];			// 保存每次 get 到的指针，最后逐个delete
	int n = 0;

	memset(&cache, 0, sizeof(cache));	// 全部slots 置 NULL，统计置0
	
	printf("======================================================================\n");
	printf(" 案例 7-02：CSO 状态对象缓存与引用计数\n");
	printf("======================================================================\n");

	/* ----- 第一组：常规 alpha 混合（第一次 -> 新建） -----*/
	printf("\n--- 第一组：6 次 create_blend_state 请求（故意有重复）---\n");
	{
		struct blend_state a = make_state(1, 1, 2, 0, 0xF);			// SCR_ALPHA/INV_SRC_ALPHA
		struct blend_state b = make_state(0, 0, 0, 0, 0xF);			// 关闭混合
		struct blend_state c = make_state(1, 1, 1, 0, 0xF);			// 加法混合
		struct blend_state d = make_state(1, 1, 2, 0, 0x7);			// 只写RGB，不写A
									
		refs[n++] = cache_get_blend(&cache, &a, "alpha 混合 #1");		// 未命中
		refs[n++] = cache_get_blend(&cache, &b, "关闭混合");			// 未命中
		refs[n++] = cache_get_blend(&cache, &a, "alpha 混合 #2");		// 命中，与#1 同对象						
		refs[n++] = cache_get_blend(&cache, &c, "加法混合");			// 未命中
		refs[n++] = cache_get_blend(&cache, &a, "alpha 混合 #3");		// 命中
		refs[n++] = cache_get_blend(&cache, &d, "只写 RGB 的 alpha 混合");	// 未命中：colormask不同
	}

	printf("\n 请求 %d 次， 命中 %d 次，未命中 %d 次，实际只创建了 %d 个CSO\n",
			n, cache.hits, cache.misses, cache.created);

	/* ----- 第2组：bind 演示 -----
	 * 连续 bind 同一个CSO，驱动可以整条命令都省掉 —— 这就是冗余状态消除*/
	printf("\n--- 第 2 组：bind_blend_state（换指针，不重建状态）---\n");
	bind_blend(&current, refs[0], "帧1 用 alpha 混合");
	bind_blend(&current, refs[0], "帧2 又是 alpha 混合");
	bind_blend(&current, refs[1], "帧3 关闭混合");
	bind_blend(&current, refs[2], "帧4 用 alpha 混合（#2 与 #1 同对象）");
	printf(" -> 最后一次 bind 的 CSO #%u 与帧 1 的CSO #%u 是【同一指针】\n",
			refs[2]->id, refs[0]->id);

	/* ----- 第3组：引用计数演示 -----
	 * 对同一状态再多 get 一次，refcount 变成4（前面 3 次 + 这次）：
	 * 然后 delete 一次，对象必须仍然存活。*/
	printf("\n--- 第 3 组：引用计数防止过早释放 ---\n");
	{
		struct blend_state a = make_state(1, 1, 2, 0, 0xF);
		struct cso *extra = cache_get_blend(&cache, &a, "额外再 get 一次");
		printf("  此刻 CSO #%u 的 refcount = %d\n", extra->id, extra->refcount);
		cache_delete_blend(&cache, extra, "释放额外的那次");
		printf(" -> 对象还在，前面 3 个引用仍然有效（没有悬空指针）\n");
	}

	/* ---- 第 4 组：把最初 6 个引用全部 delete -----*/
	printf("\n--- 第 4 组：释放所有引用，验证无泄漏 ---\n");
	{
		int i;
		for (i = 0; i < n; ++i) {
			char label[64];
			snprintf(label, sizeof(label), "释放第 %d 个引用", i + 1);
			cache_delete_blend(&cache, refs[i], label);
		}
	}
	printf("  最终 cache 中剩余 CSO 数量 = %d\n", cache.count);

	/* --- 汇总与自检 ---*/
	printf("\n--- 汇总 ---\n");
	printf("  请求次数 = %d, 命中 = %d， 未命中 = %d\n", n, cache.hits, cache.misses);
	printf("  创建 CSO = %d， 释放 CSO = %d\n", cache.created, cache.destroyed);
	if (cache.created == cache.destroyed && cache.count == 0) {
		printf("  craeted == destroyed 且 cache 为空 -> 无内存泄漏\n");
	} else {
		printf("  存在泄漏或重复释放，请检查 get/delete 是否一一匹配\n");
	}

	printf("\n--- 为什么驱动要这么做（chap07 结论）---\n");
    	printf("  1) 状态对象不可变 → 相同参数可以安全共享，不担心被别人改坏\n");
    	printf("  2) 硬件状态字只在【创建时】生成一次，bind 只是换个指针\n");
    	printf("  3) 大量重复的 glBlendFunc/glDepthFunc 被合并，命令流更短\n");
    	printf("  4) 引用计数保证多用户场景下不会过早释放（chap11 dma-buf 也用它）\n");
    	printf("  5) 真实 Mesa 位置：src/gallium/auxiliary/cso_cache/cso_cache.c\n");
    	printf("\n返回码 = 0\n");
   	return 0; 
}
























