/*
 * drivers/base/dma-mapping.c - arch-independent dma-mapping routines
 *
 * Copyright (c) 2006  SUSE Linux Products GmbH
 * Copyright (c) 2006  Tejun Heo <teheo@suse.de>
 *
 * This file is released under the GPLv2.
 */

#include <linux/acpi.h>
#include <linux/dma-mapping.h>
#include <linux/export.h>
#include <linux/gfp.h>
#include <linux/of_device.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>

/*
 * Managed DMA API
 */
struct dma_devres {
	size_t		size;
	void		*vaddr;
	dma_addr_t	dma_handle;
	unsigned long	attrs;
};

static void dmam_release(struct device *dev, void *res)
{
	struct dma_devres *this = res;

	dma_free_attrs(dev, this->size, this->vaddr, this->dma_handle,
			this->attrs);
}

static int dmam_match(struct device *dev, void *res, void *match_data)
{
	struct dma_devres *this = res, *match = match_data;

	if (this->vaddr == match->vaddr) {
		WARN_ON(this->size != match->size ||
			this->dma_handle != match->dma_handle);
		return 1;
	}
	return 0;
}

/**
 * dmam_alloc_coherent - Managed dma_alloc_coherent()
 * @dev: Device to allocate coherent memory for
 * @size: Size of allocation
 * @dma_handle: Out argument for allocated DMA handle
 * @gfp: Allocation flags
 *
 * Managed dma_alloc_coherent().  Memory allocated using this function
 * will be automatically released on driver detach.
 *
 * RETURNS:
 * Pointer to allocated memory on success, NULL on failure.
 */
void *dmam_alloc_coherent(struct device *dev, size_t size,
			   dma_addr_t *dma_handle, gfp_t gfp)
{
	struct dma_devres *dr;
	void *vaddr;

	dr = devres_alloc(dmam_release, sizeof(*dr), gfp);
	if (!dr)
		return NULL;

	vaddr = dma_alloc_coherent(dev, size, dma_handle, gfp);
	if (!vaddr) {
		devres_free(dr);
		return NULL;
	}

	dr->vaddr = vaddr;
	dr->dma_handle = *dma_handle;
	dr->size = size;

	devres_add(dev, dr);

	return vaddr;
}
EXPORT_SYMBOL(dmam_alloc_coherent);

/**
 * dmam_free_coherent - Managed dma_free_coherent()
 * @dev: Device to free coherent memory for
 * @size: Size of allocation
 * @vaddr: Virtual address of the memory to free
 * @dma_handle: DMA handle of the memory to free
 *
 * Managed dma_free_coherent().
 */
void dmam_free_coherent(struct device *dev, size_t size, void *vaddr,
			dma_addr_t dma_handle)
{
	struct dma_devres match_data = { size, vaddr, dma_handle };

	dma_free_coherent(dev, size, vaddr, dma_handle);
	WARN_ON(devres_destroy(dev, dmam_release, dmam_match, &match_data));
}
EXPORT_SYMBOL(dmam_free_coherent);

/**
 * dmam_alloc_attrs - Managed dma_alloc_attrs()
 * @dev: Device to allocate non_coherent memory for
 * @size: Size of allocation
 * @dma_handle: Out argument for allocated DMA handle
 * @gfp: Allocation flags
 * @attrs: Flags in the DMA_ATTR_* namespace.
 *
 * Managed dma_alloc_attrs().  Memory allocated using this function will be
 * automatically released on driver detach.
 *
 * RETURNS:
 * Pointer to allocated memory on success, NULL on failure.
 */
void *dmam_alloc_attrs(struct device *dev, size_t size, dma_addr_t *dma_handle,
		gfp_t gfp, unsigned long attrs)
{
	struct dma_devres *dr;
	void *vaddr;

	dr = devres_alloc(dmam_release, sizeof(*dr), gfp);
	if (!dr)
		return NULL;

	vaddr = dma_alloc_attrs(dev, size, dma_handle, gfp, attrs);
	if (!vaddr) {
		devres_free(dr);
		return NULL;
	}

	dr->vaddr = vaddr;
	dr->dma_handle = *dma_handle;
	dr->size = size;
	dr->attrs = attrs;

	devres_add(dev, dr);

	return vaddr;
}
EXPORT_SYMBOL(dmam_alloc_attrs);

