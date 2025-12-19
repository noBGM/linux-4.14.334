// SPDX-License-Identifier: GPL-2.0
/*
 * Re-map IO memory to kernel address space so that we can access it.
 * This is needed for high PCI addresses that aren't mapped in the
 * 640k-1MB IO memory area on PC's
 *
 * (C) Copyright 1995 1996 Linus Torvalds
 */
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/io.h>
#include <linux/export.h>
#include <asm/cacheflush.h>
#include <asm/pgtable.h>

#ifdef CONFIG_HAVE_ARCH_HUGE_VMAP
static int __read_mostly ioremap_p4d_capable;
static int __read_mostly ioremap_pud_capable;
static int __read_mostly ioremap_pmd_capable;
static int __read_mostly ioremap_huge_disabled;

static int __init set_nohugeiomap(char *str)
{
	ioremap_huge_disabled = 1;
	return 0;
}
early_param("nohugeiomap", set_nohugeiomap);

void __init ioremap_huge_init(void)
{
	if (!ioremap_huge_disabled) {
		if (arch_ioremap_pud_supported())
			ioremap_pud_capable = 1;
		if (arch_ioremap_pmd_supported())
			ioremap_pmd_capable = 1;
	}
}

static inline int ioremap_p4d_enabled(void)
{
	return ioremap_p4d_capable;
}

static inline int ioremap_pud_enabled(void)
{
	return ioremap_pud_capable;
}

static inline int ioremap_pmd_enabled(void)
{
	return ioremap_pmd_capable;
}

#else	/* !CONFIG_HAVE_ARCH_HUGE_VMAP */
static inline int ioremap_p4d_enabled(void) { return 0; }
static inline int ioremap_pud_enabled(void) { return 0; }
static inline int ioremap_pmd_enabled(void) { return 0; }
#endif	/* CONFIG_HAVE_ARCH_HUGE_VMAP */

static int ioremap_pte_range(pmd_t *pmd, unsigned long addr,
		unsigned long end, phys_addr_t phys_addr, pgprot_t prot)
{
	pte_t *pte;
	u64 pfn;

	pfn = phys_addr >> PAGE_SHIFT;
	pte = pte_alloc_kernel(pmd, addr);
	if (!pte)
		return -ENOMEM;
	do {
		BUG_ON(!pte_none(*pte));
		set_pte_at(&init_mm, addr, pte, pfn_pte(pfn, prot));
		pfn++;
	} while (pte++, addr += PAGE_SIZE, addr != end);
	return 0;
}

static inline int ioremap_pmd_range(pud_t *pud, unsigned long addr,
		unsigned long end, phys_addr_t phys_addr, pgprot_t prot)
{
	pmd_t *pmd;
	unsigned long next;

	phys_addr -= addr;
	pmd = pmd_alloc(&init_mm, pud, addr);
	if (!pmd)
		return -ENOMEM;
	do {
		next = pmd_addr_end(addr, end);

		if (ioremap_pmd_enabled() &&
		    ((next - addr) == PMD_SIZE) &&
		    IS_ALIGNED(phys_addr + addr, PMD_SIZE) &&
		    pmd_free_pte_page(pmd, addr)) {
			if (pmd_set_huge(pmd, phys_addr + addr, prot))
				continue;
		}

		if (ioremap_pte_range(pmd, addr, next, phys_addr + addr, prot))
			return -ENOMEM;
	} while (pmd++, addr = next, addr != end);
	return 0;
}

static inline int ioremap_pud_range(p4d_t *p4d, unsigned long addr,
		unsigned long end, phys_addr_t phys_addr, pgprot_t prot)
{
	pud_t *pud;
	unsigned long next;

	phys_addr -= addr;
	pud = pud_alloc(&init_mm, p4d, addr);
	if (!pud)
		return -ENOMEM;
	do {
		next = pud_addr_end(addr, end);

		if (ioremap_pud_enabled() &&
		    ((next - addr) == PUD_SIZE) &&
		    IS_ALIGNED(phys_addr + addr, PUD_SIZE) &&
		    pud_free_pmd_page(pud, addr)) {
			if (pud_set_huge(pud, phys_addr + addr, prot))
				continue;
		}

		if (ioremap_pmd_range(pud, addr, next, phys_addr + addr, prot))
			return -ENOMEM;
	} while (pud++, addr = next, addr != end);
	return 0;
}

