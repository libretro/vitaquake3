/* TargetConditionals.h: the stand-in for Metal (mtlsim.h) is a Mac. */
#ifndef MTLSIM_TARGETCONDITIONALS_H
#define MTLSIM_TARGETCONDITIONALS_H
#define TARGET_OS_MAC    1
#define TARGET_OS_IPHONE 0
/* A Mac's system headers may have brought this in, from libdispatch's: what the
 * core declares of it itself has to go with that. */
#include <stddef.h>
typedef struct dispatch_data_s *dispatch_data_t;
typedef struct dispatch_queue_s *dispatch_queue_t;
dispatch_data_t dispatch_data_create( const void *buffer, size_t size, dispatch_queue_t queue,
	void ( *destructor )( void ) );

#endif
