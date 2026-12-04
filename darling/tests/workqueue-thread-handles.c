/* Guest regression test: workqueue threads must register pthread_handle and
 * dispatch_qaddr via set_thread_handles() so THREAD_IDENTIFIER_INFO reports
 * pthread_self() and the active dispatch queue slot rather than uninitialized
 * or stale values.
 */
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static int check_identifier_info(const char *label, void *expected_queue)
{
	thread_identifier_info_data_t info = {0};
	mach_msg_type_number_t count = THREAD_IDENTIFIER_INFO_COUNT;
	mach_port_t self_port = mach_thread_self();
	kern_return_t kr = thread_info(self_port, THREAD_IDENTIFIER_INFO,
			(thread_info_t)&info, &count);
	mach_port_deallocate(mach_task_self(), self_port);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "FAIL [%s]: thread_info returned %d\n", label, kr);
		return 1;
	}
	if (count != THREAD_IDENTIFIER_INFO_COUNT) {
		fprintf(stderr, "FAIL [%s]: count=%u expected %u\n",
				label, count, THREAD_IDENTIFIER_INFO_COUNT);
		return 1;
	}
	uint64_t self_handle = (uint64_t)(uintptr_t)pthread_self();
	if (info.thread_handle != self_handle) {
		fprintf(stderr, "FAIL [%s]: thread_handle 0x%llx != pthread_self 0x%llx\n",
				label, (unsigned long long)info.thread_handle,
				(unsigned long long)self_handle);
		return 1;
	}
	if (info.dispatch_qaddr == 0) {
		fprintf(stderr, "FAIL [%s]: dispatch_qaddr is 0\n", label);
		return 1;
	}
	if ((info.dispatch_qaddr % sizeof(void *)) != 0) {
		fprintf(stderr, "FAIL [%s]: dispatch_qaddr 0x%llx is unaligned\n",
				label, (unsigned long long)info.dispatch_qaddr);
		return 1;
	}
	if (expected_queue != NULL) {
		void *qptr = *(void *volatile *)(uintptr_t)info.dispatch_qaddr;
		if (qptr != expected_queue) {
			fprintf(stderr, "FAIL [%s]: *dispatch_qaddr=%p != expected %p\n",
					label, qptr, expected_queue);
			return 1;
		}
	}
	return 0;
}

static void *pthread_worker(void *arg)
{
	(void)arg;
	int rc = check_identifier_info("pthread_create", NULL);
	return (void *)(intptr_t)rc;
}

int main(void)
{
	int fails = 0;

	if (check_identifier_info("main", NULL) != 0)
		fails++;

	pthread_t pt;
	if (pthread_create(&pt, NULL, pthread_worker, NULL) != 0) {
		fprintf(stderr, "FAIL: pthread_create\n");
		return 1;
	}
	void *pt_rc = NULL;
	pthread_join(pt, &pt_rc);
	if ((intptr_t)pt_rc != 0)
		fails++;

	dispatch_semaphore_t sem = dispatch_semaphore_create(0);
	dispatch_queue_t gq = dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0);
	__block int wq_rc = 1;
	dispatch_async(gq, ^{
		wq_rc = check_identifier_info("dispatch_global_async", (void *)gq);
		dispatch_semaphore_signal(sem);
	});
	dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
	if (wq_rc != 0)
		fails++;

	dispatch_queue_t sq = dispatch_queue_create("org.darlinghq.test.wq-handles",
			DISPATCH_QUEUE_SERIAL);
	for (int i = 0; i < 4; i++) {
		__block int sq_rc = 1;
		dispatch_async(sq, ^{
			sq_rc = check_identifier_info("dispatch_serial_async", (void *)sq);
			dispatch_semaphore_signal(sem);
		});
		dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
		if (sq_rc != 0)
			fails++;
	}

	dispatch_release(sq);
	dispatch_release(sem);

	printf("%s (%d failures)\n", fails ? "FAILED" : "PASS", fails);
	return fails ? 1 : 0;
}
