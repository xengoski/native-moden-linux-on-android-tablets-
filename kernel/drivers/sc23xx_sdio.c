// SPDX-License-Identifier: GPL-2.0-only
/*
 * Unisoc SC23xx (Marlin3 / SC2355) SDIO transport and power driver
 */

#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kthread.h>
#include <linux/mmc/card.h>
#include <linux/mmc/host.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/sdio_func.h>
#include <linux/mmc/sdio_ids.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/skbuff.h>
#include <linux/unaligned.h>
#include <linux/wait.h>

#include "sc23xx.h"

#define SC23XX_SDIO_BLK_SIZE		840
#define SC23XX_SDIO_MAX_RX_LEN		(40 * SC23XX_SDIO_BLK_SIZE)
#define SC23XX_SDIO_MAX_TX_LEN		(40 * SC23XX_SDIO_BLK_SIZE)
#define SC23XX_SDIO_FW_CHUNK_SIZE	(32 * 1024)

/* SDIO Function 0 / FBR & AON registers */
#define SDIOHAL_DT_MODE_ADDR		0x0f
#define SDIOHAL_PK_MODE_ADDR		0x20
#define SDIOHAL_CCCR_ABORT		0x06
#define SDIOHAL_FBR_SYSADDR0		0x15c
#define SDIOHAL_FBR_DEINT_EN		0x1ca
#define SDIOHAL_VAL_DEINT_ENABLE	0x03

/* Marlin3 sleep/wakeup AON registers (Func 0) */
#define SC23XX_REG_BTWF_SLP_STS		0x148
#define SC23XX_BTWF_IN_DEEPSLEEP	0x00
#define SC23XX_BTWF_IN_DEEPSLEEP_XLT	0x30
#define SC23XX_REG_CP_SLP_CTL		0x1a2
#define SC23XX_REG_PUB_INT_EN0		0x1c0

/* Marlin3 (SC2355) CP2 memory-mapped addresses */
#define SC23XX_CP_START_ADDR		0x40500000
#define SC23XX_CP_RESET_REG		0x40088288
#define SC23XX_CHIPID_REG		0x4083c208
#define SC23XX_MARLIN_AA_CHIPID		0x23550000
#define SC23XX_MARLIN_AB_CHIPID		0x23550001
#define SC23XX_MARLIN_AC_CHIPID		0x23550002

#define SC23XX_SYNC_ADDR		0x405f0bb0
#define SC23XX_SYNC_TSX_DAC_OFFSET	0x18
#define SC23XX_SYNC_CALI_WAITING	0xf0f0f0f1
#define SC23XX_SYNC_CALI_WRITE_DONE	0xf0f0f0f2
#define SC23XX_SYNC_ALL_FINISHED	0xf0f0f0ff

/* SDIO logical channel numbers */
#define SC23XX_SDIO_TX_CHN_NUM		12
#define SC23XX_SDIO_TX_CMD_PORT		8
#define SC23XX_SDIO_TX_DATA_PORT	10
#define SC23XX_SDIO_RX_CMD_PORT		22
#define SC23XX_SDIO_RX_PKT_LOG_PORT	23
#define SC23XX_SDIO_RX_DATA_PORT	24

#define SC23XX_SEC_HDR_MAGIC		0x42544844 /* "BTHD" */
#define SC23XX_SEC_HDR_SIZE		0x200

struct sc23xx_wcn_img_head {
	char magic[4];
	__le32 version;
	__le32 img_count;
} __packed;

struct sc23xx_wcn_img_info {
	char tag[4];
	__le32 offset;
	__le32 size;
} __packed;

struct sc23xx_sdio_puh {
#if defined(__LITTLE_ENDIAN_BITFIELD)
	u32 pad:6;
	u32 check_sum:1;
	u32 len:16;
	u32 eof:1;
	u32 subtype:4;
	u32 type:4;
#elif defined(__BIG_ENDIAN_BITFIELD)
	u32 type:4;
	u32 subtype:4;
	u32 eof:1;
	u32 len:16;
	u32 check_sum:1;
	u32 pad:6;
#else
#error "Unknown bitfield endianness"
#endif
} __packed;

struct sc23xx_pmic_bound {
	bool enabled;
	u32 addr;
	u32 mask;
	u32 unbound_val;
	u32 bound_val;
};

struct sc23xx_marlin3_pwr {
	struct device *dev;
	struct regulator *avdd12;
	struct regulator *avdd33;
	struct regulator *dcxo18;
	struct regulator *dvdd12;
	struct clk *clk_aux0;
	struct clk *clk_aux0_eb;
	struct gpio_desc *chip_en;
	struct gpio_desc *reset;
	struct gpio_desc *rx_irq_gpio;
	struct gpio_desc *pub_irq_gpio;
	struct regmap *pmic_regmap;
	struct sc23xx_pmic_bound avdd12_parent_bound;
	struct sc23xx_pmic_bound avdd12_bound;
	struct sc23xx_pmic_bound avdd33_bound;
	struct mmc_host *mmc_host;
	int rx_irq;
};