#ifdef CONFIG_HAVE_GENERIC_DMA_COHERENT

static void dmam_coherent_decl_release(struct device *dev, void *res)
{
	dma_release_declared_memory(dev);
}

/**
 * dmam_declare_coherent_memory - Managed dma_declare_coherent_memory()
 * @dev: Device to declare coherent memory for
 * @phys_addr: Physical address of coherent memory to be declared
 * @device_addr: Device address of coherent memory to be declared
 * @size: Size of coherent memory to be declared
 * @flags: Flags
 *
 * Managed dma_declare_coherent_memory().
 *
 * RETURNS:
 * 0 on success, -errno on failure.
 */
int dmam_declare_coherent_memory(struct device *dev, phys_addr_t phys_addr,
				 dma_addr_t device_addr, size_t size, int flags)
{
	void *res;
	int rc;

	res = devres_alloc(dmam_coherent_decl_release, 0, GFP_KERNEL);
	if (!res)
		return -ENOMEM;

	rc = dma_declare_coherent_memory(dev, phys_addr, device_addr, size,
					 flags);
	if (!rc)
		devres_add(dev, res);
	else
		devres_free(res);

	return rc;
}
EXPORT_SYMBOL(dmam_declare_coherent_memory);

/**
 * dmam_release_declared_memory - Managed dma_release_declared_memory().
 * @dev: Device to release declared coherent memory for
 *
 * Managed dmam_release_declared_memory().
 */
void dmam_release_declared_memory(struct device *dev)
{
	WARN_ON(devres_destroy(dev, dmam_coherent_decl_release, NULL, NULL));
}
EXPORT_SYMBOL(dmam_release_declared_memory);

#endif

/*
 * Create scatter-list for the already allocated DMA buffer.
 */
int dma_common_get_sgtable(struct device *dev, struct sg_table *sgt,
		 void *cpu_addr, dma_addr_t handle, size_t size)
{
	struct page *page = virt_to_page(cpu_addr);
	int ret;

	ret = sg_alloc_table(sgt, 1, GFP_KERNEL);
	if (unlikely(ret))
		return ret;

	sg_set_page(sgt->sgl, page, PAGE_ALIGN(size), 0);
	return 0;
}
EXPORT_SYMBOL(dma_common_get_sgtable);

/*
 * Create userspace mapping for the DMA-coherent memory.
 */
/**
 * dma_common_mmap - 为DMA一致性内存创建用户空间映射
 * @dev: 与此DMA内存关联的设备结构体指针。
 * @vma: 指向用户进程的虚拟内存区域(VMA)的指针，这是映射的目标。
 * @cpu_addr: 内核CPU可访问的DMA一致性缓冲区的起始虚拟地址。
 * @dma_addr: 设备硬件使用的DMA缓冲区的总线地址 (在此函数中未直接使用，但为API标准部分)。
 * @size: 已分配的DMA一致性缓冲区的总大小（字节）。
 *
 * 这个函数是一个通用的mmap实现，用于将内核中分配的DMA一致性内存
 * 映射到用户空间，从而实现零拷贝。它处理了地址计算、边界检查和
 * 最终的页表建立。
 */
