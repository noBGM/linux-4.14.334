/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_SLAB_DEF_H
#define	_LINUX_SLAB_DEF_H

#include <linux/reciprocal_div.h>

/*
 * Definitions unique to the original Linux SLAB allocator.
 */
struct kmem_cache {
	/* 每CPU缓存，用于快速本地CPU访问的对象缓存 */
	struct array_cache __percpu *cpu_cache;

/* 1) 缓存调优参数。受slab_mutex互斥锁保护 */
	unsigned int batchcount;  /* 批处理数量：一次从共享缓存转移到CPU缓存的对象数 */
	unsigned int limit;       /* 每个CPU缓存的对象数量上限 */
	unsigned int shared;      /* 共享缓存的对象数量上限 */

	unsigned int size;        /* 包含元数据的对象总大小 */
	struct reciprocal_value reciprocal_buffer_size;  /* 用于快速计算的缓冲区大小倒数值 */
/* 2) 每次分配和释放时都会触及的字段 */

	unsigned int flags;       /* 常量标志，例如SLAB_RED_ZONE, SLAB_POISON等 */
	unsigned int num;         /* 每个slab中可容纳的对象数量 */

/* 3) 缓存增长/收缩相关字段 */
	/* slab中页面数量的阶数(2^n) */
	unsigned int gfporder;

	/* 强制使用的GFP标志，例如GFP_DMA */
	gfp_t allocflags;

	size_t colour;            /* 缓存着色范围，用于增加内存访问随机性 */
	unsigned int colour_off;  /* 着色偏移量 */
	struct kmem_cache *freelist_cache;  /* 用于存储空闲列表的缓存 */
	unsigned int freelist_size;         /* 空闲列表大小 */

	/* 构造函数，用于初始化新分配的对象 */
	void (*ctor)(void *obj);

/* 4) 缓存创建/移除相关字段 */
	const char *name;         /* 缓存名称，用于调试和识别 */
	struct list_head list;    /* 全局链表节点，连接所有的kmem_cache */
	int refcount;             /* 引用计数，防止活跃缓存被销毁 */
	int object_size;          /* 用户请求的原始对象大小 */
	int align;                /* 对象对齐要求 */

/* 5) 统计信息 */
#ifdef CONFIG_DEBUG_SLAB
	unsigned long num_active;       /* 当前活跃对象数量 */
	unsigned long num_allocations;  /* 总分配次数 */
	unsigned long high_mark;        /* 历史最高活跃对象数 */
	unsigned long grown;            /* slab增加次数 */
	unsigned long reaped;           /* 被回收的对象数量 */
	unsigned long errors;           /* 错误计数 */
	unsigned long max_freeable;     /* 最大可释放对象数 */
	unsigned long node_allocs;      /* 节点分配次数 */
	unsigned long node_frees;       /* 节点释放次数 */
	unsigned long node_overflow;    /* 节点溢出次数 */
	atomic_t allochit;              /* 分配缓存命中计数 */
	atomic_t allocmiss;             /* 分配缓存未命中计数 */
	atomic_t freehit;               /* 释放缓存命中计数 */
	atomic_t freemiss;              /* 释放缓存未命中计数 */
#ifdef CONFIG_DEBUG_SLAB_LEAK
	atomic_t store_user_clean;      /* 清理用户存储计数 */
#endif

	/*
	 * 如果启用调试，分配器会为每个对象添加额外的字段和/或填充。
	 * size包含包括这些内部字段在内的总对象大小，
	 * 下面两个变量包含用户对象的偏移量和大小。
	 */
	int obj_offset;  /* 用户对象在总对象中的偏移量 */
#endif /* CONFIG_DEBUG_SLAB */

#ifdef CONFIG_MEMCG
	/* 内存控制组参数，用于cgroup内存限制 */
	struct memcg_cache_params memcg_params;
#endif
#ifdef CONFIG_KASAN
	/* KASAN(内核地址sanitizer)相关信息 */
	struct kasan_cache kasan_info;
#endif

#ifdef CONFIG_SLAB_FREELIST_RANDOM
	/* 随机化空闲列表，增强安全性防止某些堆利用攻击 */
	unsigned int *random_seq;
#endif
	/* 每个NUMA节点上的slab缓存管理结构 */
	struct kmem_cache_node *node[MAX_NUMNODES];
};


static inline void *nearest_obj(struct kmem_cache *cache, struct page *page,
				void *x)
{
	void *object = x - (x - page->s_mem) % cache->size;
	void *last_object = page->s_mem + (cache->num - 1) * cache->size;

	if (unlikely(object > last_object))
		return last_object;
	else
		return object;
}

#endif	/* _LINUX_SLAB_DEF_H */
