#!/usr/bin/env bash
#
# SPDX-FileCopyrightText: Copyright (c) 2026 Henry Zhang
# SPDX-License-Identifier: Apache-2.0

# ASCS server whose pairing with a first device (the denier) fails once the link is encrypted, and
# which then pairs with as many clients as it can bond with (CONFIG_BT_MAX_PAIRED)

source ${ZEPHYR_BASE}/tests/bsim/sh_common.source

SIMULATION_ID="${BOARD_TS}_ascs_pairing_fail"
VERBOSITY_LEVEL=2

cd ${BSIM_OUT_PATH}/bin

Execute ./bs_${BOARD_TS}_tests_bsim_bluetooth_audio_prj_conf \
  -v=${VERBOSITY_LEVEL} -s=${SIMULATION_ID} -d=0 -testid=ascs_pairing_fail_server \
  -RealEncryption=1 -rs=10 -D=5

Execute ./bs_${BOARD_TS}_tests_bsim_bluetooth_audio_prj_conf \
  -v=${VERBOSITY_LEVEL} -s=${SIMULATION_ID} -d=1 -testid=ascs_pairing_fail_denier \
  -RealEncryption=1 -rs=20 -D=5

for client in 2 3 4; do
  Execute ./bs_${BOARD_TS}_tests_bsim_bluetooth_audio_prj_conf \
    -v=${VERBOSITY_LEVEL} -s=${SIMULATION_ID} -d=${client} -testid=ascs_pairing_fail_client \
    -RealEncryption=1 -rs=$((10 * client + 10)) -D=5
done

Execute ./bs_2G4_phy_v1 -v=${VERBOSITY_LEVEL} -s=${SIMULATION_ID} \
  -D=5 -sim_length=60e6 $@

wait_for_background_jobs