int dma_common_mmap(struct device *dev, struct vm_area_struct *vma,
		    void *cpu_addr, dma_addr_t dma_addr, size_t size)
{
	/* 默认返回错误-ENXIO，表示"无此设备或地址"。如果后续操作不成功，则返回此值。 */
	int ret = -ENXIO;

/*
 * 这是一个编译时宏。如果目标体系结构定义了自己专属的、更优化的
 * dma mmap实现，则可以定义CONFIG_ARCH_NO_COHERENT_DMA_MMAP来禁用
 * 这个通用的实现。
 */
#ifndef CONFIG_ARCH_NO_COHERENT_DMA_MMAP
	/* 计算用户空间请求映射的页数。vma_pages是(vma->vm_end - vma->vm_start) >> PAGE_SHIFT。 */
	unsigned long user_count = vma_pages(vma);
	/* 计算整个DMA缓冲区占用的总页数。PAGE_ALIGN确保size向上对齐到页边界。 */
	unsigned long count = PAGE_ALIGN(size) >> PAGE_SHIFT;
	/*
	 * 获取DMA缓冲区起始地址对应的物理页帧号(PFN)。
	 * 这是建立页表映射的核心信息。
	 * virt_to_page: 内核虚拟地址 -> struct page *
	 * page_to_pfn:  struct page *  -> 物理页帧号
	 */
	unsigned long pfn = page_to_pfn(virt_to_page(cpu_addr));
	/*
	 * 获取用户在mmap调用中指定的文件或设备从起始位置开始的偏移量（以页为单位）。
	 * 例如 mmap(..., offset)，这个offset会通过vma->vm_pgoff传递进来。
	 * 这允许用户只映射大DMA缓冲区中的一部分。
	 */
	unsigned long off = vma->vm_pgoff;

	/*
	 * 关键步骤：设置页表项的保护属性为“非缓存”(non-cached)。
	 * 这确保了CPU和DMA硬件对这块内存的访问具有一致性，
	 * CPU的读写会绕过Cache，直接访问主存，防止读到Cache中的旧数据。
	 */
	vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);

	/*
	 * 尝试从一个特殊的、与设备关联的DMA一致性内存池进行映射。
	 * 这是一种优化路径，如果成功，`dma_mmap_from_dev_coherent`会直接完成映射并返回true。
	 * ret会被该函数在内部修改为0（成功）或错误码。
	 */
	if (dma_mmap_from_dev_coherent(dev, vma, cpu_addr, size, &ret))
		return ret; /* 如果特殊路径处理成功或失败，则直接返回结果 */

	/*
	 * 通用路径的边界检查：
	 * 1. off < count: 确保用户请求的起始偏移量没有超出整个DMA缓冲区的范围。
	 * 2. user_count <= (count - off): 确保用户请求映射的长度，不会超出从偏移量开始的剩余缓冲区范围。
	 */
	if (off < count && user_count <= (count - off)) {
		/*
		 * 最终的魔法：调用remap_pfn_range来建立页表映射。
		 * 它将用户空间的虚拟地址区间 [vma->vm_start, vma->vm_start + (user_count << PAGE_SHIFT))
		 * 映射到物理页帧 [pfn + off, pfn + off + user_count)。
		 */
		ret = remap_pfn_range(vma, vma->vm_start,
				      pfn + off,
				      user_count << PAGE_SHIFT,
				      vma->vm_page_prot);
	}
#endif	/* !CONFIG_ARCH_NO_COHERENT_DMA_MMAP */

	return ret;
}
EXPORT_SYMBOL(dma_common_mmap);

#define CONFIG_MMU 1
#ifdef CONFIG_MMU

//分配的地址区域位于 vmalloc 区域
static struct vm_struct *__dma_common_pages_remap(struct page **pages,
			size_t size, unsigned long vm_flags, pgprot_t prot,
			const void *caller)
{
	struct vm_struct *area;

	//从 vmalloc 区域获取一段连续的虚拟地址范围。
	area = get_vm_area_caller(size, vm_flags, caller);
	if (!area)
		return NULL;
		
	//通过 map_vm_area 将物理页（pages）映射到该虚拟地址范围。
	if (map_vm_area(area, prot, pages)) {
		vunmap(area->addr);
		return NULL;
	}

	return area;
}

/*
 * remaps an array of PAGE_SIZE pages into another vm_area
 * Cannot be used in non-sleeping contexts
 */
