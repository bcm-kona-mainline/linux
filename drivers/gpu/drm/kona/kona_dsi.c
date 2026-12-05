// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom Kona (BCM21664) MIPI DSI host
 *
 * The DSI clocks, PLL and D-PHY are used as the bootloader set them up; this
 * driver sends command packets and command mode frames.
 */

#include <linux/bitfield.h>
#include <linux/completion.h>
#include <linux/component.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include <drm/drm_bridge.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

#include "kona_drm.h"
#include "kona_dsi_regs.h"

#define KONA_DSI_CMD_TIMEOUT_MS		100

struct kona_dsi {
	struct drm_bridge bridge;
	struct mipi_dsi_host host;
	struct device *dev;
	void __iomem *regs;
	int irq;
	struct completion done;
	/* Serializes command transfers and frames */
	struct mutex lock;
	bool frame_active;
	struct drm_bridge *panel_bridge;
};

static inline struct kona_dsi *host_to_kona_dsi(struct mipi_dsi_host *host)
{
	return container_of(host, struct kona_dsi, host);
}

static u32 kona_dsi_read(struct kona_dsi *dsi, u32 reg)
{
	return readl(dsi->regs + reg);
}

static void kona_dsi_write(struct kona_dsi *dsi, u32 reg, u32 val)
{
	writel(val, dsi->regs + reg);
}

static irqreturn_t kona_dsi_irq(int irq, void *data)
{
	struct kona_dsi *dsi = data;
	u32 stat = kona_dsi_read(dsi, KONA_DSI_INT_STAT) &
		   kona_dsi_read(dsi, KONA_DSI_INT_EN);

	if (!stat)
		return IRQ_NONE;

	kona_dsi_write(dsi, KONA_DSI_INT_EN, 0);
	kona_dsi_write(dsi, KONA_DSI_INT_STAT, stat);
	complete(&dsi->done);

	return IRQ_HANDLED;
}

/* Arm the completion for one interrupt; the handler disables it again */
static void kona_dsi_arm(struct kona_dsi *dsi, u32 int_bit)
{
	reinit_completion(&dsi->done);
	kona_dsi_write(dsi, KONA_DSI_INT_STAT, ~0);
	kona_dsi_write(dsi, KONA_DSI_INT_EN, int_bit);
}

static int kona_dsi_wait(struct kona_dsi *dsi, u32 stat_bit,
			 unsigned int timeout_ms)
{
	if (wait_for_completion_timeout(&dsi->done,
					msecs_to_jiffies(timeout_ms)))
		return 0;

	kona_dsi_write(dsi, KONA_DSI_INT_EN, 0);

	/* Without the interrupt, the status register still tells */
	if (kona_dsi_read(dsi, KONA_DSI_STAT) & stat_bit) {
		dev_warn_once(dsi->dev, "interrupt %d did not fire\n",
			      dsi->irq);
		return 0;
	}

	return -ETIMEDOUT;
}

static ssize_t kona_dsi_read_response(struct kona_dsi *dsi,
				      const struct mipi_dsi_msg *msg)
{
	u32 rx = kona_dsi_read(dsi, KONA_DSI_RXPKT1_H);
	int len = kona_dsi_rx_len(rx);
	u8 *buf = msg->rx_buf;
	size_t i, n;

	if (rx & KONA_DSI_RXPKT_H_ERR)
		dev_dbg(dsi->dev, "reply header 0x%08x has error flags\n", rx);

	if (len < 0) {
		dev_err_ratelimited(dsi->dev, "unexpected response, header 0x%08x\n",
				    rx);
		return len;
	}

	n = min_t(size_t, len, msg->rx_len);
	if (rx & KONA_DSI_RXPKT_H_PKT_TYPE_LONG) {
		for (i = 0; i < n; i++)
			buf[i] = kona_dsi_read(dsi, KONA_DSI_RX_FIFO);
	} else {
		u32 param = FIELD_GET(KONA_DSI_RXPKT_H_BC_PARAM, rx);

		for (i = 0; i < n; i++)
			buf[i] = param >> (8 * i);
	}

	return n;
}

/*
 * A read turns data lane 0 around so that the panel can reply. A panel that
 * does not reply, for instance because it is powered off, never turns it back,
 * and with no turnaround timeout set up nothing can be sent anymore. Force the
 * lane back to its stop state, as the vendor kernel's BTA recovery does.
 */