struct sc23xx_sdio {
	struct sc23xx_dev sdev; /* must be first */
	struct sdio_func *func;
	struct sc23xx_marlin3_pwr *pwr;
	struct sk_buff_head tx_q;
	wait_queue_head_t tx_wq;
	struct completion rx_comp;
	struct task_struct *rx_thread;
	u8 *rx_buf;
	u8 *tx_buf;
	u8 *fw_chunk;
	unsigned int rx_read_len;
	bool rx_irq_enabled;
	spinlock_t irq_lock;
	bool exit;
};

static DEFINE_MUTEX(marlin3_pwr_mutex);
static struct sc23xx_marlin3_pwr *active_marlin3_pwr;

static void sc23xx_pmic_parse_bound(struct device_node *np, const char *prop,
				    struct sc23xx_pmic_bound *b)
{
	u32 vals[4];

	if (!of_property_read_u32_array(np, prop, vals, ARRAY_SIZE(vals))) {
		b->enabled = true;
		b->addr = vals[0];
		b->mask = vals[1];
		b->unbound_val = vals[2];
		b->bound_val = vals[3];
	}
}

static void sc23xx_pmic_apply_bound(struct sc23xx_marlin3_pwr *pwr,
				    const struct sc23xx_pmic_bound *b,
				    bool bound)
{
	if (!pwr->pmic_regmap || !b->enabled)
		return;

	regmap_update_bits(pwr->pmic_regmap, b->addr, b->mask,
			   bound ? b->bound_val : b->unbound_val);
	usleep_range(1000, 2000);
}

static int sc23xx_match_mmc_child(struct device *dev, const void *data)
{
	return strncmp(dev_name(dev), "mmc", 3) == 0;
}

static struct mmc_host *sc23xx_find_mmc_host(struct device_node *np)
{
	struct platform_device *pdev;
	struct device *child;

	pdev = of_find_device_by_node(np);
	if (!pdev)
		return NULL;

	child = device_find_child(&pdev->dev, NULL, sc23xx_match_mmc_child);
	put_device(&pdev->dev);
	if (!child)
		return NULL;

	return container_of(child, struct mmc_host, class_dev);
}

static int sc23xx_marlin3_power_on(struct sc23xx_marlin3_pwr *pwr)
{
	int ret;

	sc23xx_pmic_apply_bound(pwr, &pwr->avdd12_parent_bound, false);

	if (pwr->dcxo18) {
		regulator_set_voltage(pwr->dcxo18, 1800000, 1800000);
		ret = regulator_enable(pwr->dcxo18);
		if (ret)
			return ret;
	}

	ret = clk_prepare_enable(pwr->clk_aux0);
	if (ret)
		return ret;
	ret = clk_prepare_enable(pwr->clk_aux0_eb);
	if (ret)
		return ret;

	if (pwr->dvdd12) {
		regulator_set_voltage(pwr->dvdd12, 1200000, 1200000);
		ret = regulator_enable(pwr->dvdd12);
		if (ret)
			return ret;
	}

	gpiod_set_value_cansleep(pwr->chip_en, 1);
	usleep_range(4000, 5000);
	gpiod_set_value_cansleep(pwr->reset, 1);

	if (pwr->avdd12) {
		usleep_range(4000, 5000);
		regulator_set_voltage(pwr->avdd12, 1200000, 1200000);
		ret = regulator_enable(pwr->avdd12);
		if (ret)
			return ret;
		sc23xx_pmic_apply_bound(pwr, &pwr->avdd12_bound, true);
		usleep_range(100, 200);
	}

	if (pwr->avdd33) {
		usleep_range(4000, 5000);
		regulator_set_voltage(pwr->avdd33, 3300000, 3300000);
		ret = regulator_enable(pwr->avdd33);
		if (ret)
			return ret;
		sc23xx_pmic_apply_bound(pwr, &pwr->avdd33_bound, true);
	}

	msleep(50);
	return 0;
}

static void sc23xx_marlin3_power_off(struct sc23xx_marlin3_pwr *pwr)
{
	sc23xx_pmic_apply_bound(pwr, &pwr->avdd12_bound, false);
	sc23xx_pmic_apply_bound(pwr, &pwr->avdd33_bound, false);
	sc23xx_pmic_apply_bound(pwr, &pwr->avdd12_parent_bound, true);

	if (pwr->avdd33 && regulator_is_enabled(pwr->avdd33))
		regulator_disable(pwr->avdd33);
	if (pwr->avdd12 && regulator_is_enabled(pwr->avdd12))
		regulator_disable(pwr->avdd12);

	gpiod_set_value_cansleep(pwr->reset, 0);
	gpiod_set_value_cansleep(pwr->chip_en, 0);

	if (pwr->dvdd12 && regulator_is_enabled(pwr->dvdd12))
		regulator_disable(pwr->dvdd12);

	clk_disable_unprepare(pwr->clk_aux0_eb);
	clk_disable_unprepare(pwr->clk_aux0);

	if (pwr->dcxo18 && regulator_is_enabled(pwr->dcxo18))
		regulator_disable(pwr->dcxo18);
}

static int sc23xx_sdio_aon_readb(struct sdio_func *func, u32 addr, u8 *val)
{
	int err = 0;
	u8 v;

	sdio_claim_host(func);
	v = sdio_f0_readb(func, addr, &err);
	sdio_release_host(func);
	if (!err && val)
		*val = v;
	return err;
}

