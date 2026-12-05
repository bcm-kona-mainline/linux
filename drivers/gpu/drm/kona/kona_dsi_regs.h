/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Broadcom Kona (BCM21664) DSI host registers and packet register helpers
 *
 * The DSI host has the register layout of the VideoCore 4 DSI1 block. Two
 * packet engines (TXPKT1, TXPKT2) send packets whose payload comes from the
 * command FIFO, display engine 1 (DE1) or both. In command mode, a frame is
 * one DCS write_memory_start packet followed by repeated
 * write_memory_continue packets, with the pixels streamed into DE1.
 */

#ifndef __KONA_DSI_REGS_H__
#define __KONA_DSI_REGS_H__

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/types.h>

#include <video/mipi_display.h>

#define KONA_DSI_CTRL				0x00
#define   KONA_DSI_CTRL_DSI1_EN			BIT(0)
#define   KONA_DSI_CTRL_CLR_CDF			BIT(4)
#define   KONA_DSI_CTRL_CLR_PDF			BIT(5)
#define   KONA_DSI_CTRL_CLR_RXF			BIT(6)
#define   KONA_DSI_CTRL_CLR_LDF			BIT(7)
#define   KONA_DSI_CTRL_TE_TRIGC		GENMASK(17, 16)

#define KONA_DSI_TXPKT1_C			0x04
#define KONA_DSI_TXPKT1_H			0x08
#define KONA_DSI_TXPKT2_C			0x0c
#define KONA_DSI_TXPKT2_H			0x10
#define   KONA_DSI_TXPKT_C_CMD_EN		BIT(0)
#define   KONA_DSI_TXPKT_C_CMD_TE_EN		BIT(1)
#define   KONA_DSI_TXPKT_C_CMD_TYPE_LONG	BIT(2)
#define   KONA_DSI_TXPKT_C_CMD_MODE_LP		BIT(3)
#define   KONA_DSI_TXPKT_C_CMD_CTRL		GENMASK(5, 4)
#define     KONA_DSI_CMD_CTRL_BTA		1
#define   KONA_DSI_TXPKT_C_DISPLAY_NO		GENMASK(9, 8)
#define     KONA_DSI_SRC_CMD_FIFO		0
#define     KONA_DSI_SRC_DE1			2
#define   KONA_DSI_TXPKT_C_CMD_REPEAT		GENMASK(23, 10)
#define   KONA_DSI_TXPKT_H_DT			GENMASK(7, 0)
#define   KONA_DSI_TXPKT_H_BC_PARAM		GENMASK(23, 8)
#define   KONA_DSI_TXPKT_H_BC_CMDFIFO		GENMASK(31, 24)

#define KONA_DSI_RXPKT1_H			0x14
#define KONA_DSI_RXPKT2_H			0x18
#define   KONA_DSI_RXPKT_H_DT			GENMASK(7, 0)
#define   KONA_DSI_RXPKT_H_BC_PARAM		GENMASK(23, 8)
#define   KONA_DSI_RXPKT_H_PKT_TYPE_LONG	BIT(24)
/* CRC, ECC and incomplete packet flags, see kona_dsi_rx_len() */
#define   KONA_DSI_RXPKT_H_ERR			(GENMASK(31, 29) | BIT(25))

#define KONA_DSI_CMD_FIFO			0x1c
#define KONA_DSI_PIX_FIFO			0x20
#define KONA_DSI_RX_FIFO			0x24

#define KONA_DSI_DISP1_CTRL			0x2c
#define   KONA_DSI_DISP1_CTRL_EN		BIT(0)
#define   KONA_DSI_DISP1_CTRL_PFORMAT		GENMASK(2, 1)
#define     KONA_DSI_DISP1_PFORMAT_888U		1
#define     KONA_DSI_DISP1_PFORMAT_BE		3
#define   KONA_DSI_DISP1_CTRL_DMA_THRESH	GENMASK(12, 4)

#define KONA_DSI_INT_STAT			0x30
#define KONA_DSI_INT_EN				0x34
#define   KONA_DSI_INT_TXPKT1_DONE		BIT(1)
#define   KONA_DSI_INT_RX1_PKT			BIT(4)

