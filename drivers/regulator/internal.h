/*
 * internal.h  --  Voltage/Current Regulator framework internal code
 *
 * Copyright 2007, 2008 Wolfson Microelectronics PLC.
 * Copyright 2008 SlimLogic Ltd.
 *
 * Author: Liam Girdwood <lrg@slimlogic.co.uk>
 *
 *  This program is free software; you can redistribute  it and/or modify it
 *  under  the terms of  the GNU General  Public License as published by the
 *  Free Software Foundation;  either version 2 of the  License, or (at your
 *  option) any later version.
 *
 */

#ifndef __REGULATOR_INTERNAL_H
#define __REGULATOR_INTERNAL_H

/*
 * struct regulator
 *
 * One for each consumer device.
 */
struct regulator {
    struct device *dev;      // 关联的设备
    struct list_head list;   // 链表节点
    
    // 配置标志
    unsigned int always_on:1;  // 是否常开
    unsigned int bypass:1;     // 是否旁路模式
    
    // 电流电压参数
    int uA_load;    // 负载电流（微安）
    int min_uV;     // 最小电压（微伏）
    int max_uV;     // 最大电压（微伏）
    
    const char *supply_name;  // 供电名称
    
    // 设备属性和调试
    struct device_attribute dev_attr;  // sysfs属性
    struct regulator_dev *rdev;        // 实际的regulator设备
    struct dentry *debugfs;            // debugfs节点
};

#ifdef CONFIG_OF
struct regulator_init_data *regulator_of_get_init_data(struct device *dev,
			         const struct regulator_desc *desc,
				 struct regulator_config *config,
				 struct device_node **node);
#else
static inline struct regulator_init_data *
regulator_of_get_init_data(struct device *dev,
			   const struct regulator_desc *desc,
			   struct regulator_config *config,
			   struct device_node **node)
{
	return NULL;
}
#endif

enum regulator_get_type {
	NORMAL_GET,
	EXCLUSIVE_GET,
	OPTIONAL_GET,
	MAX_GET_TYPE
};

struct regulator *_regulator_get(struct device *dev, const char *id,
				 enum regulator_get_type get_type);

#endif
