/* Regression test for the QVM compiler: compiled code must do exactly what
 * the interpreter does. Small QVM programs are assembled here and run by both,
 * vm_interpreted.c and the compiler built for this machine, with the same
 * arguments on the same memory; the return value, the VM's whole memory and
 * whether the call ended in an error must be the same.
 *
 * - every arithmetic, logic, shift, compare, conversion and float
 *   instruction over edge values (0, -1, INT_MIN, shift counts past 31,
 *   NaN, infinities, denormals, rounding ties, floats past the int range),
 *   also with a constant operand, as the compiler compiles those pairs
 * - loads and stores of each size, at addresses past the memory, which
 *   both mask the same way
 * - calls with arguments, recursion, system calls, computed calls and
 *   jumps, block copies, and calls and jumps out of range, which must be
 *   errors in both (with Com_Error leaving through the compiled code)
 *
 * - damaged programs: they end in an error, also those that would not end
 *
 * It links only the VM sources and stubs for the engine around them, so it
 * runs wherever the compiler is built for, also under an emulator. Where no
 * compiler is built (NO_VM_COMPILED), it says so and passes. */

#include "vm_local.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <float.h>
#include <math.h>

#ifdef NO_VM_COMPILED
int main(void)
{
	printf("ok   vm_jit_test: no QVM compiler for this platform\n");
	return 0;
}
#else

#if defined(__ANDROID__) && (defined(__aarch64__) || defined(__arm__))
/* bionic starts no static ARM64 program whose TLS is aligned to less than 64,
 * and no ARM one to less than 32 */
__thread char vmjt_tls_align __attribute__((aligned(64), used)) = 1;
#endif

/* ---- the engine around the VM ---- */

vm_t *currentVM;
int vm_debugLevel;
static jmp_buf vmjt_drop;
static int vmjt_dropped;

void QDECL Com_Error(int code, const char *fmt, ...)
{
	(void)code; (void)fmt;
	vmjt_dropped = 1;
	longjmp(vmjt_drop, 1);
}

void QDECL Com_Printf(const char *fmt, ...) { (void)fmt; }

#ifdef HUNK_DEBUG
/* what the program being loaded has allocated, freed as the next replaces it */
#define VMJT_BLOCKS	32
typedef struct {
	void	*blocks[VMJT_BLOCKS];
	int	count;
} vmjtBlocks_t;

static vmjtBlocks_t vmjt_blocks[2], *vmjt_loading = &vmjt_blocks[0];

static void *vmjt_alloc(size_t size)
{
	void *block = calloc(1, size);

	if (vmjt_loading->count == VMJT_BLOCKS) {
		printf("FAIL: more than %d blocks for one program\n", VMJT_BLOCKS);
		exit(1);
	}
	return vmjt_loading->blocks[vmjt_loading->count++] = block;
}

void *Hunk_AllocDebug(int size, ha_pref preference, char *label, char *file, int line)
{
	(void)preference; (void)label; (void)file; (void)line;
	return vmjt_alloc(size);
}
#else
void *Hunk_Alloc(int size, ha_pref preference)
{
	(void)preference;
	return vmjt_alloc(size);
}
#endif

const char *VM_ValueToSymbol(vm_t *vm, int value) { (void)vm; (void)value; return "?"; }
vmSymbol_t *VM_ValueToFunctionSymbol(vm_t *vm, int value) { (void)vm; (void)value; return NULL; }
void VM_Debug(int level) { vm_debugLevel = level; }

void VM_BlockCopy(unsigned int dest, unsigned int src, size_t n)
{
	unsigned int dataMask = currentVM->dataMask;

	if ((dest & dataMask) != dest || (src & dataMask) != src
		|| ((dest + n) & dataMask) != dest + n || ((src + n) & dataMask) != src + n)
		Com_Error(ERR_DROP, "OP_BLOCK_COPY out of range!");
	memmove(currentVM->dataBase + dest, currentVM->dataBase + src, n);
}

/* system call n returns n * 1000 + its first three arguments mixed */
static intptr_t vmjt_syscall(intptr_t *args)
{
	return args[0] * 1000 + args[1] * 3 - args[2] + (args[3] ^ 0x55);
}

/* ---- an assembler ---- */

#define VMJT_MEM	0x20000		/* the VM's memory, a power of two */
#define VMJT_CODE	65536

static byte vmjt_code[VMJT_CODE];
static int vmjt_len, vmjt_count;
static int vmjt_jtrg[64], vmjt_numJtrg;
static int vmjt_data[16], vmjt_numData;		/* the data segment, words */

static void vmjt_begin(void) { vmjt_len = vmjt_count = vmjt_numJtrg = vmjt_numData = 0; }