static void kona_dsi_lane0_recover(struct kona_dsi *dsi)
{
	u32 phyc = kona_dsi_read(dsi, KONA_DSI_PHYC) &
		   ~KONA_DSI_PHYC_FORCE_TXSTOP_0;

	kona_dsi_write(dsi, KONA_DSI_PHYC, phyc | KONA_DSI_PHYC_FORCE_TXSTOP_0);
	usleep_range(1000, 2000);
	kona_dsi_write(dsi, KONA_DSI_CTRL, kona_dsi_read(dsi, KONA_DSI_CTRL) |
		       KONA_DSI_CTRL_CLR_CDF | KONA_DSI_CTRL_CLR_LDF);
	kona_dsi_write(dsi, KONA_DSI_PHYC, phyc);
}

static ssize_t kona_dsi_xfer(struct kona_dsi *dsi,
			     const struct mipi_dsi_msg *msg)
{
	bool lp = msg->flags & MIPI_DSI_MSG_USE_LPM;
	bool bta = msg->rx_len > 0;
	struct mipi_dsi_packet pkt;
	struct kona_dsi_cmd_regs r;
	u32 disp1 = 0;
	ssize_t ret;
	size_t i;
	int err;

	err = mipi_dsi_create_packet(&pkt, msg);
	if (err)
		return err;

	if (mipi_dsi_packet_format_is_long(msg->type)) {
		err = kona_dsi_long_regs(pkt.header[0], pkt.payload_length, lp,
					 bta, &r);
		if (err)
			return err;
	} else {
		kona_dsi_short_regs(pkt.header[0], pkt.header[1],
				    pkt.header[2], lp, bta, &r);
	}

	mutex_lock(&dsi->lock);

	kona_dsi_write(dsi, KONA_DSI_CTRL, kona_dsi_read(dsi, KONA_DSI_CTRL) |
		       KONA_DSI_CTRL_CLR_CDF | KONA_DSI_CTRL_CLR_PDF |
		       KONA_DSI_CTRL_CLR_RXF);
	kona_dsi_write(dsi, KONA_DSI_STAT, ~0);

	for (i = 0; i < r.cfifo_len; i++)
		kona_dsi_write(dsi, KONA_DSI_CMD_FIFO, pkt.payload[i]);

	if (r.pfifo_len) {
		/* The rest of the payload goes through DE1, big endian */
		disp1 = kona_dsi_read(dsi, KONA_DSI_DISP1_CTRL);
		kona_dsi_write(dsi, KONA_DSI_DISP1_CTRL,
			       (disp1 & ~KONA_DSI_DISP1_CTRL_PFORMAT) |
			       FIELD_PREP(KONA_DSI_DISP1_CTRL_PFORMAT,
					  KONA_DSI_DISP1_PFORMAT_BE) |
			       KONA_DSI_DISP1_CTRL_EN);
		for (i = r.cfifo_len; i < pkt.payload_length; i += 4) {
			const u8 *b = &pkt.payload[i];

			kona_dsi_write(dsi, KONA_DSI_PIX_FIFO,
				       b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]);
		}
	}

	kona_dsi_arm(dsi, bta ? KONA_DSI_INT_RX1_PKT : KONA_DSI_INT_TXPKT1_DONE);
	kona_dsi_write(dsi, KONA_DSI_TXPKT1_H, r.h);
	kona_dsi_write(dsi, KONA_DSI_TXPKT1_C, r.c | KONA_DSI_TXPKT_C_CMD_EN);

	err = kona_dsi_wait(dsi, bta ? KONA_DSI_STAT_RX1_PKT :
			    KONA_DSI_STAT_TXPKT1_DONE, KONA_DSI_CMD_TIMEOUT_MS);

	kona_dsi_write(dsi, KONA_DSI_TXPKT1_C, r.c);
	if (r.pfifo_len)
		kona_dsi_write(dsi, KONA_DSI_DISP1_CTRL,
			       disp1 & ~KONA_DSI_DISP1_CTRL_EN);

	if (err) {
		dev_err_ratelimited(dsi->dev, "%s of type 0x%02x timed out\n",
				    bta ? "read" : "write", msg->type);
		if (bta)
			kona_dsi_lane0_recover(dsi);
		ret = err;
	} else if (bta) {
		ret = kona_dsi_read_response(dsi, msg);
	} else {
		ret = msg->tx_len;
	}

	mutex_unlock(&dsi->lock);

	return ret;
}

