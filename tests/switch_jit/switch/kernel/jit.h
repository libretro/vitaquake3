/* libnx's jit.h, for vm_jit_test on ARM64 Linux and Android: as the Switch
 * does it, the memory is mapped twice, writable at one address and executable
 * at another. Its executable side cannot be written, and its writable side is
 * gone once it is made executable, so code that takes one for the other
 * crashes. */

#ifndef SWITCH_JIT_STUB_H
#define SWITCH_JIT_STUB_H

#include <stddef.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <switch/result.h>

typedef struct {
	size_t	size;
	void	*rx_addr;
	void	*rw_addr;
	int	handle;
} Jit;

static Result jitCreate( Jit *j, size_t size ) {
	j->size = ( size + 0xffff ) & ~(size_t)0xffff;
	j->handle = (int)syscall( SYS_memfd_create, "jit", 0 );
	if ( j->handle < 0 || ftruncate( j->handle, (off_t)j->size ) != 0 )
		return 1;
	j->rw_addr = mmap( NULL, j->size, PROT_NONE, MAP_SHARED, j->handle, 0 );
	j->rx_addr = mmap( NULL, j->size, PROT_NONE, MAP_SHARED, j->handle, 0 );
	return j->rw_addr == MAP_FAILED || j->rx_addr == MAP_FAILED;
}

static Result jitTransitionToWritable( Jit *j ) {
	return mprotect( j->rw_addr, j->size, PROT_READ | PROT_WRITE ) != 0;
}

static Result jitTransitionToExecutable( Jit *j ) {
	if ( mprotect( j->rw_addr, j->size, PROT_NONE ) != 0
		|| mprotect( j->rx_addr, j->size, PROT_READ | PROT_EXEC ) != 0 )
		return 1;
	__builtin___clear_cache( (char *)j->rx_addr, (char *)j->rx_addr + j->size );
	return 0;
}

static Result jitClose( Jit *j ) {
	munmap( j->rw_addr, j->size );
	munmap( j->rx_addr, j->size );
	return close( j->handle ) != 0;
}

static void *jitGetRwAddr( Jit *j ) { return j->rw_addr; }
static void *jitGetRxAddr( Jit *j ) { return j->rx_addr; }

#endif
