/*
 * Copyright(c) 2004 - 2006 Intel Corporation. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * The full GNU General Public License is included in this distribution in the
 * file called COPYING.
 */

/*
 * This code implements the DMA subsystem. It provides a HW-neutral interface
 * for other kernel code to use asynchronous memory copy capabilities,
 * if present, and allows different HW DMA drivers to register as providing
 * this capability.
 *
 * Due to the fact we are accelerating what is already a relatively fast
 * operation, the code goes to great lengths to avoid additional overhead,
 * such as locking.
 *
 * LOCKING:
 *
 * The subsystem keeps a global list of dma_device structs it is protected by a
 * mutex, dma_list_mutex.
 *
 * A subsystem can get access to a channel by calling dmaengine_get() followed
 * by dma_find_channel(), or if it has need for an exclusive channel it can call
 * dma_request_channel().  Once a channel is allocated a reference is taken
 * against its corresponding driver to disable removal.
 *
 * Each device has a channels list, which runs unlocked but is never modified
 * once the device is registered, it's just setup by the driver.
 *
 * See Documentation/dmaengine.txt for more details
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mm.h>
#include <linux/device.h>
#include <linux/dmaengine.h>
#include <linux/hardirq.h>
#include <linux/spinlock.h>
#include <linux/percpu.h>
#include <linux/rcupdate.h>
#include <linux/mutex.h>
#include <linux/jiffies.h>
#include <linux/rculist.h>
#include <linux/idr.h>
#include <linux/slab.h>
#include <linux/acpi.h>
#include <linux/acpi_dma.h>
#include <linux/of_dma.h>
#include <linux/mempool.h>

static DEFINE_MUTEX(dma_list_mutex);
static DEFINE_IDA(dma_ida);
static LIST_HEAD(dma_device_list);
static long dmaengine_ref_count;

/* --- sysfs implementation --- */

/**
 * dev_to_dma_chan - convert a device pointer to the its sysfs container object
 * @dev - device node
 *
 * Must be called under dma_list_mutex
 */
static struct dma_chan *dev_to_dma_chan(struct device *dev)
{
	struct dma_chan_dev *chan_dev;

	chan_dev = container_of(dev, typeof(*chan_dev), device);
	return chan_dev->chan;
}

static ssize_t memcpy_count_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct dma_chan *chan;
	unsigned long count = 0;
	int i;
	int err;

	mutex_lock(&dma_list_mutex);
	chan = dev_to_dma_chan(dev);
	if (chan) {
		for_each_possible_cpu(i)
			count += per_cpu_ptr(chan->local, i)->memcpy_count;
		err = sprintf(buf, "%lu\n", count);
	} else
		err = -ENODEV;
	mutex_unlock(&dma_list_mutex);

	return err;
}
static DEVICE_ATTR_RO(memcpy_count);

static ssize_t bytes_transferred_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct dma_chan *chan;
	unsigned long count = 0;
	int i;
	int err;

	mutex_lock(&dma_list_mutex);
	chan = dev_to_dma_chan(dev);
	if (chan) {
		for_each_possible_cpu(i)
			count += per_cpu_ptr(chan->local, i)->bytes_transferred;
		err = sprintf(buf, "%lu\n", count);
	} else
		err = -ENODEV;
	mutex_unlock(&dma_list_mutex);

	return err;
}
static DEVICE_ATTR_RO(bytes_transferred);

static ssize_t in_use_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct dma_chan *chan;
	int err;

	mutex_lock(&dma_list_mutex);
	chan = dev_to_dma_chan(dev);
	if (chan)
		err = sprintf(buf, "%d\n", chan->client_count);
	else
		err = -ENODEV;
	mutex_unlock(&dma_list_mutex);

	return err;
}
static DEVICE_ATTR_RO(in_use);

static struct attribute *dma_dev_attrs[] = {
	&dev_attr_memcpy_count.attr,
	&dev_attr_bytes_transferred.attr,
	&dev_attr_in_use.attr,
	NULL,
};
ATTRIBUTE_GROUPS(dma_dev);

static void chan_dev_release(struct device *dev)
{
	struct dma_chan_dev *chan_dev;

	chan_dev = container_of(dev, typeof(*chan_dev), device);
	if (atomic_dec_and_test(chan_dev->idr_ref)) {
		mutex_lock(&dma_list_mutex);
		ida_remove(&dma_ida, chan_dev->dev_id);
		mutex_unlock(&dma_list_mutex);
		kfree(chan_dev->idr_ref);
	}
	kfree(chan_dev);
}

static struct class dma_devclass = {
	.name		= "dma",
	.dev_groups	= dma_dev_groups,
	.dev_release	= chan_dev_release,
};

/* --- client and device registration --- */

#define dma_device_satisfies_mask(device, mask) \
	__dma_device_satisfies_mask((device), &(mask))
static int
__dma_device_satisfies_mask(struct dma_device *device,
			    const dma_cap_mask_t *want)
{
	dma_cap_mask_t has;

	bitmap_and(has.bits, want->bits, device->cap_mask.bits,
		DMA_TX_TYPE_END);
	return bitmap_equal(want->bits, has.bits, DMA_TX_TYPE_END);
}

static struct module *dma_chan_to_owner(struct dma_chan *chan)
{
	return chan->device->owner;
}

/**
 * balance_ref_count - catch up the channel reference count
 * @chan - channel to balance ->client_count versus dmaengine_ref_count
 *
 * balance_ref_count must be called under dma_list_mutex
 */
/**
 * balance_ref_count - 平衡DMA通道的引用计数
 * @chan: 需要平衡计数的DMA通道
 *
 * 这个函数是公共DMA通道分配器机制的一部分，它确保了一个公共通道
 * (即其所属设备未被标记为DMA_PRIVATE)的引用计数被维持在一个
 * 基准水平(dmaengine_ref_count)。
 *
 * 当一个公共通道第一次被客户端请求时(在dma_chan_get中)，或者在
 * DMA设备注册过程中(dma_balance_refs)，此函数会被调用。
 *
 * 它的作用是人为地将通道的客户端计数(client_count)和其所属驱动模块的
 * 引用计数增加，直到client_count达到全局变量dmaengine_ref_count
 * 的值。这可以看作是一种“基准引用”，用于防止一个尚未被实际客户端
 * 使用的公共通道的驱动模块被过早卸载。
 */
static void balance_ref_count(struct dma_chan *chan)
{
	/* 获取该DMA通道所属的驱动模块 */
	struct module *owner = dma_chan_to_owner(chan);

	/*
	 * dmaengine_ref_count 是一个全局计数器，代表了公共分配器
	 * 自身持有的一个“虚拟”引用。
	 * 这个循环会一直增加通道的client_count，直到它与全局计数器持平。
	 * 每增加一次client_count，也必须对应地增加一次模块的引用计数。
	 */
	while (chan->client_count < dmaengine_ref_count) {
		__module_get(owner); /* 增加模块引用计数 */
		chan->client_count++; /* 增加通道客户端计数 */
	}
}

/**
 * dma_chan_get - try to grab a dma channel's parent driver module
 * @chan - channel to grab
 *
 * Must be called under dma_list_mutex
 */
// ... existing code ...

/**
 * dma_chan_get - 尝试获取一个DMA通道并增加其驱动模块的引用计数
 * @chan: 需要获取的通道
 *
 * 调用此函数时必须持有 dma_list_mutex 锁。
 * 这个函数是 dma_request_channel 实现的一部分，负责在通道被分配给一个
 * 客户端（设备驱动）时进行核心的资源管理。
 */