/* returns the instruction's index */
static int vmjt_op(int op)
{
	vmjt_code[vmjt_len++] = (byte)op;
	return vmjt_count++;
}

static int vmjt_op4(int op, int v)
{
	int i = vmjt_op(op);

	vmjt_code[vmjt_len++] = (byte)v;
	vmjt_code[vmjt_len++] = (byte)(v >> 8);
	vmjt_code[vmjt_len++] = (byte)(v >> 16);
	vmjt_code[vmjt_len++] = (byte)(v >> 24);
	return i;
}

static int vmjt_arg(int v)
{
	int i = vmjt_op(OP_ARG);

	vmjt_code[vmjt_len++] = (byte)v;
	return i;
}

/* a branch whose target is set later: returns where its operand is */
static int vmjt_branch(int op)
{
	vmjt_op4(op, 0);
	return vmjt_len - 4;
}

static void vmjt_target(int at, int ins)
{
	vmjt_code[at] = (byte)ins;
	vmjt_code[at + 1] = (byte)(ins >> 8);
	vmjt_code[at + 2] = (byte)(ins >> 16);
	vmjt_code[at + 3] = (byte)(ins >> 24);
}

/* vmMain's frame: ENTER 16, so argument k (0 = the command) is at 24 + 4k */
#define VMJT_FRAME	16
#define VMJT_ARG(k)	(VMJT_FRAME + 8 + 4 * (k))

/* ---- running a program both ways ---- */

typedef struct {
	vm_t	vm;
	byte	*mem;
	int	r;
	int	dropped;
} vmjtRun_t;

static vmjtRun_t vmjt_interp, vmjt_jit;
static byte vmjt_seed[VMJT_MEM];
static int vmjt_failures, vmjt_checks;
static const char *vmjt_what;

static void vmjt_header(vmHeader_t **out)
{
	static byte buf[sizeof(vmHeader_t) + sizeof(vmjt_data) + VMJT_CODE];
	vmHeader_t *h = (vmHeader_t *)buf;

	memset(h, 0, sizeof(*h));
	h->vmMagic = VM_MAGIC;
	h->instructionCount = vmjt_count;
	h->dataOffset = sizeof(vmHeader_t);
	h->dataLength = vmjt_numData * 4;
	memcpy(buf + h->dataOffset, vmjt_data, h->dataLength);
	h->codeOffset = h->dataOffset + h->dataLength;
	h->codeLength = vmjt_len;
	memcpy(buf + h->codeOffset, vmjt_code, vmjt_len);
	*out = h;
}

static void vmjt_load(vmjtRun_t *run, int compiled)
{
	vmHeader_t *h;
	vm_t *vm = &run->vm;

	if (vm->destroy)
		vm->destroy(vm);
	memset(vm, 0, sizeof(*vm));
	vmjt_loading = &vmjt_blocks[compiled];
	while (vmjt_loading->count)
		free(vmjt_loading->blocks[--vmjt_loading->count]);
	strcpy(vm->name, compiled ? "jit" : "interp");
	if (!run->mem)
		run->mem = (byte *)malloc(VMJT_MEM + 16);	/* loads may read 3 bytes past */
	vm->dataBase = run->mem;
	vm->dataMask = VMJT_MEM - 1;
	vm->dataAlloc = VMJT_MEM;
	vm->programStack = VMJT_MEM;
	vm->stackBottom = VMJT_MEM - PROGRAM_STACK_SIZE;
	vm->systemCall = vmjt_syscall;
	vm->instructionCount = vmjt_count;
	vm->codeLength = vmjt_len;
	vm->instructionPointers = (intptr_t *)vmjt_alloc(vmjt_count * sizeof(intptr_t));
	if (vmjt_numJtrg) {
		vm->numJumpTableTargets = vmjt_numJtrg;
		vm->jumpTableTargets = (byte *)vmjt_jtrg;
	}
	vmjt_header(&h);
	if (compiled) {
		VM_Compile(vm, h);
		if (!vm->compiled) {
			printf("FAIL: %s: the compiler refused the program\n", vmjt_what);
			vmjt_failures++;
		}
	} else {
		VM_PrepareInterpreter(vm, h);
	}
}

static void vmjt_prepare(const char *what)
{
	vmjt_what = what;
	vmjt_load(&vmjt_interp, 0);
	vmjt_load(&vmjt_jit, 1);
}

