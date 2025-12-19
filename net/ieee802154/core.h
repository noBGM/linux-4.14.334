/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __IEEE802154_CORE_H
#define __IEEE802154_CORE_H

#include <net/cfg802154.h>


/**
 * @brief 这个结构体 cfg802154_registered_device 定义了一个注册到
 * IEEE 802.15.4配置框架的设备的基本信息和状态。
 * 它包含了设备操作的方法、设备在全局列表中的位置、设备的索引和状态信息、
 * 与设备关联的接口列表以及设备的物理层信息。
 * 此结构体是IEEE 802.15.4无线通信子系统中设备管理的核心数据结构之一。
*/
struct cfg802154_registered_device {
	const struct cfg802154_ops *ops; // 指向操作函数结构体的指针，定义了设备的操作方法
	struct list_head list; // 用于将设备加入到全局设备列表的链表头

	/* wpan_phy index, internal only */
	int wpan_phy_idx; // 设备的内部索引，仅在内部使用

	/* also protected by devlist_mtx */
	int opencount; // 设备打开的次数，通过devlist_mtx保护
	wait_queue_head_t dev_wait; // 设备等待队列头，用于阻塞和唤醒操作

	/* protected by RTNL only */
	int num_running_ifaces; // 正在运行的接口数量，仅通过RTNL（路由消息控制锁）保护

	/* associated wpan interfaces, protected by rtnl or RCU */
	struct list_head wpan_dev_list; // 与此设备关联的wpan接口列表，通过RTNL或RCU保护
	int devlist_generation, wpan_dev_id; // 设备列表的版本号和wpan设备的ID

	/* must be last because of the way we do wpan_phy_priv(),
	 * and it should at least be aligned to NETDEV_ALIGN
	 */
	struct wpan_phy wpan_phy __aligned(NETDEV_ALIGN); // 设备的物理层结构体，必须是最后一个字段，确保按NETDEV_ALIGN对齐
};

static inline struct cfg802154_registered_device *
wpan_phy_to_rdev(struct wpan_phy *wpan_phy)
{
	BUG_ON(!wpan_phy);
	return container_of(wpan_phy, struct cfg802154_registered_device,
			    wpan_phy);
}

extern struct list_head cfg802154_rdev_list;
extern int cfg802154_rdev_list_generation;

int cfg802154_switch_netns(struct cfg802154_registered_device *rdev,
			   struct net *net);
/* free object */
void cfg802154_dev_free(struct cfg802154_registered_device *rdev);
struct cfg802154_registered_device *
cfg802154_rdev_by_wpan_phy_idx(int wpan_phy_idx);
struct wpan_phy *wpan_phy_idx_to_wpan_phy(int wpan_phy_idx);

#endif /* __IEEE802154_CORE_H */
