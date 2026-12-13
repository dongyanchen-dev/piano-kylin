// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi Pad 8 Pro (piano) side fingerprint power, reset and IRQ interface. */
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/uaccess.h>
#include <net/net_namespace.h>
#include <net/netlink.h>

/* Control requests made by the piano Goodix HAL. */
#define GF_INIT             _IOR('g', 0, __u8)
#define GF_EXIT             _IO('g', 1)
#define GF_RESET            _IO('g', 2)
#define GF_ENABLE_IRQ       _IO('g', 3)
#define GF_DISABLE_IRQ      _IO('g', 4)
#define GF_ENABLE_SPI_CLK   _IOW('g', 5, __u32)
#define GF_DISABLE_SPI_CLK  _IO('g', 6)
#define GF_POWER_ON         _IOW('g', 7, __u8)
#define GF_POWER_OFF        _IOW('g', 8, __u8)
#define GF_GET_FW_INFO      _IOR('g', 11, __u8)
#define GF_CHIP_INFO        _IOW('g', 13, __u8[8])
#define GF_REQUEST_RESOURCE _IO('g', 37)
#define GF_IRQ_EVENT        1
#define PIANO_NL_ROUTE      25

struct piano_fp {
	struct kref refs;
	struct miscdevice misc;
	struct regulator *vdd;
	struct gpio_desc *reset;
	struct sock *nl;
	struct pid *owner;
	u32 portid;
	int irq;
	bool powered;
	bool irq_enabled;
	atomic64_t irq_count;
};

/* The vendor ABI has a single fixed device name and netlink protocol. */
static DEFINE_MUTEX(fp_lock);
static struct piano_fp *active_fp;

static void fp_free(struct kref *refs)
{
	struct piano_fp *fp = container_of(refs, struct piano_fp, refs);

	kfree(fp);
}

static void fp_subscribe(struct sk_buff *skb)
{
	struct piano_fp *fp;

	if (!nlmsg_ok(nlmsg_hdr(skb), skb->len))
		return;

	/* The HAL binds its process ID, then sends a registration datagram.
	 * Only the process holding the exclusive device fd can subscribe.
	 */
	mutex_lock(&fp_lock);
	fp = active_fp;
	if (fp && fp->owner == task_tgid(current) &&
	    NETLINK_CB(skb).portid == task_tgid_vnr(current))
		WRITE_ONCE(fp->portid, NETLINK_CB(skb).portid);
	mutex_unlock(&fp_lock);
}

static irqreturn_t fp_irq_thread(int irq, void *data)
{
	struct piano_fp *fp = data;
	u32 portid = READ_ONCE(fp->portid);
	struct sk_buff *skb;
	struct nlmsghdr *hdr;

	atomic64_inc(&fp->irq_count);
	if (!portid)
		return IRQ_HANDLED;

	skb = nlmsg_new(1, GFP_KERNEL);
	if (!skb)
		return IRQ_HANDLED;
	hdr = nlmsg_put(skb, 0, 0, NLMSG_MIN_TYPE, 1, 0);
	if (!hdr) {
		kfree_skb(skb);
		return IRQ_HANDLED;
	}
	*(u8 *)nlmsg_data(hdr) = GF_IRQ_EVENT;
	netlink_unicast(fp->nl, skb, portid, MSG_DONTWAIT);
	return IRQ_HANDLED;
}

static void fp_set_irq(struct piano_fp *fp, bool enable)
{
	if (fp->irq_enabled == enable)
		return;
	if (enable)
		enable_irq(fp->irq);
	else
		disable_irq(fp->irq);
	fp->irq_enabled = enable;
}

static int fp_power_off(struct piano_fp *fp)
{
	int ret, reset_ret;

	fp_set_irq(fp, false);
	if (!fp->powered)
		return 0;
	reset_ret = gpiod_set_value_cansleep(fp->reset, 1);
	ret = regulator_disable(fp->vdd);
	if (!ret)
		fp->powered = false;
	return ret ?: reset_ret;
}