static void vmjt_call1(vmjtRun_t *run, const int *args)
{
	int a[MAX_VMMAIN_ARGS];
	int i;

	for (i = 0; i < MAX_VMMAIN_ARGS; i++)
		a[i] = args[i];
	memcpy(run->mem, vmjt_seed, VMJT_MEM);
	memcpy(run->mem, vmjt_data, vmjt_numData * 4);
	memset(run->mem + VMJT_MEM, 0, 16);
	run->vm.programStack = VMJT_MEM;
	currentVM = &run->vm;
	vmjt_dropped = 0;
	run->r = 0;
	if (!setjmp(vmjt_drop))
		run->r = run->vm.compiled ? VM_CallCompiled(&run->vm, a) : VM_CallInterpreted(&run->vm, a);
	run->dropped = vmjt_dropped;
}

/* runs the loaded program on both with args; 0 if they agree */
static int vmjt_call(int a1, int a2, int a3)
{
	int args[MAX_VMMAIN_ARGS] = { 0 };
	int bad = 0;

	args[1] = a1; args[2] = a2; args[3] = a3;
	vmjt_call1(&vmjt_interp, args);
	vmjt_call1(&vmjt_jit, args);
	vmjt_checks++;
	if (vmjt_interp.dropped != vmjt_jit.dropped)
		bad = 1;
	else if (!vmjt_interp.dropped && (vmjt_interp.r != vmjt_jit.r
		|| memcmp(vmjt_interp.mem, vmjt_jit.mem, VMJT_MEM)))
		bad = 1;
	if (bad) {
		vmjt_failures++;
		if (vmjt_failures <= 20)
			printf("FAIL: %s (%#x, %#x, %#x): interpreter %s%#x, compiled %s%#x%s\n",
				vmjt_what, a1, a2, a3,
				vmjt_interp.dropped ? "error " : "", vmjt_interp.r,
				vmjt_jit.dropped ? "error " : "", vmjt_jit.r,
				!vmjt_interp.dropped && !vmjt_jit.dropped && vmjt_interp.r == vmjt_jit.r
					? " (memory differs)" : "");
	}
	return bad;
}

static void vmjt_expect_error(void)
{
	if (!vmjt_interp.dropped) {
		vmjt_failures++;
		printf("FAIL: %s: no error\n", vmjt_what);
	}
}

/* ---- values ---- */

static int vmjt_fbits(float f) { int i; memcpy(&i, &f, 4); return i; }

static int vmjt_ints[] = {
	0, 1, -1, 2, -2, 3, 7, 31, 32, 33, 63, 255, 256, -256, 65535,
	0x7fffffff, (int)0x80000000, (int)0x80000001, 0x12345678, -0x12345678
};
static int vmjt_floats[20];
#define VMJT_N(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void vmjt_init_floats(void)
{
	static const float f[] = { 0.0f, 0.5f, 1.5f, 2.5f, -0.5f, -1.5f, -2.5f, 1.0f / 3.0f,
		1e-40f, 1e30f, -1e30f, 2147483648.0f, -2147483648.0f, 3e9f, 123.75f, -7.0f };
	int i;

	for (i = 0; i < VMJT_N(f); i++)
		vmjt_floats[i] = vmjt_fbits(f[i]);
	vmjt_floats[i++] = vmjt_fbits(-0.0f);
	vmjt_floats[i++] = 0x7fc00000;			/* NaN */
	vmjt_floats[i++] = vmjt_fbits(HUGE_VALF);
	vmjt_floats[i++] = vmjt_fbits(-HUGE_VALF);
}

/* ---- programs ---- */

static int vmjt_is_compare(int op) { return op >= OP_EQ && op <= OP_GEF; }

/* return a OP b, or for a compare 1 if it branches and 0 if not;
 * with constant c: return a OP c */
static void vmjt_build_binary(int op, int constant, int c)
{
	vmjt_begin();
	vmjt_op4(OP_ENTER, VMJT_FRAME);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1));
	vmjt_op(OP_LOAD4);
	if (constant) {
		vmjt_op4(OP_CONST, c);
	} else {
		vmjt_op4(OP_LOCAL, VMJT_ARG(2));
		vmjt_op(OP_LOAD4);
	}
	if (vmjt_is_compare(op)) {
		int at = vmjt_branch(op);

		vmjt_op4(OP_CONST, 0);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		vmjt_target(at, vmjt_op4(OP_CONST, 1));
	} else {
		vmjt_op(op);
	}
	vmjt_op4(OP_LEAVE, VMJT_FRAME);
}

static void vmjt_build_unary(int op)
{
	vmjt_begin();
	vmjt_op4(OP_ENTER, VMJT_FRAME);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1));
	vmjt_op(OP_LOAD4);
	vmjt_op(op);
	vmjt_op4(OP_LEAVE, VMJT_FRAME);
}