static int dma_chan_get(struct dma_chan *chan)
{
	/* 获取该DMA通道所属的驱动模块 */
	struct module *owner = dma_chan_to_owner(chan);
	int ret;

	/*
	 * 如果通道已经被一个或多个客户端使用 (client_count > 0)，
	 * 说明通道资源已经分配好了。
	 */
	if (chan->client_count) {
		/* 只需要增加模块引用计数和通道客户端计数即可 */
		__module_get(owner);
		chan->client_count++;
		return 0;
	}

	/*
	 * 这是第一个客户端请求此通道。
	 * 尝试增加驱动模块的引用计数，防止驱动在使用过程中被卸载。
	 */
	if (!try_module_get(owner))
		return -ENODEV; /* 如果模块正在卸载，则获取失败 */

	/*
	 * 如果DMA控制器驱动实现了 device_alloc_chan_resources 回调，
	 * 就在第一次被客户端使用时调用它来分配该通道所需的特定资源。
	 */
	if (chan->device->device_alloc_chan_resources) {
		ret = chan->device->device_alloc_chan_resources(chan);
		if (ret < 0)
			goto err_out; /* 如果资源分配失败，则跳转到错误处理 */
	}

	/* 将客户端计数从0增加到1 */
	chan->client_count++;

	/*
	 * 如果通道不是私有通道（即可以被多个设备共享的公共通道），
	 * 则需要平衡DMA设备的引用计数。这是一个内部管理机制。
	 * 即人为增加client_count，防止该公共通道被卸载。
	 */
	if (!dma_has_cap(DMA_PRIVATE, chan->device->cap_mask))
		balance_ref_count(chan);

	return 0; /* 成功获取通道 */

err_out:
	/* 错误处理路径：释放已经获取的模块引用 */
	module_put(owner);
	return ret;
}

/**
 * dma_chan_put - drop a reference to a dma channel's parent driver module
 * @chan - channel to release
 *
 * Must be called under dma_list_mutex
 */
static void dma_chan_put(struct dma_chan *chan)
{
	/* This channel is not in use, bail out */
	if (!chan->client_count)
		return;

	chan->client_count--;
	module_put(dma_chan_to_owner(chan));

	/* This channel is not in use anymore, free it */
	if (!chan->client_count && chan->device->device_free_chan_resources) {
		/* Make sure all operations have completed */
		dmaengine_synchronize(chan);
		chan->device->device_free_chan_resources(chan);
	}

	/* If the channel is used via a DMA request router, free the mapping */
	if (chan->router && chan->router->route_free) {
		chan->router->route_free(chan->router->dev, chan->route_data);
		chan->router = NULL;
		chan->route_data = NULL;
	}
}

enum dma_status dma_sync_wait(struct dma_chan *chan, dma_cookie_t cookie)
{
	enum dma_status status;
	unsigned long dma_sync_wait_timeout = jiffies + msecs_to_jiffies(5000);

	dma_async_issue_pending(chan);
	do {
		status = dma_async_is_tx_complete(chan, cookie, NULL, NULL);
		if (time_after_eq(jiffies, dma_sync_wait_timeout)) {
			dev_err(chan->device->dev, "%s: timeout!\n", __func__);
			return DMA_ERROR;
		}
		if (status != DMA_IN_PROGRESS)
			break;
		cpu_relax();
	} while (1);

	return status;
}
EXPORT_SYMBOL(dma_sync_wait);

/**
 * dma_cap_mask_all - enable iteration over all operation types
 */
static dma_cap_mask_t dma_cap_mask_all;

/**
 * dma_chan_tbl_ent - tracks channel allocations per core/operation
 * @chan - associated channel for this entry
 */
struct dma_chan_tbl_ent {
	struct dma_chan *chan;
};

/**
 * channel_table - percpu lookup table for memory-to-memory offload providers
 */
static struct dma_chan_tbl_ent __percpu *channel_table[DMA_TX_TYPE_END];

static int __init dma_channel_table_init(void)
{
	enum dma_transaction_type cap;
	int err = 0;

	bitmap_fill(dma_cap_mask_all.bits, DMA_TX_TYPE_END);

	/* 'interrupt', 'private', and 'slave' are channel capabilities,
	 * but are not associated with an operation so they do not need
	 * an entry in the channel_table
	 */
	clear_bit(DMA_INTERRUPT, dma_cap_mask_all.bits);
	clear_bit(DMA_PRIVATE, dma_cap_mask_all.bits);
	clear_bit(DMA_SLAVE, dma_cap_mask_all.bits);

	for_each_dma_cap_mask(cap, dma_cap_mask_all) {
		channel_table[cap] = alloc_percpu(struct dma_chan_tbl_ent);
		if (!channel_table[cap]) {
			err = -ENOMEM;
			break;
		}
	}

	if (err) {
		pr_err("initialization failure\n");
		for_each_dma_cap_mask(cap, dma_cap_mask_all)
			free_percpu(channel_table[cap]);
	}

	return err;
}
arch_initcall(dma_channel_table_init);

/**
 * dma_find_channel - find a channel to carry out the operation
 * @tx_type: transaction type
 */
struct dma_chan *dma_find_channel(enum dma_transaction_type tx_type)
{
	return this_cpu_read(channel_table[tx_type]->chan);
}
EXPORT_SYMBOL(dma_find_channel);

/**
 * dma_issue_pending_all - flush all pending operations across all channels
 */
void dma_issue_pending_all(void)
{
	struct dma_device *device;
	struct dma_chan *chan;

	rcu_read_lock();
	list_for_each_entry_rcu(device, &dma_device_list, global_node) {
		if (dma_has_cap(DMA_PRIVATE, device->cap_mask))
			continue;
		list_for_each_entry(chan, &device->channels, device_node)
			if (chan->client_count)
				device->device_issue_pending(chan);
	}
	rcu_read_unlock();
}
EXPORT_SYMBOL(dma_issue_pending_all);

/**
 * dma_chan_is_local - returns true if the channel is in the same numa-node as the cpu
 */
static bool dma_chan_is_local(struct dma_chan *chan, int cpu)
{
	int node = dev_to_node(chan->device->dev);
	return node == -1 || cpumask_test_cpu(cpu, cpumask_of_node(node));
}

/**
 * min_chan - returns the channel with min count and in the same numa-node as the cpu
 * @cap: capability to match
 * @cpu: cpu index which the channel should be close to
 *
 * If some channels are close to the given cpu, the one with the lowest
 * reference count is returned. Otherwise, cpu is ignored and only the
 * reference count is taken into account.
 * Must be called under dma_list_mutex.
 */
/**
 * min_chan - 从所有公共通道中，为某个CPU选择一个最优的通道
 * @cap: 需要匹配的DMA能力 (例如 DMA_XOR)
 * @cpu: 需要此通道的CPU的ID
 *
 * 这是一个为 dma_channel_rebalance 服务的核心调度函数。它的目标是在所有
 * 可用的公共通道中，找到一个最优的通道分配给指定的CPU，以用于特定类型的DMA操作。
 *
 * 调度策略:
 * 1. NUMA亲和性优先：如果存在与目标CPU在同一个NUMA节点上的通道，
 *    则只在这些“本地”通道中进行选择。这可以最大化内存访问效率。
 * 2. 负载均衡：在选定的通道范围（本地或全局）内，选择当前被分配给CPU次数最少
 *    (chan->table_count 最小) 的那个通道。
 *
 * 注意：此函数必须在持有 dma_list_mutex 锁的情况下调用。
 *
 * 返回值：
 *  - 找到的最优通道的指针。
 *  - 如果没有找到任何合适的通道，则返回NULL。
 */
static struct dma_chan *min_chan(enum dma_transaction_type cap, int cpu)
{
	struct dma_device *device;
	struct dma_chan *chan;
	struct dma_chan *min = NULL;      /* 全局范围内负载最低的通道 */
	struct dma_chan *localmin = NULL; /* 本地NUMA节点中负载最低的通道 */

	/* 遍历系统中所有已注册的DMA控制器设备 */
	list_for_each_entry(device, &dma_device_list, global_node) {
		/*
		 * 过滤掉不符合条件的设备:
		 * 1. !dma_has_cap: 设备不具备所要求的能力 (cap)。
		 * 2. dma_has_cap(DMA_PRIVATE): 设备是私有的，不参与公共通道分配。
		 */
		if (!dma_has_cap(cap, device->cap_mask) ||
		    dma_has_cap(DMA_PRIVATE, device->cap_mask))
			continue;

		/* 遍历该公共设备上的所有通道 */
		list_for_each_entry(chan, &device->channels, device_node) {
			/*
			 * 通道必须已经被公共分配器持有(client_count > 0)，
			 * 才能被分配到 channel_table 中。
			 */
			if (!chan->client_count)
				continue;
			
			/*
			 * 始终追踪全局范围内负载最低的通道。
			 * 如果min是NULL(第一次找到可用通道)，或者当前通道的负载更低，
			 * 则更新min。
			 */
			if (!min || chan->table_count < min->table_count)
				min = chan;

			/* 检查当前通道是否与目标CPU在同一个NUMA节点上 */
			if (dma_chan_is_local(chan, cpu))
				/*
				 * 如果是本地通道，则在本地最优通道(localmin)中进行比较和更新。
				 */
				if (!localmin ||
				    chan->table_count < localmin->table_count)
					localmin = chan;
		}
	}

