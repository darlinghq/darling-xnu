// restartable-ranges-threads.c
// task_restartable_ranges_synchronize with several threads (x86_64 and i386). One range surrounds a spin loop;
// threads run inside it. The documented contract of the Mach routine is that a thread whose PC is strictly inside a
// registered range is moved to the range's recovery address before the call returns, and that a signal handler that
// returns to a PC inside a range resumes at the recovery address too. The recovery code counts the restart and
// checks that a callee-saved-free register kept its value. Run in a fresh process: registration is accepted once
// per task. Expected output: "PASS", exit 0.

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>

typedef struct {
	uint64_t location;
	unsigned short length;
	unsigned short recovery_offs;
	unsigned int flags;
} range_t;

typedef kern_return_t (*register_fn)(task_t, range_t*, mach_msg_type_number_t);
typedef kern_return_t (*synchronize_fn)(task_t);

struct spin {
	volatile uint64_t restarts;	// +0  incremented by the recovery path
	volatile uint64_t progress;	// +8  incremented by every pass of the loop
	volatile uint64_t stop;		// +16 nonzero ends the loop
	volatile uint64_t damaged;	// +24 the recovery found the register changed
};

extern void rr_spin(struct spin*);
extern void rr_addrs(uint64_t out[3]);	// range start, range end, recovery address

#if defined(__x86_64__)
#define RR_KEY "0x5a5a1234beef0042"
__asm__(
	".text\n"
	".p2align 4\n"
	".globl _rr_spin\n"
	"_rr_spin:\n"
	"	movq	%rdi, %r9\n"
	"	movabsq	$" RR_KEY ", %r10\n"
	".globl _rr_start\n"
	"_rr_start:\n"
	"	nop\n"
	"_rr_loop:\n"
	"	cmpq	$0, 16(%r9)\n"
	"	jne	_rr_exit\n"
	"	incq	8(%r9)\n"
	"	jmp	_rr_loop\n"
	".globl _rr_end\n"
	"_rr_end:\n"
	"_rr_recover:\n"
	"	incq	(%r9)\n"
	"	movabsq	$" RR_KEY ", %r11\n"
	"	cmpq	%r11, %r10\n"
	"	je	_rr_loop\n"
	"	incq	24(%r9)\n"
	"	jmp	_rr_loop\n"
	"_rr_exit:\n"
	"	ret\n"
	".globl _rr_addrs\n"
	"_rr_addrs:\n"
	"	leaq	_rr_start(%rip), %rax\n"
	"	movq	%rax, (%rdi)\n"
	"	leaq	_rr_end(%rip), %rax\n"
	"	movq	%rax, 8(%rdi)\n"
	"	leaq	_rr_recover(%rip), %rax\n"
	"	movq	%rax, 16(%rdi)\n"
	"	ret\n"
);
#elif defined(__i386__)
#define RR_KEY "0x5a5a0042"
__asm__(
	".text\n"
	".p2align 4\n"
	".globl _rr_spin\n"
	"_rr_spin:\n"
	"	movl	4(%esp), %ecx\n"
	"	movl	$" RR_KEY ", %edx\n"
	".globl _rr_start\n"
	"_rr_start:\n"
	"	nop\n"
	"_rr_loop:\n"
	"	cmpl	$0, 16(%ecx)\n"
	"	jne	_rr_exit\n"
	"	addl	$1, 8(%ecx)\n"
	"	adcl	$0, 12(%ecx)\n"
	"	jmp	_rr_loop\n"
	".globl _rr_end\n"
	"_rr_end:\n"
	"_rr_recover:\n"
	"	addl	$1, (%ecx)\n"
	"	adcl	$0, 4(%ecx)\n"
	"	cmpl	$" RR_KEY ", %edx\n"
	"	je	_rr_loop\n"
	"	addl	$1, 24(%ecx)\n"
	"	jmp	_rr_loop\n"
	"_rr_exit:\n"
	"	ret\n"
	".globl _rr_addrs\n"
	"_rr_addrs:\n"
	"	movl	4(%esp), %eax\n"
	"	movl	$_rr_start, (%eax)\n"
	"	movl	$0, 4(%eax)\n"
	"	movl	$_rr_end, 8(%eax)\n"
	"	movl	$0, 12(%eax)\n"
	"	movl	$_rr_recover, 16(%eax)\n"
	"	movl	$0, 20(%eax)\n"
	"	ret\n"
);
#else
#error "x86_64 or i386 only"
#endif

enum { kSpinners = 4, kCalls = 100 };

static int failures;
static struct spin spins[kSpinners];
static pthread_t threads[kSpinners];
static synchronize_fn sync_fn;