static int fp_power_on(struct piano_fp *fp)
{
	int ret;

	if (fp->powered)
		return 0;
	ret = gpiod_set_value_cansleep(fp->reset, 1);
	if (ret)
		return ret;
	ret = regulator_enable(fp->vdd);
	if (ret)
		return ret;
	fp->powered = true;
	msleep(20);
	return 0;
}

static int fp_reset(struct piano_fp *fp)
{
	int ret;

	if (!fp->powered)
		return -EHOSTDOWN;
	ret = gpiod_set_value_cansleep(fp->reset, 1);
	if (ret)
		return ret;
	usleep_range(5000, 6000);
	ret = gpiod_set_value_cansleep(fp->reset, 0);
	if (!ret)
		msleep(20);
	return ret;
}

static long fp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct piano_fp *fp = file->private_data;
	u8 chip_info[8];
	int ret = 0;

	mutex_lock(&fp_lock);
	if (active_fp != fp) {
		ret = -ENODEV;
		goto out;
	}
	switch (cmd) {
	case GF_REQUEST_RESOURCE:
		/* Probe has acquired and checked all three physical resources. */
		break;
	case GF_INIT:
		ret = put_user((u8)PIANO_NL_ROUTE, (u8 __user *)arg);
		break;
	case GF_GET_FW_INFO:
		/* The stock piano driver returns one zero byte for this legacy
		 * update flag. Sensor presence is established by the HAL and TA.
		 */
		ret = put_user((u8)0, (u8 __user *)arg);
		break;
	case GF_ENABLE_SPI_CLK:
	case GF_DISABLE_SPI_CLK:
		/* The stock control device only acknowledges these hints.
		 * No Linux SPI controller belongs to the fingerprint driver.
		 */
		break;
	case GF_CHIP_INFO:
		/* The vendor library reports metadata here. Do not log it. */
		if (copy_from_user(chip_info, (void __user *)arg, sizeof(chip_info)))
			ret = -EFAULT;
		break;
	case GF_EXIT:
		fp_set_irq(fp, false);
		WRITE_ONCE(fp->portid, 0);
		break;
	case GF_RESET:
		ret = fp_reset(fp);
		break;
	case GF_ENABLE_IRQ:
		fp_set_irq(fp, true);
		break;
	case GF_DISABLE_IRQ:
		fp_set_irq(fp, false);
		break;
	case GF_POWER_ON:
	case _IO('f', 1):
		ret = fp_power_on(fp);
		break;
	case GF_POWER_OFF:
	case _IO('f', 2):
		ret = fp_power_off(fp);
		break;
	case _IO('f', 5):
	case _IO('f', 6):
		ret = fp->powered ? gpiod_set_value_cansleep(fp->reset,
					cmd == _IO('f', 6)) : -EHOSTDOWN;
		break;
	default:
		ret = -ENOTTY;
	}
out:
	mutex_unlock(&fp_lock);
	return ret;
}

static int fp_open(struct inode *inode, struct file *file)
{
	struct piano_fp *fp = container_of(file->private_data, struct piano_fp, misc);
	int ret = 0;

	mutex_lock(&fp_lock);
	if (active_fp != fp)
		ret = -ENODEV;
	else if (fp->owner)
		ret = -EBUSY;
	else {
		kref_get(&fp->refs);
		fp->owner = get_task_pid(current, PIDTYPE_TGID);
		file->private_data = fp;
	}
	mutex_unlock(&fp_lock);
	return ret;
}

static int fp_close(struct inode *inode, struct file *file)
{
	struct piano_fp *fp = file->private_data;

	mutex_lock(&fp_lock);
	if (active_fp == fp && fp_power_off(fp))
		dev_warn(fp->misc.parent, "failed to power down on close\n");
	WRITE_ONCE(fp->portid, 0);
	put_pid(fp->owner);
	fp->owner = NULL;
	mutex_unlock(&fp_lock);
	kref_put(&fp->refs, fp_free);
	return 0;
}