static const char *vmjt_opname(int op)
{
	static const char *const names[] = {
		"UNDEF", "IGNORE", "BREAK", "ENTER", "LEAVE", "CALL", "PUSH", "POP", "CONST", "LOCAL",
		"JUMP", "EQ", "NE", "LTI", "LEI", "GTI", "GEI", "LTU", "LEU", "GTU", "GEU",
		"EQF", "NEF", "LTF", "LEF", "GTF", "GEF", "LOAD1", "LOAD2", "LOAD4",
		"STORE1", "STORE2", "STORE4", "ARG", "BLOCK_COPY", "SEX8", "SEX16", "NEGI",
		"ADD", "SUB", "DIVI", "DIVU", "MODI", "MODU", "MULI", "MULU", "BAND", "BOR",
		"BXOR", "BCOM", "LSH", "RSHI", "RSHU", "NEGF", "ADDF", "SUBF", "DIVF", "MULF",
		"CVIF", "CVFI" };

	return op >= 0 && op < VMJT_N(names) ? names[op] : "?";
}

static void vmjt_test_binary(const char *name, const int *ops, int nops, const int *vals, int nvals)
{
	int before = vmjt_failures, o, a, b;
	char what[64];

	for (o = 0; o < nops; o++) {
		sprintf(what, "%s %s", name, vmjt_opname(ops[o]));
		vmjt_build_binary(ops[o], 0, 0);
		vmjt_prepare(what);
		for (a = 0; a < nvals; a++)
			for (b = 0; b < nvals; b++)
				vmjt_call(vals[a], vals[b], 0);
		sprintf(what, "%s %s, constant", name, vmjt_opname(ops[o]));
		for (b = 0; b < nvals; b++) {
			vmjt_build_binary(ops[o], 1, vals[b]);
			vmjt_prepare(what);
			for (a = 0; a < nvals; a++)
				vmjt_call(vals[a], 0, 0);
		}
	}
	printf("%s %s\n", vmjt_failures == before ? "ok  " : "FAIL", name);
}

static void vmjt_test_unary(void)
{
	static const int ops[] = { OP_NEGI, OP_BCOM, OP_SEX8, OP_SEX16, OP_CVIF };
	static const int fops[] = { OP_NEGF, OP_CVFI };
	int before = vmjt_failures, o, a;

	for (o = 0; o < VMJT_N(ops); o++) {
		vmjt_build_unary(ops[o]);
		vmjt_prepare(vmjt_opname(ops[o]));
		for (a = 0; a < VMJT_N(vmjt_ints); a++)
			vmjt_call(vmjt_ints[a], 0, 0);
	}
	for (o = 0; o < VMJT_N(fops); o++) {
		vmjt_build_unary(fops[o]);
		vmjt_prepare(vmjt_opname(fops[o]));
		for (a = 0; a < VMJT_N(vmjt_floats); a++)
			vmjt_call(vmjt_floats[a], 0, 0);
	}
	printf("%s unary integer and float instructions\n", vmjt_failures == before ? "ok  " : "FAIL");
}

/* a float cast to an int in the game's C loses its fraction, as anywhere in C */
static void vmjt_test_truncates(void)
{
	static const float vals[] = { 8.8f, -8.8f, 2.5f, 3.5f, -0.75f, 0.99f, -7.0f, 123456.7f };
	static const int want[] = { 8, -8, 2, 3, 0, 0, -7, 123456 };
	int before = vmjt_failures, i;

	vmjt_build_unary(OP_CVFI);
	vmjt_prepare("CVFI");
	for (i = 0; i < VMJT_N(vals); i++) {
		if (!vmjt_call(vmjt_fbits(vals[i]), 0, 0) && vmjt_interp.r != want[i]) {
			vmjt_failures++;
			printf("FAIL: CVFI %f gives %d, not %d\n", vals[i], vmjt_interp.r, want[i]);
		}
	}
	printf("%s float to int goes towards zero\n", vmjt_failures == before ? "ok  " : "FAIL");
}

/* loads of each size at an address, from a register and from a constant;
 * stores of each size; addresses past the memory wrap with the mask */