static int sc23xx_sdio_aon_writeb(struct sdio_func *func, u32 addr, u8 val)
{
	int err = 0;

	sdio_claim_host(func);
	sdio_f0_writeb(func, val, addr, &err);
	sdio_release_host(func);
	return err;
}

static int sc23xx_sdio_wakeup_cp(struct sdio_func *func)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(20);
	u8 slp_sts = 0;
	int err;

	err = sc23xx_sdio_aon_readb(func, SC23XX_REG_BTWF_SLP_STS, &slp_sts);
	if (err)
		return err;

	slp_sts &= 0xf0;
	if (slp_sts != SC23XX_BTWF_IN_DEEPSLEEP &&
	    slp_sts != SC23XX_BTWF_IN_DEEPSLEEP_XLT)
		return 0;

	err = sc23xx_sdio_aon_writeb(func, SC23XX_REG_CP_SLP_CTL, 0);
	if (err)
		return err;

	while (time_before(jiffies, deadline)) {
		err = sc23xx_sdio_aon_readb(func, SC23XX_REG_BTWF_SLP_STS,
					    &slp_sts);
		if (err)
			return err;
		slp_sts &= 0xf0;
		if (slp_sts != SC23XX_BTWF_IN_DEEPSLEEP &&
		    slp_sts != SC23XX_BTWF_IN_DEEPSLEEP_XLT)
			return 0;
		usleep_range(50, 100);
	}

	dev_warn(&func->dev, "CP wakeup timeout (slp_sts=0x%02x)\n", slp_sts);
	return 0;
}

static int sc23xx_sdio_dt_set_addr_locked(struct sdio_func *func, u32 addr)
{
	int err = 0;
	int i;

	for (i = 0; i < 4; i++) {
		sdio_f0_writeb(func, (addr >> (8 * i)) & 0xff,
			       SDIOHAL_FBR_SYSADDR0 + i, &err);
		if (err)
			return err;
	}
	return 0;
}

static int sc23xx_sdio_dt_readl(struct sdio_func *func, u32 addr, u32 *val)
{
	int err;

	sc23xx_sdio_wakeup_cp(func);
	sdio_claim_host(func);
	err = sc23xx_sdio_dt_set_addr_locked(func, addr);
	if (!err)
		*val = sdio_readl(func, SDIOHAL_DT_MODE_ADDR, &err);
	sdio_release_host(func);
	return err;
}

static int sc23xx_sdio_dt_writel(struct sdio_func *func, u32 addr, u32 val)
{
	int err;

	sc23xx_sdio_wakeup_cp(func);
	sdio_claim_host(func);
	err = sc23xx_sdio_dt_set_addr_locked(func, addr);
	if (!err)
		sdio_writel(func, val, SDIOHAL_DT_MODE_ADDR, &err);
	sdio_release_host(func);
	return err;
}

static int sc23xx_sdio_dt_write(struct sc23xx_sdio *priv, u32 addr,
				const void *data, u32 len)
{
	struct sdio_func *func = priv->func;
	const u8 *src = data;
	u32 offset = 0;
	int err = 0;

	while (offset < len) {
		u32 chunk = min_t(u32, len - offset, SC23XX_SDIO_FW_CHUNK_SIZE);
		u32 rem = chunk;
		u32 pos = 0;

		memcpy(priv->fw_chunk, src + offset, chunk);
		sc23xx_sdio_wakeup_cp(func);

		sdio_claim_host(func);
		err = sc23xx_sdio_dt_set_addr_locked(func, addr + offset);
		while (!err && rem > 0) {
			u32 trans = min_t(u32, rem, func->cur_blksize);

			err = sdio_memcpy_toio(func, SDIOHAL_DT_MODE_ADDR,
					       priv->fw_chunk + pos, trans);
			pos += trans;
			rem -= trans;
		}
		sdio_release_host(func);
		if (err)
			return err;

		offset += chunk;
	}
	return 0;
}

static const u8 *sc23xx_select_wcn_image(struct sc23xx_sdio *priv,
					 const u8 *data, size_t size,
					 size_t *out_size, u32 chip_id)
{
	const struct sc23xx_wcn_img_head *hdr;
	const struct sc23xx_wcn_img_info *info;
	const char *want_tag;
	u32 count, i;

	if (size > SC23XX_SEC_HDR_SIZE &&
	    get_unaligned_le32(data) == SC23XX_SEC_HDR_MAGIC) {
		data += SC23XX_SEC_HDR_SIZE;
		size -= SC23XX_SEC_HDR_SIZE;
	}

	if (size < sizeof(*hdr) ||
	    (memcmp(data, "WCNM", 4) && memcmp(data, "WCNE", 4))) {
		*out_size = size;
		return data;
	}

	switch (chip_id) {
	case SC23XX_MARLIN_AA_CHIPID:
		want_tag = "MLAA";
		break;
	case SC23XX_MARLIN_AB_CHIPID:
		want_tag = "MLAB";
		break;
	case SC23XX_MARLIN_AC_CHIPID:
		want_tag = "MLAC";
		break;
	default:
		want_tag = "MLAB";
		break;
	}

	hdr = (const struct sc23xx_wcn_img_head *)data;
	count = le32_to_cpu(hdr->img_count);
	if (count > 8 || size < sizeof(*hdr) + count * sizeof(*info)) {
		*out_size = size;
		return data;
	}

	info = (const struct sc23xx_wcn_img_info *)(data + sizeof(*hdr));
	for (i = 0; i < count; i++) {
		u32 off = le32_to_cpu(info[i].offset);
		u32 sz = le32_to_cpu(info[i].size);

		if (!memcmp(info[i].tag, want_tag, 4) &&
		    off + sz <= size && sz > 0) {
			dev_info(&priv->func->dev,
				 "selected Marlin3 image %.4s (%u bytes)\n",
				 info[i].tag, sz);
			*out_size = sz;
			return data + off;
		}
	}

	/* Fallback to first entry if exact stepping tag differs */
	if (count > 0) {
		u32 off = le32_to_cpu(info[0].offset);
		u32 sz = le32_to_cpu(info[0].size);

		if (off + sz <= size && sz > 0) {
			dev_info(&priv->func->dev,
				 "fallback Marlin3 image %.4s (%u bytes)\n",
				 info[0].tag, sz);
			*out_size = sz;
			return data + off;
		}
	}

	*out_size = size;
	return data;
}

