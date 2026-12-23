/* libnx's result.h, for switch/kernel/jit.h beside this. */

#ifndef SWITCH_RESULT_STUB_H
#define SWITCH_RESULT_STUB_H

typedef unsigned Result;
#define R_FAILED( r )		( ( r ) != 0 )
#define R_SUCCEEDED( r )	( ( r ) == 0 )

#endif
