// SPDX-License-Identifier: GPL-2.0
#include <linux/spinlock.h>
#include <linux/task_work.h>
#include <linux/tracehook.h>

static struct callback_head work_exited; /* all we need is ->next == NULL */

/**
 * task_work_add - ask the @task to execute @work->func()
 * @task: the task which should run the callback
 * @work: the callback to run
 * @notify: send the notification if true
 *
 * Queue @work for task_work_run() below and notify the @task if @notify.
 * Fails if the @task is exiting/exited and thus it can't process this @work.
 * Otherwise @work->func() will be called when the @task returns from kernel
 * mode or exits.
 *
 * This is like the signal handler which runs in kernel mode, but it doesn't
 * try to wake up the @task.
 *
 * Note: there is no ordering guarantee on works queued here.
 *
 * RETURNS:
 * 0 if succeeds or -ESRCH.
 */
/**
 * task_work_add - 向指定任务（线程）添加一个回调工作
 * @task:   目标任务的 task_struct 结构体指针。回调将在这个任务的上下文中执行。
 * @work:   要添加的回调工作。它是一个 callback_head 结构体，其中包含了函数指针。
 * @notify: 布尔值。如果为 true，则会设置一个标志来“唤醒”目标任务，
 *          使其在下一次返回用户空间前检查并执行这些回调工作。
 *
 * 这个函数将一个回调工作项（work）以“后进先出”（LIFO）的方式添加到目标任务（task）的
 * 回调链表中。这是一个无锁（lock-less）的实现，使用了原子操作来保证多线程安全。
 *
 * 返回值:
 *   0:      成功
 *  -ESRCH: 失败，因为目标任务正在退出或者已经退出。
 */
int
task_work_add(struct task_struct *task, struct callback_head *work, bool notify)
{
	struct callback_head *head;

	/*
	 * 这是一个经典的无锁链表头插法循环。
	 * 使用 do-while 和 cmpxchg 来原子性地将新的 work 添加到链表的头部。
	 */
	do {
		/*
		 * 原子地读取当前链表的头指针。使用 READ_ONCE() 是为了防止编译器
		 * 对此处的内存访问进行不当的优化（比如重排序或重复读取），确保
		 * 每次循环都从内存中获取最新的值。
		 */
		head = READ_ONCE(task->task_works);

		/*
		 * 检查目标任务是否正在退出。当任务退出时，它的 task_works 字段会
		 * 被设置为一个特殊的哨兵值 &work_exited。如果检测到这个值，
		 * 说明我们不能再向这个任务添加任何工作了，因为它已经“死”了。
		 * 此时返回 -ESRCH (No such process)。
		 */
		if (unlikely(head == &work_exited))
			return -ESRCH;

		/*
		 * 头插法：让新工作项的 next 指针指向当前的链表头。
		 */
		work->next = head;

	/*
	 * 核心原子操作：cmpxchg (compare-and-exchange)。
	 * 它的作用是：
	 * 1. 比较 `task->task_works` 的当前值是否仍然等于我们之前读取的 `head`。
	 * 2. 如果相等，说明在我们读取 `head` 到现在这段时间里，没有其他线程修改过
	 *    这个链表。于是，就原子性地将 `task->task_works` 的值更新为 `work`（新的头）。
	 * 3. 如果不相等，说明有其他线程已经修改了链表。`cmpxchg` 会失败，
	 *    并返回 `task->task_works` 当前的新值。
	 * 4. 循环会继续，直到 `cmpxchg` 成功地将我们的 `work` 插入到链表头为止。
	 */
	} while (cmpxchg(&task->task_works, head, work) != head);

	/*
	 * 如果调用者要求通知（notify为true）...
	 */
	if (notify)
		/*
		 * ...就调用 set_notify_resume()。这个函数会在目标任务的线程信息标志
		 * (thread_info->flags) 中设置一个 TIF_NOTIFY_RESUME 位。
		 * 这个标志位会作为信号，让内核知道在下一次该任务从内核态返回用户态的
		 * 途中，需要暂停下来，检查并执行 task_work 链表中的所有回调。
		 */
		set_notify_resume(task);

	return 0; // 添加成功
}

/**
 * task_work_cancel - cancel a pending work added by task_work_add()
 * @task: the task which should execute the work
 * @func: identifies the work to remove
 *
 * Find the last queued pending work with ->func == @func and remove
 * it from queue.
 *
 * RETURNS:
 * The found work or NULL if not found.
 */
struct callback_head *
task_work_cancel(struct task_struct *task, task_work_func_t func)
{
	struct callback_head **pprev = &task->task_works;
	struct callback_head *work;
	unsigned long flags;

	if (likely(!task->task_works))
		return NULL;
	/*
	 * If cmpxchg() fails we continue without updating pprev.
	 * Either we raced with task_work_add() which added the
	 * new entry before this work, we will find it again. Or
	 * we raced with task_work_run(), *pprev == NULL/exited.
	 */
	raw_spin_lock_irqsave(&task->pi_lock, flags);
	while ((work = READ_ONCE(*pprev))) {
		if (work->func != func)
			pprev = &work->next;
		else if (cmpxchg(pprev, work, work->next) == work)
			break;
	}
	raw_spin_unlock_irqrestore(&task->pi_lock, flags);

	return work;
}

/**
 * task_work_run - execute the works added by task_work_add()
 *
 * Flush the pending works. Should be used by the core kernel code.
 * Called before the task returns to the user-mode or stops, or when
 * it exits. In the latter case task_work_add() can no longer add the
 * new work after task_work_run() returns.
 */
void task_work_run(void)
{
	struct task_struct *task = current;
	struct callback_head *work, *head, *next;

	for (;;) {
		/*
		 * work->func() can do task_work_add(), do not set
		 * work_exited unless the list is empty.
		 */
		raw_spin_lock_irq(&task->pi_lock);
		do {
			work = READ_ONCE(task->task_works);
			head = !work && (task->flags & PF_EXITING) ?
				&work_exited : NULL;
		} while (cmpxchg(&task->task_works, work, head) != work);
		raw_spin_unlock_irq(&task->pi_lock);

		if (!work)
			break;

		do {
			next = work->next;
			work->func(work);
			work = next;
			cond_resched();
		} while (work);
	}
}
