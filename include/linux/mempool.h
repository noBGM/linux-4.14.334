/* SPDX-License-Identifier: GPL-2.0 */
/*
 * memory buffer pool support
 */
#ifndef _LINUX_MEMPOOL_H
#define _LINUX_MEMPOOL_H

#include <linux/wait.h>
#include <linux/compiler.h>

struct kmem_cache;

typedef void * (mempool_alloc_t)(gfp_t gfp_mask, void *pool_data);
typedef void (mempool_free_t)(void *element, void *pool_data);

typedef struct mempool_s {
	spinlock_t lock;		/* 保护内存池操作的自旋锁，确保多CPU并发访问时的线程安全 */
	int min_nr;			/* 内存池保证的最小元素数量，即预留元素数
					 * 这是内存池的"底线"，即使在内存紧张时也会保留这么多元素 */
	int curr_nr;			/* 当前池中可用元素的数量
					 * 这个值会动态变化：分配时减少，释放时增加 */
	void **elements;		/* 指向元素指针数组的指针
					 * 这是一个二级指针，指向存储预分配对象指针的数组
					 * 例如：elements[0] -> 对象1的地址
					 *      elements[1] -> 对象2的地址 */
	void *pool_data;		/* 传递给分配/释放函数的私有数据指针
					 * 通常指向 slab 缓存、页分配器参数等底层分配器的上下文 */
	mempool_alloc_t *alloc;		/* 内存池的分配函数指针
					 * 当池中没有预分配对象时，调用此函数从底层分配器获取新对象
					 * 函数签名：void *(*alloc)(gfp_t gfp_mask, void *pool_data) */
	mempool_free_t *free;		/* 内存池的释放函数指针
					 * 用于将对象释放回底层分配器（如 slab 缓存）
					 * 函数签名：void (*free)(void *element, void *pool_data) */
	wait_queue_head_t wait;		/* 等待队列头
					 * 当内存池耗尽且底层分配器也无法分配内存时，
					 * 请求分配的进程会在此等待队列上睡眠，
					 * 直到有其他进程释放对象回池中时被唤醒 */
} mempool_t;

extern mempool_t *mempool_create(int min_nr, mempool_alloc_t *alloc_fn,
			mempool_free_t *free_fn, void *pool_data);
extern mempool_t *mempool_create_node(int min_nr, mempool_alloc_t *alloc_fn,
			mempool_free_t *free_fn, void *pool_data,
			gfp_t gfp_mask, int nid);

extern int mempool_resize(mempool_t *pool, int new_min_nr);
extern void mempool_destroy(mempool_t *pool);
extern void *mempool_alloc(mempool_t *pool, gfp_t gfp_mask) __malloc;
extern void mempool_free(void *element, mempool_t *pool);

/*
 * A mempool_alloc_t and mempool_free_t that get the memory from
 * a slab cache that is passed in through pool_data.
 * Note: the slab cache may not have a ctor function.
 */
void *mempool_alloc_slab(gfp_t gfp_mask, void *pool_data);
void mempool_free_slab(void *element, void *pool_data);
static inline mempool_t *
mempool_create_slab_pool(int min_nr, struct kmem_cache *kc)
{
	return mempool_create(min_nr, mempool_alloc_slab, mempool_free_slab,
			      (void *) kc);
}

/*
 * a mempool_alloc_t and a mempool_free_t to kmalloc and kfree the
 * amount of memory specified by pool_data
 */
void *mempool_kmalloc(gfp_t gfp_mask, void *pool_data);
void mempool_kfree(void *element, void *pool_data);
static inline mempool_t *mempool_create_kmalloc_pool(int min_nr, size_t size)
{
	return mempool_create(min_nr, mempool_kmalloc, mempool_kfree,
			      (void *) size);
}

/*
 * A mempool_alloc_t and mempool_free_t for a simple page allocator that
 * allocates pages of the order specified by pool_data
 */
void *mempool_alloc_pages(gfp_t gfp_mask, void *pool_data);
void mempool_free_pages(void *element, void *pool_data);
static inline mempool_t *mempool_create_page_pool(int min_nr, int order)
{
	return mempool_create(min_nr, mempool_alloc_pages, mempool_free_pages,
			      (void *)(long)order);
}

#endif /* _LINUX_MEMPOOL_H */
