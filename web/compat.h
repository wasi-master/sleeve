/* Put in front of every file of the browser demo. A page has no threads, no
 * other programs and no sockets: this stands in for them. */
#ifndef WEB_COMPAT_H
#define WEB_COMPAT_H
#define _WASI_EMULATED_SIGNAL
#define _WASI_EMULATED_PROCESS_CLOCKS
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>

/* Threads run when the page is between two turns (web_threads_run), from start
 * to end in one go. One that waits for work ends there instead, and is started
 * again when someone signals. */
typedef void *(*WebThread)(void *);
int  web_thread(WebThread fn, void *arg);
void web_wake(void);
extern int web_waited_;
#undef pthread_create
#define pthread_create(t, a, fn, arg) ((void)(t), web_thread((fn), (arg)))
#define pthread_detach(t) ((void)(t), 0)
#define pthread_join(t, r) ((void)(t), 0)
#define pthread_mutex_lock(m) ((void)(m), 0)
#define pthread_mutex_trylock(m) ((void)(m), 0)
#define pthread_mutex_unlock(m) ((void)(m), 0)
#define pthread_cond_wait(c, m) return (web_waited_ = 1, NULL)
#define pthread_cond_timedwait(c, m, ts) (web_waited_ = 1, 110)
#define pthread_cond_signal(c) web_wake()
#define pthread_cond_broadcast(c) web_wake()

/* Other programs: popen answers for the Kindle's own (web/os.c). */
FILE *web_popen(const char *cmd);
int   web_pclose(FILE *f);
#define popen(cmd, mode) web_popen(cmd)
#define pclose(f) web_pclose(f)
static inline pid_t fork(void) { return -1; }
static inline pid_t setsid(void) { return -1; }
static inline int pipe(int fd[2]) { (void)fd; return -1; }
static inline int dup2(int a, int b) { (void)a; (void)b; return -1; }
static inline int kill(pid_t p, int s) { (void)p; (void)s; return -1; }
int execl(const char *p, const char *a, ...);
int execlp(const char *p, const char *a, ...);
int execv(const char *p, char *const a[]);

/* Sleeping would hold the page up. */
#define usleep(us) ((void)(us), 0)
#define sleep(s) ((void)(s), 0)

/* How full the drive is. */
#include <sys/statvfs.h>
int web_statvfs(const char *p, struct statvfs *v);
#define statvfs(p, v) web_statvfs(p, v)

/* The clock on the wall: wasi has no time zones. */
struct tm *web_localtime_r(const time_t *t, struct tm *out);
struct tm *web_localtime(const time_t *t);
#define localtime_r web_localtime_r
#define localtime web_localtime

int socket(int, int, int);
int connect(int, const struct sockaddr *, socklen_t);
int bind(int, const struct sockaddr *, socklen_t);
int listen(int, int);
int setsockopt(int, int, int, const void *, socklen_t);
ssize_t sendto(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
ssize_t recvfrom(int, void *, size_t, int, struct sockaddr *, socklen_t *);
#ifndef SO_BROADCAST
#define SO_BROADCAST 6
#endif
struct in_addr;
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif
#endif
