// SPDX-License-Identifier: GPL-2.0
/*
 * Expose spidev nodes on DLN2 SPI controllers.
 *
 * spi-dln2 registers an SPI controller but no devices on it. On systems
 * without a device tree (x86) nothing else describes the bus, so no
 * /dev/spidevB.C node appears. This module watches for dln2-spi platform
 * devices and adds a userspace SPI device for each chip select.
 */

#include <linux/device.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>

#define DLN2_SPI_PDEV_NAME	"dln2-spi"
#define DLN2_SPIDEV_MAX_CS	8

static char *modalias = "spidev";
module_param(modalias, charp, 0444);
MODULE_PARM_DESC(modalias, "SPI modalias to bind (default: spidev)");

static uint max_speed_hz = 1000000;
module_param(max_speed_hz, uint, 0444);
MODULE_PARM_DESC(max_speed_hz, "Default max speed in Hz (default: 1000000)");

static uint mode;
module_param(mode, uint, 0444);
MODULE_PARM_DESC(mode, "Default SPI mode 0-3 (default: 0)");

static uint num_cs = 1;
module_param(num_cs, uint, 0444);
MODULE_PARM_DESC(num_cs, "Number of chip selects to expose, limited by the controller (default: 1)");

struct dln2_spidev {
	struct list_head node;
	struct device *pdev_dev;
	struct spi_device *spi[DLN2_SPIDEV_MAX_CS];
	unsigned int count;
};

static LIST_HEAD(dln2_spidev_list);
static DEFINE_MUTEX(dln2_spidev_lock);
static bool dln2_spidev_exiting;

static bool is_dln2_spi(struct device *dev)
{
	return dev->bus == &platform_bus_type &&
	       !strcmp(to_platform_device(dev)->name, DLN2_SPI_PDEV_NAME);
}

static int match_spi_controller(struct device *dev, void *data)
{
	struct spi_controller **ctlr = data;

	if (!dev->class || strcmp(dev->class->name, "spi_master"))
		return 0;
	*ctlr = container_of(dev, struct spi_controller, dev);
	return 1;
}

static struct dln2_spidev *find_entry(struct device *pdev_dev)
{
	struct dln2_spidev *e;

	list_for_each_entry(e, &dln2_spidev_list, node)
		if (e->pdev_dev == pdev_dev)
			return e;
	return NULL;
}

static void dln2_spidev_attach(struct device *pdev_dev)
{
	struct spi_controller *ctlr = NULL;
	struct dln2_spidev *e;
	unsigned int cs, n;

	if (!pdev_dev->driver)
		return;

	device_for_each_child(pdev_dev, &ctlr, match_spi_controller);
	if (!ctlr) {
		dev_warn(pdev_dev, "no SPI controller found\n");
		return;
	}

	mutex_lock(&dln2_spidev_lock);
	if (dln2_spidev_exiting || find_entry(pdev_dev))
		goto unlock;

	e = kzalloc(sizeof(*e), GFP_KERNEL);
	if (!e)
		goto unlock;
	e->pdev_dev = pdev_dev;

	n = min3(num_cs, (unsigned int)ctlr->num_chipselect,
		 (unsigned int)DLN2_SPIDEV_MAX_CS);
	for (cs = 0; cs < n; cs++) {
		struct spi_device *spi;
		int ret;

		spi = spi_alloc_device(ctlr);
		if (!spi)
			continue;

		/*
		 * Linux 6.x/7.0 removed "spidev" from spidev's id table, so a
		 * modalias of that name never binds. driver_override forces
		 * the userspace driver on regardless of the id table.
		 */
		spi->max_speed_hz = max_speed_hz;
		spi->mode = mode & (SPI_CPHA | SPI_CPOL);
		spi_set_chipselect(spi, 0, cs);
		spi->cs_index_mask = BIT(0);
		strscpy(spi->modalias, modalias, sizeof(spi->modalias));
		ret = device_set_driver_override(&spi->dev, "spidev");
		if (ret) {
			spi_dev_put(spi);
			dev_err(pdev_dev, "driver_override failed: %d\n", ret);
			continue;
		}
		ret = spi_add_device(spi);
		if (ret) {
			spi_dev_put(spi);
			dev_err(pdev_dev, "failed to add %s on cs %u: %d\n",
				modalias, cs, ret);
			continue;
		}
		e->spi[e->count++] = spi;
		dev_info(pdev_dev, "added %s as %s\n", modalias,
			 dev_name(&spi->dev));
	}

	if (!e->count) {
		kfree(e);
		goto unlock;
	}
	list_add_tail(&e->node, &dln2_spidev_list);
unlock:
	mutex_unlock(&dln2_spidev_lock);
}

static void dln2_spidev_free(struct dln2_spidev *e)
{
	while (e->count)
		spi_unregister_device(e->spi[--e->count]);
	list_del(&e->node);
	kfree(e);
}

static void dln2_spidev_detach(struct device *pdev_dev)
{
	struct dln2_spidev *e;

	mutex_lock(&dln2_spidev_lock);
	e = find_entry(pdev_dev);
	if (e)
		dln2_spidev_free(e);
	mutex_unlock(&dln2_spidev_lock);
}

static int dln2_spidev_notify(struct notifier_block *nb, unsigned long action,
			      void *data)
{
	struct device *dev = data;

	if (!is_dln2_spi(dev))
		return NOTIFY_DONE;

	switch (action) {
	case BUS_NOTIFY_BOUND_DRIVER:
		dln2_spidev_attach(dev);
		break;
	case BUS_NOTIFY_UNBIND_DRIVER:
		/* must run before spi-dln2 unregisters the controller */
		dln2_spidev_detach(dev);
		break;
	}
	return NOTIFY_OK;
}

static struct notifier_block dln2_spidev_nb = {
	.notifier_call = dln2_spidev_notify,
};

static int dln2_spidev_attach_existing(struct device *dev, void *data)
{
	if (is_dln2_spi(dev)) {
		device_lock(dev);
		dln2_spidev_attach(dev);
		device_unlock(dev);
	}
	return 0;
}

static int __init dln2_spidev_init(void)
{
	int ret;

	ret = bus_register_notifier(&platform_bus_type, &dln2_spidev_nb);
	if (ret)
		return ret;

	bus_for_each_dev(&platform_bus_type, NULL, NULL,
			 dln2_spidev_attach_existing);
	return 0;
}

static void __exit dln2_spidev_exit(void)
{
	struct dln2_spidev *e, *tmp;

	mutex_lock(&dln2_spidev_lock);
	dln2_spidev_exiting = true;
	list_for_each_entry_safe(e, tmp, &dln2_spidev_list, node)
		dln2_spidev_free(e);
	mutex_unlock(&dln2_spidev_lock);

	bus_unregister_notifier(&platform_bus_type, &dln2_spidev_nb);
}

module_init(dln2_spidev_init);
module_exit(dln2_spidev_exit);

MODULE_DESCRIPTION("Expose spidev nodes on DLN2 USB SPI adapters");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("post: spidev");
