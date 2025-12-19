/*
 * kernel userspace event delivery
 *
 * Copyright (C) 2004 Red Hat, Inc.  All rights reserved.
 * Copyright (C) 2004 Novell, Inc.  All rights reserved.
 * Copyright (C) 2004 IBM, Inc. All rights reserved.
 *
 * Licensed under the GNU GPL v2.
 *
 * Authors:
 *	Robert Love		<rml@novell.com>
 *	Kay Sievers		<kay.sievers@vrfy.org>
 *	Arjan van de Ven	<arjanv@redhat.com>
 *	Greg Kroah-Hartman	<greg@kroah.com>
 */

#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/kobject.h>
#include <linux/export.h>
#include <linux/kmod.h>
#include <linux/slab.h>
#include <linux/socket.h>
#include <linux/skbuff.h>
#include <linux/netlink.h>
#include <linux/uuid.h>
#include <linux/ctype.h>
#include <net/sock.h>
#include <net/net_namespace.h>


u64 uevent_seqnum;
#ifdef CONFIG_UEVENT_HELPER
char uevent_helper[UEVENT_HELPER_PATH_LEN] = CONFIG_UEVENT_HELPER_PATH;
#endif
#ifdef CONFIG_NET
struct uevent_sock {
	struct list_head list;
	struct sock *sk;
};
static LIST_HEAD(uevent_sock_list);
#endif

/* This lock protects uevent_seqnum and uevent_sock_list */
static DEFINE_MUTEX(uevent_sock_mutex);

/* the strings here must match the enum in include/linux/kobject.h */
static const char *kobject_actions[] = {
	[KOBJ_ADD] =		"add",
	[KOBJ_REMOVE] =		"remove",
	[KOBJ_CHANGE] =		"change",
	[KOBJ_MOVE] =		"move",
	[KOBJ_ONLINE] =		"online",
	[KOBJ_OFFLINE] =	"offline",
	[KOBJ_BIND] =		"bind",
	[KOBJ_UNBIND] =		"unbind",
};

static int kobject_action_type(const char *buf, size_t count,
			       enum kobject_action *type,
			       const char **args)
{
	enum kobject_action action;
	size_t count_first;
	const char *args_start;
	int ret = -EINVAL;

	if (count && (buf[count-1] == '\n' || buf[count-1] == '\0'))
		count--;

	if (!count)
		goto out;

	args_start = strnchr(buf, count, ' ');
	if (args_start) {
		count_first = args_start - buf;
		args_start = args_start + 1;
	} else
		count_first = count;

	for (action = 0; action < ARRAY_SIZE(kobject_actions); action++) {
		if (strncmp(kobject_actions[action], buf, count_first) != 0)
			continue;
		if (kobject_actions[action][count_first] != '\0')
			continue;
		if (args)
			*args = args_start;
		*type = action;
		ret = 0;
		break;
	}
out:
	return ret;
}

static const char *action_arg_word_end(const char *buf, const char *buf_end,
				       char delim)
{
	const char *next = buf;

	while (next <= buf_end && *next != delim)
		if (!isalnum(*next++))
			return NULL;

	if (next == buf)
		return NULL;

	return next;
}

static int kobject_action_args(const char *buf, size_t count,
			       struct kobj_uevent_env **ret_env)
{
	struct kobj_uevent_env *env = NULL;
	const char *next, *buf_end, *key;
	int key_len;
	int r = -EINVAL;

	if (count && (buf[count - 1] == '\n' || buf[count - 1] == '\0'))
		count--;

	if (!count)
		return -EINVAL;

	env = kzalloc(sizeof(*env), GFP_KERNEL);
	if (!env)
		return -ENOMEM;

	/* first arg is UUID */
	if (count < UUID_STRING_LEN || !uuid_is_valid(buf) ||
	    add_uevent_var(env, "SYNTH_UUID=%.*s", UUID_STRING_LEN, buf))
		goto out;

	/*
	 * the rest are custom environment variables in KEY=VALUE
	 * format with ' ' delimiter between each KEY=VALUE pair
	 */
	next = buf + UUID_STRING_LEN;
	buf_end = buf + count - 1;

