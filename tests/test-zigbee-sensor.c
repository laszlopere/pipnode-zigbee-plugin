/*
 * Copyright (C) 2026 Laszlo Pere
 *
 * This file is part of pipnode-zigbee-plugin, a plugin for Pipnode, and
 * is free software under the GNU General Public License version 3 or (at
 * your option) any later version.  See the file COPYING.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit tests for PnZigbeeSensor: one reading of a Z2M device, a yes/no
 * state or a measurement, as a number in data.value.
 */

#include "pn-test.h"
#include "pn-zigbee-sensor.h"

#include <json-glib/json-glib.h>

#define ADDRESS "0xa4c13860befb28ec"

/* A sensor node for @property, captured by @cap. */
static PnNode *
sensor (const char *property, TCapture *cap)
{
    PnNode *node = PN_NODE (pn_zigbee_sensor_new ());

    g_object_set (node, "property", property, NULL);
    t_capture_attach (node, cap);
    return node;
}

static void
done (PnNode *node, TCapture *cap)
{
    t_capture_clear (cap);
    g_object_unref (node);
}

/* Feed the publish @json on @topic. */
static void
feed (PnNode *node, const char *topic, const char *json)
{
    PnMessage *msg = pn_message_new (NULL, topic);

    pn_message_set_member (msg, "payload", json_from_string (json, NULL));
    pn_node_receive_message (node, msg);
    g_object_unref (msg);
}

static double
value (TCapture *cap)
{
    return json_object_get_double_member (pn_message_get_data (cap->last),
                                          "value");
}

static const char *
text (TCapture *cap, const char *key)
{
    return json_object_get_string_member_with_default (
            pn_message_get_data (cap->last), key, NULL);
}

static void
test_motion (void)
{
    TCapture cap;
    PnNode  *node = sensor ("occupancy, presence", &cap);

    /* At rest before anything is known: no motion is no news. */
    feed (node, "zigbee2mqtt/hall", "{\"occupancy\":false}");
    CHECK_INT_EQ (cap.count, 0);
    feed (node, "zigbee2mqtt/hall", "{\"occupancy\":true}");
    CHECK_INT_EQ (cap.count, 1);
    CHECK_NEAR (value (&cap), 1.0);
    CHECK_STR_EQ (text (&cap, "output"), "Motion detected on hall");
    CHECK_STR_EQ (text (&cap, "device"), "hall");
    CHECK_NULL (text (&cap, "unit"));
    CHECK (json_object_get_boolean_member (pn_message_get_data (cap.last),
                                           "success"));

    /* The same again, with every battery report. */
    feed (node, "zigbee2mqtt/hall", "{\"occupancy\":true,\"battery\":90}");
    CHECK_INT_EQ (cap.count, 1);
    feed (node, "zigbee2mqtt/hall", "{\"occupancy\":false}");
    CHECK_INT_EQ (cap.count, 2);
    CHECK_NEAR (value (&cap), 0.0);
    CHECK_STR_EQ (text (&cap, "output"), "Motion ended on hall");

    /* The second name; and a first report that tells motion is sent. */
    feed (node, "zigbee2mqtt/desk", "{\"presence\":true}");
    CHECK_INT_EQ (cap.count, 3);
    CHECK_STR_EQ (text (&cap, "device"), "desk");

    done (node, &cap);
}

static void
test_door (void)
{
    TCapture cap;
    PnNode  *node = sensor ("contact", &cap);

    /* contact is true while the door is closed. */
    feed (node, "zigbee2mqtt/door", "{\"contact\":true}");
    CHECK_INT_EQ (cap.count, 0);
    feed (node, "zigbee2mqtt/door", "{\"contact\":false}");
    CHECK_INT_EQ (cap.count, 1);
    CHECK_NEAR (value (&cap), 1.0);
    CHECK_STR_EQ (text (&cap, "output"), "door opened");
    feed (node, "zigbee2mqtt/door", "{\"contact\":true}");
    CHECK_INT_EQ (cap.count, 2);
    CHECK_NEAR (value (&cap), 0.0);
    CHECK_STR_EQ (text (&cap, "output"), "door closed");

    done (node, &cap);
}