	/*
	 * 决策：NUMA亲和性优先。
	 * 如果找到了本地最优通道(localmin)，就用它。
	 * 只有在找不到任何本地通道的情况下，才退而求其次，使用全局最优通道(min)。
	 */
	chan = localmin ? localmin : min;

	/* 如果成功找到了一个通道，就将其负载计数器加一，表示它又被分配给了一个CPU */
	if (chan)
		chan->table_count++;

	return chan; /* 返回最终选中的通道 */
}
// ... existing code ...

/**
 * dma_channel_rebalance - redistribute the available channels
 *
 * Optimize for cpu isolation (each cpu gets a dedicated channel for an
 * operation type) in the SMP case,  and operation isolation (avoid
 * multi-tasking channels) in the non-SMP case.  Must be called under
 * dma_list_mutex.
 */
static void dma_channel_rebalance(void)
{
	struct dma_chan *chan;
	struct dma_device *device;
	int cpu;
	int cap;

	/* undo the last distribution */
	for_each_dma_cap_mask(cap, dma_cap_mask_all)
		for_each_possible_cpu(cpu)
			per_cpu_ptr(channel_table[cap], cpu)->chan = NULL;

	list_for_each_entry(device, &dma_device_list, global_node) {
		if (dma_has_cap(DMA_PRIVATE, device->cap_mask))
			continue;
		list_for_each_entry(chan, &device->channels, device_node)
			chan->table_count = 0;
	}

	/* don't populate the channel_table if no clients are available */
	if (!dmaengine_ref_count)
		return;

	/* redistribute available channels */
	for_each_dma_cap_mask(cap, dma_cap_mask_all)
		for_each_online_cpu(cpu) {
			chan = min_chan(cap, cpu);
			per_cpu_ptr(channel_table[cap], cpu)->chan = chan;
		}
}

int dma_get_slave_caps(struct dma_chan *chan, struct dma_slave_caps *caps)
{
	struct dma_device *device;

	if (!chan || !caps)
		return -EINVAL;

	device = chan->device;

	/* check if the channel supports slave transactions */
	if (!(test_bit(DMA_SLAVE, device->cap_mask.bits) ||
	      test_bit(DMA_CYCLIC, device->cap_mask.bits)))
		return -ENXIO;

	/*
	 * Check whether it reports it uses the generic slave
	 * capabilities, if not, that means it doesn't support any
	 * kind of slave capabilities reporting.
	 */
	if (!device->directions)
		return -ENXIO;

	caps->src_addr_widths = device->src_addr_widths;
	caps->dst_addr_widths = device->dst_addr_widths;
	caps->directions = device->directions;
	caps->max_burst = device->max_burst;
	caps->residue_granularity = device->residue_granularity;
	caps->descriptor_reuse = device->descriptor_reuse;

	/*
	 * Some devices implement only pause (e.g. to get residuum) but no
	 * resume. However cmd_pause is advertised as pause AND resume.
	 */
	caps->cmd_pause = !!(device->device_pause && device->device_resume);
	caps->cmd_terminate = !!device->device_terminate_all;

	return 0;
}
EXPORT_SYMBOL_GPL(dma_get_slave_caps);

/**
 * @brief private_candidate - 在指定的DMA设备中查找一个“私有”的候选DMA通道
 *
 * 此函数用于在给定的 DMA 设备 `dev` 中查找一个满足特定条件的通道，
 * 该通道将被视为“私有”候选。私有通道通常不参与标准的平衡分配策略，
 * 而是由特定请求者直接获取。
 *
 * 主要检查步骤：
 * 1. 如果提供了能力掩码 `mask`，检查设备 `dev` 是否具备这些能力。
 * 2. 对于多通道设备，如果该设备尚未标记为包含私有通道 (DMA_PRIVATE)，
 *    则检查其所有通道是否都未被公共分配器占用。如果任何通道已被占用，
 *    则不能选择任何通道作为私有候选
 * 	（遵循“要么全公共，要么标记私有”的策略）。
 * 3. 遍历设备的所有通道，查找第一个满足以下条件的通道：
 *    a. 未被任何客户端占用 (client_count == 0)。
 *    b. 如果提供了过滤器函数 `fn`，则该通道必须通过 `fn` 的检查。
 *
 * @param mask 指向 dma_cap_mask_t 的指针，指定了所请求通道必须具备的 DMA 能力。
 *             如果为 NULL，则不检查设备级别的能力。
 * @param dev 指向 dma_device 结构的指针，代表要搜索的 DMA 控制器设备。
 * @param fn 一个可选的 dma_filter_fn 类型的回调函数。如果提供，则找到的候选通道
 *           还会被传递给此函数进行进一步的筛选。
 * @param fn_param 传递给过滤器函数 `fn` 的参数。
 *
 * @return 如果找到一个符合所有条件的“私有”候选通道，则返回指向该 struct dma_chan 的指针。
 *         否则，返回 NULL。
 */
static struct dma_chan *private_candidate(const dma_cap_mask_t *mask,
					  struct dma_device *dev,
					  dma_filter_fn fn, void *fn_param)
{
	struct dma_chan *chan; // 用于遍历通道链表的指针

	/* 步骤 1: 检查设备能力 (如果提供了 mask)
	 * __dma_device_satisfies_mask 会检查 dev->cap_mask 是否包含了 mask 中指定的所有能力位。
	 */
	if (mask && !__dma_device_satisfies_mask(dev, mask)) {
		dev_dbg(dev->dev, "%s: wrong capabilities\n", __func__); // 记录设备能力不匹配的调试信息
		return NULL; // 设备不具备所需能力，直接返回 NULL
	}

	/* 步骤 2: 多通道设备的私有/公共策略检查
	 * 注释说明：拥有多个通道的设备需要特殊处理，我们需要确保所有通道要么都是公共的，要么都是私有的。
	 * (更准确地说，是一旦设备有了私有通道，它会被标记为 DMA_PRIVATE，之后可以混合；
	 *  但如果它还没有被标记，并且你想把某个通道设为私有，那么所有其他通道必须是空闲的。)
	 */
	if (dev->chancnt > 1 && !dma_has_cap(DMA_PRIVATE, dev->cap_mask)) {
		// dev->chancnt > 1: 设备拥有多个通道。
		// !dma_has_cap(DMA_PRIVATE, dev->cap_mask): 设备的 cap_mask 中没有设置 DMA_PRIVATE 标志，
		//                                           意味着它当前被认为是“纯公共”设备。
		// 遍历此设备的所有虚拟通道，检查是否存在被其他客户端占用的通道。
		list_for_each_entry(chan, &dev->channels, device_node) {
			/* 检查是否有通道已经被公共分配器分配出去。
			 * client_count > 0 表示该通道有活跃的客户端。
			 */
			if (chan->client_count)
			// 如果发现任何一个通道已被占用，则不符合策略，
			// 因为如果这是公共dma，那么使用的时候就需让其他客户端无法使用。
			// 策略就是：第一个占据公共DMA的客户端将一直享有公共使用权！
				return NULL; 
		}
		// 如果循环完成，说明所有通道的 client_count 都是 0，满足策略。
	}

	/* 步骤 3: 遍历此dma控制设备的所有虚拟通道，查找第一个可用的且符合条件的候选者 */
	list_for_each_entry(chan, &dev->channels, device_node) {
		// 检查当前通道是否已经被其他客户端占用
		if (chan->client_count) {
			dev_dbg(dev->dev, "%s: %s busy\n",
				 __func__, dma_chan_name(chan)); // 记录通道繁忙的调试信息
			continue; // 通道繁忙，跳过，继续检查下一个通道
		}

		// 如果提供了过滤器函数 fn，则调用它进行额外的检查
		if (fn && !fn(chan, fn_param)) {
			// fn(chan, fn_param) 返回 false，表示此通道不符合过滤器的特定要求
			dev_dbg(dev->dev, "%s: %s filter said false\n",
				 __func__, dma_chan_name(chan)); // 记录过滤器拒绝的调试信息
			continue; // 过滤器检查未通过，跳过，继续检查下一个通道
		}

		// 如果通道未被占用，并且通过了过滤器检查 (或者没有过滤器函数)
		// 则此通道就是我们要找的候选者
		return chan; // 返回找到的第一个合适的通道
	}

	// 如果遍历完所有通道都没有找到合适的候选者
	return NULL;
}