/**
 * kona_dsi_frame_start() - start sending a command mode frame
 * @dsi: the DSI host
 * @wire_bytes: frame size on the wire, in bytes
 * @te: wait for the panel's tearing effect signal
 *
 * Sets up display engine 1 and the packet engines and starts them; the
 * caller then starts AXIPV, which streams the pixels into display engine 1.
 * After a successful call, kona_dsi_frame_stop() must always follow.
 *
 * Return: 0 or a negative error code.
 */
int kona_dsi_frame_start(struct kona_dsi *dsi, u32 wire_bytes, bool te)
{
	struct kona_dsi_frame_regs r;
	u32 val;
	int ret;

	ret = kona_dsi_frame_regs(wire_bytes, te, &r);
	if (ret)
		return ret;

	/* Held until kona_dsi_frame_stop() */
	mutex_lock(&dsi->lock);
	dsi->frame_active = true;

	kona_dsi_write(dsi, KONA_DSI_CTRL, kona_dsi_read(dsi, KONA_DSI_CTRL) |
		       KONA_DSI_CTRL_CLR_CDF | KONA_DSI_CTRL_CLR_PDF |
		       KONA_DSI_CTRL_CLR_RXF | KONA_DSI_CTRL_CLR_LDF);
	kona_dsi_write(dsi, KONA_DSI_STAT, ~0);

	val = kona_dsi_read(dsi, KONA_DSI_DISP1_CTRL) &
	      ~(KONA_DSI_DISP1_CTRL_EN | KONA_DSI_DISP1_CTRL_PFORMAT |
		KONA_DSI_DISP1_CTRL_DMA_THRESH);
	kona_dsi_write(dsi, KONA_DSI_DISP1_CTRL, val | KONA_DSI_DISP1_CTRL_EN |
		       FIELD_PREP(KONA_DSI_DISP1_CTRL_PFORMAT,
				  KONA_DSI_DISP1_PFORMAT_888U) |
		       FIELD_PREP(KONA_DSI_DISP1_CTRL_DMA_THRESH, 8));

	kona_dsi_write(dsi, KONA_DSI_CMD_FIFO, MIPI_DCS_WRITE_MEMORY_START);
	if (r.cont_c) {
		kona_dsi_write(dsi, KONA_DSI_TXPKT2_H, r.first_h);
		kona_dsi_write(dsi, KONA_DSI_TXPKT2_C, r.first_c);
		kona_dsi_write(dsi, KONA_DSI_CMD_FIFO,
			       MIPI_DCS_WRITE_MEMORY_CONTINUE);
		kona_dsi_write(dsi, KONA_DSI_TXPKT1_H, r.cont_h);
		kona_dsi_write(dsi, KONA_DSI_TXPKT1_C, r.cont_c);
	} else {
		kona_dsi_write(dsi, KONA_DSI_TXPKT1_H, r.first_h);
		kona_dsi_write(dsi, KONA_DSI_TXPKT1_C, r.first_c);
	}

	kona_dsi_arm(dsi, KONA_DSI_INT_TXPKT1_DONE);
	if (r.cont_c)
		kona_dsi_write(dsi, KONA_DSI_TXPKT2_C,
			       r.first_c | KONA_DSI_TXPKT_C_CMD_EN);
	kona_dsi_write(dsi, KONA_DSI_TXPKT1_C,
		       (r.cont_c ? r.cont_c : r.first_c) | KONA_DSI_TXPKT_C_CMD_EN);

	return 0;
}

/**
 * kona_dsi_frame_wait() - wait for the frame started by kona_dsi_frame_start()
 * @dsi: the DSI host
 * @timeout_ms: how long to wait
 *
 * Return: 0, or -ETIMEDOUT if the last packet was not sent in time.
 */
int kona_dsi_frame_wait(struct kona_dsi *dsi, unsigned int timeout_ms)
{
	return kona_dsi_wait(dsi, KONA_DSI_STAT_TXPKT1_DONE, timeout_ms);
}

