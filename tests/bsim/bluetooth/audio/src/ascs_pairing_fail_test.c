/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Henry Zhang
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/autoconf.h>
#include <zephyr/bluetooth/audio/bap.h>
#include <zephyr/bluetooth/audio/pacs.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/clock.h>
#include <zephyr/toolchain.h>

#include "bstests.h"
#include "common.h"

LOG_MODULE_REGISTER(ascs_pairing_fail_test);

#if defined(CONFIG_BT_BAP_UNICAST_SERVER)

/* Device numbers in test_scripts/ascs_pairing_fail.sh */
#define SERVER_DEV_ID       0U
#define DENIER_DEV_ID       1U
#define FIRST_CLIENT_DEV_ID 2U

/* Longer than the 30 s SMP timeout, after which the Host disconnects the link at the latest */
#define DISCONNECT_TIMEOUT K_SECONDS(35)

BUILD_ASSERT(CONFIG_BT_MAX_CONN > CONFIG_BT_MAX_PAIRED,
	     "All ASCS clients must be in use before the last connection");

CREATE_FLAG(flag_pairing_complete);
CREATE_FLAG(flag_pairing_failed);

static void pairing_complete_cb(struct bt_conn *conn, bool bonded)
{
	LOG_INF("Pairing complete: %p bonded %d", conn, bonded);

	if (!bonded) {
		FAIL("Paired without a bond\n");
		return;
	}

	SET_FLAG(flag_pairing_complete);
}

static void pairing_failed_cb(struct bt_conn *conn, enum bt_security_err reason)
{
	LOG_INF("Pairing failed: %p reason %d", conn, reason);

	/* ASCS only allocates a client once the link is encrypted */
	if (reason != BT_SECURITY_ERR_AUTH_REQUIREMENT ||
	    bt_conn_get_security(conn) < BT_SECURITY_L2) {
		FAIL("Pairing failed with reason %d at level %d\n", reason,
		     bt_conn_get_security(conn));
		return;
	}

	SET_FLAG(flag_pairing_failed);
}

static struct bt_conn_auth_info_cb auth_info_cb = {
	.pairing_complete = pairing_complete_cb,
	.pairing_failed = pairing_failed_cb,
};

static void init(void)
{
	int err;

	err = bt_enable(NULL);
	if (err != 0) {
		FAIL("Bluetooth enable failed (err %d)\n", err);
		return;
	}

	err = bt_conn_auth_info_cb_register(&auth_info_cb);
	if (err != 0) {
		FAIL("Failed to register auth info callbacks (err %d)\n", err);
		return;
	}

	err = bt_le_scan_cb_register(&common_scan_cb);
	if (err != 0) {
		FAIL("Failed to register scan callbacks (err %d)\n", err);
	}
}

static void register_ascs(void)
{
	const struct bt_pacs_register_param pacs_param = {
		.snk_pac = true,
	};
	const struct bt_bap_unicast_server_register_param ascs_param = {
		.snk_cnt = 1U,
	};
	int err;

	err = bt_pacs_register(&pacs_param);
	if (err != 0) {
		FAIL("Could not register PACS (err %d)\n", err);
		return;
	}

	err = bt_bap_unicast_server_register(&ascs_param);
	if (err != 0) {
		FAIL("Could not register ASCS (err %d)\n", err);
	}
}

/* Connect as central to the only connectable advertiser, and start pairing */
static void connect_and_pair(void)
{
	int err;

	err = bt_le_scan_start(BT_LE_SCAN_PASSIVE, NULL);
	if (err != 0) {
		FAIL("Scanning failed to start (err %d)\n", err);
		return;
	}

	WAIT_FOR_FLAG(flag_connected);

	err = bt_conn_set_security(default_conn, BT_SECURITY_L2);
	if (err != 0) {
		FAIL("Failed to set security (err %d)\n", err);
	}
}

/* The ASCS server pairs with the denier, whose pairing fails with the link already encrypted, so
 * that ASCS has allocated a client for it. The Host must disconnect that link: as many clients as
 * can be bonded then pair, and ASCS must have a client left for each of them.
 */