static int sc23xx_sdio_download_fw(struct sc23xx_sdio *priv)
{
	struct sdio_func *func = priv->func;
	const struct firmware *fw;
	const u8 *img_data;
	size_t img_size = 0;
	u32 chip_id = 0, rst_val = 0, sync_val = 0;
	bool cali_done = false;
	int i, ret;

	ret = sc23xx_sdio_dt_readl(func, SC23XX_CHIPID_REG, &chip_id);
	if (ret) {
		dev_err(&func->dev, "failed to read Marlin3 chip ID: %d\n", ret);
		return ret;
	}
	dev_info(&func->dev, "Marlin3 chip ID: 0x%08x\n", chip_id);

	ret = request_firmware(&fw, "sprd/wcnmodem.bin", &func->dev);
	if (ret)
		ret = request_firmware(&fw, "wcnmodem.bin", &func->dev);
	if (ret) {
		dev_err(&func->dev, "failed to load wcnmodem firmware: %d\n", ret);
		return ret;
	}

	img_data = sc23xx_select_wcn_image(priv, fw->data, fw->size,
					   &img_size, chip_id);

	/* Hold CP2 CPU in reset while uploading firmware */
	ret = sc23xx_sdio_dt_readl(func, SC23XX_CP_RESET_REG, &rst_val);
	if (ret)
		goto out_fw;
	rst_val |= BIT(0);
	ret = sc23xx_sdio_dt_writel(func, SC23XX_CP_RESET_REG, rst_val);
	if (ret)
		goto out_fw;

	ret = sc23xx_sdio_dt_write(priv, SC23XX_CP_START_ADDR,
				   img_data, img_size);
	if (ret) {
		dev_err(&func->dev, "firmware upload failed: %d\n", ret);
		goto out_fw;
	}

	/* Release CP2 CPU */
	ret = sc23xx_sdio_dt_readl(func, SC23XX_CP_RESET_REG, &rst_val);
	if (ret)
		goto out_fw;
	rst_val &= ~BIT(0);
	ret = sc23xx_sdio_dt_writel(func, SC23XX_CP_RESET_REG, rst_val);
	if (ret)
		goto out_fw;

	/* Wait for CP2 firmware boot and handle optional TSX DAC handshake */
	for (i = 0; i < 1000; i++) {
		ret = sc23xx_sdio_dt_readl(func, SC23XX_SYNC_ADDR, &sync_val);
		if (ret)
			goto out_fw;

		if (sync_val == SC23XX_SYNC_ALL_FINISHED) {
			dev_info(&func->dev, "Marlin3 firmware ready\n");
			ret = 0;
			goto out_fw;
		}

		if (sync_val == SC23XX_SYNC_CALI_WAITING && !cali_done) {
			u32 dac_val = 0xffff;

			sc23xx_sdio_dt_write(priv,
					     SC23XX_SYNC_ADDR +
					     SC23XX_SYNC_TSX_DAC_OFFSET,
					     &dac_val, sizeof(u16));
			sc23xx_sdio_dt_writel(func, SC23XX_SYNC_ADDR,
					      SC23XX_SYNC_CALI_WRITE_DONE);
			cali_done = true;
		}
		usleep_range(3000, 5000);
	}

	dev_err(&func->dev, "Marlin3 sync timeout (status=0x%08x)\n", sync_val);
	ret = -ETIMEDOUT;

out_fw:
	release_firmware(fw);
	return ret;
}

static inline void sc23xx_sdio_set_puh(void *buf, u8 subtype, u16 len, bool eof)
{
	struct sc23xx_sdio_puh puh = {
		.type = 0,
		.subtype = subtype,
		.eof = eof ? 1 : 0,
		.len = len,
		.check_sum = 0,
		.pad = 0,
	};

	memcpy(buf, &puh, sizeof(puh));
}

static unsigned int sc23xx_sdio_next_rx_len(unsigned int valid_len)
{
	unsigned int off;

	if (!valid_len)
		return SC23XX_SDIO_BLK_SIZE * 2;

	off = (valid_len >> 10) + 1;
	valid_len = roundup(valid_len + 8 * off + 64, SC23XX_SDIO_BLK_SIZE);
	return min_t(unsigned int, valid_len, SC23XX_SDIO_MAX_RX_LEN);
}

