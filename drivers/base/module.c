/*
 * module.c - module sysfs fun for drivers
 *
 * This file is released under the GPLv2
 *
 */
#include <linux/device.h>
#include <linux/module.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "base.h"

static char *make_driver_name(struct device_driver *drv)
{
	char *driver_name;

	driver_name = kasprintf(GFP_KERNEL, "%s:%s", drv->bus->name, drv->name);
	if (!driver_name)
		return NULL;

	return driver_name;
}

static void module_create_drivers_dir(struct module_kobject *mk)
{
	static DEFINE_MUTEX(drivers_dir_mutex);

	mutex_lock(&drivers_dir_mutex);
	if (mk && !mk->drivers_dir)
		mk->drivers_dir = kobject_create_and_add("drivers", &mk->kobj);
	mutex_unlock(&drivers_dir_mutex);
}

void module_add_driver(struct module *mod, struct device_driver *drv)
{
    char *driver_name;
    int no_warn;
    struct module_kobject *mk = NULL;

    if (!drv) // 如果没有提供驱动对象，直接返回
        return;

    if (mod) // 如果提供了模块对象
        mk = &mod->mkobj; // 获取模块的kobject
    else if (drv->mod_name) { // 如果驱动有模块名
        struct kobject *mkobj;

        /* 在/sys/modules中查找内建模块条目 */
        mkobj = kset_find_obj(module_kset, drv->mod_name); // 查找模块kobject
        if (mkobj) { // 如果找到了
            mk = container_of(mkobj, struct module_kobject, kobj); // 获取模块kobject
            /* 记住我们的模块结构 */
            drv->p->mkobj = mk; // 设置驱动的模块kobject
            /* kset_find_obj取得了一个引用 */
            kobject_put(mkobj); // 减少引用计数
        }
    }

    if (!mk) // 如果没有模块kobject，直接返回
        return;

    /* 不检查返回代码；这些调用是幂等的，即多次调用的结果都是相同 */
    no_warn = sysfs_create_link(&drv->p->kobj, &mk->kobj, "module"); // 在sysfs中创建从驱动到模块的链接
    driver_name = make_driver_name(drv); // 生成驱动的名称
    if (driver_name) { // 如果成功生成了驱动名称
        module_create_drivers_dir(mk); // 创建驱动目录，生成/sys/module/drivers
        no_warn = sysfs_create_link(mk->drivers_dir, &drv->p->kobj,
                        driver_name); // 在sysfs中创建从模块到驱动的链接
						//具体而言，在/sys/moudle/$(mk->drivers_dir)/drivers下创建一个名为driver_name的符号连接，指向驱动在/sysfs/bus/driver/xxx的条目。
        kfree(driver_name); // 释放驱动名称内存
    }
}

void module_remove_driver(struct device_driver *drv)
{
	struct module_kobject *mk = NULL;
	char *driver_name;

	if (!drv)
		return;

	sysfs_remove_link(&drv->p->kobj, "module");

	if (drv->owner)
		mk = &drv->owner->mkobj;
	else if (drv->p->mkobj)
		mk = drv->p->mkobj;
	if (mk && mk->drivers_dir) {
		driver_name = make_driver_name(drv);
		if (driver_name) {
			sysfs_remove_link(mk->drivers_dir, driver_name);
			kfree(driver_name);
		}
	}
}