static void fail(const char* what, uint64_t got, uint64_t want)
{
	printf("FAIL %s: got %llu, want %llu\n", what, (unsigned long long)got, (unsigned long long)want);
	failures++;
}

static void* spinner(void* arg)
{
	rr_spin((struct spin*)arg);
	return NULL;
}

static int wait_for(volatile uint64_t* value, uint64_t above, int ms)
{
	for (int i = 0; i < ms; i++) {
		if (*value > above)
			return 1;
		usleep(1000);
	}
	return 0;
}

static void start_spinners(void)
{
	for (int i = 0; i < kSpinners; i++) {
		memset(&spins[i], 0, sizeof(spins[i]));
		pthread_create(&threads[i], NULL, spinner, &spins[i]);
	}
	for (int i = 0; i < kSpinners; i++) {
		if (!wait_for(&spins[i].progress, 0, 5000))
			fail("spinner starts", 0, 1);
	}
}

static void stop_spinners(void)
{
	for (int i = 0; i < kSpinners; i++)
		spins[i].stop = 1;
	for (int i = 0; i < kSpinners; i++)
		pthread_join(threads[i], NULL);
}

static volatile int handler_ran;
static void on_usr1(int sig)
{
	handler_ran++;
}

int main(void)
{
	register_fn reg = (register_fn)dlsym(RTLD_DEFAULT, "task_restartable_ranges_register");
	sync_fn = (synchronize_fn)dlsym(RTLD_DEFAULT, "task_restartable_ranges_synchronize");
	if (!reg || !sync_fn) {
		printf("FAIL missing export\n");
		return 1;
	}

	uint64_t a[3];
	rr_addrs(a);
	range_t range = { a[0], (unsigned short)(a[1] - a[0]), (unsigned short)(a[2] - a[0]), 0 };
	kern_return_t kr = reg(mach_task_self(), &range, 1);
	if (kr != KERN_SUCCESS) {
		printf("FAIL register: %d\n", kr);
		return 1;
	}

	// control: spinners inside the range, no synchronize: nothing restarts
	start_spinners();
	usleep(100000);
	for (int i = 0; i < kSpinners; i++) {
		if (spins[i].restarts != 0)
			fail("restarts without synchronize", spins[i].restarts, 0);
	}

	// every call moves every spinner to the recovery address once
	for (int call = 1; call <= kCalls; call++) {
		kr = sync_fn(mach_task_self());
		if (kr != KERN_SUCCESS) {
			fail("synchronize with several threads", kr, KERN_SUCCESS);
			break;
		}
		for (int i = 0; i < kSpinners; i++) {
			uint64_t progress = spins[i].progress;
			if (!wait_for(&spins[i].progress, progress, 5000)) {
				fail("spinner makes progress after synchronize", progress, progress + 1);
				goto done;
			}
		}
	}
	for (int i = 0; i < kSpinners; i++) {
		if (spins[i].restarts != kCalls)
			fail("restarts of a spinner", spins[i].restarts, kCalls);
		if (spins[i].damaged != 0)
			fail("register state after a restart", spins[i].damaged, 0);
	}

	// a signal handler that returns to a PC inside the range resumes at the recovery address
	{
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = on_usr1;
		sigaction(SIGUSR1, &sa, NULL);
		uint64_t before = spins[0].restarts;
		int signals = 20;
		for (int i = 0; i < signals; i++) {
			int ran = handler_ran;
			pthread_kill(threads[0], SIGUSR1);
			for (int w = 0; w < 5000 && handler_ran == ran; w++)
				usleep(1000);
			uint64_t progress = spins[0].progress;
			wait_for(&spins[0].progress, progress, 5000);
		}
		if (handler_ran != signals)
			fail("signal handler runs", handler_ran, signals);
		if (spins[0].restarts - before != (uint64_t)signals)
			fail("restarts by signal return", spins[0].restarts - before, signals);
		if (spins[0].damaged != 0)
			fail("register state after signal return", spins[0].damaged, 0);
	}

	// threads that exit while others are being synchronized do not fail the call
	stop_spinners();
	kr = sync_fn(mach_task_self());
	if (kr != KERN_SUCCESS)
		fail("synchronize after the spinners exited", kr, KERN_SUCCESS);
	for (int round = 0; round < 20; round++) {
		start_spinners();
		for (int i = 0; i < kSpinners; i++)
			spins[i].stop = 1;
		kr = sync_fn(mach_task_self());
		if (kr != KERN_SUCCESS)
			fail("synchronize while threads exit", kr, KERN_SUCCESS);
		for (int i = 0; i < kSpinners; i++)
			pthread_join(threads[i], NULL);
	}
	goto report;
done:
	stop_spinners();
report:
	if (failures == 0)
		printf("PASS\n");
	return failures != 0;
}
