// SPI latency and correctness through spidev, in the shapes ArduPilot uses.
//
//   spi_bench [-s /dev/spidevB.C] [-f HZ] [-n N] [-g /dev/gpiochipN] [-r RST]
//
// With -g the RST line (default 20) is driven high for the whole run.
//
// The chip is an SX1262 after reset: ReadRegister(0x0740) returns the sync
// word 0x14 0x24. Each test checks that, so a wrong CS or a lost byte fails.
//
//   reg1   SPI_IOC_MESSAGE(1): 1D 07 40 00 + 2 bytes, full duplex
//   reg2   SPI_IOC_MESSAGE(2): send 1D 07 40 00, then receive 14 bytes
//          (ArduPilot SPIDevice::transfer, CS held across both)
//   lenN   one full-duplex transfer of N bytes, every N from 1 to 256,
//          catches lengths the adapter drops (USB packet multiples)
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fd;
static uint32_t hz = 5681818;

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

static void report(const char *name, double *t, int n, int errors)
{
    qsort(t, n, sizeof(*t), cmpd);
    double s = 0;
    for (int i = 0; i < n; i++) s += t[i];
    printf("%-34s avg %7.1f us  p50 %7.1f  p99 %7.1f  max %7.1f  errors %d/%d\n",
           name, s / n, t[n / 2], t[n * 99 / 100], t[n - 1], errors, n);
}

static void xfer_init(struct spi_ioc_transfer *x, const void *tx, void *rx, uint32_t len)
{
    memset(x, 0, sizeof(*x));
    x->tx_buf = (uintptr_t)tx;
    x->rx_buf = (uintptr_t)rx;
    x->len = len;
    x->speed_hz = hz;
    x->bits_per_word = 8;
}

// Holds RST high for the life of the process; the line falls back low on exit.
static int hold_rst_high(const char *chip, unsigned line)
{
    int cfd = open(chip, O_RDWR);
    if (cfd < 0) { perror(chip); return -1; }
    struct gpio_v2_line_request req;
    memset(&req, 0, sizeof(req));
    req.offsets[0] = line;
    req.num_lines = 1;
    strcpy(req.consumer, "spi_bench");
    req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
    req.config.num_attrs = 1;
    req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
    req.config.attrs[0].attr.values = 1;
    req.config.attrs[0].mask = 1;
    if (ioctl(cfd, GPIO_V2_GET_LINE_IOCTL, &req) < 0) { perror("GPIO_V2_GET_LINE_IOCTL"); return -1; }
    close(cfd);
    usleep(10000); // SX126x leaves reset in about 2 ms
    return req.fd;
}

int main(int argc, char **argv)
{
    const char *dev = "/dev/spidev0.0";
    const char *chip = NULL;
    unsigned rst = 20;
    int n = 500, opt;
    while ((opt = getopt(argc, argv, "s:f:n:g:r:")) != -1) {
        if (opt == 's') dev = optarg;
        else if (opt == 'f') hz = strtoul(optarg, NULL, 0);
        else if (opt == 'n') n = atoi(optarg);
        else if (opt == 'g') chip = optarg;
        else if (opt == 'r') rst = atoi(optarg);
        else {
            fprintf(stderr, "usage: %s [-s spidev] [-f hz] [-n count] [-g gpiochip] [-r rst_line]\n", argv[0]);
            return 2;
        }
    }
    if (chip && hold_rst_high(chip, rst) < 0) return 1;
    fd = open(dev, O_RDWR);
    if (fd < 0) { perror(dev); return 1; }
    uint8_t mode = SPI_MODE_0;
    ioctl(fd, SPI_IOC_WR_MODE, &mode);
    ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, &hz);
    uint32_t actual = 0;
    ioctl(fd, SPI_IOC_RD_MAX_SPEED_HZ, &actual);
    printf("%s  requested %u Hz, device max %u Hz\n", dev, hz, actual);

    double *t = calloc(n, sizeof(*t));
    int fails = 0;

    // reg1: one transfer, opcode + address + NOP + 2 data bytes
    {
        int err = 0;
        for (int i = 0; i < n; i++) {
            uint8_t tx[6] = {0x1D, 0x07, 0x40, 0x00, 0x00, 0x00}, rx[6] = {0};
            struct spi_ioc_transfer x;
            xfer_init(&x, tx, rx, sizeof(tx));
            double t0 = now_us();
            int r = ioctl(fd, SPI_IOC_MESSAGE(1), &x);
            t[i] = now_us() - t0;
            if (r < 0 || rx[4] != 0x14 || rx[5] != 0x24) err++;
        }
        report("reg1  MESSAGE(1) 6 B", t, n, err);
        fails += err;
    }

    // reg2: ArduPilot SPIDevice::transfer shape, two transfers, CS held
    {
        int err = 0;
        for (int i = 0; i < n; i++) {
            uint8_t tx[4] = {0x1D, 0x07, 0x40, 0x00}, rx[14];
            memset(rx, 0xEE, sizeof(rx));
            struct spi_ioc_transfer x[2];
            xfer_init(&x[0], tx, NULL, sizeof(tx));
            xfer_init(&x[1], NULL, rx, sizeof(rx));
            double t0 = now_us();
            int r = ioctl(fd, SPI_IOC_MESSAGE(2), x);
            t[i] = now_us() - t0;
            if (r < 0 || rx[0] != 0x14 || rx[1] != 0x24) err++;
        }
        report("reg2  MESSAGE(2) 4 B + 14 B", t, n, err);
        fails += err;
    }

    // lenN: every length 1..256 once, data integrity of the sync word
    {
        int bad = 0, slow = 0;
        char badlist[1024] = "";
        for (int len = 1; len <= 256; len++) {
            uint8_t tx[256] = {0x1D, 0x07, 0x40, 0x00}, rx[256];
            memset(rx, 0xEE, sizeof(rx));
            struct spi_ioc_transfer x;
            xfer_init(&x, tx, rx, len);
            double t0 = now_us();
            int r = ioctl(fd, SPI_IOC_MESSAGE(1), &x);
            double dt = now_us() - t0;
            int ok = r == len && (len < 6 || (rx[4] == 0x14 && rx[5] == 0x24));
            if (dt > 20000) slow++;
            if (!ok) {
                bad++;
                if (strlen(badlist) < sizeof(badlist) - 8)
                    sprintf(badlist + strlen(badlist), " %d", len);
            }
        }
        printf("%-34s failed %d/256, over 20 ms %d%s%s\n", "lenN  MESSAGE(1) 1..256 B",
               bad, slow, bad ? ", lengths:" : "", badlist);
        fails += bad;
    }

    free(t);
    close(fd);
    return fails ? 1 : 0;
}