static void sc23xx_sdio_parse_rx(struct sc23xx_sdio *priv,
				 const u8 *buf, unsigned int valid_len)
{
	unsigned int parsed = 0;
	const u8 *p = buf;

	while (parsed < valid_len && (size_t)(p - buf) + 4 <= priv->rx_read_len) {
		struct sc23xx_sdio_puh puh;
		struct sk_buff *skb;
		u16 pkt_len, adv_len;
		u8 chn;

		memcpy(&puh, p, sizeof(puh));
		if (puh.eof || puh.type == 0xf)
			break;

		pkt_len = puh.len;
		if (!pkt_len || pkt_len > SC23XX_SDIO_BLK_SIZE * 2 ||
		    (size_t)(p - buf) + 4 + pkt_len > priv->rx_read_len)
			break;

		parsed += pkt_len;
		adv_len = pkt_len + (puh.check_sum ? 2 : 0);
		chn = puh.subtype + SC23XX_SDIO_TX_CHN_NUM;

		if (chn == SC23XX_SDIO_RX_CMD_PORT) {
			skb = alloc_skb(pkt_len, GFP_KERNEL);
			if (skb) {
				skb_put_data(skb, p + 4, pkt_len);
				sc23xx_rx_msg(&priv->sdev, SC23XX_MSG_TYPE_CMD, skb);
			}
		} else if (chn == SC23XX_SDIO_RX_DATA_PORT ||
			   chn == SC23XX_SDIO_RX_PKT_LOG_PORT) {
			skb = alloc_skb(pkt_len, GFP_KERNEL);
			if (skb) {
				skb_put_data(skb, p + 4, pkt_len);
				sc23xx_rx_msg(&priv->sdev, SC23XX_MSG_TYPE_DATA, skb);
			}
		}

		p += 4 + ALIGN(adv_len, 4);
	}
}

static int sc23xx_sdio_rx_thread(void *data)
{
	struct sc23xx_sdio *priv = data;
	struct sdio_func *func = priv->func;
	unsigned int rem_pacs;

	while (!kthread_should_stop()) {
		wait_for_completion_interruptible(&priv->rx_comp);
		if (priv->exit || kthread_should_stop())
			break;

		do {
			u32 valid_len;
			int ret;

			sc23xx_sdio_wakeup_cp(func);
			sdio_claim_host(func);
			ret = sdio_readsb(func, priv->rx_buf,
					  SDIOHAL_PK_MODE_ADDR,
					  priv->rx_read_len);
			sdio_release_host(func);
			if (ret) {
				dev_err_ratelimited(&func->dev,
						    "SDIO rx read failed: %d\n",
						    ret);
				rem_pacs = 0;
				break;
			}

			rem_pacs = get_unaligned_le32(priv->rx_buf +
						      priv->rx_read_len - 4);
			valid_len = get_unaligned_le32(priv->rx_buf +
						       priv->rx_read_len - 8);
			if (valid_len > priv->rx_read_len - 8)
				valid_len = priv->rx_read_len - 8;

			if (valid_len)
				sc23xx_sdio_parse_rx(priv, priv->rx_buf, valid_len);

			priv->rx_read_len = sc23xx_sdio_next_rx_len(rem_pacs ? valid_len : 0);
		} while (rem_pacs && !priv->exit && !kthread_should_stop());

		spin_lock_irq(&priv->irq_lock);
		if (!priv->rx_irq_enabled && !priv->exit) {
			priv->rx_irq_enabled = true;
			enable_irq(priv->pwr->rx_irq);
		}
		spin_unlock_irq(&priv->irq_lock);
	}

	return 0;
}

static irqreturn_t sc23xx_sdio_rx_irq(int irq, void *data)
{
	struct sc23xx_sdio *priv = data;
	unsigned long flags;

	spin_lock_irqsave(&priv->irq_lock, flags);
	if (priv->rx_irq_enabled) {
		disable_irq_nosync(irq);
		priv->rx_irq_enabled = false;
	}
	spin_unlock_irqrestore(&priv->irq_lock, flags);

	complete(&priv->rx_comp);
	return IRQ_HANDLED;
}

