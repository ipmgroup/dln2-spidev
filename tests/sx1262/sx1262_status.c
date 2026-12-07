// SPDX-License-Identifier: GPL-2.0
/*
 * Check that an HT-RA62 (SX1262) answers on a DLN2 SPI bus.
 *
 * RST is Pico GP20. SPI is the first /dev/spidevN.0 node, mode 0, 100 kHz.
 * GetStatus is 0xC0. After reset the chip is in STDBY_RC (mode 2) and the
 * LoRa sync word at 0x0740 is 0x1424. Exit status is 0 only when both match.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define RST_OFFSET 20

static void die(const char *what)
{
	fprintf(stderr, "%s: %s\n", what, strerror(errno));
	exit(1);
}

static int find_dln2_gpio(void)
{
	char path[64];
	int i, fd = -1;

	for (i = 0; i < 16; i++) {
		struct gpiochip_info info;

		snprintf(path, sizeof(path), "/dev/gpiochip%d", i);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		memset(&info, 0, sizeof(info));
		if (ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info) == 0) {
			printf("gpiochip%d name=%s label=%s lines=%u\n",
			       i, info.name, info.label, info.lines);
			if (info.lines > RST_OFFSET &&
			    (strstr(info.label, "dln2") || strstr(info.name, "dln2")))
				return fd;
		}
		close(fd);
		fd = -1;
	}
	if (fd >= 0)
		close(fd);
	fprintf(stderr, "no dln2 gpiochip with line %d\n", RST_OFFSET);
	exit(1);
}

static int request_rst(int chipfd)
{
	struct gpio_v2_line_request req;

	memset(&req, 0, sizeof(req));
	req.offsets[0] = RST_OFFSET;
	req.num_lines = 1;
	strncpy(req.consumer, "sx1262-rst", sizeof(req.consumer) - 1);
	req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
	req.config.num_attrs = 1;
	req.config.attrs[0].mask = 1;
	req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	req.config.attrs[0].attr.values = 1;

	if (ioctl(chipfd, GPIO_V2_GET_LINE_IOCTL, &req) < 0)
		die("GPIO_V2_GET_LINE");
	return req.fd;
}

static void set_rst(int fd, int high)
{
	struct gpio_v2_line_values vals = {
		.bits = high ? 1 : 0,
		.mask = 1,
	};

	if (ioctl(fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &vals) < 0)
		die("GPIO_V2_LINE_SET_VALUES");
}

static int open_spidev(void)
{
	int i, fd;
	char path[64];
	uint8_t mode = SPI_MODE_0;
	uint8_t bpw = 8;
	uint32_t speed = 100000;

	for (i = 0; i < 8; i++) {
		snprintf(path, sizeof(path), "/dev/spidev%d.0", i);
		fd = open(path, O_RDWR);
		if (fd >= 0) {
			printf("spi %s\n", path);
			goto configured;
		}
	}
	die("open spidev");

configured:
	if (ioctl(fd, SPI_IOC_WR_MODE, &mode) < 0)
		die("SPI_IOC_WR_MODE");
	if (ioctl(fd, SPI_IOC_WR_BITS_PER_WORD, &bpw) < 0)
		die("SPI_IOC_WR_BITS_PER_WORD");
	if (ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0)
		die("SPI_IOC_WR_MAX_SPEED_HZ");
	return fd;
}

static void xfer(int fd, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	uint32_t speed = 100000;
	struct spi_ioc_transfer tr = {
		.tx_buf = (unsigned long)tx,
		.rx_buf = (unsigned long)rx,
		.len = len,
		.speed_hz = speed,
		.bits_per_word = 8,
	};
	uint32_t i;

	memset(rx, 0, len);
	if (ioctl(fd, SPI_IOC_MESSAGE(1), &tr) < 0)
		die("SPI_IOC_MESSAGE");
	printf("  tx");
	for (i = 0; i < len; i++)
		printf(" %02x", tx[i]);
	printf("\n  rx");
	for (i = 0; i < len; i++)
		printf(" %02x", rx[i]);
	printf("\n");
}

int main(void)
{
	int chip, rst, spi;
	uint8_t tx[8], rx[8];
	unsigned int chip_mode, sync;

	chip = find_dln2_gpio();
	rst = request_rst(chip);
	printf("RST GP%d low\n", RST_OFFSET);
	set_rst(rst, 0);
	usleep(5000);
	printf("RST GP%d high\n", RST_OFFSET);
	set_rst(rst, 1);
	usleep(20000);

	spi = open_spidev();

	printf("GetStatus\n");
	tx[0] = 0xc0;
	tx[1] = 0x00;
	xfer(spi, tx, rx, 2);
	chip_mode = (rx[1] >> 4) & 7;
	printf("  status=0x%02x mode=%u (expect mode 2, STDBY_RC)\n",
	       rx[1], chip_mode);

	printf("ReadRegister sync word 0x0740\n");
	tx[0] = 0x1d;
	tx[1] = 0x07;
	tx[2] = 0x40;
	tx[3] = 0x00;
	tx[4] = 0x00;
	tx[5] = 0x00;
	xfer(spi, tx, rx, 6);
	sync = ((unsigned int)rx[4] << 8) | rx[5];
	printf("  sync=0x%04x (expect 0x1424)\n", sync);

	close(spi);
	close(rst);
	close(chip);

	if (chip_mode == 2 && sync == 0x1424) {
		printf("SX1262 present\n");
		return 0;
	}
	fprintf(stderr, "SX1262 not detected\n");
	return 1;
}
