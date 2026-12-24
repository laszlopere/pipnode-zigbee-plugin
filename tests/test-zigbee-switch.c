/*
 * Copyright (C) 2026 Laszlo Pere
 *
 * This file is part of pipnode-zigbee-plugin, a plugin for Pipnode, and
 * is free software under the GNU General Public License version 3 or (at
 * your option) any later version.  See the file COPYING.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit tests for PnZigbeeSwitch: a bidirectional switch.  Inbound it
 * silently syncs its latch from a Z2M state publish (no emit); outbound
 * a toggle builds a Z2M `set` command.  No I/O to stub -- the actual
 * MQTT publish happens in a downstream sink, not here.  The wait for the
 * device's confirmation is ended by hand, not by its timer.
 */

#include "pn-test.h"
#include "pn-zigbee-switch.h"

#include <pn-flow.h>
#include <pn-switch.h>
#include <pn-wire.h>
#include <pn-wire-store.h>
#include <json-glib/json-glib.h>

#define TOGGLE_ICON "\xef\x88\x85"   /* U+F205, the node's healthy glyph */

static PnMessage *
state_publish (const char *topic, const char *state)
{
    PnMessage  *msg     = pn_message_new (NULL, topic);
    JsonObject *payload = json_object_new ();
    JsonNode   *node    = json_node_new (JSON_NODE_OBJECT);

    if (state != NULL)
        json_object_set_string_member (payload, "state", state);
    json_node_take_object (node, payload);
    pn_message_set_member (msg, "payload", node);
    return msg;
}

static const char *
payload_state (PnMessage *msg)
{
    JsonObject *data = pn_message_get_data (msg);
    JsonObject *payload;

    if (!json_object_has_member (data, "payload"))
        return NULL;
    payload = json_object_get_object_member (data, "payload");
    if (payload == NULL || !json_object_has_member (payload, "state"))
        return NULL;
    return json_object_get_string_member (payload, "state");
}