static int sc23xx_sdio_tx_thread(void *data)
{
	struct sc23xx_sdio *priv = data;
	struct sdio_func *func = priv->func;

	while (!kthread_should_stop()) {
		unsigned int used = 0;
		struct sk_buff *skb;

		wait_event_interruptible(priv->tx_wq,
					 !skb_queue_empty(&priv->tx_q) ||
					 priv->exit ||
					 kthread_should_stop());
		if (priv->exit || kthread_should_stop())
			break;

		while ((skb = skb_dequeue(&priv->tx_q)) != NULL) {
			unsigned int padded = 4 + ALIGN(skb->len, 4);
			u8 port = skb->cb[0] ? SC23XX_SDIO_TX_CMD_PORT
					     : SC23XX_SDIO_TX_DATA_PORT;

			if (used + padded + 4 > SC23XX_SDIO_MAX_TX_LEN) {
				unsigned int blk_len = roundup(used + 4,
							       SC23XX_SDIO_BLK_SIZE);

				sc23xx_sdio_set_puh(priv->tx_buf + used, 0, 0, true);
				sc23xx_sdio_wakeup_cp(func);
				sdio_claim_host(func);
				sdio_writesb(func, SDIOHAL_PK_MODE_ADDR,
					     priv->tx_buf, blk_len);
				sdio_release_host(func);
				used = 0;
			}

			if (padded + 4 > SC23XX_SDIO_MAX_TX_LEN) {
				dev_kfree_skb_any(skb);
				continue;
			}

			sc23xx_sdio_set_puh(priv->tx_buf + used, port, skb->len, false);
			memcpy(priv->tx_buf + used + 4, skb->data, skb->len);
			if (padded > 4 + skb->len)
				memset(priv->tx_buf + used + 4 + skb->len, 0,
				       padded - 4 - skb->len);
			used += padded;
			dev_kfree_skb_any(skb);
		}

		if (used) {
			unsigned int blk_len = roundup(used + 4,
						       SC23XX_SDIO_BLK_SIZE);
			int ret;

			sc23xx_sdio_set_puh(priv->tx_buf + used, 0, 0, true);
			sc23xx_sdio_wakeup_cp(func);
			sdio_claim_host(func);
			ret = sdio_writesb(func, SDIOHAL_PK_MODE_ADDR,
					   priv->tx_buf, blk_len);
			sdio_release_host(func);
			if (ret)
				dev_err_ratelimited(&func->dev,
						    "SDIO tx write failed: %d\n",
						    ret);
		}
	}

	return 0;
}

static int sc23xx_sdio_tx_cmd(struct sc23xx_dev *sdev, struct sk_buff *skb)
{
	struct sc23xx_sdio *priv = container_of(sdev, struct sc23xx_sdio, sdev);
	struct sk_buff *tx_skb;

	if (priv->exit)
		return -ENODEV;

	/* Core frees caller's skb after tx_cmd returns */
	tx_skb = skb_copy(skb, GFP_KERNEL);
	if (!tx_skb)
		return -ENOMEM;

	tx_skb->cb[0] = 1;
	skb_queue_tail(&priv->tx_q, tx_skb);
	wake_up(&priv->tx_wq);
	return 0;
}

static void sc23xx_sdio_tx_data(struct sc23xx_dev *sdev, struct sk_buff *skb)
{
	struct sc23xx_sdio *priv = container_of(sdev, struct sc23xx_sdio, sdev);

	if (priv->exit) {
		dev_kfree_skb_any(skb);
		return;
	}

	skb->cb[0] = 0;
	skb_queue_tail(&priv->tx_q, skb);
	wake_up(&priv->tx_wq);
}

static const struct sc23xx_bus_ops sc23xx_sdio_bus_ops = {
	.tx_cmd = sc23xx_sdio_tx_cmd,
	.tx_data = sc23xx_sdio_tx_data,
};

