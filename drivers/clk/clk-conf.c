/*
 * Copyright (C) 2014 Samsung Electronics Co., Ltd.
 * Sylwester Nawrocki <s.nawrocki@samsung.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/clk/clk-conf.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/printk.h>


/**
 * @brief 该函数是为设备节点设置父时钟。子时钟的属性（如频率）通常会随着父时钟的改变而改变。
 * 
 * 它首先计算设备节点在设备树中指定的父时钟数量，
 * 然后遍历这些父时钟。对于每个父时钟，它尝试从设备树的phandle中获取父时钟对象，
 * 并为当前节点设置这个父时钟。如果在任何步骤中遇到错误，如无法解析phandle或获取时钟对象失败，
 * 函数会立即停止处理并返回错误码。如果成功设置了所有父时钟，函数最终返回0，表示成功。
 * 
 * 这个过程确保了设备树中指定的时钟层级关系被正确地应用到系统中，允许设备按照预期的配置运行。
 * 这对于系统中时钟管理的正确性至关重要，特别是在复杂的硬件系统中，正确的时钟配置对于设备的稳定运行和性能优化是必不可少的。
*/
static int __set_clk_parents(struct device_node *node, bool clk_supplier)
{
    struct of_phandle_args clkspec; // 定义设备树句柄参数结构体
    int index, rc, num_parents; // 定义索引，返回码，父时钟数量
    struct clk *clk, *pclk; // 定义当前时钟和父时钟指针

    // 计算"assigned-clock-parents"属性中父时钟的数量
    num_parents = of_count_phandle_with_args(node, "assigned-clock-parents",
                         "#clock-cells");
    if (num_parents == -EINVAL) // 如果返回值是无效参数
        pr_err("clk: invalid value of clock-parents property at %pOF\n",
               node); // 打印错误信息

    for (index = 0; index < num_parents; index++) { // 遍历所有父时钟
        rc = of_parse_phandle_with_args(node, "assigned-clock-parents",
                    "#clock-cells", index, &clkspec); // 解析父时钟的phandle
        if (rc < 0) { // 如果解析失败
            if (rc == -ENOENT) // 如果是因为phandle为空
                continue; // 跳过当前循环
            else
                return rc; // 返回错误码
        }
        if (clkspec.np == node && !clk_supplier) { // 如果phandle指向自己且不是时钟供应者
            of_node_put(clkspec.np); // 释放节点引用
            return 0; // 返回成功
        }
        pclk = of_clk_get_from_provider(&clkspec); // 从提供者获取父时钟
        of_node_put(clkspec.np); // 释放节点引用
        if (IS_ERR(pclk)) { // 如果获取父时钟失败
            if (PTR_ERR(pclk) != -EPROBE_DEFER) // 如果错误不是因为设备未就绪
                pr_warn("clk: couldn't get parent clock %d for %pOF\n",
                    index, node); // 打印警告信息
            return PTR_ERR(pclk); // 返回错误码
        }

        rc = of_parse_phandle_with_args(node, "assigned-clocks",
                    "#clock-cells", index, &clkspec); // 解析当前时钟的phandle
        if (rc < 0) // 如果解析失败
            goto err; // 跳转到错误处理
        if (clkspec.np == node && !clk_supplier) { // 如果phandle指向自己且不是时钟供应者
            of_node_put(clkspec.np); // 释放节点引用
            rc = 0; // 设置返回码为成功
            goto err; // 跳转到错误处理
        }
        clk = of_clk_get_from_provider(&clkspec); // 从提供者获取当前时钟
        of_node_put(clkspec.np); // 释放节点引用
        if (IS_ERR(clk)) { // 如果获取当前时钟失败
            if (PTR_ERR(clk) != -EPROBE_DEFER) // 如果错误不是因为设备未就绪
                pr_warn("clk: couldn't get assigned clock %d for %pOF\n",
                    index, node); // 打印警告信息
            rc = PTR_ERR(clk); // 设置返回码为错误码
            goto err; // 跳转到错误处理
        }

        rc = clk_set_parent(clk, pclk); // 设置当前时钟的父时钟
        if (rc < 0) // 如果设置失败
            pr_err("clk: failed to reparent %s to %s: %d\n",
                   __clk_get_name(clk), __clk_get_name(pclk), rc); // 打印错误信息
        clk_put(clk); // 释放当前时钟的引用
        clk_put(pclk); // 释放父时钟的引用
    }
    return 0; // 返回成功
err:
    clk_put(pclk); // 释放父时钟的引用
    return rc; // 返回错误码
}

static int __set_clk_rates(struct device_node *node, bool clk_supplier)
{
	struct of_phandle_args clkspec;
	struct property	*prop;
	const __be32 *cur;
	int rc, index = 0;
	struct clk *clk;
	u32 rate;

	of_property_for_each_u32(node, "assigned-clock-rates", prop, cur, rate) {
		if (rate) {
			rc = of_parse_phandle_with_args(node, "assigned-clocks",
					"#clock-cells",	index, &clkspec);
			if (rc < 0) {
				/* skip empty (null) phandles */
				if (rc == -ENOENT)
					continue;
				else
					return rc;
			}
			if (clkspec.np == node && !clk_supplier) {
				of_node_put(clkspec.np);
				return 0;
			}

			clk = of_clk_get_from_provider(&clkspec);
			of_node_put(clkspec.np);
			if (IS_ERR(clk)) {
				if (PTR_ERR(clk) != -EPROBE_DEFER)
					pr_warn("clk: couldn't get clock %d for %pOF\n",
						index, node);
				return PTR_ERR(clk);
			}

			rc = clk_set_rate(clk, rate);
			if (rc < 0)
				pr_err("clk: couldn't set %s clk rate to %u (%d), current rate: %lu\n",
				       __clk_get_name(clk), rate, rc,
				       clk_get_rate(clk));
			clk_put(clk);
		}
		index++;
	}
	return 0;
}

/**
 * of_clk_set_defaults() - parse and set assigned clocks configuration
 * @node: device node to apply clock settings for
 * @clk_supplier: true if clocks supplied by @node should also be considered
 *
 * This function parses 'assigned-{clocks/clock-parents/clock-rates}' properties
 * and sets any specified clock parents and rates. The @clk_supplier argument
 * should be set to true if @node may be also a clock supplier of any clock
 * listed in its 'assigned-clocks' or 'assigned-clock-parents' properties.
 * If @clk_supplier is false the function exits returning 0 as soon as it
 * determines the @node is also a supplier of any of the clocks.
 */
int of_clk_set_defaults(struct device_node *node, bool clk_supplier)
{
	int rc;

	if (!node)
		return 0;

	rc = __set_clk_parents(node, clk_supplier);
	if (rc < 0)
		return rc;

	return __set_clk_rates(node, clk_supplier);
}
EXPORT_SYMBOL_GPL(of_clk_set_defaults);