#define KONA_DSI_STAT				0x38
#define   KONA_DSI_STAT_TXPKT1_DONE		BIT(1)
#define   KONA_DSI_STAT_TXPKT1_BUSY		BIT(2)
#define   KONA_DSI_STAT_TXPKT2_BUSY		BIT(5)
#define   KONA_DSI_STAT_RX1_PKT			BIT(6)

#define KONA_DSI_PHYC				0x4c
#define   KONA_DSI_PHYC_FORCE_TXSTOP_0		BIT(2)

#define KONA_DSI_ID				0x88

#define KONA_DSI_CMD_FIFO_BYTES			16
#define KONA_DSI_PIX_FIFO_BYTES			1024
#define KONA_DSI_CM_PKT_BYTES			768
#define KONA_DSI_PKT_REPEAT_MAX			0x3fff

/* Data type of the frame packets: DCS long write on virtual channel 0 */
#define KONA_DSI_DT_DCS_LONG_WRITE		0x39

/**
 * struct kona_dsi_frame_regs - packet engine values for one command mode frame
 * @first_c: control value of the write_memory_start packet
 * @first_h: header value of the write_memory_start packet
 * @cont_c: control value of the write_memory_continue packets, 0 if none
 * @cont_h: header value of the write_memory_continue packets, 0 if none
 */
struct kona_dsi_frame_regs {
	u32 first_c;
	u32 first_h;
	u32 cont_c;
	u32 cont_h;
};

/**
 * struct kona_dsi_cmd_regs - packet engine values for one command packet
 * @c: control value
 * @h: header value
 * @cfifo_len: payload bytes to write to the command FIFO, first
 * @pfifo_len: payload bytes to write to the pixel FIFO, after those
 */
struct kona_dsi_cmd_regs {
	u32 c;
	u32 h;
	u32 cfifo_len;
	u32 pfifo_len;
};

static inline u32 kona_dsi_pkt_h(u8 dt_vc, u32 param, u32 cfifo_len)
{
	return FIELD_PREP(KONA_DSI_TXPKT_H_DT, dt_vc) |
	       FIELD_PREP(KONA_DSI_TXPKT_H_BC_PARAM, param) |
	       FIELD_PREP(KONA_DSI_TXPKT_H_BC_CMDFIFO, cfifo_len);
}

static inline u32 kona_dsi_pkt_c(bool long_pkt, bool lp, bool bta, u32 src,
				 u32 repeat)
{
	return (long_pkt ? KONA_DSI_TXPKT_C_CMD_TYPE_LONG : 0) |
	       (lp ? KONA_DSI_TXPKT_C_CMD_MODE_LP : 0) |
	       FIELD_PREP(KONA_DSI_TXPKT_C_CMD_CTRL,
			  bta ? KONA_DSI_CMD_CTRL_BTA : 0) |
	       FIELD_PREP(KONA_DSI_TXPKT_C_DISPLAY_NO, src) |
	       FIELD_PREP(KONA_DSI_TXPKT_C_CMD_REPEAT, repeat);
}

/**
 * kona_dsi_frame_regs() - compute the packets of one command mode frame
 * @wire_bytes: frame size on the wire, in bytes
 * @te: wait for the tearing effect signal before the first packet
 * @r: the packet engine values, without CMD_EN
 *
 * The frame is split into 768 byte packets: one write_memory_start packet
 * that also carries any remainder, then write_memory_continue packets. Each
 * packet takes its DCS command byte from the command FIFO and its pixels
 * from DE1, and is sent in high speed mode.
 *
 * Return: 0, or -EINVAL if the frame cannot be sent this way.
 */
static inline int kona_dsi_frame_regs(u32 wire_bytes, bool te,
				      struct kona_dsi_frame_regs *r)
{
	u32 repeat = wire_bytes / KONA_DSI_CM_PKT_BYTES;
	u32 first = wire_bytes % KONA_DSI_CM_PKT_BYTES;

	if (repeat && !first) {
		first = KONA_DSI_CM_PKT_BYTES;
		repeat--;
	}
	if (!first || first % 4 || repeat > KONA_DSI_PKT_REPEAT_MAX)
		return -EINVAL;

	r->first_c = kona_dsi_pkt_c(true, false, false, KONA_DSI_SRC_DE1, 1) |
		     (te ? KONA_DSI_TXPKT_C_CMD_TE_EN : 0);
	r->first_h = kona_dsi_pkt_h(KONA_DSI_DT_DCS_LONG_WRITE, first + 1, 1);