/*
 * Clearing CMD_EN does not stop a packet engine that has started: one that
 * waits for a tearing effect signal that never comes stays busy, and the
 * command packets of engine 1 then queue behind it. Switching the DSI host
 * off and on again resets the packet engines and keeps its setup.
 */
static void kona_dsi_reset_engines(struct kona_dsi *dsi)
{
	u32 ctrl;

	if (!(kona_dsi_read(dsi, KONA_DSI_STAT) &
	      (KONA_DSI_STAT_TXPKT1_BUSY | KONA_DSI_STAT_TXPKT2_BUSY)))
		return;

	ctrl = kona_dsi_read(dsi, KONA_DSI_CTRL);
	kona_dsi_write(dsi, KONA_DSI_CTRL, ctrl & ~KONA_DSI_CTRL_DSI1_EN);
	usleep_range(1000, 2000);
	kona_dsi_write(dsi, KONA_DSI_CTRL, ctrl | KONA_DSI_CTRL_DSI1_EN);
}

/**
 * kona_dsi_frame_stop() - stop the packet engines and display engine 1
 * @dsi: the DSI host
 *
 * Ends a frame, finished or not. For an unfinished frame, the caller stops
 * the pixel source first: pixels that arrive after the FIFO clear here would
 * start the next frame.
 */
void kona_dsi_frame_stop(struct kona_dsi *dsi)
{
	kona_dsi_write(dsi, KONA_DSI_INT_EN, 0);
	kona_dsi_write(dsi, KONA_DSI_TXPKT1_C,
		       kona_dsi_read(dsi, KONA_DSI_TXPKT1_C) &
		       ~KONA_DSI_TXPKT_C_CMD_EN);
	kona_dsi_write(dsi, KONA_DSI_TXPKT2_C,
		       kona_dsi_read(dsi, KONA_DSI_TXPKT2_C) &
		       ~KONA_DSI_TXPKT_C_CMD_EN);
	/*
	 * Clear the FIFOs while display engine 1 still runs: a clear with it
	 * disabled leaves the pixels of an unfinished frame in its input, and
	 * every later frame then starts with the last pixels of the one before.
	 */
	kona_dsi_write(dsi, KONA_DSI_CTRL, kona_dsi_read(dsi, KONA_DSI_CTRL) |
		       KONA_DSI_CTRL_CLR_CDF | KONA_DSI_CTRL_CLR_PDF);
	kona_dsi_write(dsi, KONA_DSI_DISP1_CTRL,
		       kona_dsi_read(dsi, KONA_DSI_DISP1_CTRL) &
		       ~KONA_DSI_DISP1_CTRL_EN);
	kona_dsi_reset_engines(dsi);

	if (dsi->frame_active) {
		dsi->frame_active = false;
		mutex_unlock(&dsi->lock);
	}
}

struct drm_bridge *kona_dsi_bridge(struct kona_dsi *dsi)
{
	return &dsi->bridge;
}

static int kona_dsi_bridge_attach(struct drm_bridge *bridge,
				  struct drm_encoder *encoder,
				  enum drm_bridge_attach_flags flags)
{
	return drm_bridge_attach(encoder, bridge->next_bridge, bridge, flags);
}

static const struct drm_bridge_funcs kona_dsi_bridge_funcs = {
	.attach = kona_dsi_bridge_attach,
};

static int kona_dsi_bind(struct device *dev, struct device *master,
			 void *data)
{
	struct kona_dsi *dsi = dev_get_drvdata(dev);
	struct kona_drm *kona = data;
	struct device_node *child;
	struct drm_bridge *bridge;
	struct drm_panel *panel;

	child = of_get_next_available_child(dev->of_node, NULL);
	if (!child)
		return dev_err_probe(dev, -ENODEV, "no panel node\n");
	panel = of_drm_find_panel(child);
	of_node_put(child);
	if (IS_ERR(panel))
		return dev_err_probe(dev, PTR_ERR(panel), "no panel\n");

	bridge = drm_panel_bridge_add_typed(panel, DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(bridge))
		return dev_err_probe(dev, PTR_ERR(bridge),
				     "cannot add the panel bridge\n");

	dsi->panel_bridge = bridge;
	/* Put by the DRM core when this bridge is freed, or in unbind */
	dsi->bridge.next_bridge = drm_bridge_get(bridge);
	kona->dsi = dsi;

	return 0;
}