static void vmjt_test_memory(void)
{
	static const int addrs[] = { 0, 1, 2, 3, 0x100, 0x1fffc, 0x1fffd, 0x1ffff, 0x20000,
		0x20005, -4, -1, 0x7ffffff0, 0x12345 };
	static const int loads[] = { OP_LOAD1, OP_LOAD2, OP_LOAD4 };
	static const int stores[] = { OP_STORE1, OP_STORE2, OP_STORE4 };
	int before = vmjt_failures, o, a;

	for (o = 0; o < 3; o++) {
		vmjt_build_unary(loads[o]);
		vmjt_prepare("load");
		for (a = 0; a < VMJT_N(addrs); a++)
			vmjt_call(addrs[a], 0, 0);
		for (a = 0; a < VMJT_N(addrs); a++) {
			vmjt_begin();
			vmjt_op4(OP_ENTER, VMJT_FRAME);
			vmjt_op4(OP_CONST, addrs[a]);
			vmjt_op(loads[o]);
			vmjt_op4(OP_LEAVE, VMJT_FRAME);
			vmjt_prepare("load from a constant address");
			vmjt_call(0, 0, 0);
		}
		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		vmjt_op4(OP_LOCAL, VMJT_ARG(1));
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_LOCAL, VMJT_ARG(2));
		vmjt_op(OP_LOAD4);
		vmjt_op(stores[o]);
		vmjt_op4(OP_CONST, 0);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		vmjt_prepare("store");
		for (a = 0; a < VMJT_N(addrs); a++)
			vmjt_call(addrs[a], 0x89abcdef, 0);
	}
	printf("%s loads and stores, wrapped by the mask\n", vmjt_failures == before ? "ok  " : "FAIL");
}

/* f(x) = x + 1 through ARG; fib(n) recursively; system calls; a call
 * through a computed address; out of range calls */
static void vmjt_test_calls(void)
{
	int before = vmjt_failures, f, fib, at, a;

	/* main: return f(a1) + syscall 2 (a1, a2, a3) */
	vmjt_begin();
	vmjt_op4(OP_ENTER, VMJT_FRAME + 16);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_arg(8);
	at = vmjt_len + 1;
	vmjt_op4(OP_CONST, 0);				/* f */
	vmjt_op(OP_CALL);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_arg(8);
	vmjt_op4(OP_LOCAL, VMJT_ARG(2) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_arg(12);
	vmjt_op4(OP_LOCAL, VMJT_ARG(3) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_arg(16);
	vmjt_op4(OP_CONST, -1 - 2);			/* system call 2 */
	vmjt_op(OP_CALL);
	vmjt_op(OP_ADD);
	vmjt_op4(OP_LEAVE, VMJT_FRAME + 16);
	f = vmjt_op4(OP_ENTER, 8);
	vmjt_op4(OP_LOCAL, 16);
	vmjt_op(OP_LOAD4);
	vmjt_op4(OP_CONST, 1);
	vmjt_op(OP_ADD);
	vmjt_op4(OP_LEAVE, 8);
	vmjt_target(at, f);
	vmjt_prepare("call and system call");
	for (a = 0; a < VMJT_N(vmjt_ints); a++)
		vmjt_call(vmjt_ints[a], vmjt_ints[(a + 3) % VMJT_N(vmjt_ints)], a);

	/* main: return fib(a1), fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2) */
	vmjt_begin();
	vmjt_op4(OP_ENTER, VMJT_FRAME + 16);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_arg(8);
	at = vmjt_len + 1;
	vmjt_op4(OP_CONST, 0);
	vmjt_op(OP_CALL);
	vmjt_op4(OP_LEAVE, VMJT_FRAME + 16);
	fib = vmjt_op4(OP_ENTER, 16);
	vmjt_target(at, fib);
	{
		int ge, back;

		vmjt_op4(OP_LOCAL, 24);
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_CONST, 2);
		ge = vmjt_branch(OP_GEI);
		vmjt_op4(OP_LOCAL, 24);
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_LEAVE, 16);
		vmjt_target(ge, vmjt_op4(OP_LOCAL, 24));
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_CONST, 1);
		vmjt_op(OP_SUB);
		vmjt_arg(8);
		back = vmjt_len + 1;
		vmjt_op4(OP_CONST, 0);
		vmjt_op(OP_CALL);
		vmjt_target(back, fib);
		vmjt_op4(OP_LOCAL, 24);
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_CONST, 2);
		vmjt_op(OP_SUB);
		vmjt_arg(8);
		back = vmjt_len + 1;
		vmjt_op4(OP_CONST, 0);
		vmjt_op(OP_CALL);
		vmjt_target(back, fib);
		vmjt_op(OP_ADD);
		vmjt_op4(OP_LEAVE, 16);
	}
	vmjt_prepare("recursion");
	for (a = 0; a < 16; a++)
		vmjt_call(a, 0, 0);

	/* main: call the address in a1 with a2: a function, a system call
	 * or out of range */
	vmjt_begin();
	vmjt_op4(OP_ENTER, VMJT_FRAME + 16);
	vmjt_op4(OP_LOCAL, VMJT_ARG(2) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_arg(8);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1) + 16);
	vmjt_op(OP_LOAD4);
	vmjt_op(OP_CALL);
	vmjt_op4(OP_LEAVE, VMJT_FRAME + 16);
	f = vmjt_op4(OP_ENTER, 8);
	vmjt_op4(OP_LOCAL, 16);
	vmjt_op(OP_LOAD4);
	vmjt_op4(OP_CONST, 3);
	vmjt_op(OP_MULI);
	vmjt_op4(OP_LEAVE, 8);
	vmjt_prepare("computed call");
	vmjt_call(f, 14, 0);
	vmjt_call(-1 - 7, 14, 0);
	vmjt_call(vmjt_count, 14, 0);
	vmjt_call(0x7fffffff, 14, 0);
	printf("%s calls, recursion, system calls, errors\n", vmjt_failures == before ? "ok  " : "FAIL");
}

