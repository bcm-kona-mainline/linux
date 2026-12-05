// SPDX-License-Identifier: GPL-2.0-only
/*
 * KUnit tests for the Broadcom Kona DSI packet register helpers
 *
 * The 480x800 frame values were verified on a BCM21664 phone, where the
 * bootloader leaves exactly these packet engine values behind.
 */

#include <kunit/test.h>

#include "../kona_dsi_regs.h"

/* 480x800 pixels, RGB888 on the wire */
#define FRAME_480X800_BYTES	(480 * 800 * 3)

static void kona_dsi_test_frame_480x800(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_frame_regs(FRAME_480X800_BYTES, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.first_c, 0x00000604U);
	KUNIT_EXPECT_EQ(test, r.first_h, 0x01030139U);
	KUNIT_EXPECT_EQ(test, r.cont_c, 0x00176e04U);
	KUNIT_EXPECT_EQ(test, r.cont_h, 0x01030139U);
}

static void kona_dsi_test_frame_te(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_frame_regs(FRAME_480X800_BYTES, true, &r), 0);
	KUNIT_EXPECT_EQ(test, r.first_c, 0x00000606U);
	KUNIT_EXPECT_EQ(test, r.cont_c, 0x00176e04U);
}

static void kona_dsi_test_frame_remainder(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_frame_regs(1000, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.first_c, 0x00000604U);
	KUNIT_EXPECT_EQ(test, r.first_h, 0x0100e939U);
	KUNIT_EXPECT_EQ(test, r.cont_c, 0x00000604U);
	KUNIT_EXPECT_EQ(test, r.cont_h, 0x01030139U);
}

static void kona_dsi_test_frame_single(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_frame_regs(768, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.first_c, 0x00000604U);
	KUNIT_EXPECT_EQ(test, r.first_h, 0x01030139U);
	KUNIT_EXPECT_EQ(test, r.cont_c, 0U);
	KUNIT_EXPECT_EQ(test, r.cont_h, 0U);
}

static void kona_dsi_test_frame_unaligned(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_EXPECT_EQ(test, kona_dsi_frame_regs(1001, false, &r), -EINVAL);
}

static void kona_dsi_test_frame_too_long(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_EXPECT_EQ(test, kona_dsi_frame_regs(768 * 16385, false, &r), -EINVAL);
}

static void kona_dsi_test_frame_empty(struct kunit *test)
{
	struct kona_dsi_frame_regs r = { };

	KUNIT_EXPECT_EQ(test, kona_dsi_frame_regs(0, false, &r), -EINVAL);
}

static void kona_dsi_test_short_dcs(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	kona_dsi_short_regs(0x05, 0x11, 0x00, true, false, &r);
	KUNIT_EXPECT_EQ(test, r.c, 0x00000408U);
	KUNIT_EXPECT_EQ(test, r.h, 0x00001105U);
	KUNIT_EXPECT_EQ(test, r.cfifo_len, 0U);
	KUNIT_EXPECT_EQ(test, r.pfifo_len, 0U);
}

static void kona_dsi_test_short_dcs_param(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	kona_dsi_short_regs(0x15, 0x35, 0x00, true, false, &r);
	KUNIT_EXPECT_EQ(test, r.c, 0x00000408U);
	KUNIT_EXPECT_EQ(test, r.h, 0x00003515U);
}

static void kona_dsi_test_short_two_bytes(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	kona_dsi_short_regs(0x15, 0x36, 0x02, true, false, &r);
	KUNIT_EXPECT_EQ(test, r.h, 0x00023615U);
}

static void kona_dsi_test_short_read_bta(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	kona_dsi_short_regs(0x06, 0x0a, 0x00, true, true, &r);
	KUNIT_EXPECT_EQ(test, r.c, 0x00000418U);
	KUNIT_EXPECT_EQ(test, r.h, 0x00000a06U);
}

static void kona_dsi_test_short_hs(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	kona_dsi_short_regs(0x05, 0x29, 0x00, false, false, &r);
	KUNIT_EXPECT_EQ(test, r.c, 0x00000400U);
	KUNIT_EXPECT_EQ(test, r.h, 0x00002905U);
}

static void kona_dsi_test_long_cmdfifo(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_long_regs(0x39, 5, true, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.c, 0x0000040cU);
	KUNIT_EXPECT_EQ(test, r.h, 0x05000539U);
	KUNIT_EXPECT_EQ(test, r.cfifo_len, 5U);
	KUNIT_EXPECT_EQ(test, r.pfifo_len, 0U);
}

static void kona_dsi_test_long_16(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_long_regs(0x39, 16, true, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.c, 0x0000040cU);
	KUNIT_EXPECT_EQ(test, r.h, 0x10001039U);
	KUNIT_EXPECT_EQ(test, r.cfifo_len, 16U);
	KUNIT_EXPECT_EQ(test, r.pfifo_len, 0U);
}