	while (next <= buf_end) {
		if (*next != ' ')
			goto out;

		/* skip the ' ', key must follow */
		key = ++next;
		if (key > buf_end)
			goto out;

		buf = next;
		next = action_arg_word_end(buf, buf_end, '=');
		if (!next || next > buf_end || *next != '=')
			goto out;
		key_len = next - buf;

		/* skip the '=', value must follow */
		if (++next > buf_end)
			goto out;

		buf = next;
		next = action_arg_word_end(buf, buf_end, ' ');
		if (!next)
			goto out;

		if (add_uevent_var(env, "SYNTH_ARG_%.*s=%.*s",
				   key_len, key, (int) (next - buf), buf))
			goto out;
	}

	r = 0;
out:
	if (r)
		kfree(env);
	else
		*ret_env = env;
	return r;
}

/**
 * kobject_synth_uevent - send synthetic uevent with arguments
 *
 * @kobj: struct kobject for which synthetic uevent is to be generated
 * @buf: buffer containing action type and action args, newline is ignored
 * @count: length of buffer
 *
 * Returns 0 if kobject_synthetic_uevent() is completed with success or the
 * corresponding error when it fails.
 */
int kobject_synth_uevent(struct kobject *kobj, const char *buf, size_t count)
{
	char *no_uuid_envp[] = { "SYNTH_UUID=0", NULL };
	enum kobject_action action;
	const char *action_args;
	struct kobj_uevent_env *env;
	const char *msg = NULL, *devpath;
	int r;

	r = kobject_action_type(buf, count, &action, &action_args);
	if (r) {
		msg = "unknown uevent action string\n";
		goto out;
	}

	if (!action_args) {
		r = kobject_uevent_env(kobj, action, no_uuid_envp);
		goto out;
	}

	r = kobject_action_args(action_args,
				count - (action_args - buf), &env);
	if (r == -EINVAL) {
		msg = "incorrect uevent action arguments\n";
		goto out;
	}

	if (r)
		goto out;

	r = kobject_uevent_env(kobj, action, env->envp);
	kfree(env);
out:
	if (r) {
		devpath = kobject_get_path(kobj, GFP_KERNEL);
		printk(KERN_WARNING "synth uevent: %s: %s",
		       devpath ?: "unknown device",
		       msg ?: "failed to send uevent");
		kfree(devpath);
	}
	return r;
}

#ifdef CONFIG_NET
static int kobj_bcast_filter(struct sock *dsk, struct sk_buff *skb, void *data)
{
	struct kobject *kobj = data, *ksobj;
	const struct kobj_ns_type_operations *ops;

	ops = kobj_ns_ops(kobj);
	if (!ops && kobj->kset) {
		ksobj = &kobj->kset->kobj;
		if (ksobj->parent != NULL)
			ops = kobj_ns_ops(ksobj->parent);
	}

	if (ops && ops->netlink_ns && kobj->ktype->namespace) {
		const void *sock_ns, *ns;
		ns = kobj->ktype->namespace(kobj);
		sock_ns = ops->netlink_ns(dsk);
		return sock_ns != ns;
	}

	return 0;
}
#endif

#ifdef CONFIG_UEVENT_HELPER
static int kobj_usermode_filter(struct kobject *kobj)
{
	const struct kobj_ns_type_operations *ops;

	ops = kobj_ns_ops(kobj);
	if (ops) {
		const void *init_ns, *ns;
		ns = kobj->ktype->namespace(kobj);
		init_ns = ops->initial_ns();
		return ns != init_ns;
	}

	return 0;
}

static int init_uevent_argv(struct kobj_uevent_env *env, const char *subsystem)
{
	int buffer_size = sizeof(env->buf) - env->buflen;
	int len;

	len = strlcpy(&env->buf[env->buflen], subsystem, buffer_size);
	if (len >= buffer_size) {
		pr_warn("init_uevent_argv: buffer size of %d too small, needed %d\n",
			buffer_size, len);
		return -ENOMEM;
	}

	env->argv[0] = uevent_helper;
	env->argv[1] = &env->buf[env->buflen];
	env->argv[2] = NULL;

	env->buflen += len + 1;
	return 0;
}

static void cleanup_uevent_env(struct subprocess_info *info)
{
	kfree(info->data);
}
#endif