static void test_server(void)
{
	struct bt_le_ext_adv *ext_adv;
	k_timepoint_t timeout;
	int err;

	if (get_dev_cnt() != FIRST_CLIENT_DEV_ID + CONFIG_BT_MAX_PAIRED) {
		FAIL("Expected %u clients\n", CONFIG_BT_MAX_PAIRED);
		return;
	}

	init();
	register_ascs();

	/* Bond with the second identity of the denier, then forget the bond */
	connect_and_pair();
	WAIT_FOR_AND_CLEAR_FLAG(flag_pairing_complete);

	UNSET_FLAG(flag_disconnected);
	err = bt_conn_disconnect(default_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	if (err != 0) {
		FAIL("Failed to disconnect (err %d)\n", err);
		return;
	}

	WAIT_FOR_AND_CLEAR_FLAG(flag_disconnected);

	err = bt_unpair(BT_ID_DEFAULT, NULL);
	if (err != 0) {
		FAIL("Failed to unpair (err %d)\n", err);
		return;
	}

	LOG_INF("Pairing with the denier");
	setup_connectable_adv(&ext_adv);
	backchannel_sync_send(DENIER_DEV_ID);
	WAIT_FOR_FLAG(flag_pairing_failed);

	/* Even if the link stays up, let the clients pair, to see whether ASCS copes with it */
	timeout = sys_timepoint_calc(DISCONNECT_TIMEOUT);
	while (!TEST_FLAG(flag_disconnected) && !sys_timepoint_expired(timeout)) {
		k_sleep(K_MSEC(10));
	}

	for (uint16_t dev = FIRST_CLIENT_DEV_ID; dev < get_dev_cnt(); dev++) {
		LOG_INF("Pairing with client %u", dev);

		err = bt_le_ext_adv_start(ext_adv, BT_LE_EXT_ADV_START_DEFAULT);
		if (err != 0) {
			FAIL("Failed to start advertising (err %d)\n", err);
			return;
		}

		backchannel_sync_send(dev);
		WAIT_FOR_AND_CLEAR_FLAG(flag_pairing_complete);
	}

	PASS("ASCS pairing failure server passed\n");
}

/* Bonds with the server on a second identity, then refuses to pair with it on the default identity.
 * As central, it refuses the identity of the server after the link has been encrypted.
 */
static void test_denier(void)
{
	struct bt_le_adv_param adv_param = *BT_BAP_ADV_PARAM_CONN_QUICK;
	struct bt_le_ext_adv *ext_adv;
	int id;
	int err;

	init();

	id = bt_id_create(NULL, NULL);
	if (id < 0) {
		FAIL("Failed to create an identity (err %d)\n", id);
		return;
	}

	adv_param.id = (uint8_t)id;
	err = bt_le_ext_adv_create(&adv_param, NULL, &ext_adv);
	if (err != 0) {
		FAIL("Failed to create advertising set (err %d)\n", err);
		return;
	}

	err = bt_le_ext_adv_start(ext_adv, BT_LE_EXT_ADV_START_DEFAULT);
	if (err != 0) {
		FAIL("Failed to start advertising (err %d)\n", err);
		return;
	}

	WAIT_FOR_FLAG(flag_pairing_complete);
	WAIT_FOR_FLAG(flag_disconnected);

	backchannel_sync_wait(SERVER_DEV_ID);
	connect_and_pair();
	WAIT_FOR_FLAG(flag_pairing_failed);

	PASS("ASCS pairing failure denier passed\n");
}

static void test_client(void)
{
	init();

	backchannel_sync_wait(SERVER_DEV_ID);
	connect_and_pair();
	WAIT_FOR_FLAG(flag_pairing_complete);

	PASS("ASCS pairing failure client passed\n");
}

static const struct bst_test_instance test_ascs_pairing_fail[] = {
	{
		.test_id = "ascs_pairing_fail_server",
		.test_pre_init_f = test_init,
		.test_tick_f = test_tick,
		.test_main_f = test_server,
	},
	{
		.test_id = "ascs_pairing_fail_denier",
		.test_pre_init_f = test_init,
		.test_tick_f = test_tick,
		.test_main_f = test_denier,
	},
	{
		.test_id = "ascs_pairing_fail_client",
		.test_pre_init_f = test_init,
		.test_tick_f = test_tick,
		.test_main_f = test_client,
	},
	BSTEST_END_MARKER,
};

struct bst_test_list *test_ascs_pairing_fail_install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, test_ascs_pairing_fail);
}

#else /* !CONFIG_BT_BAP_UNICAST_SERVER */

struct bst_test_list *test_ascs_pairing_fail_install(struct bst_test_list *tests)
{
	return tests;
}

#endif /* CONFIG_BT_BAP_UNICAST_SERVER */