/*
 * 处理P4D(Post-Global Directory)级别的页表映射
 * @pgd: 上级页全局目录项指针
 * @addr: 当前处理的虚拟地址
 * @end: 映射结束地址
 * @phys_addr: 物理地址
 * @prot: 页面保护属性
 * 返回值: 成功返回0，失败返回-ENOMEM
 */
static inline int ioremap_p4d_range(pgd_t *pgd, unsigned long addr,
		unsigned long end, phys_addr_t phys_addr, pgprot_t prot)
{
	p4d_t *p4d;         // P4D表项指针
	unsigned long next;  // 当前P4D项覆盖的地址范围的结束地址

	/*
	 * 计算物理地址偏移
	 * 后续使用时加上虚拟地址就能得到对应的物理地址
	 */
	phys_addr -= addr;

	/*
	 * 为当前虚拟地址分配P4D页表
	 * init_mm是内核的内存描述符
	 */
	p4d = p4d_alloc(&init_mm, pgd, addr);
	if (!p4d)
		return -ENOMEM;

	do {
		/*
		 * 计算当前P4D表项覆盖的地址范围的结束地址
		 * 可能是下一个P4D项的起始地址，或者是映射结束地址
		 */
		next = p4d_addr_end(addr, end);

		/*
		 * 尝试使用大页映射优化（如果支持）
		 * 条件：
		 * 1. 系统支持P4D级别的大页
		 * 2. 映射大小正好是P4D_SIZE
		 * 3. 物理地址按P4D_SIZE对齐
		 */
		if (ioremap_p4d_enabled() &&
		    ((next - addr) == P4D_SIZE) &&
		    IS_ALIGNED(phys_addr + addr, P4D_SIZE)) {
			if (p4d_set_huge(p4d, phys_addr + addr, prot))
				continue;  // 大页映射成功，处理下一个P4D项
		}

		/*
		 * 大页映射失败或不满足条件时
		 * 递归处理下一级PUD(Page Upper Directory)的映射
		 */
		if (ioremap_pud_range(p4d, addr, next, phys_addr + addr, prot))
			return -ENOMEM;

		/*
		 * 处理下一个P4D表项：
		 * p4d++：移动到下一个P4D表项
		 * addr = next：更新当前处理的虚拟地址
		 * addr != end：检查是否处理完所有地址范围
		 */
	} while (p4d++, addr = next, addr != end);

	return 0;
}

/*
 * 为IO设备内存建立页表映射
 * @addr: 映射的起始虚拟地址
 * @end: 映射的结束虚拟地址
 * @phys_addr: 要映射的物理地址
 * @prot: 页面保护属性
 * 返回值: 成功返回0，失败返回错误码
 */
int ioremap_page_range(unsigned long addr,
		       unsigned long end, phys_addr_t phys_addr, pgprot_t prot)
{
	pgd_t *pgd;          // 页全局目录指针
	unsigned long start;  // 保存起始地址用于最后的缓存刷新
	unsigned long next;   // 当前页目录项覆盖的地址范围的结束地址
	int err;

	might_sleep();       // 提醒该函数可能会睡眠
	BUG_ON(addr >= end); // 确保地址范围有效

	start = addr;
	/*
	 * 计算物理地址偏移
	 * 后续使用时加上虚拟地址就能得到对应的物理地址
	 */
	phys_addr -= addr;

	/*
	 * 获取虚拟地址对应的顶级页目录项
	 * pgd_offset_k专门用于内核地址空间
	 */
	pgd = pgd_offset_k(addr);

	do {
		/*
		 * 计算当前页目录项覆盖的地址范围的结束地址
		 * 可能是下一个页目录项的起始地址，或者是映射结束地址
		 */
		next = pgd_addr_end(addr, end);

		/*
		 * 为当前页目录项对应的地址范围建立映射
		 * 会递归处理下一级页表
		 */
		err = ioremap_p4d_range(pgd, addr, next, phys_addr+addr, prot);
		if (err)
			break;

		/*
		 * 处理下一个页目录项：
		 * pgd++：移动到下一个页目录项
		 * addr = next：更新当前处理的虚拟地址
		 * addr != end：检查是否处理完所有地址范围
		 */
	} while (pgd++, addr = next, addr != end);

	/*
	 * 刷新映射地址范围的CPU缓存
	 * 确保映射对CPU立即可见
	 */
	flush_cache_vmap(start, end);

	return err;
}