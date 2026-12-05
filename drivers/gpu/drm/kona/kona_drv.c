// SPDX-License-Identifier: GPL-2.0-only
/*
 * Broadcom Kona (BCM21664) display driver
 *
 * The AXIPV (AXI pixel valve) fetches a frame from memory and, for a DSI
 * command mode panel, streams it into display engine 1 of the DSI host,
 * which sends it as DCS write_memory_start/continue packets. Each update of
 * the primary plane sends one such frame.
 */

#include <linux/aperture.h>
#include <linux/bits.h>
#include <linux/component.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_bridge.h>
#include <drm/drm_bridge_connector.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_of.h>
#include <drm/drm_print.h>

#include "kona_drm.h"

#define AXIPV_NEXT_FRAME		0x00
#define AXIPV_LINE_STRIDE		0x0c
#define AXIPV_BYTES_PER_LINE		0x10
#define AXIPV_LINES_PER_FRAME		0x14
#define AXIPV_AXI_BURST_LEN		0x18
#define AXIPV_WATER_LVL_1		0x1c
#define AXIPV_WATER_LVL_2		0x20
#define AXIPV_PV_START_THRESH		0x24
#define AXIPV_TE_LINE			0x28
#define AXIPV_CTRL			0x2c
#define   AXIPV_CTRL_EN			BIT(0)
#define   AXIPV_CTRL_SFT_RSTN		BIT(1)
#define   AXIPV_CTRL_SINGLE_SHOT	BIT(2)
#define   AXIPV_CTRL_CMD_MODE		BIT(3)
/* Bits 8 and 29 route the pixels to DSI display engine 1, bypassing PV */
#define   AXIPV_CTRL_BYPASS_PV		(BIT(29) | BIT(8))
#define   AXIPV_CTRL_NUM_OUTSTDG_XFERS_8	(3 << 9)
#define   AXIPV_CTRL_AXI_ID_SYS_DUAL	BIT(11)
#define   AXIPV_CTRL_ARPROT		(2 << 12)
#define   AXIPV_CTRL_ARCACHE		(2 << 15)
#define AXIPV_INTR_EN			0x34
#define AXIPV_INTR_STAT			0x38
#define AXIPV_INTR_CLR			0x3c
#define   AXIPV_INTR_ERR_ON_RDATA	BIT(4)
#define AXIPV_AXI_ID_CFG_1		0x40
#define AXIPV_AXI_ID_CFG_2		0x44
#define AXIPV_LB_EMPTY_THRES		0x48

/* Single frames in command mode, as the downstream kernel sets it up */
#define AXIPV_CTRL_CMD_SINGLE_SHOT	(AXIPV_CTRL_SFT_RSTN |		\
					 AXIPV_CTRL_SINGLE_SHOT |	\
					 AXIPV_CTRL_CMD_MODE |		\
					 AXIPV_CTRL_BYPASS_PV |		\
					 AXIPV_CTRL_NUM_OUTSTDG_XFERS_8 | \
					 AXIPV_CTRL_AXI_ID_SYS_DUAL |	\
					 AXIPV_CTRL_ARPROT |		\
					 AXIPV_CTRL_ARCACHE)

#define KONA_FRAME_TIMEOUT_MS		100

static bool te_sync;
module_param(te_sync, bool, 0444);
MODULE_PARM_DESC(te_sync, "Wait for the panel tearing effect signal");

static u32 kona_axipv_read(struct kona_drm *kona, u32 reg)
{
	return readl(kona->axipv + reg);
}

static void kona_axipv_write(struct kona_drm *kona, u32 reg, u32 val)
{
	writel(val, kona->axipv + reg);
}