void *dma_common_pages_remap(struct page **pages, size_t size,
			unsigned long vm_flags, pgprot_t prot,
			const void *caller)
{
	struct vm_struct *area;

	area = __dma_common_pages_remap(pages, size, vm_flags, prot, caller);
	if (!area)
		return NULL;

	area->pages = pages;

	return area->addr;
}

/*
 * remaps an allocated contiguous region into another vm_area.
 * Cannot be used in non-sleeping contexts
 */
/*
我们来详细分析一下。
相同点：返回连续的虚拟地址
dma_common_contiguous_remap 和 vmalloc 一样，最终都会返回一个在虚拟地址空间上连续的内存块。

它们都使用了相同的底层技术：
在内核的虚拟地址空间中找到一块连续的、未被使用的区域。
通过修改内核页表，将一页一页的物理内存映射到这块连续的虚拟地址上。
最终，从CPU的角度看，它可以通过一个连续的指针（如 area->addr）来访问这块内存，
但这些虚拟地址背后对应的物理页帧（Physical Page Frame）在物理内存中可能是“东一榔头西一棒槌”，完全不相邻。
__dma_common_pages_remap 这个内部函数就是执行这个映射的核心工作，它的行为模式和 vmalloc 非常相似。

关键区别：操作的对象不同
这是两者最本质的区别：
vmalloc 的任务是：从无到有地分配并映射内存。它会自己去向伙伴系统（Buddy System）申请一个个物理上不连续的页面，
然后再把它们映射成虚拟连续的。它是一个创造者。
dma_common_contiguous_remap 的任务是：重映射（remap）一块已经存在的、物理上连续的内存。它不负责分配物理内存，
它只是为一个已经存在的物理内存块创建一个新的虚拟映射。它是一个“地图绘制者”或“搬运工”。

*/
void *dma_common_contiguous_remap(struct page *page, size_t size,
			unsigned long vm_flags,
			pgprot_t prot, const void *caller)
{
	int i;
	struct page **pages;
	struct vm_struct *area;

	pages = kmalloc(sizeof(struct page *) << get_order(size), GFP_KERNEL);
	if (!pages)
		return NULL;

	for (i = 0; i < (size >> PAGE_SHIFT); i++)
		pages[i] = nth_page(page, i);

	area = __dma_common_pages_remap(pages, size, vm_flags, prot, caller);

	kfree(pages);

	if (!area)
		return NULL;
	return area->addr;
}

/*
 * unmaps a range previously mapped by dma_common_*_remap
 */
void dma_common_free_remap(void *cpu_addr, size_t size, unsigned long vm_flags)
{
	struct vm_struct *area = find_vm_area(cpu_addr);

	if (!area || (area->flags & vm_flags) != vm_flags) {
		WARN(1, "trying to free invalid coherent area: %p\n", cpu_addr);
		return;
	}

	unmap_kernel_range((unsigned long)cpu_addr, PAGE_ALIGN(size));
	vunmap(cpu_addr);
}
#endif

/*
 * Common configuration to enable DMA API use for a device
 */
#include <linux/pci.h>

int dma_configure(struct device *dev)
{
	struct device *bridge = NULL, *dma_dev = dev;
	enum dev_dma_attr attr;
	int ret = 0;

	if (dev_is_pci(dev)) {
		bridge = pci_get_host_bridge_device(to_pci_dev(dev));
		dma_dev = bridge;
		if (IS_ENABLED(CONFIG_OF) && dma_dev->parent &&
		    dma_dev->parent->of_node)
			dma_dev = dma_dev->parent;
	}

	if (dma_dev->of_node) {
		ret = of_dma_configure(dev, dma_dev->of_node);
	} else if (has_acpi_companion(dma_dev)) {
		attr = acpi_get_dma_attr(to_acpi_device_node(dma_dev->fwnode));
		if (attr != DEV_DMA_NOT_SUPPORTED)
			ret = acpi_dma_configure(dev, attr);
	}

	if (bridge)
		pci_put_host_bridge_device(bridge);

	return ret;
}

void dma_deconfigure(struct device *dev)
{
	of_dma_deconfigure(dev);
	acpi_dma_deconfigure(dev);
}
