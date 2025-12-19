/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_UIDGID_H
#define _LINUX_UIDGID_H

/*
 * A set of types for the internal kernel types representing uids and gids.
 *
 * The types defined in this header allow distinguishing which uids and gids in
 * the kernel are values used by userspace and which uid and gid values are
 * the internal kernel values.  With the addition of user namespaces the values
 * can be different.  Using the type system makes it possible for the compiler
 * to detect when we overlook these differences.
 *
 */
#include <linux/types.h>
#include <linux/highuid.h>

struct user_namespace;
extern struct user_namespace init_user_ns;

typedef struct {
	uid_t val;
} kuid_t;


typedef struct {
	gid_t val;
} kgid_t;

#define KUIDT_INIT(value) (kuid_t){ value }
#define KGIDT_INIT(value) (kgid_t){ value }

#ifdef CONFIG_MULTIUSER
static inline uid_t __kuid_val(kuid_t uid)
{
	return uid.val;
}

static inline gid_t __kgid_val(kgid_t gid)
{
	return gid.val;
}
#else
static inline uid_t __kuid_val(kuid_t uid)
{
	return 0;
}

static inline gid_t __kgid_val(kgid_t gid)
{
	return 0;
}
#endif

#define GLOBAL_ROOT_UID KUIDT_INIT(0)
#define GLOBAL_ROOT_GID KGIDT_INIT(0)

#define INVALID_UID KUIDT_INIT(-1)
#define INVALID_GID KGIDT_INIT(-1)

static inline bool uid_eq(kuid_t left, kuid_t right)
{
	return __kuid_val(left) == __kuid_val(right);
}

static inline bool gid_eq(kgid_t left, kgid_t right)
{
	return __kgid_val(left) == __kgid_val(right);
}

static inline bool uid_gt(kuid_t left, kuid_t right)
{
	return __kuid_val(left) > __kuid_val(right);
}

static inline bool gid_gt(kgid_t left, kgid_t right)
{
	return __kgid_val(left) > __kgid_val(right);
}

static inline bool uid_gte(kuid_t left, kuid_t right)
{
	return __kuid_val(left) >= __kuid_val(right);
}

static inline bool gid_gte(kgid_t left, kgid_t right)
{
	return __kgid_val(left) >= __kgid_val(right);
}

static inline bool uid_lt(kuid_t left, kuid_t right)
{
	return __kuid_val(left) < __kuid_val(right);
}

static inline bool gid_lt(kgid_t left, kgid_t right)
{
	return __kgid_val(left) < __kgid_val(right);
}

static inline bool uid_lte(kuid_t left, kuid_t right)
{
	return __kuid_val(left) <= __kuid_val(right);
}

static inline bool gid_lte(kgid_t left, kgid_t right)
{
	return __kgid_val(left) <= __kgid_val(right);
}

static inline bool uid_valid(kuid_t uid)
{
	return __kuid_val(uid) != (uid_t) -1;
}

static inline bool gid_valid(kgid_t gid)
{
	return __kgid_val(gid) != (gid_t) -1;
}

#ifdef CONFIG_USER_NS


/**
 * make_kuid - 从一个用户空间的uid_t创建一个内核的kuid_t
 * @from: uid_t所在的源用户命名空间
 * @uid:  用户空间的uid
 *
 * 将一个在指定用户命名空间(@from)中有效的uid_t，转换成内核全局唯一的
 * kuid_t内部表示。kuid_t本身是一个包含uid_t的结构体，用于在内核中
 * 实现类型安全，但这个函数的核心是执行从一个命名空间到全局视角的映射。
 *
 * 返回值:
 *   转换后的kuid_t。
 */
extern kuid_t make_kuid(struct user_namespace *from, uid_t uid);

/**
 * make_kgid - 从一个用户空间的gid_t创建一个内核的kgid_t
 * @from: gid_t所在的源用户命名空间
 * @gid:  用户空间的gid
 *
 * 与make_kuid类似，用于处理组ID。
 *
 * 返回值:
 *   转换后的kgid_t。
 */
extern kgid_t make_kgid(struct user_namespace *from, gid_t gid);

/**
 * from_kuid - 将一个内核kuid_t翻译成目标命名空间中的uid_t
 * @to:   目标用户命名空间
 * @kuid: 内核全局的kuid_t
 *
 * 这是User Namespace映射机制的核心。它会查询 @to 这个命名空间的uid_map，
 * 看看给定的全局kuid在@to命名空间中是否有对应的映射。
 *
 * 返回值:
 *   - 如果存在映射，返回在@to命名空间中对应的uid_t值。
 *   - 如果不存在映射，返回 (uid_t)-1，表示无效或不可映射。
 */
