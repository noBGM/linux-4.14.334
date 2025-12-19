/*
 * Copyright (C) 2007-2012 Siemens AG
 *
 * Written by:
 * Alexander Smirnov <alex.bluesman.smirnov@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/netdevice.h>

#include <net/netlink.h>
#include <net/nl802154.h>
#include <net/mac802154.h>
#include <net/ieee802154_netdev.h>
#include <net/route.h>
#include <net/cfg802154.h>

#include "ieee802154_i.h"
#include "cfg.h"

static void ieee802154_tasklet_handler(unsigned long data)
{
	struct ieee802154_local *local = (struct ieee802154_local *)data;
	struct sk_buff *skb;

	while ((skb = skb_dequeue(&local->skb_queue))) {
		switch (skb->pkt_type) {
		case IEEE802154_RX_MSG:
			/* Clear skb->pkt_type in order to not confuse kernel
			 * netstack.
			 */
			skb->pkt_type = 0;
			ieee802154_rx(local, skb);
			break;
		default:
			WARN(1, "mac802154: Packet is of unknown type %d\n",
			     skb->pkt_type);
			kfree_skb(skb);
			break;
		}
	}
}

struct ieee802154_hw *
ieee802154_alloc_hw(size_t priv_data_len, const struct ieee802154_ops *ops)
{
    struct wpan_phy *phy; // 定义无线物理设备指针
    struct ieee802154_local *local; // 定义本地802.15.4设备指针
    size_t priv_size; // 私有数据的大小

    // 检查操作函数集是否完整，不完整则警告并返回NULL
    if (WARN_ON(!ops || !(ops->xmit_async || ops->xmit_sync) || !ops->ed ||
                !ops->start || !ops->stop || !ops->set_channel))
        return NULL;

    /* 确保私有数据和硬件私有数据的32字节对齐。
     * 我们将wpan_phy的私有数据用于ieee802154_local和驱动的私有数据
     *
     * 内存布局将如下所示：
     *
     * +-------------------------+
     * | struct wpan_phy         | 无线物理设备结构体
     * +-------------------------+
     * | struct ieee802154_local | 本地802.15.4设备结构体
     * +-------------------------+
     * | driver's private data   | 驱动的私有数据
     * +-------------------------+
     *
     * 由于ieee802154层不了解驱动和MAC结构，
     * 所以在这里进行对齐。
     */

    priv_size = ALIGN(sizeof(*local), NETDEV_ALIGN) + priv_data_len; // 计算总的私有数据大小，确保对齐

    phy = wpan_phy_new(&mac802154_config_ops, priv_size); // 创建新的无线物理设备
    if (!phy) {
        pr_err("failure to allocate master IEEE802.15.4 device\n"); // 分配失败时打印错误信息
        return NULL;
    }

    phy->privid = mac802154_wpan_phy_privid; // 设置无线物理设备的私有ID

    local = wpan_phy_priv(phy); // 获取指向ieee802154_local的指针，即phy的priv数据
    local->phy = phy; // 设置本地设备的无线物理设备指针
    local->hw.phy = local->phy; // 设置硬件设备的无线物理设备指针
    local->hw.priv = (char *)local + ALIGN(sizeof(*local), NETDEV_ALIGN); // 设置硬件设备的私有数据指针，确保对齐
    local->ops = ops; // 设置操作函数集

    INIT_LIST_HEAD(&local->interfaces); // 初始化接口列表
    mutex_init(&local->iflist_mtx); // 初始化接口列表互斥锁

    tasklet_init(&local->tasklet, // 初始化任务小程序
                 ieee802154_tasklet_handler,
                 (unsigned long)local);

    skb_queue_head_init(&local->skb_queue); // 初始化skb队列

    INIT_WORK(&local->tx_work, ieee802154_xmit_worker); // 初始化传输工作

    /* 初始化支持的标志为802.15.4默认范围 */
    phy->supported.max_minbe = 8; // 设置最大最小退避指数为8
    phy->supported.min_maxbe = 3; // 设置最小最大退避指数为3
    phy->supported.max_maxbe = 8; // 设置最大最大退避指数为8
    phy->supported.min_frame_retries = 0; // 设置最小帧重传次数为0
    phy->supported.max_frame_retries = 7; // 设置最大帧重传次数为7
    phy->supported.max_csma_backoffs = 5; // 设置最大CSMA退避次数为5
    phy->supported.lbt = NL802154_SUPPORTED_BOOL_FALSE; // 设置监听前检测（LBT）为不支持

    /* 总是支持的 */
    phy->supported.iftypes = BIT(NL802154_IFTYPE_NODE); // 设置支持的接口类型

    return &local->hw; // 返回硬件设备指针
}
EXPORT_SYMBOL(ieee802154_alloc_hw);

