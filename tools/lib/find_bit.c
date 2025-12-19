/* bit search implementation
 *
 * Copied from lib/find_bit.c to tools/lib/find_bit.c
 *
 * Copyright (C) 2004 Red Hat, Inc. All Rights Reserved.
 * Written by David Howells (dhowells@redhat.com)
 *
 * Copyright (C) 2008 IBM Corporation
 * 'find_last_bit' is written by Rusty Russell <rusty@rustcorp.com.au>
 * (Inspired by David Howell's find_next_bit implementation)
 *
 * Rewritten by Yury Norov <yury.norov@gmail.com> to decrease
 * size and improve performance, 2015.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version
 * 2 of the License, or (at your option) any later version.
 */

#include <linux/bitops.h>
#include <linux/bitmap.h>
#include <linux/kernel.h>

#if !defined(find_next_bit)

/*
 * This is a common helper function for find_next_bit and
 * find_next_zero_bit.  The difference is the "invert" argument, which
 * is XORed with each fetched word before searching it for one bits.
 */
/*
 * 在位图中查找下一个置位（或清零）的位
 * @addr: 位图数组
 * @nbits: 位图总位数
 * @start: 开始查找的位置
 * @invert: 反转标志（0查找1，1查找0）
 * 返回值: 找到的位置，如果未找到返回 nbits
 */
static unsigned long _find_next_bit(const unsigned long *addr,
        unsigned long nbits, unsigned long start, unsigned long invert)
{
    unsigned long tmp;

    // 检查起始位置是否超出范围
    if (unlikely(start >= nbits))
        return nbits;

    // 获取包含起始位的字，并根据 invert 进行异或操作
    // 如果 invert=0，查找1；如果 invert=1，查找0
    tmp = addr[start / BITS_PER_LONG] ^ invert;

    /* 处理第一个字 */
    // 将起始位之前的位清零，只考虑从 start 开始的位
    tmp &= BITMAP_FIRST_WORD_MASK(start);
    // 将 start 向下对齐到字边界
    start = round_down(start, BITS_PER_LONG);

    // 如果当前字中没有要找的位，继续查找下一个字
    while (!tmp) {
        // 移动到下一个字
        start += BITS_PER_LONG;
        // 检查是否超出范围
        if (start >= nbits)
            return nbits;

        // 获取下一个字并进行异或操作
        tmp = addr[start / BITS_PER_LONG] ^ invert;
    }

    // 找到了包含目标位的字
    // __ffs 返回最低位1的位置
    // 返回找到的位置和总位数中的较小值
    return min(start + __ffs(tmp), nbits);
}
#endif

#ifndef find_next_bit
/*
 * Find the next set bit in a memory region.
 */
unsigned long find_next_bit(const unsigned long *addr, unsigned long size,
			    unsigned long offset)
{
	return _find_next_bit(addr, size, offset, 0UL);
}
#endif

#ifndef find_first_bit
/*
 * Find the first set bit in a memory region.
 */
unsigned long find_first_bit(const unsigned long *addr, unsigned long size)
{
	unsigned long idx;

	for (idx = 0; idx * BITS_PER_LONG < size; idx++) {
		if (addr[idx])
			return min(idx * BITS_PER_LONG + __ffs(addr[idx]), size);
	}

	return size;
}
#endif

#ifndef find_first_zero_bit
/*
 * Find the first cleared bit in a memory region.
 */
unsigned long find_first_zero_bit(const unsigned long *addr, unsigned long size)
{
	unsigned long idx;

	for (idx = 0; idx * BITS_PER_LONG < size; idx++) {
		if (addr[idx] != ~0UL)
			return min(idx * BITS_PER_LONG + ffz(addr[idx]), size);
	}

	return size;
}
#endif

#ifndef find_next_zero_bit
unsigned long find_next_zero_bit(const unsigned long *addr, unsigned long size,
				 unsigned long offset)
{
	return _find_next_bit(addr, size, offset, ~0UL);
}
#endif