extern uid_t from_kuid(struct user_namespace *to, kuid_t uid);

/**
 * from_kgid - 将一个内核kgid_t翻译成目标命名空间中的gid_t
 * @to:   目标用户命名空间
 * @kgid: 内核全局的kgid_t
 *
 * 与from_kuid类似，用于处理组ID。
 *
 * 返回值:
 *   - 如果存在映射，返回在@to命名adece空间中对应的gid_t值。
 *   - 如果不存在映射，返回 (gid_t)-1。
 */
extern gid_t from_kgid(struct user_namespace *to, kgid_t gid);

/**
 * from_kuid_munged - from_kuid的一个安全回退版本
 * @to:   目标用户命名空间
 * @kuid: 内核全局的kuid_t
 *
 * "munged"意为“篡改/修改过的”。在内核的一些地方（尤其是旧的文件系统），
 * 不希望看到-1这样的无效UID。这个函数就是为了兼容它们而生。
 *
 * 工作方式：
 *  - 如果kuid在@to命名空间中有映射，行为与from_kuid完全相同。
 *  - 如果没有映射，它不会返回-1，而是返回系统全局定义的“溢出UID”
 *    (overflowuid，通常是65534，代表nobody用户)。
 * 这样做可以保证总能返回一个有效的、低权限的UID。
 */
extern uid_t from_kuid_munged(struct user_namespace *to, kuid_t uid);

/**
 * from_kgid_munged - from_kgid的一个安全回退版本
 * @to:   目标用户命名空间
 * @kgid: 内核全局的kgid_t
 *
 * 与from_kuid_munged类似，用于处理组ID，在无映射时返回overflowgid。
 */
extern gid_t from_kgid_munged(struct user_namespace *to, kgid_t gid);

/**
 * kuid_has_mapping - 检查一个内核kuid_t在指定命名空间中是否存在映射
 * @ns:  目标用户命名空间
 * @uid: 内核全局的kuid_t
 *
 * 这是一个内联辅助函数，提供了一种简洁的方式来判断映射是否存在，
 * 而无需关心具体的映射值是什么。
 *
 * 返回值:
 *   如果存在映射，返回true；否则返回false。
 */
static inline bool kuid_has_mapping(struct user_namespace *ns, kuid_t uid)
{
	/*
	 * 其实现非常直接：调用from_kuid进行翻译，
	 * 然后检查返回值是否为表示“无效/无映射”的-1。
	 */
	return from_kuid(ns, uid) != (uid_t) -1;
}

/**
 * kgid_has_mapping - 检查一个内核kgid_t在指定命名空间中是否存在映射
 * @ns:  目标用户命名空间
 * @gid: 内核全局的kgid_t
 *
 * 与kuid_has_mapping类似，用于处理组ID。
 *
 * 返回值:
 *   如果存在映射，返回true；否则返回false。
 */
static inline bool kgid_has_mapping(struct user_namespace *ns, kgid_t gid)
{
	return from_kgid(ns, gid) != (gid_t) -1;
}

#else

static inline kuid_t make_kuid(struct user_namespace *from, uid_t uid)
{
	return KUIDT_INIT(uid);
}

static inline kgid_t make_kgid(struct user_namespace *from, gid_t gid)
{
	return KGIDT_INIT(gid);
}

static inline uid_t from_kuid(struct user_namespace *to, kuid_t kuid)
{
	return __kuid_val(kuid);
}

static inline gid_t from_kgid(struct user_namespace *to, kgid_t kgid)
{
	return __kgid_val(kgid);
}

static inline uid_t from_kuid_munged(struct user_namespace *to, kuid_t kuid)
{
	uid_t uid = from_kuid(to, kuid);
	if (uid == (uid_t)-1)
		uid = overflowuid;
	return uid;
}

static inline gid_t from_kgid_munged(struct user_namespace *to, kgid_t kgid)
{
	gid_t gid = from_kgid(to, kgid);
	if (gid == (gid_t)-1)
		gid = overflowgid;
	return gid;
}

static inline bool kuid_has_mapping(struct user_namespace *ns, kuid_t uid)
{
	return uid_valid(uid);
}

static inline bool kgid_has_mapping(struct user_namespace *ns, kgid_t gid)
{
	return gid_valid(gid);
}

#endif /* CONFIG_USER_NS */

#endif /* _LINUX_UIDGID_H */
