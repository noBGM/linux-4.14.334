/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_ARM_JUMP_LABEL_H
#define _ASM_ARM_JUMP_LABEL_H

#ifndef __ASSEMBLY__

#include <linux/types.h>
#include <asm/unified.h>

#define JUMP_LABEL_NOP_SIZE 4

static __always_inline bool arch_static_branch(struct static_key *key, bool branch)
{
    // 内联汇编开始，使用asm volatile goto语法
    asm_volatile_goto("1:\n\t"  // 定义一个标签1
         WASM(nop) "\n\t"       // WASM(nop)是一个宏，展开为nop指令，即“无操作”
         ".pushsection __jump_table,  \"aw\"\n\t"  // .pushsection是通知编译器，以下的内容写入到段“__jump_table”，属性为aw（可分配、可写）
         ".word 1b, %l[l_yes], %c0\n\t"  // 存储三个值：标签1的地址、标签l_yes的地址和静态键struct static_key *key的地址
         ".popsection\n\t"  // 恢复之前的段
         : :  "i" (&((char *)key)[branch]) :  : l_yes);  // 输出部分为空，输入部分为静态键地址，无副作用声明，跳转标签为l_yes

    return false;  // 默认返回false
l_yes:
    return true;  // 如果跳转到l_yes标签，则返回true
}

static __always_inline bool arch_static_branch_jump(struct static_key *key, bool branch)
{
	asm_volatile_goto("1:\n\t"
		 WASM(b) " %l[l_yes]\n\t"
		 ".pushsection __jump_table,  \"aw\"\n\t"
		 ".word 1b, %l[l_yes], %c0\n\t"
		 ".popsection\n\t"
		 : :  "i" (&((char *)key)[branch]) :  : l_yes);

	return false;
l_yes:
	return true;
}

typedef u32 jump_label_t;

struct jump_entry {
	jump_label_t code;
	jump_label_t target;
	jump_label_t key;
};

#endif  /* __ASSEMBLY__ */
#endif