/* a jump through a table of targets, in range and out of it, with and
 * without the table's list of targets; a block copy */
static void vmjt_test_jumps(void)
{
	int before = vmjt_failures, pass, a, t0, t1, t2;

	for (pass = 0; pass < 2; pass++) {
		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		vmjt_op4(OP_LOCAL, VMJT_ARG(1));
		vmjt_op(OP_LOAD4);
		vmjt_op(OP_JUMP);
		t0 = vmjt_op4(OP_CONST, 10);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		t1 = vmjt_op4(OP_CONST, 20);
		vmjt_op4(OP_LOCAL, VMJT_ARG(2));
		vmjt_op(OP_LOAD4);
		vmjt_op(OP_ADD);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		t2 = vmjt_op4(OP_LOCAL, VMJT_ARG(2));
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		if (pass) {
			vmjt_jtrg[0] = t0; vmjt_jtrg[1] = t1; vmjt_jtrg[2] = t2;
			vmjt_numJtrg = 3;
		}
		vmjt_prepare(pass ? "jump table" : "jump without a target list");
		vmjt_call(t0, 5, 0);
		vmjt_call(t1, 5, 0);
		vmjt_call(t2, 5, 0);
		vmjt_call(vmjt_count, 5, 0);
		vmjt_call(-1, 5, 0);
	}

	/* a switch with its table in the data, listed and not; each case is where
	 * the compiler would take two instructions as one, and a case comes from
	 * the one before it as well, with something left in registers */
	for (pass = 0; pass < 2; pass++) {
		int end;

		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		vmjt_op4(OP_LOCAL, 8);
		vmjt_op4(OP_LOCAL, VMJT_ARG(2));
		vmjt_op(OP_LOAD4);
		vmjt_op(OP_STORE4);
		vmjt_op4(OP_LOCAL, 8);			/* what is under the switch */
		vmjt_op4(OP_LOCAL, 8);
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_LOCAL, VMJT_ARG(1));
		vmjt_op(OP_LOAD4);
		vmjt_op4(OP_CONST, 2);
		vmjt_op(OP_LSH);
		vmjt_op4(OP_CONST, 4);			/* the table, after a word */
		vmjt_op(OP_ADD);
		vmjt_op(OP_LOAD4);
		vmjt_op(OP_JUMP);
		t0 = vmjt_op4(OP_CONST, 3);
		vmjt_op(OP_ADD);
		t1 = vmjt_op4(OP_CONST, 5);
		vmjt_op(OP_MULI);
		t2 = vmjt_op(OP_SUB);			/* by the address under it */
		vmjt_op4(OP_LOCAL, 8);
		vmjt_op(OP_SUB);
		vmjt_op4(OP_CONST, 0);
		vmjt_op(OP_JUMP);
		end = vmjt_op4(OP_LEAVE, VMJT_FRAME);
		vmjt_target(vmjt_len - 5 - 1 - 4, end);
		vmjt_data[0] = -1; vmjt_data[1] = t0; vmjt_data[2] = t1; vmjt_data[3] = t2;
		vmjt_numData = 4;
		if (pass) {
			vmjt_jtrg[0] = t0; vmjt_jtrg[1] = t1; vmjt_jtrg[2] = t2;
			vmjt_numJtrg = 3;
		}
		vmjt_prepare(pass ? "a switch, its targets listed" : "a switch, its targets in the data");
		for (a = 0; a < 3; a++) {
			static const int want[3] = { -40, -25, -5 };

			vmjt_call(a, 5, 0);
			if (vmjt_interp.dropped || vmjt_interp.r != want[a]) {
				vmjt_failures++;
				printf("FAIL: %s: case %d gives %d\n", vmjt_what, a, vmjt_interp.r);
			}
		}
		vmjt_call(-1, 5, 0);
	}

	/* copy a2 bytes from a3 to a1 */
	vmjt_begin();
	vmjt_op4(OP_ENTER, VMJT_FRAME);
	vmjt_op4(OP_LOCAL, VMJT_ARG(1));
	vmjt_op(OP_LOAD4);
	vmjt_op4(OP_LOCAL, VMJT_ARG(3));
	vmjt_op(OP_LOAD4);
	vmjt_op4(OP_BLOCK_COPY, 64);
	vmjt_op4(OP_CONST, 0);
	vmjt_op4(OP_LEAVE, VMJT_FRAME);
	vmjt_prepare("block copy");
	for (a = 0; a < 4; a++)
		vmjt_call(0x100 + a * 0x40, 0, 0x1000 + a * 7);
	vmjt_call(0x1fff0, 0, 0x100);
	printf("%s jumps and block copies\n", vmjt_failures == before ? "ok  " : "FAIL");
}

