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

#ifndef PN_ZIGBEE_DEVICE_H
#define PN_ZIGBEE_DEVICE_H

#include <glib.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include <pn-message.h>

G_BEGIN_DECLS

/* The nodes' `device` property: a device by its IEEE address, the way
 * worksheets from peth-nodes name it.  It counts only while the node has
 * no `friendly-name`.  Header-only, so each node source still builds
 * alone in the tests. */

/** @value without surrounding blanks, or %NULL when nothing is left. */
static inline gchar *
zb_device_normalize (const gchar *value)
{
    gchar *copy = value != NULL ? g_strstrip (g_strdup (value)) : NULL;

    if (copy != NULL && *copy == '\0')
        g_clear_pointer (&copy, g_free);
    return copy;
}

/** Is @message a publish of the device at @address?  Known by the
 *  `data.payload.device.ieeeAddr` a Zigbee Source injects, or by the
 *  topic, zigbee2mqtt/<address>, of a device that was never renamed.
 *  Sub-topics (/set, /availability) are not the device's state. */
static inline gboolean
zb_device_matches (PnMessage *message, const gchar *address)
{
    static const gchar  prefix[] = "zigbee2mqtt/";
    JsonNode           *node     = pn_message_get_member (message, "payload");
    const gchar        *topic    = pn_message_get_topic (message);

    if (node != NULL && JSON_NODE_HOLDS_OBJECT (node))
    {
        node = json_object_get_member (json_node_get_object (node), "device");
        if (node != NULL && JSON_NODE_HOLDS_OBJECT (node))
        {
            node = json_object_get_member (json_node_get_object (node),
                                           "ieeeAddr");
            if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
                json_node_get_value_type (node) == G_TYPE_STRING)
                return g_ascii_strcasecmp (json_node_get_string (node),
                                           address) == 0;
        }
    }

    return topic != NULL && g_str_has_prefix (topic, prefix) &&
           g_ascii_strcasecmp (topic + strlen (prefix), address) == 0;
}

G_END_DECLS

#endif /* PN_ZIGBEE_DEVICE_H */