static void kona_axipv_setup(struct kona_drm *kona,
			     const struct drm_display_mode *mode)
{
	u32 val;

	kona_axipv_write(kona, AXIPV_CTRL, 0);
	if (readl_poll_timeout_atomic(kona->axipv + AXIPV_CTRL, val,
				      val & AXIPV_CTRL_SFT_RSTN, 1, 10))
		drm_warn(&kona->drm, "AXIPV soft reset did not complete\n");

	kona_axipv_write(kona, AXIPV_BYTES_PER_LINE, mode->hdisplay * 4);
	kona_axipv_write(kona, AXIPV_LINES_PER_FRAME, mode->vdisplay);
	kona_axipv_write(kona, AXIPV_LINE_STRIDE, mode->hdisplay * 4);
	kona_axipv_write(kona, AXIPV_AXI_BURST_LEN, 7);
	kona_axipv_write(kona, AXIPV_TE_LINE, mode->vdisplay - 1);
	kona_axipv_write(kona, AXIPV_WATER_LVL_1, 0x701);
	kona_axipv_write(kona, AXIPV_WATER_LVL_2, 0x1c0);
	kona_axipv_write(kona, AXIPV_PV_START_THRESH, 0x80);
	kona_axipv_write(kona, AXIPV_LB_EMPTY_THRES, 0);
	kona_axipv_write(kona, AXIPV_AXI_ID_CFG_1, 0);
	kona_axipv_write(kona, AXIPV_AXI_ID_CFG_2, 0x80);
	kona_axipv_write(kona, AXIPV_INTR_CLR, ~0);
	kona_axipv_write(kona, AXIPV_INTR_EN, AXIPV_INTR_ERR_ON_RDATA);
	kona_axipv_write(kona, AXIPV_CTRL, AXIPV_CTRL_CMD_SINGLE_SHOT);
}

static irqreturn_t kona_axipv_irq(int irq, void *data)
{
	struct kona_drm *kona = data;
	u32 stat = kona_axipv_read(kona, AXIPV_INTR_STAT) &
		   kona_axipv_read(kona, AXIPV_INTR_EN);

	if (!stat)
		return IRQ_NONE;

	kona_axipv_write(kona, AXIPV_INTR_CLR, stat);
	drm_err_ratelimited(&kona->drm, "AXIPV read error, status 0x%08x\n",
			    stat);

	return IRQ_HANDLED;
}

static void kona_send_frame(struct kona_drm *kona, struct drm_framebuffer *fb,
			    struct drm_plane_state *plane_state,
			    const struct drm_display_mode *mode)
{
	u32 ctrl;
	int ret;

	kona_axipv_write(kona, AXIPV_LINE_STRIDE, fb->pitches[0]);
	kona_axipv_write(kona, AXIPV_NEXT_FRAME,
			 drm_fb_dma_get_gem_addr(fb, plane_state, 0));
	kona_axipv_write(kona, AXIPV_INTR_CLR, ~0);

	ret = kona_dsi_frame_start(kona->dsi,
				   mode->hdisplay * mode->vdisplay * 3, te_sync);
	if (ret) {
		drm_err_ratelimited(&kona->drm, "cannot send a %ux%u frame: %d\n",
				    mode->hdisplay, mode->vdisplay, ret);
		return;
	}

	/* One frame: enabling and disabling AXIPV in single shot mode */
	ctrl = kona_axipv_read(kona, AXIPV_CTRL);
	kona_axipv_write(kona, AXIPV_CTRL, ctrl | AXIPV_CTRL_EN);
	kona_axipv_write(kona, AXIPV_CTRL, ctrl & ~AXIPV_CTRL_EN);

	ret = kona_dsi_frame_wait(kona->dsi, KONA_FRAME_TIMEOUT_MS);
	if (ret) {
		drm_err_ratelimited(&kona->drm, "frame timeout\n");
		/* Stop AXIPV before the DSI host clears its FIFOs */
		kona_axipv_setup(kona, mode);
	}
	kona_dsi_frame_stop(kona->dsi);
}

static int kona_plane_atomic_check(struct drm_plane *plane,
				   struct drm_atomic_state *state)
{
	struct drm_plane_state *new_state =
		drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state = NULL;
	int ret;

	if (new_state->crtc)
		crtc_state = drm_atomic_get_new_crtc_state(state,
							   new_state->crtc);

	ret = drm_atomic_helper_check_plane_state(new_state, crtc_state,
						  DRM_PLANE_NO_SCALING,
						  DRM_PLANE_NO_SCALING,
						  false, false);
	if (ret)
		return ret;

	/* AXIPV fetches whole 64-bit words per line */
	if (new_state->fb && new_state->fb->pitches[0] % 8)
		return -EINVAL;

	return 0;
}

static void kona_plane_atomic_update(struct drm_plane *plane,
				     struct drm_atomic_state *state)
{
	struct drm_plane_state *old_state =
		drm_atomic_get_old_plane_state(state, plane);
	struct drm_plane_state *new_state =
		drm_atomic_get_new_plane_state(state, plane);
	struct kona_drm *kona = to_kona_drm(plane->dev);
	struct drm_crtc_state *crtc_state;
	struct drm_rect damage;
	int idx;

