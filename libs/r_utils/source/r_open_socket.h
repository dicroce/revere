#ifndef _r_utils_r_open_socket_h
#define _r_utils_r_open_socket_h

#include "r_utils/r_socket.h"

namespace r_utils
{

// ::socket(), but a program this process starts doesn't inherit it. With an
// inherited listening socket such a program would hold the port after this
// process has crashed or was killed. kInvalidSock if there's no socket to be had.
sock_t open_socket( int af, int type, int protocol );

}

#endif
