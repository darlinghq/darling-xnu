// Copyright (C) 2026 Lubos Dolezel
// qos_class_main() and the main thread's QoS come from the kernel's answer to libpthread's registration. On macOS
// they are QOS_CLASS_DEFAULT for a process started without a QoS (observed on 10.14.4), never QOS_CLASS_UNSPECIFIED.
#include <pthread.h>
#include <pthread/qos.h>
#include <stdio.h>

static int failures;

static void expect(const char* what, qos_class_t have, qos_class_t want)
{
	if (have != want) {
		fprintf(stderr, "%s: have %#x, expected %#x\n", what, have, want);
		failures++;
	}
}

static void* thread_main(void* unused)
{
	(void) unused;
	// a thread created without a QoS attribute does not take the main thread's class
	expect("qos_class_main() on a second thread", qos_class_main(), QOS_CLASS_DEFAULT);
	return NULL;
}

int main(void)
{
	qos_class_t qos = QOS_CLASS_UNSPECIFIED;
	int relative = -1;

	expect("qos_class_main()", qos_class_main(), QOS_CLASS_DEFAULT);
	expect("qos_class_self() on the main thread", qos_class_self(), QOS_CLASS_DEFAULT);
	if (pthread_get_qos_class_np(pthread_self(), &qos, &relative) != 0) {
		fprintf(stderr, "pthread_get_qos_class_np failed\n");
		failures++;
	}
	expect("pthread_get_qos_class_np() of the main thread", qos, QOS_CLASS_DEFAULT);
	if (relative != 0) {
		fprintf(stderr, "relative priority %d, expected 0\n", relative);
		failures++;
	}

	// raising the main thread's QoS does not change the class the process started with
	if (pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0) != 0) {
		fprintf(stderr, "pthread_set_qos_class_self_np failed\n");
		failures++;
	}
	expect("qos_class_self() after raising it", qos_class_self(), QOS_CLASS_USER_INITIATED);
	expect("qos_class_main() after raising the main thread", qos_class_main(), QOS_CLASS_DEFAULT);

	pthread_t thread;
	if (pthread_create(&thread, NULL, thread_main, NULL) != 0 || pthread_join(thread, NULL) != 0) {
		fprintf(stderr, "thread failed\n");
		failures++;
	}

	if (failures) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