	if (!new_state->fb || !new_state->visible ||
	    !drm_atomic_helper_damage_merged(old_state, new_state, &damage))
		return;

	if (!drm_dev_enter(plane->dev, &idx))
		return;

	crtc_state = drm_atomic_get_new_crtc_state(state, new_state->crtc);
	kona_send_frame(kona, new_state->fb, new_state,
			&crtc_state->adjusted_mode);

	drm_dev_exit(idx);
}

static const struct drm_plane_helper_funcs kona_plane_helper_funcs = {
	.atomic_check = kona_plane_atomic_check,
	.atomic_update = kona_plane_atomic_update,
};

static const struct drm_plane_funcs kona_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static int kona_crtc_atomic_check(struct drm_crtc *crtc,
				  struct drm_atomic_state *state)
{
	struct drm_crtc_state *crtc_state =
		drm_atomic_get_new_crtc_state(state, crtc);

	/* Frames are sent on request: there is no vblank interrupt */
	crtc_state->no_vblank = true;

	if (!crtc_state->enable)
		return 0;

	return drm_atomic_helper_check_crtc_primary_plane(crtc_state);
}

static void kona_crtc_atomic_enable(struct drm_crtc *crtc,
				    struct drm_atomic_state *state)
{
	struct drm_crtc_state *crtc_state =
		drm_atomic_get_new_crtc_state(state, crtc);
	struct kona_drm *kona = to_kona_drm(crtc->dev);
	int idx;

	if (!drm_dev_enter(crtc->dev, &idx))
		return;

	kona_axipv_setup(kona, &crtc_state->adjusted_mode);

	drm_dev_exit(idx);
}

static void kona_crtc_atomic_disable(struct drm_crtc *crtc,
				     struct drm_atomic_state *state)
{
	struct kona_drm *kona = to_kona_drm(crtc->dev);

	kona_dsi_frame_stop(kona->dsi);
}

static const struct drm_crtc_helper_funcs kona_crtc_helper_funcs = {
	.atomic_check = kona_crtc_atomic_check,
	.atomic_enable = kona_crtc_atomic_enable,
	.atomic_disable = kona_crtc_atomic_disable,
};

static const struct drm_crtc_funcs kona_crtc_funcs = {
	.reset = drm_atomic_helper_crtc_reset,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
};

static const struct drm_mode_config_funcs kona_mode_config_funcs = {
	.fb_create = drm_gem_fb_create_with_dirty,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

/* Enable the panel and AXIPV before the plane update sends the frame */
static const struct drm_mode_config_helper_funcs kona_mode_config_helpers = {
	.atomic_commit_tail = drm_atomic_helper_commit_tail_rpm,
};

static const u32 kona_formats[] = {
	DRM_FORMAT_XRGB8888,
};

static const u64 kona_modifiers[] = {
	DRM_FORMAT_MOD_LINEAR,
	DRM_FORMAT_MOD_INVALID,
};

DEFINE_DRM_GEM_DMA_FOPS(kona_drm_fops);

static const struct drm_driver kona_drm_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.fops = &kona_drm_fops,
	.name = "kona",
	.desc = "Broadcom Kona display",
	.major = 1,
	.minor = 0,
	DRM_GEM_DMA_DRIVER_OPS,
	DRM_FBDEV_DMA_DRIVER_OPS,
};