static int sc23xx_sdio_probe(struct sdio_func *func,
			    const struct sdio_device_id *id)
{
	struct sc23xx_marlin3_pwr *pwr;
	struct sc23xx_sdio *priv;
	u8 deint_val = 0;
	int ret;

	if (func->num != 1)
		return -ENODEV;

	mutex_lock(&marlin3_pwr_mutex);
	pwr = active_marlin3_pwr;
	mutex_unlock(&marlin3_pwr_mutex);
	if (!pwr || func->card->host != pwr->mmc_host)
		return -ENODEV;

	/* Allow Func 0 FBR/AON register access outside 0xF0..0xFF */
	func->card->quirks |= MMC_QUIRK_LENIENT_FN0;
	func->card->host->caps |= MMC_CAP_NONREMOVABLE;

	priv = sc23xx_alloc_device(&func->dev, sizeof(*priv),
				   &sc23xx_sdio_bus_ops);
	if (IS_ERR(priv))
		return PTR_ERR(priv);

	sdio_set_drvdata(func, priv);
	priv->func = func;
	priv->pwr = pwr;
	priv->sdev.use_dma = false;
	priv->rx_read_len = SC23XX_SDIO_BLK_SIZE * 2;
	skb_queue_head_init(&priv->tx_q);
	init_waitqueue_head(&priv->tx_wq);
	init_completion(&priv->rx_comp);
	spin_lock_init(&priv->irq_lock);

	priv->rx_buf = kzalloc(SC23XX_SDIO_MAX_RX_LEN, GFP_KERNEL);
	priv->tx_buf = kzalloc(SC23XX_SDIO_MAX_TX_LEN, GFP_KERNEL);
	priv->fw_chunk = kzalloc(SC23XX_SDIO_FW_CHUNK_SIZE, GFP_KERNEL);
	if (!priv->rx_buf || !priv->tx_buf || !priv->fw_chunk) {
		ret = -ENOMEM;
		goto err_free_bufs;
	}

	sdio_claim_host(func);
	ret = sdio_enable_func(func);
	if (!ret) {
		ret = sdio_set_block_size(func, SC23XX_SDIO_BLK_SIZE);
		func->max_blksize = SC23XX_SDIO_BLK_SIZE;
	}
	sdio_release_host(func);
	if (ret) {
		dev_err(&func->dev, "failed to enable SDIO func1: %d\n", ret);
		goto err_free_bufs;
	}

	ret = sc23xx_sdio_download_fw(priv);
	if (ret)
		goto err_disable_func;

	ret = sc23xx_sdio_aon_readb(func, SDIOHAL_FBR_DEINT_EN, &deint_val);
	if (!ret)
		sc23xx_sdio_aon_writeb(func, SDIOHAL_FBR_DEINT_EN,
				       deint_val | SDIOHAL_VAL_DEINT_ENABLE);

	priv->rx_thread = kthread_run(sc23xx_sdio_rx_thread, priv,
				      "sc23xx-sdio-rx");
	if (IS_ERR(priv->rx_thread)) {
		ret = PTR_ERR(priv->rx_thread);
		priv->rx_thread = NULL;
		goto err_disable_func;
	}

	priv->sdev.tx_thread = kthread_run(sc23xx_sdio_tx_thread, priv,
					   "sc23xx-sdio-tx");
	if (IS_ERR(priv->sdev.tx_thread)) {
		ret = PTR_ERR(priv->sdev.tx_thread);
		priv->sdev.tx_thread = NULL;
		goto err_stop_rx;
	}

	priv->rx_irq_enabled = true;
	ret = request_irq(pwr->rx_irq, sc23xx_sdio_rx_irq,
			  IRQF_TRIGGER_HIGH | IRQF_NO_SUSPEND,
			  "sc23xx-sdio-rx", priv);
	if (ret) {
		dev_err(&func->dev, "failed to request RX IRQ %d: %d\n",
			pwr->rx_irq, ret);
		priv->rx_irq_enabled = false;
		goto err_stop_tx;
	}

	ret = sc23xx_load_config(&priv->sdev, "sprd/wifi_board_config.bin");
	if (ret)
		dev_info(&func->dev,
			 "optional wifi_board_config.bin not loaded (%d)\n", ret);

	ret = sc23xx_register_device(&priv->sdev);
	if (ret) {
		dev_err(&func->dev, "sc23xx_register_device failed: %d\n", ret);
		goto err_free_irq;
	}

	return 0;

err_free_irq:
	free_irq(pwr->rx_irq, priv);
err_stop_tx:
	priv->exit = true;
	wake_up(&priv->tx_wq);
	if (priv->sdev.tx_thread)
		kthread_stop(priv->sdev.tx_thread);
err_stop_rx:
	priv->exit = true;
	complete(&priv->rx_comp);
	if (priv->rx_thread)
		kthread_stop(priv->rx_thread);
err_disable_func:
	sdio_claim_host(func);
	sdio_disable_func(func);
	sdio_release_host(func);
err_free_bufs:
	skb_queue_purge(&priv->tx_q);
	kfree(priv->fw_chunk);
	kfree(priv->tx_buf);
	kfree(priv->rx_buf);
	sc23xx_free_device(&priv->sdev);
	return ret;
}

static void sc23xx_sdio_remove(struct sdio_func *func)
{
	struct sc23xx_sdio *priv = sdio_get_drvdata(func);

	if (!priv)
		return;

	priv->exit = true;
	free_irq(priv->pwr->rx_irq, priv);
	wake_up(&priv->tx_wq);
	if (priv->sdev.tx_thread)
		kthread_stop(priv->sdev.tx_thread);
	complete(&priv->rx_comp);
	if (priv->rx_thread)
		kthread_stop(priv->rx_thread);

	sc23xx_unregister_device(&priv->sdev);

	sdio_claim_host(func);
	sdio_disable_func(func);
	sdio_release_host(func);

	skb_queue_purge(&priv->tx_q);
	kfree(priv->fw_chunk);
	kfree(priv->tx_buf);
	kfree(priv->rx_buf);
	sc23xx_free_device(&priv->sdev);
}

static const struct sdio_device_id sc23xx_sdio_ids[] = {
	{ SDIO_DEVICE(0x0000, 0x0000) },
	{ },
};
MODULE_DEVICE_TABLE(sdio, sc23xx_sdio_ids);

static struct sdio_driver sc23xx_sdio_driver = {
	.name = "sc23xx-wlan-sdio",
	.id_table = sc23xx_sdio_ids,
	.probe = sc23xx_sdio_probe,
	.remove = sc23xx_sdio_remove,
};

