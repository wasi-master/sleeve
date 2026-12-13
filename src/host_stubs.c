/* Stand-ins so the UI can be built and rendered on a desktop (./build-host.sh). */
#include "common.h"
#include "input.h"

int  input_open(int w, int h) { (void)w; (void)h; return -1; }
int  input_pollfds(struct pollfd *fds, int max) { (void)fds; (void)max; return 0; }
int  input_read(InputEvent *ev, int max) { (void)ev; (void)max; return 0; }
void input_close(void) {}
int  daemon_main(int argc, char **argv) { (void)argc; (void)argv; return 1; }
void input_rollover(int on) { (void)on; }