/**
 * @brief find_candidate - 在指定的DMA设备上查找一个满足条件的候选DMA通道
 *
 * 此函数尝试从给定的 `device` (DMA控制器) 中找到一个符合 `mask` (能力掩码)
 * 并且通过了可选的 `fn` (过滤器函数) 检查的 DMA 通道。
 * 如果找到了合适的私有通道，它会尝试获取该通道。
 *
 * @param device 指向 dma_device 结构的指针，代表要搜索的 DMA 控制器。
 * @param mask 指向 dma_cap_mask_t 的指针，指定了所请求通道必须具备的 DMA 能力 (例如，DMA_MEMCPY, DMA_SLAVE 等)。
 * @param fn 一个可选的 dma_filter_fn 类型的回调函数。如果提供，则找到的候选通道
 *           还会被传递给此函数进行进一步的筛选。只有当此函数返回 true 时，通道才被认为是合适的。
 * @param fn_param 传递给过滤器函数 `fn` 的参数。
 *
 * @return 如果成功找到并获取了一个合适的通道，则返回指向该 struct dma_chan 的指针。
 *         如果找到了一个合适的通道但获取失败，则返回一个 ERR_PTR 错误码 (例如 -ENODEV, -EBUSY)。
 *         如果没有找到合适的通道，或者过滤器函数拒绝了所有候选通道，则返回 ERR_PTR(-EPROBE_DEFER)，
 *         表示此时没有合适的通道，但将来可能会有 (例如，当依赖的驱动加载后)。
 */
static struct dma_chan *find_candidate(struct dma_device *device,
				       const dma_cap_mask_t *mask,
				       dma_filter_fn fn, void *fn_param)
{
	/* 调用 private_candidate 尝试找到一个“私有”的候选通道。
	 * “私有”通常意味着这个通道可能不参与通用的平衡分配，或者有特定的匹配逻辑。
	 * private_candidate 内部会遍历 device->channels 链表，
	 * 检查每个通道的能力是否满足 mask，并通过 fn(filter_param) 的过滤。
	 */
	struct dma_chan *chan = private_candidate(mask, device, fn, fn_param);
	int err; // 用于存储 dma_chan_get 的返回值

	if (chan) { // 如果找到了一个初步符合条件的候选通道
		/* 找到了一个合适的通道，现在尝试获取它，并为后续操作做准备。
		 * 此时chan可能是来自公共通道，也可能是私有通道。
		 * 首先设置 DMA_PRIVATE 标志到设备的能力掩码中。
		 * 这通常是为了禁用 balance_ref_count（一种引用计数平衡机制），
		 * 因为这个通道将不会被发布到通用的 DMA 通道分配器中，而是作为私有通道使用。
		 */
		dma_cap_set(DMA_PRIVATE, device->cap_mask);
		device->privatecnt++; // 增加私有通道的计数器

		/* 尝试正式获取（"grab"）这个通道。
		 * dma_chan_get 可能会增加通道的引用计数，并执行必要的初始化。
		 * 如果通道已经被其他客户端占用或无法获取，会返回错误。
		 */
		err = dma_chan_get(chan);

		if (err) { // 如果获取通道失败
			if (err == -ENODEV) {
				/* 如果错误是 -ENODEV，通常表示拥有该通道的设备（或其模块）已经被移除。
				 * 记录调试信息，并将此 DMA 设备从全局链表中移除，
				 * 因为它似乎不再有效或可用。
				 */
				dev_dbg(device->dev, "%s: %s module removed\n",
					__func__, dma_chan_name(chan));
				/* list_del_rcu 用于在 RCU (Read-Copy Update) 保护下安全地删除节点。
				 * global_node 是 dma_device 在全局 dma_device_list 中的链表节点。
				 */
				list_del_rcu(&device->global_node);
			} else {
				// 其他获取失败的原因，记录调试信息。
				dev_dbg(device->dev,
					"%s: failed to get %s: (%d)\n",
					 __func__, dma_chan_name(chan), err);
			}

			/* 既然获取通道失败，之前增加的 privatecnt 需要减回去。
			 * 如果 privatecnt 减到 0，表示这个 DMA 设备上没有活动的私有通道了，
			 * 那么就清除设备能力掩码中的 DMA_PRIVATE 标志。
			 */
			if (--device->privatecnt == 0)
				dma_cap_clear(DMA_PRIVATE, device->cap_mask);

			// 将错误码包装成 ERR_PTR 返回给调用者。
			chan = ERR_PTR(err);
		}
		// 如果 dma_chan_get 成功 (err == 0)，chan 保持原样 (指向获取到的通道)。
	}

	/* 如果最初就找到了候选通道 (chan != NULL 并且获取成功)，则返回该通道。
	 * 如果最初没有找到候选通道 (chan == NULL)，或者找到了但获取失败 (chan 变成了 ERR_PTR)，
	 * 则返回 ERR_PTR(-EPROBE_DEFER)。
	 * -EPROBE_DEFER 是一个特殊的错误码，它告诉调用者（通常是驱动的 probe 函数）
	 * 当前无法满足请求，但应该稍后重试。这通常发生在依赖的资源尚未就绪时。
	 */
	return chan ? chan : ERR_PTR(-EPROBE_DEFER);
}

/**
 * dma_get_slave_channel - try to get specific channel exclusively
 * @chan: target channel
 */
struct dma_chan *dma_get_slave_channel(struct dma_chan *chan)
{
	int err = -EBUSY;

	/* lock against __dma_request_channel */
	mutex_lock(&dma_list_mutex);

	if (chan->client_count == 0) {
		struct dma_device *device = chan->device;

		dma_cap_set(DMA_PRIVATE, device->cap_mask);
		device->privatecnt++;
		err = dma_chan_get(chan);
		if (err) {
			dev_dbg(chan->device->dev,
				"%s: failed to get %s: (%d)\n",
				__func__, dma_chan_name(chan), err);
			chan = NULL;
			if (--device->privatecnt == 0)
				dma_cap_clear(DMA_PRIVATE, device->cap_mask);
		}
	} else
		chan = NULL;

	mutex_unlock(&dma_list_mutex);


	return chan;
}
EXPORT_SYMBOL_GPL(dma_get_slave_channel);

struct dma_chan *dma_get_any_slave_channel(struct dma_device *device)
{
	dma_cap_mask_t mask;
	struct dma_chan *chan;

	dma_cap_zero(mask);
	dma_cap_set(DMA_SLAVE, mask);

	/* lock against __dma_request_channel */
	mutex_lock(&dma_list_mutex);

	chan = find_candidate(device, &mask, NULL, NULL);

	mutex_unlock(&dma_list_mutex);

	return IS_ERR(chan) ? NULL : chan;
}
EXPORT_SYMBOL_GPL(dma_get_any_slave_channel);

/**
 * __dma_request_channel - try to allocate an exclusive channel
 * @mask: capabilities that the channel must satisfy
 * @fn: optional callback to disposition available channels
 * @fn_param: opaque parameter to pass to dma_filter_fn
 *
 * Returns pointer to appropriate DMA channel on success or NULL.
 */
struct dma_chan *__dma_request_channel(const dma_cap_mask_t *mask,
				       dma_filter_fn fn, void *fn_param)
{
	struct dma_device *device, *_d;
	struct dma_chan *chan = NULL;

	/* Find a channel */
	mutex_lock(&dma_list_mutex);
	list_for_each_entry_safe(device, _d, &dma_device_list, global_node) {
		chan = find_candidate(device, mask, fn, fn_param);
		if (!IS_ERR(chan))
			break;

		chan = NULL;
	}
	mutex_unlock(&dma_list_mutex);

	pr_debug("%s: %s (%s)\n",
		 __func__,
		 chan ? "success" : "fail",
		 chan ? dma_chan_name(chan) : NULL);

	return chan;
}
EXPORT_SYMBOL_GPL(__dma_request_channel);

static const struct dma_slave_map *dma_filter_match(struct dma_device *device,
						    const char *name,
						    struct device *dev)
{
	int i;

	if (!device->filter.mapcnt)
		return NULL;

	for (i = 0; i < device->filter.mapcnt; i++) {
		const struct dma_slave_map *map = &device->filter.map[i];

		if (!strcmp(map->devname, dev_name(dev)) &&
		    !strcmp(map->slave, name))
			return map;
	}

	return NULL;
}

