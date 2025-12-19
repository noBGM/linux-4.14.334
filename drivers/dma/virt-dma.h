/*
 * Virtual DMA channel support for DMAengine
 *
 * Copyright (C) 2012 Russell King
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */
#ifndef VIRT_DMA_H
#define VIRT_DMA_H

#include <linux/dmaengine.h>
#include <linux/interrupt.h>

#include "dmaengine.h"

struct virt_dma_desc {
	struct dma_async_tx_descriptor tx;
	/* protected by vc.lock */
	struct list_head node;
};

struct virt_dma_chan {
	/*
	 * 为什么包含 dma_chan:
	 * 1. 对外接口: dma_chan 是Linux DMA引擎框架的标准通道对象。任何希望被
	 *    DMA客户端驱动发现和使用的通道，都必须提供一个 dma_chan 实例。
	 * 2. 框架集成: 将 dma_chan 作为第一个成员，允许 virt_dma_chan 指针
	 *    与 dma_chan 指针之间进行直接转换。这使得虚拟通道可以无缝集成到
	 *    通用的dmaengine API中（如 dmaengine_prep_slave_sg, dmaengine_submit）。
	 *    客户端驱动看到的只是一个标准的dma_chan，而其具体实现由虚拟通道的
	 *    操作函数集（ops）提供。
	 */
	struct dma_chan	chan;
	/*
	 * 虚拟通道与物理通道的绑定关系:
	 * 虚拟通道本身并不直接“绑定”或包含一个物理通道的指针。这种“绑定”关系
	 * 是通过上一层的DMA控制器驱动（即虚拟化的实现者）来管理的，是一种
	 * “多路复用”的抽象。
	 *
	 * 工作模式:
	 * 1. 物理通道持有者: 一个实现了虚拟化的DMA驱动，会首先向物理DMA控制器
	 *    申请一个或多个真实的物理通道，并自己持有它们。
	 * 2. 虚拟通道创建: 当有客户端向这个虚拟化驱动请求DMA通道时，它会创建
	 *    一个 virt_dma_chan 实例并返回给客户端。它可以创建出比物理通道
	 *    数量更多的虚拟通道。
	 * 3. 请求调度: 当客户端向虚拟通道提交一个传输请求（描述符）时，这个
	 *    请求会被放入队列中（如 desc_submitted）。这里的 tasklet (task)
	 *    通常被用来处理这些队列。它会作为调度器，在合适的时机，将虚拟
	 *    通道的请求，提交到底层的、共享的那个物理通道上去执行。
	 *
	 * 总结: 绑定是逻辑上的，由更上一层的驱动代码负责调度和管理，而非
	 *       一个直接的指针链接。
	 */
	struct tasklet_struct task;
	void (*desc_free)(struct virt_dma_desc *);
	spinlock_t lock;
	/*
	 * 这些队列用于虚拟DMA通道的请求调度和状态管理，确保多线程/中断环境下的并发安全。
	 * 由 vc.lock 保护
	 */
	struct list_head desc_allocated;//已分配但尚未提交的描述符队列
	struct list_head desc_submitted;//已提交但尚未下发到物理通道的描述符队列
	struct list_head desc_issued;//已下发到物理通道但尚未完成的描述符队列
	struct list_head desc_completed;//已完成但尚未被上层回收的描述符队列
	/*
	 * cyclic: 指向当前正在进行循环（cyclic）传输的描述符。
	 * 仅当通道处于循环模式（如音频等周期性DMA）时有效。
	 */
	struct virt_dma_desc *cyclic;
};

static inline struct virt_dma_chan *to_virt_chan(struct dma_chan *chan)
{
	return container_of(chan, struct virt_dma_chan, chan);
}

void vchan_dma_desc_free_list(struct virt_dma_chan *vc, struct list_head *head);
void vchan_init(struct virt_dma_chan *vc, struct dma_device *dmadev);
struct virt_dma_desc *vchan_find_desc(struct virt_dma_chan *, dma_cookie_t);
extern dma_cookie_t vchan_tx_submit(struct dma_async_tx_descriptor *);
extern int vchan_tx_desc_free(struct dma_async_tx_descriptor *);