static void zap_modalias_env(struct kobj_uevent_env *env)
{
	static const char modalias_prefix[] = "MODALIAS=";
	int i;

	for (i = 0; i < env->envp_idx;) {
		if (strncmp(env->envp[i], modalias_prefix,
			    sizeof(modalias_prefix) - 1)) {
			i++;
			continue;
		}

		if (i != env->envp_idx - 1)
			memmove(&env->envp[i], &env->envp[i + 1],
				sizeof(env->envp[i]) * env->envp_idx - 1);

		env->envp_idx--;
	}
}

/**
 * kobject_uevent_env - send an uevent with environmental data
 *
 * @kobj: struct kobject that the action is happening to
 * @action: action that is happening
 * @envp_ext: pointer to environmental data
 *
 * Returns 0 if kobject_uevent_env() is completed with success or the
 * corresponding error when it fails.
 */
/**
 * kobject_uevent_env - 发送带有额外环境变量的kobject uevent
 * @kobj: 相关的kobject
 * @action: 要执行的动作 (KOBJ_ADD, KOBJ_REMOVE, 等)
 * @envp_ext: 指向环境变量字符串数组的指针，这些字符串将被添加到uevent环境中。
 *            数组以NULL指针结尾。
 *
 * 此函数构造并发送一个uevent给用户空间。它包含一组默认的环境变量，
 * 如ACTION, DEVPATH, SUBSYSTEM。调用者可以通过@envp_ext提供额外的
 * 环境变量。
 *
 * uevent通过netlink套接字广播给所有监听的用户空间进程（通常是udevd）。
 * 如果定义了CONFIG_UEVENT_HELPER，并且usermodehelper路径被设置，
 * 它也会尝试调用用户空间辅助程序。
 *
 * 返回: 成功时返回0，错误时返回负的错误码。
 */