/**
 * dma_request_chan - try to allocate an exclusive slave channel
 * @dev:	pointer to client device structure
 * @name:	slave channel name
 *
 * Returns pointer to appropriate DMA channel on success or an error pointer.
 */
struct dma_chan *dma_request_chan(struct device *dev, const char *name)
{
	struct dma_device *d, *_d;
	struct dma_chan *chan = NULL;

	/* If device-tree is present get slave info from here */
	if (dev->of_node)
		chan = of_dma_request_slave_channel(dev->of_node, name);

	/* If device was enumerated by ACPI get slave info from here */
	if (has_acpi_companion(dev) && !chan)
		chan = acpi_dma_request_slave_chan_by_name(dev, name);

	if (chan) {
		/* Valid channel found or requester need to be deferred */
		if (!IS_ERR(chan) || PTR_ERR(chan) == -EPROBE_DEFER)
			return chan;
	}

	/* Try to find the channel via the DMA filter map(s) */
	mutex_lock(&dma_list_mutex);
	list_for_each_entry_safe(d, _d, &dma_device_list, global_node) {
		dma_cap_mask_t mask;
		const struct dma_slave_map *map = dma_filter_match(d, name, dev);

		if (!map)
			continue;

		dma_cap_zero(mask);
		dma_cap_set(DMA_SLAVE, mask);

		chan = find_candidate(d, &mask, d->filter.fn, map->param);
		if (!IS_ERR(chan))
			break;
	}
	mutex_unlock(&dma_list_mutex);

	return chan ? chan : ERR_PTR(-EPROBE_DEFER);
}
EXPORT_SYMBOL_GPL(dma_request_chan);

/**
 * dma_request_slave_channel - try to allocate an exclusive slave channel
 * @dev:	pointer to client device structure
 * @name:	slave channel name
 *
 * Returns pointer to appropriate DMA channel on success or NULL.
 */
struct dma_chan *dma_request_slave_channel(struct device *dev,
					   const char *name)
{
	struct dma_chan *ch = dma_request_chan(dev, name);
	if (IS_ERR(ch))
		return NULL;

	return ch;
}
EXPORT_SYMBOL_GPL(dma_request_slave_channel);

/**
 * dma_request_chan_by_mask - allocate a channel satisfying certain capabilities
 * @mask: capabilities that the channel must satisfy
 *
 * Returns pointer to appropriate DMA channel on success or an error pointer.
 */
struct dma_chan *dma_request_chan_by_mask(const dma_cap_mask_t *mask)
{
	struct dma_chan *chan;

	if (!mask)
		return ERR_PTR(-ENODEV);

	chan = __dma_request_channel(mask, NULL, NULL);
	if (!chan)
		chan = ERR_PTR(-ENODEV);

	return chan;
}
EXPORT_SYMBOL_GPL(dma_request_chan_by_mask);

void dma_release_channel(struct dma_chan *chan)
{
	mutex_lock(&dma_list_mutex);
	WARN_ONCE(chan->client_count != 1,
		  "chan reference count %d != 1\n", chan->client_count);
	dma_chan_put(chan);
	/* drop PRIVATE cap enabled by __dma_request_channel() */
	if (--chan->device->privatecnt == 0)
		dma_cap_clear(DMA_PRIVATE, chan->device->cap_mask);
	mutex_unlock(&dma_list_mutex);
}
EXPORT_SYMBOL_GPL(dma_release_channel);

/**
 * dmaengine_get - register interest in dma_channels
 */

/**
 * dmaengine_get - 注册对公共DMA通道的使用意图
 *
 * 这个函数由期望使用通用DMA引擎的内核子系统调用。
 * 它的作用是增加一个全局引用计数器(dmaengine_ref_count)，并确保所有
 * 当前可用的“公共”DMA通道都相应地增加了它们的客户端计数。
 * 这可以防止DMA驱动模块在有潜在客户端时被意外卸载。
 */
void dmaengine_get(void)
{
	struct dma_device *device, *_d;
	struct dma_chan *chan;
	int err;

	/* 锁住全局DMA设备列表，防止并发修改 */
	mutex_lock(&dma_list_mutex);
	/* 全局的公共DMA引擎使用者引用计数加一 */
	dmaengine_ref_count++;

	/* 尝试获取所有当前存在的公共通道的引用 */
	/* 遍历全局DMA设备列表 */
	list_for_each_entry_safe(device, _d, &dma_device_list, global_node) {
		/* 如果设备被标记为私有(DMA_PRIVATE)，则跳过它，因为我们只关心公共通道 */
		if (dma_has_cap(DMA_PRIVATE, device->cap_mask))
			continue;

		/* 遍历该公共设备上的所有通道 */
		list_for_each_entry(chan, &device->channels, device_node) {
			/*
			 * 尝试获取通道。dma_chan_get内部会调用balance_ref_count,
			 * 它会把chan->client_count增加到dmaengine_ref_count
			 * 的最新值。
			 */
			err = dma_chan_get(chan);
			if (err == -ENODEV) {
				/*
				 * 在我们尝试使用它之前，模块就被移除了。
				 * 将这个设备从全局列表中安全地删除。
				 */
				list_del_rcu(&device->global_node);
				break; /* 中断对该设备上其余通道的遍历 */
			} else if (err)
				dev_dbg(chan->device->dev,
					"%s: failed to get %s: (%d)\n",
					__func__, dma_chan_name(chan), err);
		}
	}

	/*
	 * 如果这是第一个使用者(dmaengine_ref_count从0变为1)，并且之前
	 * 可能已经有一些DMA通道被注册了(当时dmaengine_ref_count为0)，
	 * 我们需要调用dma_channel_rebalance来确保这些“早期”注册的通道
	 * 的引用计数也能被正确地提升到基准水平1。
	 */
	if (dmaengine_ref_count == 1)
		dma_channel_rebalance();

	mutex_unlock(&dma_list_mutex);
}
EXPORT_SYMBOL(dmaengine_get);

/**
 * dmaengine_put - let dma drivers be removed when ref_count == 0
 */
void dmaengine_put(void)
{
	struct dma_device *device;
	struct dma_chan *chan;

	mutex_lock(&dma_list_mutex);
	dmaengine_ref_count--;
	BUG_ON(dmaengine_ref_count < 0);
	/* drop channel references */
	list_for_each_entry(device, &dma_device_list, global_node) {
		if (dma_has_cap(DMA_PRIVATE, device->cap_mask))
			continue;
		list_for_each_entry(chan, &device->channels, device_node)
			dma_chan_put(chan);
	}
	mutex_unlock(&dma_list_mutex);
}
EXPORT_SYMBOL(dmaengine_put);

static bool device_has_all_tx_types(struct dma_device *device)
{
	/* A device that satisfies this test has channels that will never cause
	 * an async_tx channel switch event as all possible operation types can
	 * be handled.
	 */
	#ifdef CONFIG_ASYNC_TX_DMA
	if (!dma_has_cap(DMA_INTERRUPT, device->cap_mask))
		return false;
	#endif

	#if IS_ENABLED(CONFIG_ASYNC_MEMCPY)
	if (!dma_has_cap(DMA_MEMCPY, device->cap_mask))
		return false;
	#endif

	#if IS_ENABLED(CONFIG_ASYNC_XOR)
	if (!dma_has_cap(DMA_XOR, device->cap_mask))
		return false;

	#ifndef CONFIG_ASYNC_TX_DISABLE_XOR_VAL_DMA
	if (!dma_has_cap(DMA_XOR_VAL, device->cap_mask))
		return false;
	#endif
	#endif

	#if IS_ENABLED(CONFIG_ASYNC_PQ)
	if (!dma_has_cap(DMA_PQ, device->cap_mask))
		return false;

	#ifndef CONFIG_ASYNC_TX_DISABLE_PQ_VAL_DMA
	if (!dma_has_cap(DMA_PQ_VAL, device->cap_mask))
		return false;
	#endif
	#endif

	return true;
}

static int get_dma_id(struct dma_device *device)
{
	int rc;

	do {
		if (!ida_pre_get(&dma_ida, GFP_KERNEL))
			return -ENOMEM;
		mutex_lock(&dma_list_mutex);
		rc = ida_get_new(&dma_ida, &device->dev_id);
		mutex_unlock(&dma_list_mutex);
	} while (rc == -EAGAIN);

	return rc;
}

/**
 * dma_async_device_register - registers DMA devices found
 * @device: &dma_device
 */