/**
 * vchan_tx_prep - prepare a descriptor
 * @vc: virtual channel allocating this descriptor
 * @vd: virtual descriptor to prepare
 * @tx_flags: flags argument passed in to prepare function
 */
static inline struct dma_async_tx_descriptor *vchan_tx_prep(struct virt_dma_chan *vc,
	struct virt_dma_desc *vd, unsigned long tx_flags)
{
	unsigned long flags;

	dma_async_tx_descriptor_init(&vd->tx, &vc->chan);
	vd->tx.flags = tx_flags;
	vd->tx.tx_submit = vchan_tx_submit;
	vd->tx.desc_free = vchan_tx_desc_free;

	spin_lock_irqsave(&vc->lock, flags);
	list_add_tail(&vd->node, &vc->desc_allocated);
	spin_unlock_irqrestore(&vc->lock, flags);

	return &vd->tx;
}

/**
 * vchan_issue_pending - move submitted descriptors to issued list
 * @vc: virtual channel to update
 *
 * vc.lock must be held by caller
 */
static inline bool vchan_issue_pending(struct virt_dma_chan *vc)
{
	list_splice_tail_init(&vc->desc_submitted, &vc->desc_issued);
	return !list_empty(&vc->desc_issued);
}

/**
 * vchan_cookie_complete - report completion of a descriptor
 * @vd: virtual descriptor to update
 *
 * vc.lock must be held by caller
 */
static inline void vchan_cookie_complete(struct virt_dma_desc *vd)
{
	struct virt_dma_chan *vc = to_virt_chan(vd->tx.chan);
	dma_cookie_t cookie;

	cookie = vd->tx.cookie;
	dma_cookie_complete(&vd->tx);
	dev_vdbg(vc->chan.device->dev, "txd %p[%x]: marked complete\n",
		 vd, cookie);
	list_add_tail(&vd->node, &vc->desc_completed);

	tasklet_schedule(&vc->task);
}

/**
 * vchan_cyclic_callback - report the completion of a period
 * @vd: virtual descriptor
 */
static inline void vchan_cyclic_callback(struct virt_dma_desc *vd)
{
	struct virt_dma_chan *vc = to_virt_chan(vd->tx.chan);

	vc->cyclic = vd;
	tasklet_schedule(&vc->task);
}

/**
 * vchan_next_desc - peek at the next descriptor to be processed
 * @vc: virtual channel to obtain descriptor from
 *
 * vc.lock must be held by caller
 */
static inline struct virt_dma_desc *vchan_next_desc(struct virt_dma_chan *vc)
{
	return list_first_entry_or_null(&vc->desc_issued,
					struct virt_dma_desc, node);
}

/**
 * vchan_get_all_descriptors - obtain all submitted and issued descriptors
 * @vc: virtual channel to get descriptors from
 * @head: list of descriptors found
 *
 * vc.lock must be held by caller
 *
 * Removes all submitted and issued descriptors from internal lists, and
 * provides a list of all descriptors found
 */
static inline void vchan_get_all_descriptors(struct virt_dma_chan *vc,
	struct list_head *head)
{
	list_splice_tail_init(&vc->desc_allocated, head);
	list_splice_tail_init(&vc->desc_submitted, head);
	list_splice_tail_init(&vc->desc_issued, head);
	list_splice_tail_init(&vc->desc_completed, head);
}

static inline void vchan_free_chan_resources(struct virt_dma_chan *vc)
{
	struct virt_dma_desc *vd;
	unsigned long flags;
	LIST_HEAD(head);

	spin_lock_irqsave(&vc->lock, flags);
	vchan_get_all_descriptors(vc, &head);
	list_for_each_entry(vd, &head, node)
		dmaengine_desc_clear_reuse(&vd->tx);
	spin_unlock_irqrestore(&vc->lock, flags);

	vchan_dma_desc_free_list(vc, &head);
}

/**
 * vchan_synchronize() - synchronize callback execution to the current context
 * @vc: virtual channel to synchronize
 *
 * Makes sure that all scheduled or active callbacks have finished running. For
 * proper operation the caller has to ensure that no new callbacks are scheduled
 * after the invocation of this function started.
 */
static inline void vchan_synchronize(struct virt_dma_chan *vc)
{
	tasklet_kill(&vc->task);
}

#endif