int kobject_uevent_env(struct kobject *kobj, enum kobject_action action,
		       char *envp_ext[])
{
	struct kobj_uevent_env *env; // 用于构建uevent环境变量的辅助结构
	const char *action_string = kobject_actions[action]; // 将枚举类型的action转换为字符串
	const char *devpath = NULL; // 指向kobject在sysfs中的完整路径字符串
	const char *subsystem; // kobject所属的子系统名称
	struct kobject *top_kobj; // 用于查找kset的辅助kobject指针
	struct kset *kset; // kobject所属的kset
	const struct kset_uevent_ops *uevent_ops; // 指向kset的uevent操作函数集
	int i = 0; // 循环计数器
	int retval = 0; // 返回值
#ifdef CONFIG_NET // 如果配置了网络支持 (netlink依赖于此)
	struct uevent_sock *ue_sk; // 用于遍历uevent套接字列表
#endif

	/*
	 * Mark "remove" event done regardless of result, for some subsystems
	 * do not want to re-trigger "remove" event via automatic cleanup.
	 */
	// 对于KOBJ_REMOVE动作，立即标记uevent已发送（state_remove_uevent_sent = 1），
	// 无论后续发送是否成功。这是为了防止某些子系统在自动清理时重复触发remove事件。
	if (action == KOBJ_REMOVE)
		kobj->state_remove_uevent_sent = 1;

	pr_debug("kobject: '%s' (%p): %s\n",
		 kobject_name(kobj), kobj, __func__); // 调试信息

	/* search the kset we belong to */
	// 查找kobject所属的kset。kset通常定义了如何处理其成员kobject的uevent。
	// 从当前kobj开始向上遍历父kobject，直到找到一个设置了kset的kobject。
	top_kobj = kobj;
	while (!top_kobj->kset && top_kobj->parent)
		top_kobj = top_kobj->parent;

	if (!top_kobj->kset) { // 如果最终没有找到kset
		pr_debug("kobject: '%s' (%p): %s: attempted to send uevent "
			 "without kset!\n", kobject_name(kobj), kobj,
			 __func__); // 打印调试信息并返回错误
		return -EINVAL;
	}

	kset = top_kobj->kset; // 获取找到的kset
	uevent_ops = kset->uevent_ops; // 获取kset定义的uevent操作函数

	/* skip the event, if uevent_suppress is set*/
	// 如果kobject设置了uevent_suppress标志，则抑制（跳过）此uevent的发送
	if (kobj->uevent_suppress) {
		pr_debug("kobject: '%s' (%p): %s: uevent_suppress "
				 "caused the event to drop!\n",
				 kobject_name(kobj), kobj, __func__);
		return 0; // 事件被丢弃，返回成功
	}
	/* skip the event, if the filter returns zero. */
	// 如果kset定义了filter操作，并且filter函数返回0，则丢弃此事件
	if (uevent_ops && uevent_ops->filter)
		if (!uevent_ops->filter(kset, kobj)) {
			pr_debug("kobject: '%s' (%p): %s: filter function "
				 "caused the event to drop!\n",
				 kobject_name(kobj), kobj, __func__);
			return 0; // 事件被丢弃，返回成功
		}

	/* originating subsystem */
	// 获取子系统名称。优先使用kset的uevent_ops中定义的name函数获取，
	// 否则使用kset的kobject的名称作为子系统名称。
	if (uevent_ops && uevent_ops->name)
		subsystem = uevent_ops->name(kset, kobj);
	else
		subsystem = kobject_name(&kset->kobj);
	if (!subsystem) { // 如果无法获取子系统名称
		pr_debug("kobject: '%s' (%p): %s: unset subsystem caused the "
			 "event to drop!\n", kobject_name(kobj), kobj,
			 __func__); // 打印调试信息并返回成功（事件被丢弃）
		return 0;
	}

	/* environment buffer */
	// 分配用于存储uevent环境变量的内存缓冲区
	env = kzalloc(sizeof(struct kobj_uevent_env), GFP_KERNEL);
	if (!env) // 分配失败
		return -ENOMEM;

	/* complete object path */
	// 获取kobject在sysfs中的完整路径
	devpath = kobject_get_path(kobj, GFP_KERNEL);
	if (!devpath) { // 获取路径失败
		retval = -ENOENT;
		goto exit; // 跳转到退出清理逻辑
	}

	/* default keys */
	// 添加默认的环境变量到env缓冲区：
	// ACTION=动作字符串 (如 "add", "remove")
	retval = add_uevent_var(env, "ACTION=%s", action_string);
	if (retval)
		goto exit;
	// DEVPATH=sysfs路径
	retval = add_uevent_var(env, "DEVPATH=%s", devpath);
	if (retval)
		goto exit;
	// SUBSYSTEM=子系统名称
	retval = add_uevent_var(env, "SUBSYSTEM=%s", subsystem);
	if (retval)
		goto exit;

	/* keys passed in from the caller */
	// 如果调用者传递了额外的环境变量 (envp_ext)
	if (envp_ext) {
		for (i = 0; envp_ext[i]; i++) { // 遍历所有额外的环境变量字符串
			retval = add_uevent_var(env, "%s", envp_ext[i]); // 添加到env缓冲区
			if (retval) // 添加失败则退出
				goto exit;
		}
	}

	/* let the kset specific function add its stuff */
	// 如果kset的uevent_ops定义了uevent函数，则调用它
	// 这个函数允许kset为其成员的uevent添加特定的环境变量
	if (uevent_ops && uevent_ops->uevent) {
		retval = uevent_ops->uevent(kset, kobj, env);
		if (retval) { // kset的uevent函数返回错误
			pr_debug("kobject: '%s' (%p): %s: uevent() returned "
				 "%d\n", kobject_name(kobj), kobj,
				 __func__, retval);
			goto exit;
		}
	}

	// 根据不同的action做一些特定的处理
	switch (action) {
	case KOBJ_ADD:
		/*
		 * Mark "add" event so we can make sure we deliver "remove"
		 * event to userspace during automatic cleanup. If
		 * the object did send an "add" event, "remove" will
		 * automatically generated by the core, if not already done
		 * by the caller.
		 */
		// 对于KOBJ_ADD动作，标记uevent已发送 (state_add_uevent_sent = 1)。
		// 这有助于确保在对象自动清理时，如果之前发送了add事件，内核核心会生成一个remove事件。
		kobj->state_add_uevent_sent = 1;
		break;

	case KOBJ_UNBIND:
		// 对于KOBJ_UNBIND动作（通常用于驱动与设备解绑），
		// 清除环境变量中的MODALIAS（模块别名），因为它可能不再有效。
		zap_modalias_env(env);
		break;

	default:
		break;
	}

	// 锁定uevent_sock_mutex以保护全局的uevent_seqnum和uevent_sock_list的访问
	mutex_lock(&uevent_sock_mutex);
	/* we will send an event, so request a new sequence number */
	// 添加序列号环境变量 SEQNUM=xxx，每次发送uevent时序列号会递增
	retval = add_uevent_var(env, "SEQNUM=%llu", (unsigned long long)++uevent_seqnum);
	if (retval) { // 添加失败
		mutex_unlock(&uevent_sock_mutex); // 解锁
		goto exit;
	}

#if defined(CONFIG_NET) // 如果配置了网络支持
	/* send netlink message */
	// 遍历所有已注册的uevent netlink套接字 (uevent_sock_list)
	list_for_each_entry(ue_sk, &uevent_sock_list, list) {
		struct sock *uevent_sock = ue_sk->sk; // 获取netlink socket
		struct sk_buff *skb; // 用于构造netlink消息的sk_buff
		size_t len; // 消息长度

		// 检查此netlink套接字是否有监听者 (用户空间进程，如udevd)
		if (!netlink_has_listeners(uevent_sock, 1)) // 1表示广播组
			continue; // 没有监听者则跳过

		/* allocate message with the maximum possible size */
		// 计算netlink消息头部的长度 ("ACTION@DEVPATH\0")
		len = strlen(action_string) + strlen(devpath) + 2; // +1 for '@', +1 for '\0'
		// 分配sk_buff，大小为头部长度 + 环境变量总长度
		skb = alloc_skb(len + env->buflen, GFP_KERNEL);
		if (skb) { // 分配成功
			char *scratch; // 用于写入数据的临时指针

			/* add header */
			// 将头部信息 ("ACTION@DEVPATH") 放入sk_buff
			scratch = skb_put(skb, len); // skb_put返回数据区的指针并增加skb->len
			sprintf(scratch, "%s@%s", action_string, devpath);

			/* copy keys to our continuous event payload buffer */
			// 将env中准备好的所有环境变量（每个都是以'\0'结尾的字符串）
			// 依次拷贝到sk_buff的payload中
			for (i = 0; i < env->envp_idx; i++) {
				len = strlen(env->envp[i]) + 1; // +1 for '\0'
				scratch = skb_put(skb, len);
				strcpy(scratch, env->envp[i]);
			}

			// 设置netlink控制块的目标组为1 (通常是udev监听的组)
			NETLINK_CB(skb).dst_group = 1;
			// 广播netlink消息。kobj_bcast_filter是一个可选的过滤器函数。
			retval = netlink_broadcast_filtered(uevent_sock, skb,
							    0, 1, GFP_KERNEL, // pid=0, group=1
							    kobj_bcast_filter,
							    kobj);
			/* ENOBUFS should be handled in userspace */
			// 如果广播返回ENOBUFS (缓冲区不足) 或 ESRCH (没有这样的进程/组)，
			// 内核层面认为这不是一个致命错误，用户空间应该处理。
			if (retval == -ENOBUFS || retval == -ESRCH)
				retval = 0;
		} else // sk_buff分配失败
			retval = -ENOMEM;
	}
#endif
	mutex_unlock(&uevent_sock_mutex); // 解锁

#ifdef CONFIG_UEVENT_HELPER // 如果配置了用户空间辅助程序 (uevent_helper)
	/* call uevent_helper, usually only enabled during early boot */
	// uevent_helper通常只在早期启动阶段使用，当netlink和udevd可能还未完全准备好时。
	// kobj_usermode_filter用于判断是否应该为这个kobject调用usermode helper。
	if (uevent_helper[0] && !kobj_usermode_filter(kobj)) {
		struct subprocess_info *info; // 用于调用用户空间程序的结构

		// 为usermode helper准备一些基本的环境变量
		retval = add_uevent_var(env, "HOME=/");
		if (retval)
			goto exit;
		retval = add_uevent_var(env,
					"PATH=/sbin:/bin:/usr/sbin:/usr/bin");
		if (retval)
			goto exit;
		// 将env中的环境变量转换为argv和envp格式，用于传递给用户空间程序
		retval = init_uevent_argv(env, subsystem);
		if (retval)
			goto exit;

		retval = -ENOMEM;
		// 设置调用用户空间辅助程序所需的信息
		// env->argv[0] 是 uevent_helper 的路径
		// cleanup_uevent_env 是执行完毕后的清理函数
		info = call_usermodehelper_setup(env->argv[0], env->argv,
						 env->envp, GFP_KERNEL,
						 NULL, cleanup_uevent_env, env);
		if (info) {
			// 以非阻塞方式执行用户空间辅助程序
			retval = call_usermodehelper_exec(info, UMH_NO_WAIT);
			env = NULL;	/* freed by cleanup_uevent_env */ // env会被清理函数释放
		}
	}
#endif

exit: // 清理和退出点
	kfree(devpath); // 释放devpath字符串占用的内存
	kfree(env);     // 释放env结构及其内部envp数组占用的内存 (除非被usermodehelper接管)
	return retval;  // 返回最终结果
}
EXPORT_SYMBOL_GPL(kobject_uevent_env); // 导出符号，允许其他模块调用

