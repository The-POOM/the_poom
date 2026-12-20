// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Jay Chugstein

#ifndef MENU_POLTERPOOM_H
#define MENU_POLTERPOOM_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opens POLTERPOOM, the ghost-hunting toy: unattended hunts with a presence engine, RF meter,
 *        distance scope, signals, RF sweep, Wi-Fi field (CSI), motion trap, spirit box and evidence log.
 *
 * The readings come from the POOM's radios (Bluetooth LE, Wi-Fi, Zigbee energy), the Wi-Fi CSI field,
 * the on-board IMU (motion, knocks and chip temperature). Hunts are saved to the
 * SD card. It is entertainment, not a detector of anything paranormal.
 */
void menu_polterpoom_show(void);

#ifdef __cplusplus
}
#endif

#endif /* MENU_POLTERPOOM_H */
