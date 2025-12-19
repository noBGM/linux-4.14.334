/*
 * copy offload engine support
 *
 * Copyright © 2006, Intel Corporation.
 *
 *      Dan Williams <dan.j.williams@intel.com>
 *
 *      with architecture considerations by:
 *      Neil Brown <neilb@suse.de>
 *      Jeff Garzik <jeff@garzik.org>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin St - Fifth Floor, Boston, MA 02110-1301 USA.
 *
 */
#include <linux/kernel.h>
#include <linux/highmem.h>
#include <linux/module.h>
#include <linux/mm.h>
#include <linux/dma-mapping.h>
#include <linux/async_tx.h>

/**
 * async_memcpy - attempt to copy memory with a dma engine.
 * @dest: destination page
 * @src: src page
 * @dest_offset: offset into 'dest' to start transaction
 * @src_offset: offset into 'src' to start transaction
 * @len: length in bytes
 * @submit: submission / completion modifiers
 *
 * honored flags: ASYNC_TX_ACK
 */
/**
 * @brief  执行一个异步的、基于页的内存拷贝
 * @dest:          目标物理页
 * @src:           源物理页
 * @dest_offset:   在目标页内的偏移
 * @src_offset:    在源页内的偏移
 * @len:           拷贝的长度
 * @submit:        异步提交控制结构体，包含回调函数、依赖等信息
 *
 * 这个函数尝试使用 DMA 引擎来异步地执行一次内存拷贝操作。
 * 如果由于某些原因（如找不到 DMA 通道、内存未对齐、DMA 引擎繁忙等）
 * 无法发起异步 DMA 操作，它会自动回退 (fallback) 到一个
 * 同步的、基于 CPU 的 memcpy 实现。
 *
 * 返回值:
 *  - 如果成功发起了异步拷贝，返回一个有效的 DMA 事务描述符指针。
 *  - 如果回退到了同步拷贝，或者失败，返回 NULL。
 */
struct dma_async_tx_descriptor *
async_memcpy(struct page *dest, struct page *src, unsigned int dest_offset,
	     unsigned int src_offset, size_t len,
	     struct async_submit_ctl *submit)
{
	/* 1. 寻找一个合适的 DMA 通道 */
	/* 尝试根据提交请求，找到一个能处理 MEMCPY 类型操作的 DMA 通道 */
	struct dma_chan *chan = async_tx_find_channel(submit, DMA_MEMCPY,
						      &dest, 1, &src, 1, len);
	/* 获取 DMA 设备指针：如果找到了通道，则使用其关联的设备，否则为 NULL */
	struct dma_device *device = chan ? chan->device : NULL;
	/* DMA 事务描述符，用于描述和控制一次 DMA 传输操作 */
	struct dma_async_tx_descriptor *tx = NULL;
	/* DMA 映射清理数据结构，用于在 DMA 完成后自动解除内存映射 */
	struct dmaengine_unmap_data *unmap = NULL;

	/* 2. 准备异步拷贝 */
	if (device)
		/* 如果找到了 DMA 设备，预分配一个用于 DMA 清理的 unmap 结构。
		 * 使用 GFP_NOWAIT 表示不等待，如果内存池为空则立即失败，
		 * 这与后续的回退逻辑相匹配。*/
		unmap = dmaengine_get_unmap_data(device->dev, 2, GFP_NOWAIT);

	/* 检查是否满足所有异步 DMA 的条件 */
	if (unmap && is_dma_copy_aligned(device, src_offset, dest_offset, len)) {
		/* 条件满足：unmap 结构分配成功，且源/目标地址/长度满足对齐要求 */
		unsigned long dma_prep_flags = 0;

		/* 根据提交请求，设置 DMA 准备标志 */
		if (submit->cb_fn) /* 如果有回调函数，请求完成时产生中断 */
			dma_prep_flags |= DMA_PREP_INTERRUPT;
		if (submit->flags & ASYNC_TX_FENCE) /* 如果设置了 FENCE 标志，确保障碍操作 */
			dma_prep_flags |= DMA_PREP_FENCE;

		/* 映射内存页以供 DMA 使用，并记录映射信息 */
		unmap->to_cnt = 1;
		unmap->addr[0] = dma_map_page(device->dev, src, src_offset, len,
					      DMA_TO_DEVICE); /* 源页，CPU -> 设备 */
		unmap->from_cnt = 1;
		unmap->addr[1] = dma_map_page(device->dev, dest, dest_offset, len,
					      DMA_FROM_DEVICE); /* 目标页，设备 -> CPU */
		unmap->len = len;

		/* 调用 DMA 驱动的 prepare 回调函数，准备内存拷贝事务 */
		tx = device->device_prep_dma_memcpy(chan, unmap->addr[1],
						    unmap->addr[0], len,
						    dma_prep_flags);
	}

	/* 3. 提交或回退 */
	if (tx) {
		/* 异步路径：DMA 事务描述符成功创建 */
		pr_debug("%s: (async) len: %zu\n", __func__, len);

		/* 将 unmap 数据附加到描述符上，以便完成时能自动清理 */
		dma_set_unmap(tx, unmap);
		/* 提交事务到 DMA 引擎的队列中 */
		async_tx_submit(chan, tx, submit);
	} else {
		/* 同步回退路径：无法创建 DMA 事务 (tx 为 NULL) */
		void *dest_buf, *src_buf;
		pr_debug("%s: (sync) len: %zu\n", __func__, len);

		/* 如果有依赖的前序操作，先等待它们全部完成 */
		async_tx_quiesce(&submit->depend_tx);

		/* 使用 kmap_atomic 创建临时的虚拟地址映射，因为 page 可能来自高端内存 */
		dest_buf = kmap_atomic(dest) + dest_offset;
		src_buf = kmap_atomic(src) + src_offset;

		/* 执行标准的、基于 CPU 的内存拷贝 */
		memcpy(dest_buf, src_buf, len);

		/* 立刻解除映射。注意 kunmap_atomic 的顺序可以和 kmap_atomic 不一样。 */
		kunmap_atomic(src_buf);
		kunmap_atomic(dest_buf);

		/* 执行同步提交的收尾工作，比如直接调用回调函数 */
		async_tx_sync_epilog(submit);
	}

	/* 4. 清理 */
	/* 
	 * 释放对 unmap 结构的引用。
	 * - 在异步路径中，dma_set_unmap 会增加引用计数，所以这里只是减少我们自己的引用。
	 * - 在同步路径中，这是唯一的引用，调用后 unmap 结构会被直接释放回内存池。
	 */
	dmaengine_unmap_put(unmap);

	return tx; /* 返回事务描述符或 NULL */
}
EXPORT_SYMBOL_GPL(async_memcpy);

MODULE_AUTHOR("Intel Corporation");
MODULE_DESCRIPTION("asynchronous memcpy api");
MODULE_LICENSE("GPL");


