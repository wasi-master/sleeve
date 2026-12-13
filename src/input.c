#include "input.h"
#include "common.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <fcntl.h>
#include <linux/input.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BITS_LONG (sizeof(long) * 8)
#define TEST_BIT(b, arr) (((arr)[(b) / BITS_LONG] >> ((b) % BITS_LONG)) & 1)

static int touch_fd = -1, power_fd = -1;
static int sw, sh;
static struct input_absinfo ax, ay;
static int debug_;
#define SLOTS 10
static struct { int live, x, y; } fing[SLOTS];
static int slot, prim, next_prim = -1, tracked, down, moved, rollover;

void input_rollover(int on) { rollover = on; }

int input_open(int screen_w, int screen_h)
{
    sw = screen_w;
    sh = screen_h;
    debug_ = getenv("SLEEVE_DEBUG_INPUT") != NULL;
    for (int n = 0; n < 16; n++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/input/event%d", n);
        int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[80] = { 0 };
        ioctl(fd, EVIOCGNAME(sizeof name), name);
        unsigned long absb[(ABS_MAX + BITS_LONG) / BITS_LONG] = { 0 };
        unsigned long keyb[(KEY_MAX + BITS_LONG) / BITS_LONG] = { 0 };
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof absb), absb);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keyb), keyb);
        if (touch_fd < 0 && TEST_BIT(ABS_MT_POSITION_X, absb)) {
            touch_fd = fd;
            ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax);
            ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay);
            int g = ioctl(fd, EVIOCGRAB, 1);
            logmsg("touch: %s (%s) x %d..%d y %d..%d, grab %s", p, name, ax.minimum, ax.maximum, ay.minimum,
                   ay.maximum, g ? strerror(errno) : "ok");
        } else if (power_fd < 0 && strstr(name, "pwrkey") && TEST_BIT(KEY_POWER, keyb)) {
            power_fd = fd;
            int g = ioctl(fd, EVIOCGRAB, 1);
            logmsg("power: %s (%s), grab %s", p, name, g ? strerror(errno) : "ok");
        } else {
            close(fd);
        }
    }
    return touch_fd >= 0 ? 0 : -1;
}

int input_pollfds(struct pollfd *fds, int max)
{
    int n = 0;
    if (touch_fd >= 0 && n < max) fds[n++] = (struct pollfd){ touch_fd, POLLIN, 0 };
    if (power_fd >= 0 && n < max) fds[n++] = (struct pollfd){ power_fd, POLLIN, 0 };
    return n;
}

static int scale(int v, const struct input_absinfo *a, int size)
{
    int span = a->maximum - a->minimum;
    if (span <= 0) return v;
    return (int)((long)(v - a->minimum) * (size - 1) / span);
}

int input_read(InputEvent *ev, int max)
{
    int n = 0;
    struct input_event e[64];
    ssize_t r;
    while (power_fd >= 0 && (r = read(power_fd, e, sizeof e)) > 0) {
        for (int i = 0; i < r / (ssize_t)sizeof e[0]; i++)
            if (e[i].type == EV_KEY && e[i].code == KEY_POWER && e[i].value == 1 && n < max)
                ev[n++] = (InputEvent){ IN_POWER, 0, 0 };
    }
    while (touch_fd >= 0 && (r = read(touch_fd, e, sizeof e)) > 0) {
        for (int i = 0; i < r / (ssize_t)sizeof e[0]; i++) {
            struct input_event *x = &e[i];
            if (debug_) logmsg("ev %d %d %d", x->type, x->code, x->value);
            if (x->type == EV_ABS) {
                switch (x->code) {
                case ABS_MT_SLOT: slot = x->value >= 0 && x->value < SLOTS ? x->value : SLOTS - 1; break;
                case ABS_MT_TRACKING_ID:
                    tracked = 1;
                    fing[slot].live = x->value >= 0;
                    if (x->value >= 0) {
                        if (!down && !fing[prim].live) prim = slot;
                        else if (rollover && slot != prim) next_prim = slot;
                    } else if (slot == next_prim && !down) next_prim = -1;
                    break;
                case ABS_MT_POSITION_X: fing[slot].x = scale(x->value, &ax, sw); if (slot == prim) moved = 1; break;
                case ABS_MT_POSITION_Y: fing[slot].y = scale(x->value, &ay, sh); if (slot == prim) moved = 1; break;
                }
            } else if (x->type == EV_KEY && x->code == BTN_TOUCH) {
                if (!x->value) for (int k = 0; k < SLOTS; k++) fing[k].live = 0;
                else if (!tracked) fing[prim].live = 1;
            } else if (x->type == EV_SYN && x->code == SYN_REPORT && n + 3 < max) {
                if (next_prim >= 0) {
                    if (!down && fing[prim].live) { down = 1; ev[n++] = (InputEvent){ IN_DOWN, fing[prim].x, fing[prim].y }; }
                    if (down) { down = 0; ev[n++] = (InputEvent){ IN_UP, fing[prim].x, fing[prim].y }; }
                    prim = next_prim;
                    next_prim = -1;
                }
                int on = fing[prim].live, px = fing[prim].x, py = fing[prim].y;
                if (on && !down) { down = 1; ev[n++] = (InputEvent){ IN_DOWN, px, py }; }
                else if (!on && down) { down = 0; ev[n++] = (InputEvent){ IN_UP, px, py }; }
                else if (on && moved) ev[n++] = (InputEvent){ IN_MOVE, px, py };
                moved = 0;
            }
        }
    }
    return n;
}

void input_close(void)
{
    if (touch_fd >= 0) { ioctl(touch_fd, EVIOCGRAB, 0); close(touch_fd); }
    if (power_fd >= 0) { ioctl(power_fd, EVIOCGRAB, 0); close(power_fd); }
    touch_fd = power_fd = -1;
}
