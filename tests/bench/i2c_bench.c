// I2C latency through i2c-dev, in the shape ArduPilot uses: one I2C_RDWR
// with a register-address write and a read (repeated START).
//
//   i2c_bench -d /dev/i2c-N -a ADDR [-r REG] [-l LEN] [-n N]
//
// Prints the per-call latency and how many calls failed. With no device at
// ADDR every call fails with a NACK; the timing then shows how fast the
// adapter reports that.
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static int cmpd(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    const char *dev = NULL;
    int addr = -1, reg = 0, len = 6, n = 300, opt;
    while ((opt = getopt(argc, argv, "d:a:r:l:n:")) != -1) {
        if (opt == 'd') dev = optarg;
        else if (opt == 'a') addr = strtol(optarg, NULL, 0);
        else if (opt == 'r') reg = strtol(optarg, NULL, 0);
        else if (opt == 'l') len = atoi(optarg);
        else if (opt == 'n') n = atoi(optarg);
    }
    if (!dev || addr < 0 || len < 1 || len > 256) {
        fprintf(stderr, "usage: %s -d /dev/i2c-N -a ADDR [-r REG] [-l LEN] [-n N]\n", argv[0]);
        return 2;
    }
    int fd = open(dev, O_RDWR);
    if (fd < 0) { perror(dev); return 1; }

    double *t = calloc(n, sizeof(*t));
    uint8_t r = reg, buf[256];
    int fails = 0, last_errno = 0;
    for (int i = 0; i < n; i++) {
        struct i2c_msg m[2] = {
            { .addr = addr, .flags = 0, .len = 1, .buf = &r },
            { .addr = addr, .flags = I2C_M_RD, .len = len, .buf = buf },
        };
        struct i2c_rdwr_ioctl_data d = { .msgs = m, .nmsgs = 2 };
        double t0 = now_us();
        if (ioctl(fd, I2C_RDWR, &d) < 0) { fails++; last_errno = errno; }
        t[i] = now_us() - t0;
    }
    qsort(t, n, sizeof(*t), cmpd);
    double s = 0;
    for (int i = 0; i < n; i++) s += t[i];
    printf("%s addr 0x%02x reg 0x%02x len %d: avg %.1f us  p50 %.1f  p99 %.1f  max %.1f  failed %d/%d%s%s\n",
           dev, addr, reg, len, s / n, t[n / 2], t[n * 99 / 100], t[n - 1], fails, n,
           fails ? "  last error: " : "", fails ? strerror(last_errno) : "");
    if (!fails) {
        printf("data:");
        for (int i = 0; i < len; i++) printf(" %02x", buf[i]);
        printf("\n");
    }
    return fails ? 1 : 0;
}
