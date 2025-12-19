/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_NUMA_H
#define _LINUX_NUMA_H

/*
1. NODES_SHIFT是一个位移值
   - 用于定义最大节点数
   - 最大节点数 = 2^NODES_SHIFT
   - 如NODES_SHIFT=6,则最大64个节点

2. 配置选项
   - 可以在内核配置中设置
   - 如果未配置则默认为0
   - 0表示单节点系统(UMA)

3. 实际应用
   - 小型系统可能只有1-2个节点
   - 大型服务器可能有多个节点
   - 需要根据硬件配置选择
典型定义：
config NODES_SHIFT
    int "Maximum NUMA Nodes (as a power of 2)"
    range 1 10
    depends on NUMA
    default "6" if X86
    default "4"
    help
      Specify the maximum number of NUMA Nodes available on the target
      system.  Increases memory reserved to accommodate various tables.

# 这意味着：
# 2^6 = 64 个节点 (x86)
# 2^4 = 16 个节点 (其他架构默认)
*/
#ifdef CONFIG_NODES_SHIFT
#define NODES_SHIFT     CONFIG_NODES_SHIFT
#else
#define NODES_SHIFT     0
#endif

#define MAX_NUMNODES    (1 << NODES_SHIFT)

#define	NUMA_NO_NODE	(-1)

#endif /* _LINUX_NUMA_H */
