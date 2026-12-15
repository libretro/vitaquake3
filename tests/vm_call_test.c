/* Regression test for VM_Call: a VM entry point gets exactly the arguments
 * passed and zeros after them, never what the host left on its stack. That
 * garbage would land in VM memory, where savestates and replays could not
 * reproduce it. */

#include "q_shared.h"
#include "qcommon.h"
#include "vm_local.h"
#include <stdio.h>
#include <string.h>

static int got[MAX_VMMAIN_ARGS];

static intptr_t QDECL entry(int callnum, ...)
{
	va_list ap;
	int i;

	got[0] = callnum;
	va_start(ap, callnum);
	for (i = 1; i < MAX_VMMAIN_ARGS; i++)
		got[i] = va_arg(ap, int);
	va_end(ap);
	return 0;
}

/* leaves a recognisable pattern on the stack VM_Call is about to use */
static int dirty(int n)
{
	volatile int junk[512];
	int i, sum = 0;

	for (i = 0; i < 512; i++)
		junk[i] = 0x5a5a5a5a + i * n;
	for (i = 0; i < 512; i++)
		sum += junk[i];
	return sum;
}

int main(void)
{
	static vm_t vm;
	static const int given[3] = { 11, 22, 33 };
	int n, k, failures = 0;

	strcpy(vm.name, "test");
	vm.entryPoint = entry;
	for (n = 0; n <= 3; n++) {
		dirty(n + 1);
		memset(got, 0xff, sizeof(got));
		switch (n) {
		case 0: VM_Call(&vm, 0, 7); break;
		case 1: VM_Call(&vm, 1, 7, 11); break;
		case 2: VM_Call(&vm, 2, 7, 11, 22); break;
		default: VM_Call(&vm, 3, 7, 11, 22, 33); break;
		}
		if (got[0] != 7) {
			printf("FAIL: command %d\n", got[0]);
			failures++;
		}
		for (k = 0; k < MAX_VMMAIN_ARGS - 1; k++) {
			int want = k < n ? given[k] : 0;
			if (got[k + 1] != want) {
				printf("FAIL: %d arguments given, argument %d is %#x\n", n, k, (unsigned)got[k + 1]);
				failures++;
			}
		}
	}
	if (!failures)
		printf("ok   VM_Call passes no stack garbage\n");
	return failures != 0;
}
