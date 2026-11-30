/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Broadcom Kona (BCM21664) display driver
 */

#ifndef __KONA_DRM_H__
#define __KONA_DRM_H__

#include <linux/container_of.h>
#include <linux/types.h>

#include <drm/drm_crtc.h>
#include <drm/drm_device.h>
#include <drm/drm_encoder.h>
#include <drm/drm_plane.h>

struct drm_bridge;
struct kona_dsi;
struct platform_driver;

/**
 * struct kona_drm - the display pipeline: AXIPV display controller + DSI host
 * @drm: the DRM device
 * @axipv: AXIPV registers
 * @plane: the primary plane
 * @crtc: the CRTC, driven by AXIPV
 * @encoder: the DSI encoder
 * @dsi: the DSI host, set by its component bind
 */
struct kona_drm {
	struct drm_device drm;
	void __iomem *axipv;
	struct drm_plane plane;
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct kona_dsi *dsi;
};

#define to_kona_drm(dev) container_of(dev, struct kona_drm, drm)

extern struct platform_driver kona_dsi_driver;

int kona_dsi_frame_start(struct kona_dsi *dsi, u32 wire_bytes, bool te);
int kona_dsi_frame_wait(struct kona_dsi *dsi, unsigned int timeout_ms);
void kona_dsi_frame_stop(struct kona_dsi *dsi);
struct drm_bridge *kona_dsi_bridge(struct kona_dsi *dsi);

#endif /* __KONA_DRM_H__ */