/* damaged programs, which are to end in an error in both, not write outside of
 * the VM's memory: calls with the program stack below it or above it, from
 * frames of any size, and code that runs off its end */
static void vmjt_test_damaged(void)
{
	static const int frames[] = { 0x10000, 0x7000, 16, 0x7ffffff0 };
	static const int leaves[] = { 0x10008, 0x1000, (int)0x80000000, 0x7ffffff0 };
	int before = vmjt_failures, i, at, sys;

	/* f() { f(); } */
	for (i = 0; i < VMJT_N(frames); i++) {
		vmjt_begin();
		vmjt_op4(OP_ENTER, frames[i]);
		vmjt_op4(OP_CONST, 0);
		vmjt_op(OP_CALL);
		vmjt_op4(OP_LEAVE, frames[i]);
		vmjt_prepare("endless recursion");
		vmjt_call(0, 0, 0);
		vmjt_expect_error();
	}

	/* for (;;) f(); with an f that leaves more than it entered, and a system
	 * call or none */
	for (i = 0; i < VMJT_N(leaves) * 2; i++) {
		sys = i & 1;
		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		at = vmjt_op4(OP_CONST, sys ? 9 : 6);
		vmjt_op(OP_CALL);
		vmjt_op(OP_POP);
		if (sys) {
			vmjt_op4(OP_CONST, -1 - 2);
			vmjt_op(OP_CALL);
			vmjt_op(OP_POP);
		}
		vmjt_op4(OP_CONST, at);
		vmjt_op(OP_JUMP);
		vmjt_op4(OP_ENTER, 8);
		vmjt_op4(OP_CONST, 0);
		vmjt_op4(OP_LEAVE, leaves[i >> 1]);
		vmjt_prepare("unbalanced return");
		vmjt_call(0, 0, 0);
		vmjt_expect_error();
	}

	/* a branch to the end, and none */
	for (i = 0; i < 2; i++) {
		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		vmjt_op4(OP_CONST, 1);
		vmjt_op4(OP_CONST, 1);
		at = vmjt_branch(i ? OP_EQ : OP_NE);
		vmjt_op4(OP_LOCAL, 8);
		vmjt_target(at, vmjt_count);
		vmjt_prepare("off the end");
		vmjt_call(0, 0, 0);
		vmjt_expect_error();
	}

	/* loops without end: a jump to itself, one with a compare of each kind, and
	 * one through a computed jump. Those that end do so. */
	for (i = 0; i < 7; i++) {
		int loop;

		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		loop = vmjt_op4(OP_CONST, 0);
		if (i == 0) {
			vmjt_op(OP_POP);
			vmjt_op4(OP_CONST, loop);
			vmjt_op(OP_JUMP);
		} else if (i == 6) {
			/* with a system call: the jumps alone would be fewer */
			vmjt_op(OP_POP);
			vmjt_op4(OP_CONST, -1 - 2);
			vmjt_op(OP_CALL);
			vmjt_op(OP_POP);
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op(OP_LOAD4);
			vmjt_op4(OP_CONST, 2);
			vmjt_op(OP_SUB);
			vmjt_op(OP_STORE4);
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op(OP_LOAD4);
			vmjt_op4(OP_CONST, 0);
			vmjt_op4(OP_NE, loop);
		} else if (i == 1) {
			vmjt_op4(OP_CONST, 0);
			vmjt_op4(OP_EQ, loop);
		} else if (i == 2) {
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op(OP_LOAD4);
			vmjt_op4(OP_LEU, loop);
		} else if (i == 3) {
			vmjt_op4(OP_CONST, 0);
			vmjt_op4(OP_EQF, loop);
		} else if (i == 4) {
			vmjt_op(OP_POP);
			vmjt_op4(OP_LOCAL, VMJT_ARG(2));
			vmjt_op(OP_LOAD4);
			vmjt_op(OP_JUMP);
		} else {
			/* a1 counts down to 0, then its address is the result */
			vmjt_op(OP_POP);
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op(OP_LOAD4);
			vmjt_op4(OP_CONST, 1);
			vmjt_op(OP_SUB);
			vmjt_op(OP_STORE4);
			vmjt_op4(OP_LOCAL, VMJT_ARG(1));
			vmjt_op(OP_LOAD4);
			vmjt_op4(OP_CONST, 0);
			vmjt_op4(OP_NE, loop);
		}
		vmjt_op4(OP_CONST, 7);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		vmjt_prepare(i == 5 ? "a long loop" : "loop without end");
		vmjt_call(VM_LOOP_LIMIT - 10, loop, 0);
		if (i == 5) {
			if (vmjt_interp.dropped || vmjt_interp.r != 7) {
				vmjt_failures++;
				printf("FAIL: a long loop is taken for one without end\n");
			}
			vmjt_call(VM_LOOP_LIMIT + 10, loop, 0);
		}
		vmjt_expect_error();
	}

	/* more taken off the operand stack than there was, then a constant left
	 * above its top, for a compare, a sum and a call */
	for (i = 0; i < 3; i++) {
		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		vmjt_op(OP_POP);
		if (i < 2) {
			vmjt_op4(OP_CONST, 0x41414141);
			if (i)
				vmjt_op(OP_ADD);
			else
				vmjt_op4(OP_EQ, 4);
		} else {
			vmjt_op4(OP_CONST, 5);
			vmjt_op(OP_CALL);
		}
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		vmjt_op4(OP_ENTER, 8);
		vmjt_op4(OP_LEAVE, 8);
		vmjt_prepare("operand stack underflow");
		vmjt_call(0, 0, 0);
		vmjt_expect_error();
	}

	/* a frame's return position overwritten: compiled code does not read it,
	 * the interpreter takes none that is not after a CALL */
	for (i = 0; i < 40; i++) {
		int args[MAX_VMMAIN_ARGS] = { 0 };

		vmjt_begin();
		vmjt_op4(OP_ENTER, VMJT_FRAME);
		vmjt_op4(OP_CONST, 5);
		vmjt_op(OP_CALL);
		vmjt_op4(OP_LEAVE, VMJT_FRAME);
		vmjt_op4(OP_CONST, 0x12345678);
		vmjt_op4(OP_ENTER, 8);
		vmjt_op4(OP_LOCAL, 8);
		vmjt_op4(OP_CONST, i == 39 ? 0x7fffffff : i - 2);
		vmjt_op(OP_STORE4);
		vmjt_op4(OP_CONST, 7);
		vmjt_op4(OP_LEAVE, 8);
		vmjt_prepare("overwritten return position");
		vmjt_call1(&vmjt_interp, args);
		/* 5 is the right one, -1 ends the call */
		if (!vmjt_interp.dropped && i - 2 != 5 && i - 2 != -1) {
			vmjt_failures++;
			printf("FAIL: the interpreter returned to %d\n", i - 2);
		}
		vmjt_checks++;
	}
	printf("%s damaged programs end in an error\n", vmjt_failures == before ? "ok  " : "FAIL");
}