static void
test_inbound_syncs_latch_silently (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    TCapture  cap;
    PnMessage *on, *off;

    g_object_set (node, "friendly-name", "lamp", NULL);
    t_capture_attach (node, &cap);

    on = state_publish ("zigbee2mqtt/lamp", "ON");
    pn_node_receive_message (node, on);
    CHECK (pn_switch_get_on (sw));
    /* Syncing the latch from a state publish must not emit (no command). */
    CHECK_INT_EQ (cap.count, 0);

    off = state_publish ("zigbee2mqtt/lamp", "OFF");
    pn_node_receive_message (node, off);
    CHECK_FALSE (pn_switch_get_on (sw));
    CHECK_INT_EQ (cap.count, 0);

    g_object_unref (on);
    g_object_unref (off);
    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_inbound_wrong_topic_ignored (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    PnMessage *msg;

    g_object_set (node, "friendly-name", "lamp", NULL);

    msg = state_publish ("zigbee2mqtt/other", "ON");
    pn_node_receive_message (node, msg);
    CHECK_FALSE (pn_switch_get_on (sw));

    g_object_unref (msg);
    g_object_unref (node);
}

static void
test_inbound_unconfigured_noop (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    PnMessage *msg;

    msg = state_publish ("zigbee2mqtt/lamp", "ON");
    pn_node_receive_message (node, msg);
    CHECK_FALSE (pn_switch_get_on (sw));

    g_object_unref (msg);
    g_object_unref (node);
}

static void
test_inbound_non_binary_state_logs (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    TCapture  cap;
    PnMessage *toggle, *empty;

    g_object_set (node, "friendly-name", "lamp", NULL);
    t_capture_attach (node, &cap);

    /* A present-but-non-binary inbound state (e.g. "TOGGLE") leaves the
     * latch alone and emits nothing, but is bounded and diagnostic, so
     * it is logged at INFO naming the value. */
    toggle = state_publish ("zigbee2mqtt/lamp", "TOGGLE");
    pn_node_receive_message (node, toggle);
    CHECK_FALSE (pn_switch_get_on (sw));
    CHECK_INT_EQ (cap.count, 0);
    CHECK_INT_EQ (t_log_count (node, PN_LOG_LEVEL_INFO), 1);
    CHECK (t_log_contains (node, PN_LOG_LEVEL_INFO, "TOGGLE"));

    /* A payload with no `state` member is the routine attribute-update
     * case (Z2M publishes brightness/linkquality on this same topic),
     * so it is dropped WITHOUT logging -- nothing new is recorded. */
    empty = state_publish ("zigbee2mqtt/lamp", NULL);
    pn_node_receive_message (node, empty);
    CHECK_INT_EQ (cap.count, 0);
    CHECK_INT_EQ (t_log_total (node), 1);

    g_object_unref (toggle);
    g_object_unref (empty);
    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_unconfigured_outbound_logs (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    TCapture  cap;

    /* No friendly-name set: a toggle still emits (the base switch
     * shape, via the dispatcher) but cannot build a real
     * zigbee2mqtt/<dev>/set command.  Unlike the inbound read path,
     * this fires only on a user toggle, so it is surfaced as a WARNING. */
    t_capture_attach (node, &cap);
    pn_switch_toggle (sw);

    CHECK_INT_EQ (cap.count, 1);
    /* The fallback's whole purpose is to avoid publishing a command to
     * the empty "zigbee2mqtt//set" topic; whatever base topic it emits,
     * it must not be that. */
    CHECK (g_strcmp0 (pn_message_get_topic (cap.last),
                      "zigbee2mqtt//set") != 0);
    CHECK_INT_EQ (t_log_count (node, PN_LOG_LEVEL_WARNING), 1);
    CHECK (t_log_contains (node, PN_LOG_LEVEL_WARNING,
                           "no friendly_name configured"));

    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_outbound_toggle_builds_command (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    TCapture  cap;
    JsonObject *data;

    g_object_set (node, "friendly-name", "lamp", NULL);
    t_capture_attach (node, &cap);

    /* A fresh switch starts off; one toggle drives it on and emits the
     * Z2M command for that new state. */
    pn_switch_toggle (sw);
    CHECK_INT_EQ (cap.count, 1);
    CHECK_STR_EQ (pn_message_get_topic (cap.last), "zigbee2mqtt/lamp/set");
    CHECK_STR_EQ (payload_state (cap.last), "ON");
    data = pn_message_get_data (cap.last);
    CHECK_NEAR (json_object_get_double_member (data, "value"), 1.0);
    CHECK_STR_EQ (json_object_get_string_member (data, "device"), "lamp");
    CHECK_STR_EQ (json_object_get_string_member (data, "output"),
                  "lamp: command state ON");

    /* Toggling back commands OFF. */
    pn_switch_toggle (sw);
    CHECK_INT_EQ (cap.count, 2);
    CHECK_STR_EQ (payload_state (cap.last), "OFF");

    t_capture_clear (&cap);
    g_object_unref (node);
}

static void
test_visual_state (void)
{
    PnNode *node = PN_NODE (pn_zigbee_switch_new ());

    /* Unconfigured: the node raises the host error overlay (red ❗)
     * rather than swapping its own icon, which stays the healthy
     * toggle glyph (PLUGINS §12). */
    CHECK (pn_node_get_has_error (node));
    CHECK_STR_EQ (pn_node_get_icon (node), TOGGLE_ICON);

    /* Setting a target clears the error; the icon never changed. */
    g_object_set (node, "friendly-name", "lamp", NULL);
    CHECK_FALSE (pn_node_get_has_error (node));
    CHECK_STR_EQ (pn_node_get_icon (node), TOGGLE_ICON);

    CHECK (pn_node_get_has_input (node));
    CHECK (pn_node_get_has_output (node));
    CHECK_STR_EQ (pn_node_get_category (node), "Zigbee");
    CHECK_STR_EQ (pn_node_get_class_name (node), "Zigbee Switch");

    g_object_unref (node);
}

/* @msg with the address block a #PnZigbeeSource injects. */
static PnMessage *
with_address (PnMessage *msg, const char *address)
{
    JsonObject *payload = json_node_get_object (
            pn_message_get_member (msg, "payload"));
    JsonObject *device  = json_object_new ();

    json_object_set_string_member (device, "ieeeAddr", address);
    json_object_set_object_member (payload, "device", device);
    return msg;
}

#define ADDRESS "0xa4c13860befb28ec"

static void
test_device_address (void)
{
    PnNode    *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch  *sw   = PN_SWITCH (node);
    TCapture   cap;
    PnMessage *msg;

    CHECK (pn_node_get_has_error (node));
    g_object_set (node, "device", ADDRESS, NULL);
    CHECK_FALSE (pn_node_get_has_error (node));
    t_capture_attach (node, &cap);

    msg = with_address (state_publish ("zigbee2mqtt/a", "ON"), "0x01");
    pn_node_receive_message (node, msg);
    CHECK_FALSE (pn_switch_get_on (sw));
    g_object_unref (msg);

    /* Our own command coming back is not the device's state. */
    msg = state_publish ("zigbee2mqtt/" ADDRESS "/set", "ON");
    pn_node_receive_message (node, msg);
    CHECK_FALSE (pn_switch_get_on (sw));
    g_object_unref (msg);

    msg = with_address (state_publish ("zigbee2mqtt/lamp", "ON"), ADDRESS);
    pn_node_receive_message (node, msg);
    CHECK (pn_switch_get_on (sw));
    CHECK_INT_EQ (cap.count, 0);
    g_object_unref (msg);

    pn_switch_toggle (sw);
    CHECK_INT_EQ (cap.count, 1);
    CHECK_STR_EQ (pn_message_get_topic (cap.last),
                  "zigbee2mqtt/" ADDRESS "/set");
    CHECK_STR_EQ (payload_state (cap.last), "OFF");

    t_capture_clear (&cap);
    g_object_unref (node);
}

/* The switch's address, as a worksheet would save it. */
static gboolean
address_is (PnNode *node, const char *want)
{
    char    *address = NULL;
    gboolean same;

    g_object_get (node, "device", &address, NULL);
    same = g_strcmp0 (address, want) == 0;
    g_free (address);
    return same;
}

static void
feed (PnNode *node, const char *topic, const char *state, const char *address)
{
    PnMessage *msg = state_publish (topic, state);

    if (address != NULL)
        with_address (msg, address);
    pn_node_receive_message (node, msg);
    g_object_unref (msg);
}

static void
on_notify (GObject *object, GParamSpec *pspec, gpointer count)
{
    (void) object;
    (void) pspec;
    ++*(guint *) count;
}

static void
test_renamed_device (void)
{
    PnNode   *node = PN_NODE (pn_zigbee_switch_new ());
    PnSwitch *sw   = PN_SWITCH (node);
    TCapture  cap;
    guint     notified = 0;

    g_object_set (node, "friendly-name", "lamp", NULL);
    g_signal_connect (node, "notify::device", G_CALLBACK (on_notify),
                      &notified);
    t_capture_attach (node, &cap);

    /* A report without an address teaches nothing, nor does another's. */
    feed (node, "zigbee2mqtt/lamp", "OFF", NULL);
    feed (node, "zigbee2mqtt/fan",  "OFF", "0x01");
    CHECK (address_is (node, NULL));

    /* The device's own does, with no edit of the worksheet. */
    feed (node, "zigbee2mqtt/lamp", "OFF", ADDRESS);
    CHECK (address_is (node, ADDRESS));
    CHECK_INT_EQ (notified, 0);

    /* Renamed, it is still followed and commanded. */
    feed (node, "zigbee2mqtt/bedroom", "ON", ADDRESS);
    CHECK (pn_switch_get_on (sw));
    pn_switch_toggle (sw);
    CHECK_STR_EQ (pn_message_get_topic (cap.last),
                  "zigbee2mqtt/" ADDRESS "/set");
    CHECK_STR_EQ (json_object_get_string_member (
            pn_message_get_data (cap.last), "device"), "lamp");

    /* Another device that got the old name is not taken for it. */
    feed (node, "zigbee2mqtt/lamp", "ON", "0x01");
    CHECK_FALSE (pn_switch_get_on (sw));

    /* Another name is another device. */
    g_object_set (node, "friendly-name", "fan", NULL);
    CHECK (address_is (node, NULL));
    CHECK_INT_EQ (notified, 1);
    feed (node, "zigbee2mqtt/bedroom", "ON", ADDRESS);
    CHECK_FALSE (pn_switch_get_on (sw));
    feed (node, "zigbee2mqtt/fan", "ON", "0x01");
    CHECK (pn_switch_get_on (sw));

    t_capture_clear (&cap);
    g_object_unref (node);

    /* A worksheet gives both, in either order. */
    node = PN_NODE (pn_zigbee_switch_new ());
    g_object_set (node, "device", ADDRESS, "friendly-name", "lamp", NULL);
    CHECK (address_is (node, ADDRESS));
    g_object_unref (node);

    /* The address given as the name. */
    node = PN_NODE (pn_zigbee_switch_new ());
    g_object_set (node, "friendly-name", ADDRESS, NULL);
    feed (node, "zigbee2mqtt/bedroom", "ON", ADDRESS);
    CHECK (pn_switch_get_on (PN_SWITCH (node)));
    g_object_unref (node);
}

/* A switch for "lamp" in @flow, with another node wired to its input when
 * @wired. */
static PnNode *
switch_in_flow (PnFlow *flow, gboolean wired)
{
    PnNode *node   = PN_NODE (pn_zigbee_switch_new ());
    PnNode *source = PN_NODE (pn_switch_new ());

    g_object_set (node, "friendly-name", "lamp", NULL);
    pn_node_store_add (pn_flow_get_nodes (flow), source);
    pn_node_store_add (pn_flow_get_nodes (flow), node);
    if (wired)
    {
        PnWire *wire = pn_wire_new (source, node);

        pn_wire_store_add (pn_flow_get_wires (flow), wire);
        g_object_unref (wire);
    }
    g_object_unref (source);
    return node;
}

static void
report (PnNode *node, const char *state, gboolean retained)
{
    PnMessage *msg = state_publish ("zigbee2mqtt/lamp", state);

    pn_message_set_boolean (msg, "retained", retained);
    pn_node_receive_message (node, msg);
    g_object_unref (msg);
}

static void
time_out (PnNode *node)
{
    pn_zigbee_switch_confirm_timeout (PN_ZIGBEE_SWITCH (node));
}

static void
test_confirmed_command (void)
{
    PnFlow *flow = pn_flow_new ();
    PnNode *node = switch_in_flow (flow, TRUE);

    /* Nothing was commanded, so nothing is awaited. */
    time_out (node);
    CHECK_FALSE (pn_node_get_has_error (node));

    pn_switch_toggle (PN_SWITCH (node));
    CHECK_FALSE (pn_node_get_has_error (node));
    report (node, "ON", FALSE);
    time_out (node);
    CHECK_FALSE (pn_node_get_has_error (node));
    CHECK_INT_EQ (t_log_count (node, PN_LOG_LEVEL_WARNING), 0);

    g_object_unref (node);
    g_object_unref (flow);
}

static void
test_unconfirmed_command (void)
{
    PnFlow   *flow = pn_flow_new ();
    PnNode   *node = switch_in_flow (flow, TRUE);
    PnSwitch *sw   = PN_SWITCH (node);

    pn_switch_toggle (sw);
    time_out (node);
    CHECK (pn_node_get_has_error (node));
    CHECK (pn_switch_get_on (sw));
    CHECK_INT_EQ (t_log_count (node, PN_LOG_LEVEL_WARNING), 1);
    CHECK (t_log_contains (node, PN_LOG_LEVEL_WARNING,
                           "lamp did not confirm the command state ON"));

    /* A stored report says nothing of now, nor does one without a state. */
    report (node, "ON", TRUE);
    report (node, NULL, FALSE);
    CHECK (pn_node_get_has_error (node));

    /* The late answer clears it. */
    report (node, "ON", FALSE);
    CHECK_FALSE (pn_node_get_has_error (node));

    /* So do a new command, which is awaited in turn, ... */
    pn_switch_toggle (sw);
    time_out (node);
    CHECK (pn_node_get_has_error (node));
    pn_switch_toggle (sw);
    CHECK_FALSE (pn_node_get_has_error (node));
    time_out (node);
    CHECK (pn_node_get_has_error (node));

    /* ... and another device. */
    g_object_set (node, "friendly-name", "other", NULL);
    CHECK_FALSE (pn_node_get_has_error (node));

    g_object_unref (node);
    g_object_unref (flow);
}

static void
test_old_state_is_no_confirmation (void)
{
    PnFlow *flow = pn_flow_new ();
    PnNode *node = switch_in_flow (flow, TRUE);

    /* The device's routine report, or the broker's stored one, crosses
     * the command. */
    pn_switch_toggle (PN_SWITCH (node));
    report (node, "OFF", FALSE);
    report (node, "ON", TRUE);
    CHECK_FALSE (pn_node_get_has_error (node));
    time_out (node);
    CHECK (pn_node_get_has_error (node));

    g_object_unref (node);
    g_object_unref (flow);
}

static void
test_confirmation_not_awaited (void)
{
    PnFlow *flow = pn_flow_new ();
    PnNode *node = switch_in_flow (flow, FALSE);

    /* With no wire to its input, the switch cannot hear the device. */
    pn_switch_toggle (PN_SWITCH (node));
    time_out (node);
    CHECK_FALSE (pn_node_get_has_error (node));
    g_object_unref (node);

    /* A disabled switch sends no command. */
    node = switch_in_flow (flow, TRUE);
    pn_node_set_disabled (node, TRUE);
    pn_switch_toggle (PN_SWITCH (node));
    pn_node_set_disabled (node, FALSE);
    time_out (node);
    CHECK_FALSE (pn_node_get_has_error (node));
    g_object_unref (node);

    g_object_unref (flow);
}

int
main (int argc, char **argv)
{
    t_init (&argc, &argv, "pn-zigbee-switch");
    t_add ("inbound_syncs_latch_silently", test_inbound_syncs_latch_silently);
    t_add ("inbound_wrong_topic_ignored",  test_inbound_wrong_topic_ignored);
    t_add ("inbound_unconfigured_noop",     test_inbound_unconfigured_noop);
    t_add ("inbound_non_binary_state_logs", test_inbound_non_binary_state_logs);
    t_add ("unconfigured_outbound_logs",    test_unconfigured_outbound_logs);
    t_add ("outbound_toggle_builds_cmd",    test_outbound_toggle_builds_command);
    t_add ("visual_state",                  test_visual_state);
    t_add ("device_address", test_device_address);
    t_add ("renamed_device",                test_renamed_device);
    t_add ("confirmed_command",             test_confirmed_command);
    t_add ("unconfirmed_command",           test_unconfirmed_command);
    t_add ("old_state_no_confirmation",     test_old_state_is_no_confirmation);
    t_add ("confirmation_not_awaited",      test_confirmation_not_awaited);
    return t_run ();
}
