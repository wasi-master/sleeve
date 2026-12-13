#ifndef WEB_WAIT_H
#define WEB_WAIT_H
#include <sys/types.h>
pid_t waitpid(pid_t, int *, int);
#define WNOHANG 1
#endif