int main(void)
{
	static const int intops[] = { OP_ADD, OP_SUB, OP_MULI, OP_MULU, OP_DIVI, OP_DIVU,
		OP_MODI, OP_MODU, OP_BAND, OP_BOR, OP_BXOR, OP_LSH, OP_RSHI, OP_RSHU,
		OP_EQ, OP_NE, OP_LTI, OP_LEI, OP_GTI, OP_GEI, OP_LTU, OP_LEU, OP_GTU, OP_GEU };
	static const int floatops[] = { OP_ADDF, OP_SUBF, OP_MULF, OP_DIVF,
		OP_EQF, OP_NEF, OP_LTF, OP_LEF, OP_GTF, OP_GEF };
	int i;

	for (i = 0; i < VMJT_MEM; i++)
		vmjt_seed[i] = (byte)(i * 131 + (i >> 8) * 7);
	vmjt_init_floats();

	vmjt_test_binary("integer instructions", intops, VMJT_N(intops), vmjt_ints, VMJT_N(vmjt_ints));
	vmjt_test_binary("float instructions", floatops, VMJT_N(floatops), vmjt_floats, VMJT_N(vmjt_floats));
	vmjt_test_unary();
	vmjt_test_truncates();
	vmjt_test_memory();
	vmjt_test_calls();
	vmjt_test_jumps();
	vmjt_test_damaged();

	if (vmjt_failures) {
		printf("%d of %d calls differ\n", vmjt_failures, vmjt_checks);
		return 1;
	}
	printf("ok   vm_jit_test: %d calls, compiled the same as interpreted\n", vmjt_checks);
	return 0;
}
#endif