static void
test_modes (void)
{
    TCapture cap;
    PnNode  *node = sensor ("smoke", &cap);

    g_object_set (node, "mode", PN_ZIGBEE_SENSOR_BEGIN, NULL);
    feed (node, "zigbee2mqtt/k", "{\"smoke\":true}");
    CHECK_INT_EQ (cap.count, 1);
    CHECK_STR_EQ (text (&cap, "output"), "Smoke detected on k");
    feed (node, "zigbee2mqtt/k", "{\"smoke\":false}");
    CHECK_INT_EQ (cap.count, 1);

    g_object_set (node, "mode", PN_ZIGBEE_SENSOR_END, NULL);
    feed (node, "zigbee2mqtt/k", "{\"smoke\":true}");
    CHECK_INT_EQ (cap.count, 1);
    feed (node, "zigbee2mqtt/k", "{\"smoke\":false}");
    CHECK_INT_EQ (cap.count, 2);
    CHECK_STR_EQ (text (&cap, "output"), "Smoke cleared on k");
    done (node, &cap);

    /* A measurement has no begin or end. */
    node = sensor ("power", &cap);
    g_object_set (node, "mode", PN_ZIGBEE_SENSOR_BEGIN, NULL);
    feed (node, "zigbee2mqtt/p", "{\"power\":5}");
    feed (node, "zigbee2mqtt/p", "{\"power\":0}");
    CHECK_INT_EQ (cap.count, 2);
    done (node, &cap);
}

static void
test_measurement (void)
{
    TCapture cap;
    PnNode  *node = sensor ("temperature", &cap);

    /* The first one is sent, without a unit when none is told. */
    feed (node, "zigbee2mqtt/t", "{\"temperature\":21}");
    CHECK_INT_EQ (cap.count, 1);
    CHECK_NEAR (value (&cap), 21.0);
    CHECK_STR_EQ (text (&cap, "output"), "t temperature 21");
    CHECK_NULL (text (&cap, "unit"));

    feed (node, "zigbee2mqtt/t", "{\"temperature\":21,\"battery\":80}");
    CHECK_INT_EQ (cap.count, 1);

    feed (node, "zigbee2mqtt/t",
          "{\"temperature\":21.4,\"device\":{\"friendlyName\":\"t\","
          "\"units\":{\"temperature\":\"\302\260C\"}}}");
    CHECK_INT_EQ (cap.count, 2);
    CHECK_NEAR (value (&cap), 21.4);
    CHECK_STR_EQ (text (&cap, "unit"), "\302\260C");
    CHECK_STR_EQ (text (&cap, "output"), "t temperature 21.4 \302\260C");

    done (node, &cap);
}

static void
test_every_report (void)
{
    TCapture cap;
    PnNode  *node = sensor ("gas", &cap);

    g_object_set (node, "on-change", FALSE, NULL);
    feed (node, "zigbee2mqtt/g", "{\"gas\":false}");
    feed (node, "zigbee2mqtt/g", "{\"gas\":false}");
    CHECK_INT_EQ (cap.count, 2);

    /* The mode holds all the same. */
    g_object_set (node, "mode", PN_ZIGBEE_SENSOR_BEGIN, NULL);
    feed (node, "zigbee2mqtt/g", "{\"gas\":false}");
    CHECK_INT_EQ (cap.count, 2);
    feed (node, "zigbee2mqtt/g", "{\"gas\":true}");
    feed (node, "zigbee2mqtt/g", "{\"gas\":true}");
    CHECK_INT_EQ (cap.count, 4);

    done (node, &cap);
}

static void
test_dropped (void)
{
    TCapture   cap;
    PnNode    *node = sensor ("power", &cap);
    PnMessage *bare = pn_message_new (NULL, "zigbee2mqtt/p");

    feed (node, "zigbee2mqtt/p", "{\"state\":\"ON\"}");
    feed (node, "zigbee2mqtt/p", "{\"power\":null}");
    feed (node, "zigbee2mqtt/p", "{\"power\":\"5\"}");
    feed (node, "zigbee2mqtt/p", "{\"power\":[5]}");
    feed (node, "zigbee2mqtt/p", "\"online\"");
    feed (node, "zigbee2mqtt/p/set", "{\"power\":5}");
    feed (node, "zigbee2mqtt/bridge/event", "{\"power\":5}");
    pn_node_receive_message (node, bare);
    g_object_unref (bare);
    CHECK_INT_EQ (cap.count, 0);
    CHECK_INT_EQ (t_log_total (node), 0);

    done (node, &cap);
}