/**
 * kobject_uevent - notify userspace by sending an uevent
 *
 * @kobj: struct kobject that the action is happening to
 * @action: action that is happening
 *
 * Returns 0 if kobject_uevent() is completed with success or the
 * corresponding error when it fails.
 */
int kobject_uevent(struct kobject *kobj, enum kobject_action action)
{
	return kobject_uevent_env(kobj, action, NULL);
}
EXPORT_SYMBOL_GPL(kobject_uevent);

/**
 * add_uevent_var - add key value string to the environment buffer
 * @env: environment buffer structure
 * @format: printf format for the key=value pair
 *
 * Returns 0 if environment variable was added successfully or -ENOMEM
 * if no space was available.
 */
int add_uevent_var(struct kobj_uevent_env *env, const char *format, ...)
{
	va_list args;
	int len;

	if (env->envp_idx >= ARRAY_SIZE(env->envp)) {
		WARN(1, KERN_ERR "add_uevent_var: too many keys\n");
		return -ENOMEM;
	}

	va_start(args, format);
	len = vsnprintf(&env->buf[env->buflen],
			sizeof(env->buf) - env->buflen,
			format, args);
	va_end(args);

	if (len >= (sizeof(env->buf) - env->buflen)) {
		WARN(1, KERN_ERR "add_uevent_var: buffer size too small\n");
		return -ENOMEM;
	}

	env->envp[env->envp_idx++] = &env->buf[env->buflen];
	env->buflen += len + 1;
	return 0;
}
EXPORT_SYMBOL_GPL(add_uevent_var);