	if (repeat) {
		r->cont_c = kona_dsi_pkt_c(true, false, false, KONA_DSI_SRC_DE1,
					   repeat);
		r->cont_h = kona_dsi_pkt_h(KONA_DSI_DT_DCS_LONG_WRITE,
					   KONA_DSI_CM_PKT_BYTES + 1, 1);
	} else {
		r->cont_c = 0;
		r->cont_h = 0;
	}

	return 0;
}

/**
 * kona_dsi_short_regs() - compute a short command packet
 * @dt_vc: data type and virtual channel (packet header byte 0)
 * @d0: first data byte (packet header byte 1)
 * @d1: second data byte (packet header byte 2)
 * @lp: send in low power mode
 * @bta: end with a bus turnaround, to receive a response
 * @r: the packet engine values, without CMD_EN
 */
static inline void kona_dsi_short_regs(u8 dt_vc, u8 d0, u8 d1, bool lp,
				       bool bta, struct kona_dsi_cmd_regs *r)
{
	r->c = kona_dsi_pkt_c(false, lp, bta, KONA_DSI_SRC_CMD_FIFO, 1);
	r->h = kona_dsi_pkt_h(dt_vc, d0 | d1 << 8, 0);
	r->cfifo_len = 0;
	r->pfifo_len = 0;
}

/**
 * kona_dsi_long_regs() - compute a long command packet
 * @dt_vc: data type and virtual channel (packet header byte 0)
 * @len: payload length in bytes
 * @lp: send in low power mode
 * @bta: end with a bus turnaround, to receive a response
 * @r: the packet engine values, without CMD_EN
 *
 * Payloads of up to 16 bytes go through the command FIFO. Longer ones put
 * their first len % 4 bytes (or whatever exceeds the 1024 byte pixel FIFO)
 * into the command FIFO and the rest, as 32-bit words, into the pixel FIFO.
 *
 * Return: 0, or -EINVAL if the payload does not fit the FIFOs.
 */
static inline int kona_dsi_long_regs(u8 dt_vc, size_t len, bool lp, bool bta,
				     struct kona_dsi_cmd_regs *r)
{
	size_t cfifo;

	if (len <= KONA_DSI_CMD_FIFO_BYTES)
		cfifo = len;
	else if (len <= KONA_DSI_PIX_FIFO_BYTES)
		cfifo = len % 4;
	else
		cfifo = len - KONA_DSI_PIX_FIFO_BYTES;
	if (cfifo > KONA_DSI_CMD_FIFO_BYTES)
		return -EINVAL;

	r->cfifo_len = cfifo;
	r->pfifo_len = len - cfifo;
	r->c = kona_dsi_pkt_c(true, lp, bta, r->pfifo_len ? KONA_DSI_SRC_DE1 :
			      KONA_DSI_SRC_CMD_FIFO, 1);
	r->h = kona_dsi_pkt_h(dt_vc, len, cfifo);

	return 0;
}

/**
 * kona_dsi_rx_len() - decode the header of a received packet
 * @rx_h: RXPKT1_H value
 *
 * The CRC and ECC flags are not checked, as vc4's driver for the same DSI
 * block does not check them either: the replies of the Galaxy Ace 3 Duos
 * panel carry ECC_ERR with valid data.
 *
 * Return: the number of data bytes of a read response, or -EIO for an
 * acknowledge and error report or any other packet.
 */
static inline int kona_dsi_rx_len(u32 rx_h)
{
	switch (FIELD_GET(KONA_DSI_RXPKT_H_DT, rx_h) & 0x3f) {
	case MIPI_DSI_RX_GENERIC_SHORT_READ_RESPONSE_1BYTE:
	case MIPI_DSI_RX_DCS_SHORT_READ_RESPONSE_1BYTE:
		return 1;
	case MIPI_DSI_RX_GENERIC_SHORT_READ_RESPONSE_2BYTE:
	case MIPI_DSI_RX_DCS_SHORT_READ_RESPONSE_2BYTE:
		return 2;
	case MIPI_DSI_RX_GENERIC_LONG_READ_RESPONSE:
	case MIPI_DSI_RX_DCS_LONG_READ_RESPONSE:
		return FIELD_GET(KONA_DSI_RXPKT_H_BC_PARAM, rx_h);
	default:
		return -EIO;
	}
}

#endif /* __KONA_DSI_REGS_H__ */