static const struct file_operations fp_fops = {
	.owner = THIS_MODULE,
	.open = fp_open,
	.release = fp_close,
	.unlocked_ioctl = fp_ioctl,
	.llseek = noop_llseek,
};

static ssize_t irq_count_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct piano_fp *fp = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%lld\n", atomic64_read(&fp->irq_count));
}
static DEVICE_ATTR_RO(irq_count);

static int fp_probe(struct platform_device *pdev)
{
	struct netlink_kernel_cfg cfg = { .input = fp_subscribe };
	struct device *dev = &pdev->dev;
	struct gpio_desc *irq_gpio;
	struct piano_fp *fp;
	u32 route;
	int ret;

	if (!of_machine_is_compatible("xiaomi,piano") ||
	    of_property_read_u32(dev->of_node, "netlink-event", &route) ||
	    route != PIANO_NL_ROUTE)
		return -ENODEV;

	fp = kzalloc(sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;
	kref_init(&fp->refs);
	/* Require a real provider. A dummy supply cannot power the sensor. */
	fp->vdd = devm_regulator_get_optional(dev, "vdd");
	if (IS_ERR(fp->vdd)) {
		ret = PTR_ERR(fp->vdd);
		goto put;
	}
	fp->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(fp->reset)) {
		ret = PTR_ERR(fp->reset);
		goto put;
	}
	irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(irq_gpio)) {
		ret = PTR_ERR(irq_gpio);
		goto put;
	}
	fp->irq = gpiod_to_irq(irq_gpio);
	if (fp->irq < 0) {
		ret = fp->irq;
		goto put;
	}

	fp->nl = netlink_kernel_create(&init_net, route, &cfg);
	if (!fp->nl) {
		ret = -EADDRINUSE;
		goto put;
	}
	ret = request_threaded_irq(fp->irq, NULL, fp_irq_thread,
				   IRQF_TRIGGER_RISING | IRQF_ONESHOT | IRQF_NO_AUTOEN,
				   "xiaomi-fp", fp);
	if (ret)
		goto release_nl;

	platform_set_drvdata(pdev, fp);
	ret = device_create_file(dev, &dev_attr_irq_count);
	if (ret)
		goto release_irq;
	fp->misc.minor = MISC_DYNAMIC_MINOR;
	fp->misc.name = "xiaomi-fp";
	fp->misc.fops = &fp_fops;
	fp->misc.parent = dev;
	fp->misc.mode = 0600;
	ret = misc_register(&fp->misc);
	if (ret) {
		device_remove_file(dev, &dev_attr_irq_count);
		goto release_irq;
	}
	mutex_lock(&fp_lock);
	active_fp = fp;
	mutex_unlock(&fp_lock);
	return 0;

release_irq:
	free_irq(fp->irq, fp);
release_nl:
	netlink_kernel_release(fp->nl);
put:
	kref_put(&fp->refs, fp_free);
	return dev_err_probe(dev, ret, "fingerprint resources unavailable\n");
}

static void fp_remove(struct platform_device *pdev)
{
	struct piano_fp *fp = platform_get_drvdata(pdev);

	misc_deregister(&fp->misc);
	device_remove_file(&pdev->dev, &dev_attr_irq_count);
	mutex_lock(&fp_lock);
	active_fp = NULL;
	if (fp_power_off(fp))
		dev_warn(&pdev->dev, "failed to power down on removal\n");
	mutex_unlock(&fp_lock);
	free_irq(fp->irq, fp);
	netlink_kernel_release(fp->nl);
	kref_put(&fp->refs, fp_free);
}

static const struct of_device_id fp_match[] = {
	{ .compatible = "xiaomi,piano-fingerprint" },
	{}
};
MODULE_DEVICE_TABLE(of, fp_match);

static struct platform_driver fp_driver = {
	.probe = fp_probe,
	.remove = fp_remove,
	.driver = {
		.name = "piano-fingerprint",
		.of_match_table = fp_match,
	},
};
module_platform_driver(fp_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("piano");
MODULE_DESCRIPTION("Xiaomi Pad 8 Pro side fingerprint power, reset and IRQ");