int dma_async_device_register(struct dma_device *device)
{
	int chancnt = 0, rc;
	struct dma_chan* chan;
	atomic_t *idr_ref;

	if (!device)
		return -ENODEV;

	/* validate device routines */
	if (!device->dev) {
		pr_err("DMAdevice must have dev\n");
		return -EIO;
	}

	device->owner = device->dev->driver->owner;

	if (dma_has_cap(DMA_MEMCPY, device->cap_mask) && !device->device_prep_dma_memcpy) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_MEMCPY");
		return -EIO;
	}

	if (dma_has_cap(DMA_XOR, device->cap_mask) && !device->device_prep_dma_xor) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_XOR");
		return -EIO;
	}

	if (dma_has_cap(DMA_XOR_VAL, device->cap_mask) && !device->device_prep_dma_xor_val) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_XOR_VAL");
		return -EIO;
	}

	if (dma_has_cap(DMA_PQ, device->cap_mask) && !device->device_prep_dma_pq) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_PQ");
		return -EIO;
	}

	if (dma_has_cap(DMA_PQ_VAL, device->cap_mask) && !device->device_prep_dma_pq_val) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_PQ_VAL");
		return -EIO;
	}

	if (dma_has_cap(DMA_MEMSET, device->cap_mask) && !device->device_prep_dma_memset) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_MEMSET");
		return -EIO;
	}

	if (dma_has_cap(DMA_INTERRUPT, device->cap_mask) && !device->device_prep_dma_interrupt) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_INTERRUPT");
		return -EIO;
	}

	if (dma_has_cap(DMA_CYCLIC, device->cap_mask) && !device->device_prep_dma_cyclic) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_CYCLIC");
		return -EIO;
	}

	if (dma_has_cap(DMA_INTERLEAVE, device->cap_mask) && !device->device_prep_interleaved_dma) {
		dev_err(device->dev,
			"Device claims capability %s, but op is not defined\n",
			"DMA_INTERLEAVE");
		return -EIO;
	}


	if (!device->device_tx_status) {
		dev_err(device->dev, "Device tx_status is not defined\n");
		return -EIO;
	}


	if (!device->device_issue_pending) {
		dev_err(device->dev, "Device issue_pending is not defined\n");
		return -EIO;
	}

	/* note: this only matters in the
	 * CONFIG_ASYNC_TX_ENABLE_CHANNEL_SWITCH=n case
	 */
	if (device_has_all_tx_types(device))
		dma_cap_set(DMA_ASYNC_TX, device->cap_mask);

	idr_ref = kmalloc(sizeof(*idr_ref), GFP_KERNEL);
	if (!idr_ref)
		return -ENOMEM;
	rc = get_dma_id(device);
	if (rc != 0) {
		kfree(idr_ref);
		return rc;
	}

	atomic_set(idr_ref, 0);

	/* represent channels in sysfs. Probably want devs too */
	list_for_each_entry(chan, &device->channels, device_node) {
		rc = -ENOMEM;
		chan->local = alloc_percpu(typeof(*chan->local));
		if (chan->local == NULL)
			goto err_out;
		chan->dev = kzalloc(sizeof(*chan->dev), GFP_KERNEL);
		if (chan->dev == NULL) {
			free_percpu(chan->local);
			chan->local = NULL;
			goto err_out;
		}

		chan->chan_id = chancnt++;
		chan->dev->device.class = &dma_devclass;
		chan->dev->device.parent = device->dev;
		chan->dev->chan = chan;
		chan->dev->idr_ref = idr_ref;
		chan->dev->dev_id = device->dev_id;
		atomic_inc(idr_ref);
		dev_set_name(&chan->dev->device, "dma%dchan%d",
			     device->dev_id, chan->chan_id);

		rc = device_register(&chan->dev->device);
		if (rc) {
			free_percpu(chan->local);
			chan->local = NULL;
			kfree(chan->dev);
			atomic_dec(idr_ref);
			goto err_out;
		}
		chan->client_count = 0;
	}

	if (!chancnt) {
		dev_err(device->dev, "%s: device has no channels!\n", __func__);
		rc = -ENODEV;
		goto err_out;
	}

	device->chancnt = chancnt;

	mutex_lock(&dma_list_mutex);
	/* take references on public channels */
	if (dmaengine_ref_count && !dma_has_cap(DMA_PRIVATE, device->cap_mask))
		list_for_each_entry(chan, &device->channels, device_node) {
			/* if clients are already waiting for channels we need
			 * to take references on their behalf
			 */
			if (dma_chan_get(chan) == -ENODEV) {
				/* note we can only get here for the first
				 * channel as the remaining channels are
				 * guaranteed to get a reference
				 */
				rc = -ENODEV;
				mutex_unlock(&dma_list_mutex);
				goto err_out;
			}
		}
	list_add_tail_rcu(&device->global_node, &dma_device_list);
	if (dma_has_cap(DMA_PRIVATE, device->cap_mask))
		device->privatecnt++;	/* Always private */
	dma_channel_rebalance();
	mutex_unlock(&dma_list_mutex);

	return 0;

err_out:
	/* if we never registered a channel just release the idr */
	if (atomic_read(idr_ref) == 0) {
		mutex_lock(&dma_list_mutex);
		ida_remove(&dma_ida, device->dev_id);
		mutex_unlock(&dma_list_mutex);
		kfree(idr_ref);
		return rc;
	}

	list_for_each_entry(chan, &device->channels, device_node) {
		if (chan->local == NULL)
			continue;
		mutex_lock(&dma_list_mutex);
		chan->dev->chan = NULL;
		mutex_unlock(&dma_list_mutex);
		device_unregister(&chan->dev->device);
		free_percpu(chan->local);
	}
	return rc;
}
EXPORT_SYMBOL(dma_async_device_register);

/**
 * dma_async_device_unregister - unregister a DMA device
 * @device: &dma_device
 *
 * This routine is called by dma driver exit routines, dmaengine holds module
 * references to prevent it being called while channels are in use.
 */
void dma_async_device_unregister(struct dma_device *device)
{
	struct dma_chan *chan;

	mutex_lock(&dma_list_mutex);
	list_del_rcu(&device->global_node);
	dma_channel_rebalance();
	mutex_unlock(&dma_list_mutex);

	list_for_each_entry(chan, &device->channels, device_node) {
		WARN_ONCE(chan->client_count,
			  "%s called while %d clients hold a reference\n",
			  __func__, chan->client_count);
		mutex_lock(&dma_list_mutex);
		chan->dev->chan = NULL;
		mutex_unlock(&dma_list_mutex);
		device_unregister(&chan->dev->device);
		free_percpu(chan->local);
	}
}
EXPORT_SYMBOL(dma_async_device_unregister);

struct dmaengine_unmap_pool {
	struct kmem_cache *cache;
	const char *name;
	mempool_t *pool;
	size_t size;
};

/**
 * @brief  定义一个宏，用于方便地初始化 dmaengine_unmap_pool 结构体
 * @x:     内存池的大小 (即能容纳的 dma_addr_t 数量)
 *
 * 这个宏有两个巧妙之处：
 * 1.  `.size = x`: 使用 C99 的指定初始化器 (designated initializer) 语法，
 *     明确地为 `size` 成员赋值，代码可读性好。
 *
 * 2.  `"dmaengine-unmap-" __stringify(x)`:
 *     - `__stringify(x)` 是一个预处理宏，它会将宏参数 `x` 转换成一个字符串字面量。
 *       例如，如果 `x` 是 `16`，`__stringify(x)` 就变成 `"16"`。
 *     - C 语言中，两个相邻的字符串字面量会自动合并成一个。
 *       所以，`"dmaengine-unmap-" "16"` 会被编译器合并为 `"dmaengine-unmap-16"`。
 *
 * 这个宏使得定义 `unmap_pool` 数组变得非常简洁和不易出错。
 */
#define __UNMAP_POOL(x) { .size = x, .name = "dmaengine-unmap-" __stringify(x) }

/**
 * @brief  预定义的 unmap 内存池数组
 *
 * 这个数组定义了几个不同大小等级的内存池。DMA 引擎会根据
 * 一次传输所涉及的 scatter-gather 列表的长度，从这个数组中选择
 * 一个最合适的池来分配 `dmaengine_unmap_data` 结构。
 */
static struct dmaengine_unmap_pool unmap_pool[] = {
	/* 
	 * 第一个池，大小为 2。
	 * 用于最常见的简单 DMA 传输，比如只有一个源和一个目的地址的 memcpy。
	 * 宏展开后相当于: { .size = 2, .name = "dmaengine-unmap-2" }
	 */
	__UNMAP_POOL(2),