static void kona_dsi_unbind(struct device *dev, struct device *master,
			    void *data)
{
	struct kona_dsi *dsi = dev_get_drvdata(dev);
	struct kona_drm *kona = data;

	kona->dsi = NULL;
	drm_bridge_put(dsi->bridge.next_bridge);
	dsi->bridge.next_bridge = NULL;
	drm_panel_bridge_remove(dsi->panel_bridge);
	dsi->panel_bridge = NULL;
}

static const struct component_ops kona_dsi_component_ops = {
	.bind = kona_dsi_bind,
	.unbind = kona_dsi_unbind,
};

static int kona_dsi_host_attach(struct mipi_dsi_host *host,
				struct mipi_dsi_device *device)
{
	struct kona_dsi *dsi = host_to_kona_dsi(host);

	/* The bootloader set up two lanes for an RGB888 command mode panel */
	if (device->lanes != 2 || device->format != MIPI_DSI_FMT_RGB888 ||
	    device->mode_flags & MIPI_DSI_MODE_VIDEO) {
		dev_err(dsi->dev, "only 2 lane RGB888 command mode panels are supported\n");
		return -EINVAL;
	}

	/* The panel is there now: let the display controller bind */
	return component_add(dsi->dev, &kona_dsi_component_ops);
}

static int kona_dsi_host_detach(struct mipi_dsi_host *host,
				struct mipi_dsi_device *device)
{
	struct kona_dsi *dsi = host_to_kona_dsi(host);

	component_del(dsi->dev, &kona_dsi_component_ops);

	return 0;
}

static ssize_t kona_dsi_host_transfer(struct mipi_dsi_host *host,
				      const struct mipi_dsi_msg *msg)
{
	return kona_dsi_xfer(host_to_kona_dsi(host), msg);
}

static const struct mipi_dsi_host_ops kona_dsi_host_ops = {
	.attach = kona_dsi_host_attach,
	.detach = kona_dsi_host_detach,
	.transfer = kona_dsi_host_transfer,
};

static int kona_dsi_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct kona_dsi *dsi;
	int ret;

	dsi = devm_drm_bridge_alloc(dev, struct kona_dsi, bridge,
				    &kona_dsi_bridge_funcs);
	if (IS_ERR(dsi))
		return PTR_ERR(dsi);

	dsi->dev = dev;
	init_completion(&dsi->done);
	ret = devm_mutex_init(dev, &dsi->lock);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, dsi);

	dsi->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(dsi->regs))
		return PTR_ERR(dsi->regs);

	if (!(kona_dsi_read(dsi, KONA_DSI_CTRL) & KONA_DSI_CTRL_DSI1_EN))
		return dev_err_probe(dev, -ENODEV,
				     "DSI host not enabled by the bootloader\n");

	dsi->irq = platform_get_irq(pdev, 0);
	if (dsi->irq < 0)
		return dsi->irq;

	kona_dsi_write(dsi, KONA_DSI_INT_EN, 0);
	kona_dsi_write(dsi, KONA_DSI_INT_STAT, ~0);
	ret = devm_request_irq(dev, dsi->irq, kona_dsi_irq, 0, dev_name(dev),
			       dsi);
	if (ret)
		return ret;

	dsi->bridge.of_node = dev->of_node;
	ret = devm_drm_bridge_add(dev, &dsi->bridge);
	if (ret)
		return ret;

	dsi->host.dev = dev;
	dsi->host.ops = &kona_dsi_host_ops;
	/*
	 * The component is added once the panel attaches, so that the
	 * display controller never binds without it.
	 */
	return mipi_dsi_host_register(&dsi->host);
}

static void kona_dsi_remove(struct platform_device *pdev)
{
	struct kona_dsi *dsi = platform_get_drvdata(pdev);

	mipi_dsi_host_unregister(&dsi->host);
}

static const struct of_device_id kona_dsi_of_match[] = {
	{ .compatible = "brcm,bcm21664-dsi" },
	{ }
};
MODULE_DEVICE_TABLE(of, kona_dsi_of_match);

struct platform_driver kona_dsi_driver = {
	.probe = kona_dsi_probe,
	.remove = kona_dsi_remove,
	.driver = {
		.name = "kona-dsi",
		.of_match_table = kona_dsi_of_match,
	},
};