static void
test_device (void)
{
    TCapture cap;
    PnNode  *node = sensor ("temperature", &cap);

    /* Each device has a last value of its own. */
    feed (node, "zigbee2mqtt/a", "{\"temperature\":20}");
    feed (node, "zigbee2mqtt/b", "{\"temperature\":20}");
    feed (node, "zigbee2mqtt/a", "{\"temperature\":20}");
    CHECK_INT_EQ (cap.count, 2);

    g_object_set (node, "device", " " ADDRESS " ", NULL);
    feed (node, "zigbee2mqtt/a", "{\"temperature\":21}");
    CHECK_INT_EQ (cap.count, 2);
    feed (node, "zigbee2mqtt/c", "{\"temperature\":21,\"device\":"
          "{\"friendlyName\":\"c\",\"ieeeAddr\":\"" ADDRESS "\"}}");
    CHECK_INT_EQ (cap.count, 3);
    feed (node, "zigbee2mqtt/" ADDRESS, "{\"temperature\":22}");
    CHECK_INT_EQ (cap.count, 4);

    /* The address goes before the friendly name, which decides on a report
     * without an address. */
    g_object_set (node, "friendly-name", "a", NULL);
    feed (node, "zigbee2mqtt/a", "{\"temperature\":23,\"device\":"
          "{\"friendlyName\":\"a\",\"ieeeAddr\":\"0x01\"}}");
    CHECK_INT_EQ (cap.count, 4);
    feed (node, "zigbee2mqtt/a", "{\"temperature\":24}");
    CHECK_INT_EQ (cap.count, 5);

    done (node, &cap);
}

static void
test_property_setting (void)
{
    TCapture cap;
    PnNode  *node = sensor ("temperature", &cap);

    feed (node, "zigbee2mqtt/a", "{\"temperature\":5,\"power\":5}");
    CHECK_INT_EQ (cap.count, 1);

    /* Another reading starts anew, even with the same number. */
    g_object_set (node, "property", "power", NULL);
    feed (node, "zigbee2mqtt/a", "{\"temperature\":5,\"power\":5}");
    CHECK_INT_EQ (cap.count, 2);
    CHECK_FALSE (pn_node_get_has_error (node));

    g_object_set (node, "property", " , ", NULL);
    CHECK (pn_node_get_has_error (node));
    feed (node, "zigbee2mqtt/a", "{\"temperature\":6,\"power\":6}");
    CHECK_INT_EQ (cap.count, 2);

    done (node, &cap);
}

static void
test_metadata (void)
{
    PnNode            *node = PN_NODE (pn_zigbee_sensor_new ());
    PnZigbeeSensorMode mode;
    gboolean           on_change;
    char              *property;

    CHECK (pn_node_get_has_input (node));
    CHECK (pn_node_get_has_output (node));
    CHECK_STR_EQ (G_OBJECT_TYPE_NAME (node), "PnZigbeeSensor");
    CHECK_STR_EQ (pn_node_get_class_name (node), "Zigbee Sensor");
    CHECK_STR_EQ (pn_node_get_category (node), "Zigbee");

    g_object_get (node, "mode", &mode, "on-change", &on_change,
                  "property", &property, NULL);
    CHECK_INT_EQ (mode, PN_ZIGBEE_SENSOR_BOTH);
    CHECK (on_change);
    CHECK_STR_EQ (property, "temperature");

    g_free (property);
    g_object_unref (node);
}

int
main (int argc, char **argv)
{
    t_init (&argc, &argv, "pn-zigbee-sensor");
    t_add ("motion",           test_motion);
    t_add ("door",             test_door);
    t_add ("modes",            test_modes);
    t_add ("measurement",      test_measurement);
    t_add ("every_report",     test_every_report);
    t_add ("dropped",          test_dropped);
    t_add ("device",           test_device);
    t_add ("property_setting", test_property_setting);
    t_add ("metadata",         test_metadata);
    return t_run ();
}