static int kona_drm_bind(struct device *dev)
{
	struct kona_drm *kona = dev_get_drvdata(dev);
	struct drm_device *drm = &kona->drm;
	struct drm_connector *connector;
	int ret;

	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;

	drm->mode_config.max_width = 2048;
	drm->mode_config.max_height = 2048;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.funcs = &kona_mode_config_funcs;
	drm->mode_config.helper_private = &kona_mode_config_helpers;

	ret = component_bind_all(dev, kona);
	if (ret)
		return ret;

	ret = drm_universal_plane_init(drm, &kona->plane, BIT(0),
				       &kona_plane_funcs, kona_formats,
				       ARRAY_SIZE(kona_formats), kona_modifiers,
				       DRM_PLANE_TYPE_PRIMARY, NULL);
	if (ret)
		goto err_unbind;
	drm_plane_helper_add(&kona->plane, &kona_plane_helper_funcs);
	drm_plane_enable_fb_damage_clips(&kona->plane);

	ret = drmm_crtc_init_with_planes(drm, &kona->crtc, &kona->plane, NULL,
					 &kona_crtc_funcs, NULL);
	if (ret)
		goto err_unbind;
	drm_crtc_helper_add(&kona->crtc, &kona_crtc_helper_funcs);

	ret = drmm_encoder_init(drm, &kona->encoder, NULL,
				DRM_MODE_ENCODER_DSI, NULL);
	if (ret)
		goto err_unbind;
	kona->encoder.possible_crtcs = drm_crtc_mask(&kona->crtc);

	ret = drm_bridge_attach(&kona->encoder, kona_dsi_bridge(kona->dsi),
				NULL, DRM_BRIDGE_ATTACH_NO_CONNECTOR);
	if (ret)
		goto err_unbind;

	connector = drm_bridge_connector_init(drm, &kona->encoder);
	if (IS_ERR(connector)) {
		ret = PTR_ERR(connector);
		goto err_unbind;
	}
	ret = drm_connector_attach_encoder(connector, &kona->encoder);
	if (ret)
		goto err_unbind;

	drm_mode_config_reset(drm);

	ret = aperture_remove_all_conflicting_devices(kona_drm_driver.name);
	if (ret)
		goto err_unbind;

	ret = drm_dev_register(drm, 0);
	if (ret)
		goto err_unbind;

	drm_client_setup(drm, NULL);

	return 0;

err_unbind:
	component_unbind_all(dev, kona);
	return ret;
}

static void kona_drm_unbind(struct device *dev)
{
	struct kona_drm *kona = dev_get_drvdata(dev);

	drm_dev_unplug(&kona->drm);
	drm_atomic_helper_shutdown(&kona->drm);
	component_unbind_all(dev, kona);
}

static const struct component_master_ops kona_drm_master_ops = {
	.bind = kona_drm_bind,
	.unbind = kona_drm_unbind,
};

static int kona_drm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct component_match *match = NULL;
	struct device_node *child;
	struct kona_drm *kona;
	int irq, ret;

	kona = devm_drm_dev_alloc(dev, &kona_drm_driver, struct kona_drm, drm);
	if (IS_ERR(kona))
		return PTR_ERR(kona);
	platform_set_drvdata(pdev, kona);

	kona->axipv = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(kona->axipv))
		return PTR_ERR(kona->axipv);

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	kona_axipv_write(kona, AXIPV_INTR_EN, 0);
	kona_axipv_write(kona, AXIPV_INTR_CLR, ~0);
	ret = devm_request_irq(dev, irq, kona_axipv_irq, 0, dev_name(dev),
			       kona);
	if (ret)
		return ret;

	/* The DSI host is a child node */
	ret = devm_of_platform_populate(dev);
	if (ret)
		return ret;

	for_each_available_child_of_node(dev->of_node, child)
		drm_of_component_match_add(dev, &match, component_compare_of,
					   child);
	if (IS_ERR_OR_NULL(match))
		return match ? PTR_ERR(match) : -ENODEV;

	return component_master_add_with_match(dev, &kona_drm_master_ops,
					       match);
}

static void kona_drm_remove(struct platform_device *pdev)
{
	component_master_del(&pdev->dev, &kona_drm_master_ops);
}

static void kona_drm_shutdown(struct platform_device *pdev)
{
	struct kona_drm *kona = platform_get_drvdata(pdev);

	if (kona->drm.registered)
		drm_atomic_helper_shutdown(&kona->drm);
}

static const struct of_device_id kona_drm_of_match[] = {
	{ .compatible = "brcm,bcm21664-axipv" },
	{ }
};
MODULE_DEVICE_TABLE(of, kona_drm_of_match);

static struct platform_driver kona_drm_platform_driver = {
	.probe = kona_drm_probe,
	.remove = kona_drm_remove,
	.shutdown = kona_drm_shutdown,
	.driver = {
		.name = "kona-drm",
		.of_match_table = kona_drm_of_match,
	},
};

static struct platform_driver * const kona_drivers[] = {
	&kona_dsi_driver,
	&kona_drm_platform_driver,
};

static int __init kona_drm_init(void)
{
	if (drm_firmware_drivers_only())
		return -ENODEV;

	return platform_register_drivers(kona_drivers, ARRAY_SIZE(kona_drivers));
}
module_init(kona_drm_init);

static void __exit kona_drm_exit(void)
{
	platform_unregister_drivers(kona_drivers, ARRAY_SIZE(kona_drivers));
}
module_exit(kona_drm_exit);

MODULE_DESCRIPTION("Broadcom Kona (BCM21664) display driver");
MODULE_LICENSE("GPL");
