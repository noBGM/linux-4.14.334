/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_CDEV_H
#define _LINUX_CDEV_H

#include <linux/kobject.h>
#include <linux/kdev_t.h>
#include <linux/list.h>
#include <linux/device.h>

struct file_operations;
struct inode;
struct module;


/**
在 Linux 内核中，`struct cdev` 是一个核心结构，用于表示一个字符设备。这个结构体包含了管理字符设备所需的所有基本信息。下面是每个字段的作用说明：

@kobj:
- **：`kobj` 是内核对象（kobject）的一个实例，用于将字符设备嵌入到内核的设备模型中。
`kobject` 提供了一个标准化的方式来管理设备的属性和引用计数。
通过 `kobj`，字符设备可以与 sysfs 文件系统集成，允许用户空间访问设备的元数据。
@owner:
- **`struct module *owner;`**：`owner` 指向一个模块结构体的指针，
表示拥有这个字符设备的内核模块。这个字段用于防止在字符设备仍在使用时卸载其驱动模块，
增加了模块的引用计数。
@ops:
- **`const struct file_operations *ops;`**：`ops` 指向一个 `file_operations` 结构体，
这个结构体包含了指向设备操作函数的指针，如 `open`、`read`、`write` 和 `ioctl`。这些操作函数定义了用户空间程序如何与设备交互。
@list:
- **`struct list_head list;`**：`list` 是一个链表头，用于将多个 `cdev` 结构体链接在一起。
这允许内核维护和遍历一个字符设备列表。
@dev:
- **`dev_t dev;`**：`dev` 是设备的设备号，包括主设备号和次设备号。
在 Linux 中，设备号是设备的唯一标识，用于区分不同的设备。
@count:
- **`unsigned int count;`**：`count` 表示分配给该设备的连续次设备号的数量。
这允许一个字符设备结构体管理多个次设备号，这在某些类型的设备（如多端口串行卡）中非常有用。

总的来说，`struct cdev` 结构体是 Linux 内核中表示字符设备的关键数据结构，它包含了管理和操作字符设备所需的所有信息。
*/
struct cdev {
	struct kobject kobj; //这玩意可以看作是基类，然后cdev本质上是kobj的派生类，多了下面几个字段。
	struct module *owner;
	const struct file_operations *ops;
	struct list_head list;
	dev_t dev;
	unsigned int count;
} __randomize_layout;

void cdev_init(struct cdev *, const struct file_operations *);

struct cdev *cdev_alloc(void);

void cdev_put(struct cdev *p);

int cdev_add(struct cdev *, dev_t, unsigned);

void cdev_set_parent(struct cdev *p, struct kobject *kobj);
int cdev_device_add(struct cdev *cdev, struct device *dev);
void cdev_device_del(struct cdev *cdev, struct device *dev);

void cdev_del(struct cdev *);

void cd_forget(struct inode *);

#endif
