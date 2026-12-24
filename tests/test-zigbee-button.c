/*
 * Copyright (C) 2026 Laszlo Pere
 *
 * This file is part of pipnode-zigbee-plugin, a plugin for Pipnode, and
 * is free software under the GNU General Public License version 3 or (at
 * your option) any later version.  See the file COPYING.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit tests for PnZigbeeButton: which button's presses it sends on.
 */

#include "pn-test.h"
#include "pn-zigbee-button.h"

#include <json-glib/json-glib.h>

#define ADDRESS "0xa4c13860befb28ec"

/* A single press published on @topic, with the address block of a
 * #PnZigbeeSource when @address is given. */
static PnMessage *
press (const char *topic, const char *address)
{
    PnMessage  *msg     = pn_message_new (NULL, topic);
    JsonObject *payload = json_object_new ();
    JsonNode   *node    = json_node_new (JSON_NODE_OBJECT);

    json_object_set_string_member (payload, "action", "single");
    if (address != NULL)
    {
        JsonObject *device = json_object_new ();

        json_object_set_string_member (device, "ieeeAddr", address);
        json_object_set_object_member (payload, "device", device);
    }
    json_node_take_object (node, payload);
    pn_message_set_member (msg, "payload", node);
    return msg;
}

/* Give @node the message, and tell whether it was sent on. */
static gboolean
passes (PnNode *node, TCapture *cap, const char *topic, const char *address)
{
    const guint  before = cap->count;
    PnMessage   *msg    = press (topic, address);

    pn_node_receive_message (node, msg);
    g_object_unref (msg);
    return cap->count > before;
}

static void
test_every_button (void)
{
    PnNode  *node = PN_NODE (pn_zigbee_button_new ());
    TCapture cap;

    t_capture_attach (node, &cap);
    CHECK (passes (node, &cap, "zigbee2mqtt/a", ADDRESS));
    CHECK (passes (node, &cap, "zigbee2mqtt/b", "0x01"));
    CHECK (passes (node, &cap, "zigbee2mqtt/c", NULL));

    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_device_address (void)
{
    PnNode  *node = PN_NODE (pn_zigbee_button_new ());
    TCapture cap;

    g_object_set (node, "device", " 0xA4C13860BEFB28EC ", NULL);
    t_capture_attach (node, &cap);
    CHECK (passes (node, &cap, "zigbee2mqtt/a", ADDRESS));
    CHECK (passes (node, &cap, "zigbee2mqtt/" ADDRESS, NULL));
    CHECK_FALSE (passes (node, &cap, "zigbee2mqtt/a", "0x01"));
    CHECK_FALSE (passes (node, &cap, "zigbee2mqtt/a", NULL));

    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_renamed (void)
{
    PnNode  *node = PN_NODE (pn_zigbee_button_new ());
    TCapture cap;

    g_object_set (node, "friendly-name", "a", NULL);
    t_capture_attach (node, &cap);
    CHECK_FALSE (passes (node, &cap, "zigbee2mqtt/b", ADDRESS));
    CHECK (passes (node, &cap, "zigbee2mqtt/a", ADDRESS));
    CHECK (passes (node, &cap, "zigbee2mqtt/b", ADDRESS));
    CHECK_FALSE (passes (node, &cap, "zigbee2mqtt/a", "0x01"));

    /* Without the name every button counts again. */
    g_object_set (node, "friendly-name", "", NULL);
    CHECK (passes (node, &cap, "zigbee2mqtt/a", "0x01"));

    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_message (void)
{
    PnNode     *node = PN_NODE (pn_zigbee_button_new ());
    TCapture    cap;
    PnMessage  *msg  = press ("zigbee2mqtt/" ADDRESS, ADDRESS);
    JsonObject *payload = json_node_get_object (
            pn_message_get_member (msg, "payload"));
    JsonObject *data;

    json_object_set_string_member (
            json_object_get_object_member (payload, "device"),
            "friendlyName", "Doorbell");
    t_capture_attach (node, &cap);
    pn_node_receive_message (node, msg);

    CHECK_INT_EQ (cap.count, 1);
    data = pn_message_get_data (cap.last);
    CHECK_NEAR (json_object_get_double_member (data, "value"), 1.0);
    CHECK_STR_EQ (json_object_get_string_member (data, "device"), "Doorbell");
    CHECK_STR_EQ (json_object_get_string_member (data, "action"), "single");
    CHECK_STR_EQ (json_object_get_string_member (data, "output"),
                  "Button Doorbell pressed (action: single)");

    /* What the device sent stays as it was. */
    payload = json_object_get_object_member (data, "payload");
    CHECK_STR_EQ (json_object_get_string_member (payload, "action"), "single");
    CHECK (json_object_has_member (payload, "device"));

    g_object_unref (msg);
    t_capture_clear (&cap);
    g_object_unref (node);
}

int
main (int argc, char **argv)
{
    t_init (&argc, &argv, "pn-zigbee-button");
    t_add ("every_button",   test_every_button);
    t_add ("device_address", test_device_address);
    t_add ("renamed",        test_renamed);
    t_add ("message",        test_message);
    return t_run ();
}
