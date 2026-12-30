// kyty-gpu-right </full/path/of/a/program> [arguments]: starts the program with the right to a GPU queue of high priority (CAP_SYS_NICE), and with no other.
//
// amdgpu gives such a queue only to a process with that capability. This file has it (setcap cap_sys_nice=p, by kyty-gpu-right.sh) and hands it on as an ambient one:
// to the kernel the started program is an ordinary one then, which keeps its library path and its core dumps; with the capability on the emulator's own file it would
// lose both. Kyty uses the right for the making of its Vulkan device and gives it up before the title's code runs (src/common/gpuPriorityRight.h).
//
// The capability allows more than the queue: real-time scheduling, and to change priority, processors and I/O class of any process, root's too. Whoever may run this file
// can have that for any program of theirs, enough to bring the machine to a stand. So it is for the group of the player alone (mode 0750).
//
// Kyty is started by it with KYTY_PRESENT_QUEUE_HIGH=1 only (kytyps5-run.sh). High priority helps beside work that fills all compute units (a made-up load: a picture done
// after 1 ms in place of 177) and can cost pictures otherwise (PPSA21564 with frame generation, two pairs of runs, high against normal: generated picture ready after 7.7 and
// 7.3 ms against 4.5 and 4.5, real ones too early 25 and 24 % against 4 and 4 %, shown 118.8 and 118.0 a second against 119.5 and 119.8).
//
// No C library: the start-up code of one takes LD_LIBRARY_PATH and others out of the environment of a program with a file capability, and Kyty would start without them.
//   cc -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-pie -no-pie -o kyty-gpu-right kyty-gpu-right.c
#include <linux/capability.h>
#include <linux/prctl.h>
#include <sys/syscall.h>

#if !defined(__x86_64__)
#error "x86-64 Linux only"
#endif

static long Call(long number, long a, long b, long c, long d, long e) {
	register long r10 __asm__("r10") = d;
	register long r8 __asm__("r8")   = e;
	long          result;
	__asm__ volatile("syscall" : "=a"(result) : "a"(number), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
	return result;
}

static __attribute__((noreturn)) void End(const char* text, int code) {
	long length = 0;
	while (text[length] != 0) length++;
	Call(SYS_write, 2, (long)text, length, 0, 0);
	for (;;) Call(SYS_exit_group, code, 0, 0, 0, 0);
}

__attribute__((noreturn, used)) void Begin(long* stack) {
	const long   argc = stack[0];
	char** const argv = (char**)(stack + 1);
	char** const envp = argv + argc + 1;
	if (argc < 2 || argv[1][0] != '/') End("kyty-gpu-right </full/path/of/a/program> [arguments]\n", 2);

	const unsigned                 bit    = 1u << CAP_SYS_NICE; // (below 32: the first word)
	struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct   data[2];
	data[0].effective = data[0].permitted = data[0].inheritable = 0;
	data[1].effective = data[1].permitted = data[1].inheritable = 0;
	// Nothing of what whoever started this may have handed on.
	Call(SYS_prctl, PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
	data[0].permitted = data[0].inheritable = bit;
	if (Call(SYS_capset, (long)&header, (long)data, 0, 0, 0) == 0) {
		Call(SYS_prctl, PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_SYS_NICE, 0, 0);
	} else { // (the file has lost its capability: the program starts all the same, without the right, and says so itself)
		data[0].permitted = data[0].inheritable = 0;
		Call(SYS_capset, (long)&header, (long)data, 0, 0, 0);
	}
	Call(SYS_execve, (long)argv[1], (long)(argv + 1), (long)envp, 0, 0);
	End("kyty-gpu-right: the program cannot be started\n", 127);
}

__asm__(".globl _start\n_start:\n\txor %ebp, %ebp\n\tmov %rsp, %rdi\n\tand $-16, %rsp\n\tcall Begin\n");
