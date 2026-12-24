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

#ifndef PN_ZIGBEE_SILENCE_H
#define PN_ZIGBEE_SILENCE_H

#include <pn-node.h>

G_BEGIN_DECLS

/* ------------------------------------------------------------------ */
/*  PnZigbeeSilence                                                    */
/*                                                                     */
/*  The offline alarm of a Zigbee device bridged through Zigbee2MQTT:  */
/*  one message when the device has not been heard from for `hours`     */
/*  (value 1), and one when it is heard again (value 0).               */
/*                                                                     */
/*  Sits downstream of a #PnZigbeeSource (or a plain MQTT Source).     */
/*  peth-nodes has the same node as PethZigbeeSilence, which the host  */
/*  loads as this one: keep the ports, the property names and the      */
/*  nicks of the modes the same as there.                              */
/* ------------------------------------------------------------------ */

/**
 * PnZigbeeSilenceMode:
 * @PN_ZIGBEE_SILENCE_BEGIN: send only that the device went silent.
 * @PN_ZIGBEE_SILENCE_END:   send only that it is heard again.
 * @PN_ZIGBEE_SILENCE_BOTH:  send both (the default).
 *
 * Which changes the alarm output sends; the offline output sends both in
 * every mode.
 */
typedef enum
{
    PN_ZIGBEE_SILENCE_BEGIN,
    PN_ZIGBEE_SILENCE_END,
    PN_ZIGBEE_SILENCE_BOTH,
} PnZigbeeSilenceMode;

#define PN_TYPE_ZIGBEE_SILENCE_MODE (pn_zigbee_silence_mode_get_type ())
GType pn_zigbee_silence_mode_get_type (void);

/* The outputs. */
enum
{
    PN_ZIGBEE_SILENCE_OUT_ALARM,
    PN_ZIGBEE_SILENCE_OUT_OFFLINE,
    PN_ZIGBEE_SILENCE_N_OUTPUTS,
};

#define PN_TYPE_ZIGBEE_SILENCE (pn_zigbee_silence_get_type ())

G_DECLARE_FINAL_TYPE (PnZigbeeSilence, pn_zigbee_silence,
                      PN, ZIGBEE_SILENCE, PnNode)

PnZigbeeSilence *pn_zigbee_silence_new (void);

/**
 * pn_zigbee_silence_check:
 * @self: the node
 * @now:  the time, on the clock of g_get_monotonic_time()
 *
 * Sends what is due at @now.  Called by the node's own timer, and by the
 * tests, which cannot wait for hours.
 */
void pn_zigbee_silence_check (PnZigbeeSilence *self, gint64 now);

G_END_DECLS

#endif /* PN_ZIGBEE_SILENCE_H */
