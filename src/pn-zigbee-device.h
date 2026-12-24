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

/* What the nodes share to tell their device by its IEEE address, the
 * `device` property, and by its name, the `friendly-name` one.  The address
 * goes first, since it stays when the device is renamed; worksheets from
 * peth-nodes mean the two the same way.  Header-only, so each node source
 * still builds alone in the tests. */

#define ZB_DEVICE_TOPIC_PREFIX "zigbee2mqtt/"

/** The help text of the `device` property. */
#define ZB_DEVICE_BLURB \
    "IEEE address of the device (e.g. 0xa4c13860befb28ec).  It stays the " \
    "same when the device is renamed, so it goes before the friendly name.  " \
    "Filled in when a device is chosen by its friendly name, or when the " \
    "first report of that device arrives through a Zigbee Source.  Cleared " \
    "when the friendly name is changed."

/** @value without surrounding blanks, or %NULL when nothing is left. */
static inline gchar *
zb_device_normalize (const gchar *value)
{
    gchar *copy = value != NULL ? g_strstrip (g_strdup (value)) : NULL;

    if (copy != NULL && *copy == '\0')
        g_clear_pointer (&copy, g_free);
    return copy;
}

/** The text @key of the device block a Zigbee Source adds to a report as
 *  `data.payload.device`, or %NULL.  Borrowed from @message. */
static inline const gchar *
zb_device_block_text (PnMessage *message, const gchar *key)
{
    JsonNode *node = pn_message_get_member (message, "payload");

    if (node == NULL || !JSON_NODE_HOLDS_OBJECT (node))
        return NULL;
    node = json_object_get_member (json_node_get_object (node), "device");
    if (node == NULL || !JSON_NODE_HOLDS_OBJECT (node))
        return NULL;
    node = json_object_get_member (json_node_get_object (node), key);
    if (node == NULL || !JSON_NODE_HOLDS_VALUE (node) ||
        json_node_get_value_type (node) != G_TYPE_STRING ||
        *json_node_get_string (node) == '\0')
        return NULL;
    return json_node_get_string (node);
}

/** Is @message a report of the device at *@address, else of the one named
 *  @name?  Either may be %NULL; with both so, no message is.
 *
 *  A report that tells its address is judged by that alone once *@address
 *  is known: the name may have gone to another device meanwhile.  Without
 *  one, the topic, zigbee2mqtt/<name or address>, has to do.  Sub-topics
 *  (/set, /availability) are not the device's state.
 *
 *  While *@address is not known, it is learnt from the first report of the
 *  device named @name.  That is not notified: opening a worksheet is no
 *  edit of it.  The next save stores the address. */
static inline gboolean
zb_device_matches (PnMessage *message, const gchar *name, gchar **address)
{
    const gchar *sender     = zb_device_block_text (message, "ieeeAddr");
    const gchar *block_name = zb_device_block_text (message, "friendlyName");
    const gchar *topic      = pn_message_get_topic (message);
    const gchar *tail       = NULL;

    if (*address != NULL && sender != NULL)
        return g_ascii_strcasecmp (sender, *address) == 0;

    if (topic != NULL && g_str_has_prefix (topic, ZB_DEVICE_TOPIC_PREFIX))
        tail = topic + strlen (ZB_DEVICE_TOPIC_PREFIX);
    if (*address != NULL && tail != NULL &&
        g_ascii_strcasecmp (tail, *address) == 0)
        return TRUE;

    /* The address may also have been given in place of the name. */
    if (name == NULL || *name == '\0' ||
        (g_strcmp0 (tail, name) != 0 && g_strcmp0 (block_name, name) != 0 &&
         (sender == NULL || g_ascii_strcasecmp (sender, name) != 0)))
        return FALSE;

    if (*address == NULL)
        *address = g_strdup (sender);
    return TRUE;
}

/** The friendly name of a node is about to change from @old_name to
 *  @new_name: forget the address of the device it had, or the node would
 *  stay with that one.  A name given for the first time, as on loading a
 *  worksheet, belongs to the address already there.  Returns whether
 *  *@address was cleared, for the caller to notify. */
static inline gboolean
zb_device_name_changes (const gchar *old_name, const gchar *new_name,
                        gchar **address)
{
    if (*address == NULL || old_name == NULL || *old_name == '\0' ||
        g_strcmp0 (old_name, new_name) == 0)
        return FALSE;
    g_clear_pointer (address, g_free);
    return TRUE;
}

G_END_DECLS

#endif /* PN_ZIGBEE_DEVICE_H */