	/*
	 * 以下的池只在内核配置了 RAID 支持的 DMA 引擎时才会被编译进去。
	 * 这是因为 RAID（特别是 RAID5/6 的 XOR 操作）会同时处理多个
	 * 数据源，需要能容纳更多地址的 unmap 结构。
	 */
	#if IS_ENABLED(CONFIG_DMA_ENGINE_RAID)
	/*
	 * 第二个池，大小为 16。
	 * 用于中等数量源的 RAID 或 scatter-gather 操作。
	 */
	__UNMAP_POOL(16),
	/*
	 * 第三个池，大小为 128。
	 * 用于具有大量源或高度分散的 scatter-gather 列表的复杂操作。
	 */
	__UNMAP_POOL(128),
	/*
	 * 第四个池，大小为 256。
	 * 为非常大的 RAID 或 I/O 请求提供支持。
	 */
	__UNMAP_POOL(256),
	#endif
};

/**
 * @brief  根据需要的地址数量，选择一个合适的 unmap 内存池
 * @nr:    需要的 dma_addr_t 数量
 *
 * 这个函数是一个内部帮助函数，它实现了一个简单的分级策略，
 * 根据调用者需要的地址槽位数量 (`nr`)，返回一个预先创建好的、
 * 大小最合适的 `dmaengine_unmap_pool`。
 *
 * 这种分级策略的目的是为了节约内存：
 * - 对于只需要少量地址的简单 DMA 传输，使用小池，避免浪费。
 * - 对于需要大量地址的复杂 scatter-gather 传输，使用大池来满足需求。
 *
 * 返回值: 指向选中的 dmaengine_unmap_pool 结构体的指针。
 */
static struct dmaengine_unmap_pool *__get_unmap_pool(int nr)
{
	/*
	 * get_count_order(nr) 是一个计算对数的宏或函数，
	 * 它返回不小于 nr 的 2 的最小次幂的指数。
	 * 例如:
	 * get_count_order(1) -> 0 (2^0=1)
	 * get_count_order(2) -> 1 (2^1=2)
	 * get_count_order(3) -> 2 (2^2=4)
	 * get_count_order(8) -> 3 (2^3=8)
	 * get_count_order(9) -> 4 (2^4=16)
	 * 
	 * 这里的 `order` 实质上是对 `nr` 进行了分组。
	 */
	int order = get_count_order(nr);

	switch (order) {
	case 0 ... 1:
		return &unmap_pool[0];
/*
 * 这部分代码只在开启了 RAID 支持的 DMA 引擎时才编译。
 * RAID 操作（如 XOR）通常涉及多个源地址，因此需要更大的 unmap 池。
 */
#if IS_ENABLED(CONFIG_DMA_ENGINE_RAID)
	/* 
	 * 匹配 order 值为 2, 3, 4 的情况。
	 * 这对应于 nr 的范围是 3 到 16 (2^4)。
	 * 使用第二个池 (unmap_pool[1])，通常配置为大小 16。
	 */
	case 2 ... 4:
		return &unmap_pool[1];
	/* 
	 * 使用第三个池 (unmap_pool[2])，通常配置为大小 128。
	 */
	case 5 ... 7:
		return &unmap_pool[2];
	/* 
	 * 使用第四个池 (unmap_pool[3])，通常配置为大小 256。
	 */
	case 8:
		return &unmap_pool[3];
#endif
	/*
	 * 如果 `order` 的值超出了所有定义的范围 (例如 nr 非常大)，
	 * 或者在没有开启 RAID 支持时请求了一个大尺寸，就会进入 default 分支。
	 */
	default:
		/*
		 * BUG() 会立即触发一个内核 panic。
		 * 这是一个明确的信号，表示驱动程序请求了一个不支持的、
		 * 过大的 unmap 结构，这是一个编程错误，必须被修正。
		 * 它防止了潜在的内存越界或未定义行为。
		 */
		BUG();
		return NULL; // 理论上 BUG() 不会返回，这里是为了让编译器满意。
	}
}

static void dmaengine_unmap(struct kref *kref)
{
	struct dmaengine_unmap_data *unmap = container_of(kref, typeof(*unmap), kref);
	struct device *dev = unmap->dev;
	int cnt, i;

	cnt = unmap->to_cnt;
	for (i = 0; i < cnt; i++)
		dma_unmap_page(dev, unmap->addr[i], unmap->len,
			       DMA_TO_DEVICE);
	cnt += unmap->from_cnt;
	for (; i < cnt; i++)
		dma_unmap_page(dev, unmap->addr[i], unmap->len,
			       DMA_FROM_DEVICE);
	cnt += unmap->bidi_cnt;
	for (; i < cnt; i++) {
		if (unmap->addr[i] == 0)
			continue;
		dma_unmap_page(dev, unmap->addr[i], unmap->len,
			       DMA_BIDIRECTIONAL);
	}
	cnt = unmap->map_cnt;
	mempool_free(unmap, __get_unmap_pool(cnt)->pool);
}

/**
 * @brief  释放对 dmaengine_unmap_data 结构体的引用，并在引用计数为零时执行清理
 * @unmap: 指向 dmaengine_unmap_data 结构体的指针
 *
 * 这个函数是 dmaengine_get_unmap_data 的配对函数。
 * 每次调用 get 获取 unmap 结构后，在完成使用时都必须调用 put 来释放它。
 *
 * 典型的调用场景是在 DMA 传输完成回调函数中，当收到 unmap 结构作为
 * 回调参数时，调用此函数来触发实际的 unmap 操作和内存释放。
 */
void dmaengine_unmap_put(struct dmaengine_unmap_data *unmap)
{
	/* 
	 * 检查传入的指针是否有效，避免对 NULL 指针进行操作。
	 * 这是一个标准的防御性编程实践。
	 */
	if (unmap)
		/*
		 * kref_put - 减少引用计数，并在计数达到 0 时调用指定的销毁函数。
		 *
		 * 参数1: &unmap->kref
		 *   指向 kref 引用计数结构体的指针。
		 *
		 * 参数2: dmaengine_unmap
		 *   这是一个函数指针。当 kref_put 执行后，如果发现 kref->refcount
		 *   的值降到了 0，它就会调用这个函数来执行最终的清理工作。
		 *   dmaengine_unmap 函数会负责实际调用 dma_unmap_sg/single
		 *   并释放 unmap 结构体本身回内存池。
		 *
		 * 行为:
		 * - 如果引用计数 > 1: 仅仅将计数减 1。
		 * - 如果引用计数 == 1: 将计数减到 0，然后调用 dmaengine_unmap(unmap)。
		 */
		kref_put(&unmap->kref, dmaengine_unmap);
}
EXPORT_SYMBOL_GPL(dmaengine_unmap_put);

static void dmaengine_destroy_unmap_pool(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(unmap_pool); i++) {
		struct dmaengine_unmap_pool *p = &unmap_pool[i];

		mempool_destroy(p->pool);
		p->pool = NULL;
		kmem_cache_destroy(p->cache);
		p->cache = NULL;
	}
}

/**
 * @brief  初始化 DMA 引擎的 unmap 数据结构内存池
 *
 * 这个函数在 DMA 引擎子系统初始化时被调用 (通过 __init 标记)。
 * 它的核心任务是创建几个不同大小的内存池，用于预分配
 * `dmaengine_unmap_data` 结构体。
 *
 * 为什么要预分配？
 * 因为 DMA 的 unmap 操作（清理阶段）通常发生在中断上下文中，
 * 而在中断上下文中进行内存分配是受限且可能失败的（不能睡眠）。
 * 通过预先创建内存池，可以保证在中断处理时总能快速、可靠地
 * 获取到所需的 unmap 数据结构，从而避免资源泄漏和系统不稳定。
 *
 * 这是一个典型的 "性能 vs 可靠性" 权衡中，为可靠性服务的机制。
 */