void ieee802154_free_hw(struct ieee802154_hw *hw)
{
	struct ieee802154_local *local = hw_to_local(hw);

	BUG_ON(!list_empty(&local->interfaces));

	mutex_destroy(&local->iflist_mtx);

	wpan_phy_free(local->phy);
}
EXPORT_SYMBOL(ieee802154_free_hw);

static void ieee802154_setup_wpan_phy_pib(struct wpan_phy *wpan_phy)
{
	/* TODO warn on empty symbol_duration
	 * Should be done when all drivers sets this value.
	 */

	wpan_phy->lifs_period = IEEE802154_LIFS_PERIOD *
				wpan_phy->symbol_duration;
	wpan_phy->sifs_period = IEEE802154_SIFS_PERIOD *
				wpan_phy->symbol_duration;
}

int ieee802154_register_hw(struct ieee802154_hw *hw)
{
    struct ieee802154_local *local = hw_to_local(hw); // 将ieee802154_hw结构体转换为ieee802154_local结构体
    struct net_device *dev;
    int rc = -ENOSYS; // 初始化返回码为-ENOSYS，表示函数未实现

    local->workqueue =
        create_singlethread_workqueue(wpan_phy_name(local->phy)); // 创建一个单线程工作队列
    if (!local->workqueue) {
        rc = -ENOMEM; // 如果创建工作队列失败，设置返回码为-ENOMEM，表示内存不足
        goto out;
    }

    hrtimer_init(&local->ifs_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL); // 初始化高分辨率定时器
    local->ifs_timer.function = ieee802154_xmit_ifs_timer; // 设置定时器的回调函数

    wpan_phy_set_dev(local->phy, local->hw.parent); // 设置物理层设备

    ieee802154_setup_wpan_phy_pib(local->phy); // 设置物理层协议信息块

    if (!(hw->flags & IEEE802154_HW_CSMA_PARAMS)) { // 如果硬件不支持CSMA参数
        local->phy->supported.min_csma_backoffs = 4;
        local->phy->supported.max_csma_backoffs = 4;
        local->phy->supported.min_maxbe = 5;
        local->phy->supported.max_maxbe = 5;
        local->phy->supported.min_minbe = 3;
        local->phy->supported.max_minbe = 3;
    }

    if (!(hw->flags & IEEE802154_HW_FRAME_RETRIES)) { // 如果硬件不支持帧重传
        local->phy->supported.min_frame_retries = 3;
        local->phy->supported.max_frame_retries = 3;
    }

    if (hw->flags & IEEE802154_HW_PROMISCUOUS) // 如果硬件支持混杂模式
        local->phy->supported.iftypes |= BIT(NL802154_IFTYPE_MONITOR);

    rc = wpan_phy_register(local->phy); // 注册物理层
    if (rc < 0)
        goto out_wq; // 如果注册失败，跳转到清理工作队列的代码

    rtnl_lock(); // 锁定路由表
    
    // 添加一个IEEE802.15.4网络接口
    dev = ieee802154_if_add(local, "wpan%d", NET_NAME_ENUM,
                NL802154_IFTYPE_NODE, //node说明是普通模式，非监控模式。
                cpu_to_le64(0x0000000000000000ULL)); 
    if (IS_ERR(dev)) {
        rtnl_unlock(); // 解锁路由表
        rc = PTR_ERR(dev); // 获取错误码
        goto out_phy; // 跳转到注销物理层的代码
    }

    rtnl_unlock(); // 解锁路由表

    return 0; // 成功返回0

out_phy:
    wpan_phy_unregister(local->phy); // 注销物理层
out_wq:
    destroy_workqueue(local->workqueue); // 销毁工作队列
out:
    return rc; // 返回错误码
}
EXPORT_SYMBOL(ieee802154_register_hw); // 导出ieee802154_register_hw符号，使其可以被其他模块使用

void ieee802154_unregister_hw(struct ieee802154_hw *hw)
{
	struct ieee802154_local *local = hw_to_local(hw);

	tasklet_kill(&local->tasklet);
	flush_workqueue(local->workqueue);

	rtnl_lock();

	ieee802154_remove_interfaces(local);

	rtnl_unlock();

	destroy_workqueue(local->workqueue);
	wpan_phy_unregister(local->phy);
}
EXPORT_SYMBOL(ieee802154_unregister_hw);

static int __init ieee802154_init(void)
{
	return ieee802154_iface_init();
}

static void __exit ieee802154_exit(void)
{
	ieee802154_iface_exit();

	rcu_barrier();
}

subsys_initcall(ieee802154_init);
module_exit(ieee802154_exit);

MODULE_DESCRIPTION("IEEE 802.15.4 subsystem");
MODULE_LICENSE("GPL v2");