#if defined(CONFIG_NET)
static int uevent_net_init(struct net *net)
{
	struct uevent_sock *ue_sk;
	struct netlink_kernel_cfg cfg = {
		.groups	= 1,
		.flags	= NL_CFG_F_NONROOT_RECV,
	};

	ue_sk = kzalloc(sizeof(*ue_sk), GFP_KERNEL);
	if (!ue_sk)
		return -ENOMEM;

	ue_sk->sk = netlink_kernel_create(net, NETLINK_KOBJECT_UEVENT, &cfg);
	if (!ue_sk->sk) {
		printk(KERN_ERR
		       "kobject_uevent: unable to create netlink socket!\n");
		kfree(ue_sk);
		return -ENODEV;
	}
	mutex_lock(&uevent_sock_mutex);
	list_add_tail(&ue_sk->list, &uevent_sock_list);
	mutex_unlock(&uevent_sock_mutex);
	return 0;
}

static void uevent_net_exit(struct net *net)
{
	struct uevent_sock *ue_sk;

	mutex_lock(&uevent_sock_mutex);
	list_for_each_entry(ue_sk, &uevent_sock_list, list) {
		if (sock_net(ue_sk->sk) == net)
			goto found;
	}
	mutex_unlock(&uevent_sock_mutex);
	return;

found:
	list_del(&ue_sk->list);
	mutex_unlock(&uevent_sock_mutex);

	netlink_kernel_release(ue_sk->sk);
	kfree(ue_sk);
}

static struct pernet_operations uevent_net_ops = {
	.init	= uevent_net_init,
	.exit	= uevent_net_exit,
};

static int __init kobject_uevent_init(void)
{
	return register_pernet_subsys(&uevent_net_ops);
}


postcore_initcall(kobject_uevent_init);
#endif