static int __init dmaengine_init_unmap_pool(void)
{
	int i;

	/* 
	 * 遍历预定义的 unmap_pool 数组。这个数组定义了几个不同规格的内存池，
	 * 例如，一个用于小的 unmap (2个地址)，一个中等的 (16个)，一个大的 (128个)。
	 * 这样可以根据实际需要从最合适的池中分配，节约内存。
	 */
	for (i = 0; i < ARRAY_SIZE(unmap_pool); i++) {
		struct dmaengine_unmap_pool *p = &unmap_pool[i];
		size_t size;

		/* 
		 * 计算每个 unmap 对象所需的总内存大小。
		 * 这包括 `dmaengine_unmap_data` 结构体自身的大小，
		 * 加上其尾部柔性数组成员 `addr[0]` 的实际大小。
		 * `p->size` 定义了该池中对象能存储的 dma_addr_t 的数量。
		 */
		size = sizeof(struct dmaengine_unmap_data) +
		       sizeof(dma_addr_t) * p->size;

		/* 
		 * 第一步：创建一个 slab 缓存 (kmem_cache)。
		 * slab 是内核中用于管理特定大小对象的高效内存分配器。
		 * p->name: 缓存的名称，如 "dmaengine-unmap-16"
		 * size:      每个对象的大小
		 * 0:         对齐方式 (0 表示默认)
		 * SLAB_HWCACHE_ALIGN: 确保对象按硬件缓存行对齐，以提高性能。
		 * NULL:      构造函数 (这里不需要)。
		 */
		p->cache = kmem_cache_create(p->name, size, 0,
					     SLAB_HWCACHE_ALIGN, NULL);
		/* 如果创建 slab 缓存失败，则跳出循环，进入错误处理流程。*/
		if (!p->cache)
			break;
		
		/* 
		 * 第二步：基于 slab 缓存创建一个内存池 (mempool)。
		 * mempool 在 slab 之上提供了一个预留保障层。
		 * 1:           内存池保证的最小预留对象数量。
		 * p->cache:    底层使用的 slab 分配器。
		 */
		p->pool = mempool_create_slab_pool(1, p->cache);
		/* 如果创建内存池失败，同样跳出循环进行错误处理。*/
		if (!p->pool)
			break;
	}

	/* 
	 * 检查循环是否成功完成了所有池的创建。
	 * 如果 i 等于数组大小，说明所有池都已成功初始化。
	 */
	if (i == ARRAY_SIZE(unmap_pool))
		return 0; // 成功，返回 0

	/*
	 * 如果循环在中途因为某个分配失败而退出，则执行清理操作。
	 * dmaengine_destroy_unmap_pool 会销毁所有已经成功创建的池和缓存，
	 * 防止资源泄漏，然后返回内存不足的错误码。
	 * 这是一种健壮的错误处理方式。
	 */
	dmaengine_destroy_unmap_pool();
	return -ENOMEM;
}

/**
 * dmaengine_get_unmap_data - 为 DMA unmap 操作分配和初始化数据结构
 * @dev: 执行 DMA 操作的设备指针，用于后续的 unmap 操作
 * @nr: 需要记录的 DMA 映射数量（即 scatterlist 条目数或 DMA 地址数）
 * @flags: 内存分配标志，如 GFP_KERNEL（可睡眠）或 GFP_ATOMIC（中断中）
 *
 * 这个函数为后续的 DMA unmap 操作预分配一个数据结构。该结构会记录
 * DMA 映射的地址和长度信息，以便在 DMA 传输完成后正确地清理映射。
 *
 * 返回值: 成功时返回初始化好的 dmaengine_unmap_data 指针，失败时返回 NULL
 * 这个函数最常见的调用场景是在 DMA 传输开始前，为后续的 unmap 操作预分配清理数据结构。
 * 
 * 典型的使用流程如下：
 * 1. 在 DMA 传输开始前，调用 dmaengine_get_unmap_data() 分配 unmap 数据结构
 * 2. 执行 DMA 映射操作，将映射得到的 DMA 地址和长度保存到 unmap->addr[] 和 unmap->len[]
 * 3. 将 unmap 结构传递给 DMA 完成回调
 * 4. 在完成回调中调用 dmaengine_unmap_put() 进行清理
 */
struct dmaengine_unmap_data *
dmaengine_get_unmap_data(struct device *dev, int nr, gfp_t flags)
{
	struct dmaengine_unmap_data *unmap;

	/* 从适当大小的内存池中分配 unmap 数据结构
	 * __get_unmap_pool(nr) 根据所需的地址数量选择合适的池
	 * - nr <= 2: 使用 unmap_pool[0] (小池，用于简单传输)
	 * - nr <= 16: 使用 unmap_pool[1] (中池，用于中等复杂度传输)  
	 * - nr <= 128: 使用 unmap_pool[2] (大池，用于复杂的 scatter-gather 传输)
	 */
	unmap = mempool_alloc(__get_unmap_pool(nr)->pool, flags);
	if (!unmap)
		return NULL;  /* 内存分配失败，在中断上下文中可能发生 */

	/* 清零整个结构体，确保所有字段都有确定的初始值
	 * 这很重要，因为从内存池获取的对象可能包含之前使用时的旧数据 */
	memset(unmap, 0, sizeof(*unmap));
	
	/* 初始化引用计数为 1
	 * 使用 kref 机制来管理这个结构体的生命周期
	 * 当引用计数降到 0 时，结构体会被自动释放回内存池 */
	kref_init(&unmap->kref);
	
	/* 记录执行 DMA 操作的设备
	 * 后续 unmap 操作需要知道是哪个设备进行的映射 */
	unmap->dev = dev;
	
	/* 记录需要 unmap 的地址数量
	 * 这个值决定了 unmap->addr[] 数组中有多少个有效条目 */
	unmap->map_cnt = nr;

	/* 返回初始化完成的 unmap 数据结构
	 * 调用者接下来应该：
	 * 1. 执行 DMA 映射操作
	 * 2. 将映射得到的 DMA 地址和长度保存到 unmap->addr[] 和 unmap->len[]
	 * 3. 将 unmap 结构传递给 DMA 完成回调
	 * 4. 在完成回调中调用 dmaengine_unmap_put() 进行清理 */
	return unmap;
}
EXPORT_SYMBOL(dmaengine_get_unmap_data);

void dma_async_tx_descriptor_init(struct dma_async_tx_descriptor *tx,
	struct dma_chan *chan)
{
	tx->chan = chan;
	#ifdef CONFIG_ASYNC_TX_ENABLE_CHANNEL_SWITCH
	spin_lock_init(&tx->lock);
	#endif
}
EXPORT_SYMBOL(dma_async_tx_descriptor_init);

/* dma_wait_for_async_tx - spin wait for a transaction to complete
 * @tx: in-flight transaction to wait on
 */
enum dma_status
dma_wait_for_async_tx(struct dma_async_tx_descriptor *tx)
{
	unsigned long dma_sync_wait_timeout = jiffies + msecs_to_jiffies(5000);

	if (!tx)
		return DMA_COMPLETE;

	while (tx->cookie == -EBUSY) {
		if (time_after_eq(jiffies, dma_sync_wait_timeout)) {
			dev_err(tx->chan->device->dev,
				"%s timeout waiting for descriptor submission\n",
				__func__);
			return DMA_ERROR;
		}
		cpu_relax();
	}
	return dma_sync_wait(tx->chan, tx->cookie);
}
EXPORT_SYMBOL_GPL(dma_wait_for_async_tx);

/* dma_run_dependencies - helper routine for dma drivers to process
 *	(start) dependent operations on their target channel
 * @tx: transaction with dependencies
 */
void dma_run_dependencies(struct dma_async_tx_descriptor *tx)
{
	struct dma_async_tx_descriptor *dep = txd_next(tx);
	struct dma_async_tx_descriptor *dep_next;
	struct dma_chan *chan;

	if (!dep)
		return;

	/* we'll submit tx->next now, so clear the link */
	txd_clear_next(tx);
	chan = dep->chan;

	/* keep submitting up until a channel switch is detected
	 * in that case we will be called again as a result of
	 * processing the interrupt from async_tx_channel_switch
	 */
	for (; dep; dep = dep_next) {
		txd_lock(dep);
		txd_clear_parent(dep);
		dep_next = txd_next(dep);
		if (dep_next && dep_next->chan == chan)
			txd_clear_next(dep); /* ->next will be submitted */
		else
			dep_next = NULL; /* submit current dep and terminate */
		txd_unlock(dep);

		dep->tx_submit(dep);
	}

	chan->device->device_issue_pending(chan);
}
EXPORT_SYMBOL_GPL(dma_run_dependencies);

static int __init dma_bus_init(void)
{
	int err = dmaengine_init_unmap_pool();

	if (err)
		return err;
	return class_register(&dma_devclass);
}
arch_initcall(dma_bus_init);