static void kona_dsi_test_long_17(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_long_regs(0x39, 17, true, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.c, 0x0000060cU);
	KUNIT_EXPECT_EQ(test, r.h, 0x01001139U);
	KUNIT_EXPECT_EQ(test, r.cfifo_len, 1U);
	KUNIT_EXPECT_EQ(test, r.pfifo_len, 16U);
}

static void kona_dsi_test_long_gamma(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_long_regs(0x39, 53, true, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.c, 0x0000060cU);
	KUNIT_EXPECT_EQ(test, r.h, 0x01003539U);
	KUNIT_EXPECT_EQ(test, r.cfifo_len, 1U);
	KUNIT_EXPECT_EQ(test, r.pfifo_len, 52U);
}

static void kona_dsi_test_long_max(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_long_regs(0x39, 1040, true, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.c, 0x0000060cU);
	KUNIT_EXPECT_EQ(test, r.h, 0x10041039U);
	KUNIT_EXPECT_EQ(test, r.cfifo_len, 16U);
	KUNIT_EXPECT_EQ(test, r.pfifo_len, 1024U);
}

static void kona_dsi_test_long_too_big(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_EXPECT_EQ(test, kona_dsi_long_regs(0x39, 1041, true, false, &r), -EINVAL);
}

static void kona_dsi_test_long_hs(struct kunit *test)
{
	struct kona_dsi_cmd_regs r = { };

	KUNIT_ASSERT_EQ(test, kona_dsi_long_regs(0x39, 5, false, false, &r), 0);
	KUNIT_EXPECT_EQ(test, r.c, 0x00000404U);
}

/* Read response headers (RXPKT1_H) */
static void kona_dsi_test_rx_short_ecc_flag(struct kunit *test)
{
	/* get_power_mode reply seen on the phone: ECC_ERR set, data valid */
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x20009c21), 1);
}

static void kona_dsi_test_rx_short_2(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x00341222), 2);
}

static void kona_dsi_test_rx_generic_short_1(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x00005511), 1);
}

static void kona_dsi_test_rx_vc1(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x00005561), 1);
}

static void kona_dsi_test_rx_long(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x0100031c), 3);
}

static void kona_dsi_test_rx_error_report(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x00000102), -EIO);
}

static void kona_dsi_test_rx_unexpected(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, kona_dsi_rx_len(0x00000008), -EIO);
}

static struct kunit_case kona_dsi_regs_tests[] = {
	KUNIT_CASE(kona_dsi_test_frame_480x800),
	KUNIT_CASE(kona_dsi_test_frame_te),
	KUNIT_CASE(kona_dsi_test_frame_remainder),
	KUNIT_CASE(kona_dsi_test_frame_single),
	KUNIT_CASE(kona_dsi_test_frame_unaligned),
	KUNIT_CASE(kona_dsi_test_frame_too_long),
	KUNIT_CASE(kona_dsi_test_frame_empty),
	KUNIT_CASE(kona_dsi_test_short_dcs),
	KUNIT_CASE(kona_dsi_test_short_dcs_param),
	KUNIT_CASE(kona_dsi_test_short_two_bytes),
	KUNIT_CASE(kona_dsi_test_short_read_bta),
	KUNIT_CASE(kona_dsi_test_short_hs),
	KUNIT_CASE(kona_dsi_test_long_cmdfifo),
	KUNIT_CASE(kona_dsi_test_long_16),
	KUNIT_CASE(kona_dsi_test_long_17),
	KUNIT_CASE(kona_dsi_test_long_gamma),
	KUNIT_CASE(kona_dsi_test_long_max),
	KUNIT_CASE(kona_dsi_test_long_too_big),
	KUNIT_CASE(kona_dsi_test_long_hs),
	KUNIT_CASE(kona_dsi_test_rx_short_ecc_flag),
	KUNIT_CASE(kona_dsi_test_rx_short_2),
	KUNIT_CASE(kona_dsi_test_rx_generic_short_1),
	KUNIT_CASE(kona_dsi_test_rx_vc1),
	KUNIT_CASE(kona_dsi_test_rx_long),
	KUNIT_CASE(kona_dsi_test_rx_error_report),
	KUNIT_CASE(kona_dsi_test_rx_unexpected),
	{ }
};

static struct kunit_suite kona_dsi_regs_test_suite = {
	.name = "kona_dsi_regs",
	.test_cases = kona_dsi_regs_tests,
};

kunit_test_suite(kona_dsi_regs_test_suite);

MODULE_DESCRIPTION("Test cases for the Broadcom Kona DSI packet register helpers");
MODULE_LICENSE("GPL");
