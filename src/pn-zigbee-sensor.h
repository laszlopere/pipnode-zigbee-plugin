/*
 * Copyright (C) 2026 Laszlo Pere
 *
 * This file is part of pipnode-zigbee-plugin, a plugin for Pipnode.  It
 * is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License version 3, or (at your option)
 * any later version, as published by the Free Software Foundation.
 *
 * The plugin links the Pipnode host solely through the documented plugin
 * interface and is covered by Pipnode's LICENSE.PLUGIN-EXCEPTION; this
 * file's own license is the GPL, version 3 or later.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; see the GNU General Public License for more
 * details.  You should have received a copy of the license in the file
 * COPYING.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef PN_ZIGBEE_SENSOR_H
#define PN_ZIGBEE_SENSOR_H

#include <pn-node.h>

G_BEGIN_DECLS

/* ------------------------------------------------------------------ */
/*  PnZigbeeSensor                                                     */
/*                                                                     */
/*  One reading of a Zigbee sensor bridged through Zigbee2MQTT, as a   */
/*  number in `data.value`.  `property` names the member of the state  */
/*  publish: a yes/no state (occupancy, contact, smoke, gas, ...),     */
/*  sent as 1 / 0, or a measurement (temperature, power, ...), sent    */
/*  as it is with the unit of the device's exposes in `data.unit`.     */
/*                                                                     */
/*  Sits downstream of a #PnZigbeeSource (or a plain MQTT Source).     */
/* ------------------------------------------------------------------ */

/**
 * PnZigbeeSensorMode:
 * @PN_ZIGBEE_SENSOR_BEGIN: send only when a state begins (value 1).
 * @PN_ZIGBEE_SENSOR_END:   send only when a state ends (value 0).
 * @PN_ZIGBEE_SENSOR_BOTH:  send both (the default).
 *
 * Which values of a yes/no state are sent.  A measurement has no begin
 * and end and is sent in every mode.
 */
typedef enum
{
    PN_ZIGBEE_SENSOR_BEGIN,
    PN_ZIGBEE_SENSOR_END,
    PN_ZIGBEE_SENSOR_BOTH,
} PnZigbeeSensorMode;

#define PN_TYPE_ZIGBEE_SENSOR_MODE (pn_zigbee_sensor_mode_get_type ())
GType pn_zigbee_sensor_mode_get_type (void);

#define PN_TYPE_ZIGBEE_SENSOR (pn_zigbee_sensor_get_type ())

G_DECLARE_FINAL_TYPE (PnZigbeeSensor, pn_zigbee_sensor,
                      PN, ZIGBEE_SENSOR, PnNode)

PnZigbeeSensor *pn_zigbee_sensor_new (void);

G_END_DECLS

#endif /* PN_ZIGBEE_SENSOR_H */