static int sc23xx_marlin3_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct device_node *sdio_np, *pmic_np;
	struct platform_device *pmic_pdev;
	struct sc23xx_marlin3_pwr *pwr;
	int ret;

	sdio_np = of_parse_phandle(np, "sdhci-name", 0);
	if (!sdio_np)
		return -EINVAL;

	pwr = devm_kzalloc(dev, sizeof(*pwr), GFP_KERNEL);
	if (!pwr) {
		of_node_put(sdio_np);
		return -ENOMEM;
	}

	pwr->dev = dev;
	pwr->mmc_host = sc23xx_find_mmc_host(sdio_np);
	of_node_put(sdio_np);
	if (!pwr->mmc_host)
		return -EPROBE_DEFER;

	pwr->avdd12 = devm_regulator_get_optional(dev, "avdd12");
	if (IS_ERR(pwr->avdd12)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->avdd12);
	}
	pwr->avdd33 = devm_regulator_get_optional(dev, "avdd33");
	if (IS_ERR(pwr->avdd33)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->avdd33);
	}
	pwr->dcxo18 = devm_regulator_get_optional(dev, "dcxo18");
	if (IS_ERR(pwr->dcxo18)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->dcxo18);
	}
	pwr->dvdd12 = devm_regulator_get_optional(dev, "dvdd12");
	if (IS_ERR(pwr->dvdd12)) {
		if (PTR_ERR(pwr->dvdd12) == -EPROBE_DEFER) {
			put_device(&pwr->mmc_host->class_dev);
			return -EPROBE_DEFER;
		}
		pwr->dvdd12 = NULL;
	}

	pwr->clk_aux0 = devm_clk_get_optional(dev, "aux0");
	if (IS_ERR(pwr->clk_aux0)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->clk_aux0);
	}
	pwr->clk_aux0_eb = devm_clk_get_optional(dev, "aux0_eb");
	if (IS_ERR(pwr->clk_aux0_eb)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->clk_aux0_eb);
	}

	pwr->chip_en = devm_gpiod_get(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(pwr->chip_en)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->chip_en);
	}
	pwr->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(pwr->reset)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->reset);
	}
	pwr->rx_irq_gpio = devm_gpiod_get(dev, "m2-wakeup-ap", GPIOD_IN);
	if (IS_ERR(pwr->rx_irq_gpio)) {
		put_device(&pwr->mmc_host->class_dev);
		return PTR_ERR(pwr->rx_irq_gpio);
	}
	pwr->rx_irq = gpiod_to_irq(pwr->rx_irq_gpio);
	if (pwr->rx_irq < 0) {
		put_device(&pwr->mmc_host->class_dev);
		return pwr->rx_irq;
	}

	pmic_np = of_parse_phandle(np, "sprd,pmic-syscon", 0);
	if (pmic_np) {
		pmic_pdev = of_find_device_by_node(pmic_np);
		of_node_put(pmic_np);
		if (!pmic_pdev) {
			put_device(&pwr->mmc_host->class_dev);
			return -EPROBE_DEFER;
		}
		pwr->pmic_regmap = dev_get_regmap(&pmic_pdev->dev, NULL);
		put_device(&pmic_pdev->dev);
	}

	sc23xx_pmic_parse_bound(np, "avdd12-parent-bound-chip",
				&pwr->avdd12_parent_bound);
	sc23xx_pmic_parse_bound(np, "avdd12-bound-wbreq", &pwr->avdd12_bound);
	sc23xx_pmic_parse_bound(np, "avdd33-bound-wbreq", &pwr->avdd33_bound);

	platform_set_drvdata(pdev, pwr);

	mutex_lock(&marlin3_pwr_mutex);
	active_marlin3_pwr = pwr;
	mutex_unlock(&marlin3_pwr_mutex);

	ret = sc23xx_marlin3_power_on(pwr);
	if (ret) {
		dev_err(dev, "Marlin3 power on failed: %d\n", ret);
		goto err_clear;
	}

	dev_info(dev, "Marlin3 powered on; rescanning SDIO host %s\n",
		 mmc_hostname(pwr->mmc_host));
	mmc_detect_change(pwr->mmc_host, 0);
	return 0;

err_clear:
	mutex_lock(&marlin3_pwr_mutex);
	if (active_marlin3_pwr == pwr)
		active_marlin3_pwr = NULL;
	mutex_unlock(&marlin3_pwr_mutex);
	put_device(&pwr->mmc_host->class_dev);
	return ret;
}

static void sc23xx_marlin3_remove(struct platform_device *pdev)
{
	struct sc23xx_marlin3_pwr *pwr = platform_get_drvdata(pdev);

	sc23xx_marlin3_power_off(pwr);
	mutex_lock(&marlin3_pwr_mutex);
	if (active_marlin3_pwr == pwr)
		active_marlin3_pwr = NULL;
	mutex_unlock(&marlin3_pwr_mutex);
	put_device(&pwr->mmc_host->class_dev);
}

static const struct of_device_id sc23xx_marlin3_of_match[] = {
	{ .compatible = "sprd,marlin3" },
	{ }
};
MODULE_DEVICE_TABLE(of, sc23xx_marlin3_of_match);

static struct platform_driver sc23xx_marlin3_driver = {
	.probe = sc23xx_marlin3_probe,
	.remove = sc23xx_marlin3_remove,
	.driver = {
		.name = "sprd-marlin3-pwr",
		.of_match_table = sc23xx_marlin3_of_match,
	},
};

static int __init sc23xx_sdio_module_init(void)
{
	int ret;

	ret = sdio_register_driver(&sc23xx_sdio_driver);
	if (ret)
		return ret;

	ret = platform_driver_register(&sc23xx_marlin3_driver);
	if (ret)
		sdio_unregister_driver(&sc23xx_sdio_driver);

	return ret;
}

static void __exit sc23xx_sdio_module_exit(void)
{
	platform_driver_unregister(&sc23xx_marlin3_driver);
	sdio_unregister_driver(&sc23xx_sdio_driver);
}

module_init(sc23xx_sdio_module_init);
module_exit(sc23xx_sdio_module_exit);

MODULE_AUTHOR("Unisoc / GTA8 Maintainers");
MODULE_DESCRIPTION("Unisoc SC23xx / Marlin3 SDIO wireless driver");
MODULE_LICENSE("GPL");
