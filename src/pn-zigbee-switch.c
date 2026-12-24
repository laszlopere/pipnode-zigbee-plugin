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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "pn-zigbee-switch.h"

#include "pn-zigbee-device.h"

#include <pn-flow.h>
#include <pn-message.h>
#include <pn-wire.h>
#include <pn-wire-store.h>

#include <json-glib/json-glib.h>

/* Zigbee2MQTT publishes endpoint state on `zigbee2mqtt/<friendly_name>`
 * and accepts commands on `zigbee2mqtt/<friendly_name>/set`.  The prefix
 * is configurable in Z2M but the default ("zigbee2mqtt") is what almost
 * every install uses; we pin it here for parity with the Tasmota switch
 * (which similarly pins "cmnd" / "stat") and to keep the property dialog
 * down to a single field.  A user on a non-default prefix can either
 * rename their Z2M base topic or wire the explicit, factored chain. */
#define PN_ZIGBEE_BASE_TOPIC "zigbee2mqtt"

/* fa-toggle-on U+F205 -- same glyph the host's PnSwitch base and the
 * Tasmota switch use, since this is the same role on a different
 * transport.  While the friendly-name field is empty the node flags
 * itself via the host's has-error overlay (red body + ❗), the way
 * #PnInject marks a node that needs configuration before it can do
 * anything useful -- see PLUGINS §12. */
#define PN_ZIGBEE_SWITCH_ICON         "\xef\x88\x85"

/* How long the device may take to report the state it was commanded to. */
#define PN_ZIGBEE_SWITCH_CONFIRM_SECONDS 3

struct _PnZigbeeSwitch
{
    PnSwitch parent_instance;

    /* Zigbee2MQTT friendly name of the device the node binds to.
     * Inbound: only publishes on `zigbee2mqtt/<friendly-name>` (exact
     * topic match, no suffix) update the latch.  Outbound: stamped
     * into `zigbee2mqtt/<friendly-name>/set`.  Mandatory: an empty
     * value rejects every inbound message and refuses to emit on
     * user-click, since silently defaulting would risk reading or
     * flipping the wrong physical device. */
    gchar *friendly_name;

    /* IEEE address of the device, from a peth-nodes worksheet; used only
     * while friendly_name is empty. */
    gchar *device;

    /* The command the device has yet to confirm: confirm_id is the timer
     * that ends the wait, 0 when nothing is awaited, and commanded_on the
     * state that was asked for.  unconfirmed is set when the wait was in
     * vain, until the device reports its state or a new command goes out. */
    guint    confirm_id;
    gboolean commanded_on;
    gboolean unconfirmed;
};

G_DEFINE_TYPE (PnZigbeeSwitch, pn_zigbee_switch, PN_TYPE_SWITCH)

enum {
    PROP_0,
    PROP_FRIENDLY_NAME,
    PROP_DEVICE,
    PROP_ENFORCE_ON_STARTUP,
    N_PROPS,
};

static GParamSpec *props[N_PROPS];

/** What the node is bound to and commands: its friendly name, else its
 *  device's IEEE address (Zigbee2MQTT takes either in a /set topic), or
 *  %NULL when it is not configured. */
static const gchar *
zigbee_switch_target (PnZigbeeSwitch *self)
{
    if (self->friendly_name != NULL && *self->friendly_name != '\0')
        return self->friendly_name;
    return self->device;
}

/* ------------------------------------------------------------------ */
/*  Visual state                                                       */
/* ------------------------------------------------------------------ */

/** Override of the base #PnSwitch vfunc.  Keeps the Zigbee identity
 *  (magenta + toggle glyph, matching the shared Zigbee palette) set
 *  unconditionally and toggles the host's has-error
 *  overlay (red body + ❗) while no device is chosen or the device
 *  did not confirm the last command, the way PLUGINS §12 prescribes -- no hand-rolled colour/icon swap.
 *  Repaint is still needed for the slider widget to redraw, so we keep
 *  the base contract. */
static void
pn_zigbee_switch_apply_visual_state (PnSwitch *base)
{
    PnZigbeeSwitch *self = PN_ZIGBEE_SWITCH (base);
    PnNode         *node = PN_NODE (self);
    PnColor         magenta = { 0.78, 0.27, 0.60, 1.0 };
    gboolean        configured;

    configured = zigbee_switch_target (self) != NULL;

    pn_node_set_color (node, &magenta);
    pn_node_set_icon  (node, PN_ZIGBEE_SWITCH_ICON);
    pn_node_set_has_error (node, !configured || self->unconfirmed);

    pn_node_request_repaint (node);
}

/* ------------------------------------------------------------------ */
/*  Waiting for the device to confirm a command                        */
/* ------------------------------------------------------------------ */

/** Show or clear the error of an unconfirmed command. */
static void
set_unconfirmed (PnZigbeeSwitch *self, gboolean unconfirmed)
{
    if (self->unconfirmed == unconfirmed)
        return;
    self->unconfirmed = unconfirmed;
    PN_SWITCH_GET_CLASS (self)->apply_visual_state (PN_SWITCH (self));
}

static void
stop_waiting (PnZigbeeSwitch *self)
{
    if (self->confirm_id != 0)
    {
        g_source_remove (self->confirm_id);
        self->confirm_id = 0;
    }
}

/** Does a wire lead to the node?  Without one it only sends commands, and
 *  no report of the device can ever reach it. */
static gboolean
has_input_wire (PnZigbeeSwitch *self)
{
    PnFlow      *flow = pn_node_get_flow (PN_NODE (self));
    PnWireStore *wires;

    if (flow == NULL)
        return FALSE;

    wires = pn_flow_get_wires (flow);
    for (guint i = 0; i < pn_wire_store_get_length (wires); i++)
        if (pn_wire_get_target (pn_wire_store_get_wire (wires, i)) ==
            PN_NODE (self))
            return TRUE;
    return FALSE;
}

void
pn_zigbee_switch_confirm_timeout (PnZigbeeSwitch *self)
{
    g_return_if_fail (PN_IS_ZIGBEE_SWITCH (self));

    if (self->confirm_id == 0)
        return;
    stop_waiting (self);

    /* A node disabled meanwhile is deaf to the report. */
    if (pn_node_get_disabled (PN_NODE (self)) || !has_input_wire (self))
        return;

    pn_node_log_warning (PN_NODE (self),
                         "%s did not confirm the command state %s within "
                         "%d seconds",
                         zigbee_switch_target (self),
                         self->commanded_on ? "ON" : "OFF",
                         PN_ZIGBEE_SWITCH_CONFIRM_SECONDS);
    set_unconfirmed (self, TRUE);
}

static gboolean
on_confirm_timer (gpointer user_data)
{
    /* This removes the source, so there is nothing left to tell GLib. */
    pn_zigbee_switch_confirm_timeout (PN_ZIGBEE_SWITCH (user_data));
    return G_SOURCE_REMOVE;
}

/** Wait for the device to report @on, which it is about to be sent. */
static void
await_confirmation (PnZigbeeSwitch *self, gboolean on)
{
    stop_waiting (self);
    set_unconfirmed (self, FALSE);

    /* The command of a disabled node is dropped. */
    if (pn_node_get_disabled (PN_NODE (self)))
        return;

    self->commanded_on = on;
    self->confirm_id   = g_timeout_add (
            PN_ZIGBEE_SWITCH_CONFIRM_SECONDS * 1000, on_confirm_timer, self);
}

/** The device reported the state @on in @message. */
static void
state_reported (PnZigbeeSwitch *self, PnMessage *message, gboolean on)
{
    JsonNode *retained = pn_message_get_member (message, "retained");

    /* A stored report may be older than the command. */
    if (retained != NULL && JSON_NODE_HOLDS_VALUE (retained) &&
        json_node_get_value_type (retained) == G_TYPE_BOOLEAN &&
        json_node_get_boolean (retained))
        return;

    /* A routine report sent before the device got the command carries the
     * old state, and does not end the wait. */
    if (self->confirm_id != 0 && on == self->commanded_on)
        stop_waiting (self);

    /* After the wait any report will do: the device answers again, and the
     * slider shows its true state. */
    set_unconfirmed (self, FALSE);
}

/** The node is bound to another device: forget the last command. */
static void
target_changed (PnZigbeeSwitch *self)
{
    stop_waiting (self);
    self->unconfirmed = FALSE;

    /* The visual cue (magenta vs red ❗) depends on the target, not on
     * the latch position, so a change of it has to re-run the vfunc.
     * Going through the base class's apply_visual_state hook keeps the
     * dispatch consistent with everything else. */
    PN_SWITCH_GET_CLASS (self)->apply_visual_state (PN_SWITCH (self));
}

/* ------------------------------------------------------------------ */
/*  Outbound -- Zigbee2MQTT `set` command shape                        */
/* ------------------------------------------------------------------ */

/** Override of the base #PnSwitch vfunc.  Build a Z2M command message:
 *  envelope topic = `zigbee2mqtt/<friendly_name>/set`, `data.payload`
 *  a structured JSON object `{ "state": "ON" | "OFF" }` (the
 *  #PnMqttSink serialises structured payload members back to JSON for
 *  the wire), plus the standard `data.value` / `data.success` /
 *  `data.device` / `data.output` mirror so a downstream LED / Debug /
 *  Graph reads the same shape regardless of which transport the
 *  click was encoded for.  The base class emits what is built here at
 *  once, so this is also where the wait for the confirmation starts. */
static PnMessage *
pn_zigbee_switch_build_outbound_message (PnSwitch *base)
{
    PnZigbeeSwitch *self = PN_ZIGBEE_SWITCH (base);
    PnNode         *node = PN_NODE (self);
    const gchar    *target = zigbee_switch_target (self);
    PnMessage      *msg;
    JsonObject     *payload_obj;
    JsonNode       *payload_node;
    gboolean        on;
    gchar          *topic;
    gchar          *output;

    on = pn_switch_get_on (base);

    /* Unconfigured nodes still build a message (the dispatcher will
     * emit it) but without a friendly_name there is nothing useful
     * to stamp -- fall back to the base shape so a misconfigured
     * node does not silently publish to an empty
     * `zigbee2mqtt//set` topic.  The red ❗ visual already nags the
     * user to configure the field. */
    if (target == NULL)
    {
        pn_node_log_warning (node,
                             "no friendly_name configured; emitting the base "
                             "switch shape instead of a zigbee2mqtt set command");
        return pn_switch_real_build_outbound_message (base);
    }

    msg   = pn_message_new (node, NULL);
    topic = g_strdup_printf ("%s/%s/set", PN_ZIGBEE_BASE_TOPIC,
                             target);
    pn_message_set_topic (msg, topic);
    g_free (topic);

    /* Structured payload: Z2M's `set` endpoint expects a JSON object
     * (typically `{"state":"ON"}`); #PnMqttSink notices that
     * `data.payload` is structured and serialises it back to JSON
     * bytes on the wire.  Setting it as a JsonNode object (rather
     * than a pre-stringified string) keeps the message
     * downstream-introspectable -- a Debug node sees the structured
     * form, not opaque bytes. */
    payload_obj = json_object_new ();
    json_object_set_string_member (payload_obj, "state", on ? "ON" : "OFF");
    payload_node = json_node_new (JSON_NODE_OBJECT);
    json_node_take_object (payload_node, payload_obj);
    pn_message_set_member (msg, "payload", payload_node);

    pn_message_set_double  (msg, "value",   on ? 1.0 : 0.0);
    pn_message_set_boolean (msg, "success", TRUE);
    pn_message_set_string  (msg, "device",  target);

    output = g_strdup_printf ("%s: command state %s",
                              target, on ? "ON" : "OFF");
    pn_message_set_string (msg, "output", output);
    g_free (output);

    await_confirmation (self, on);

    return msg;
}

/* ------------------------------------------------------------------ */
/*  Inbound -- Z2M state decode, latch sync silently                   */
/* ------------------------------------------------------------------ */

/** Z2M publishes a device's full state on the bare friendly-name
 *  topic (`zigbee2mqtt/<friendly_name>`).  Per-feature sub-topics
 *  exist (`/availability`, `/set`, etc.) but the state object lives
 *  at the bare path.  Exact-match here so a sibling endpoint named
 *  "lamp" does not steal publishes destined for "lamp_bedroom". */
static gboolean
topic_matches_zigbee_state (
        const gchar *topic,
        const gchar *friendly_name)
{
    gchar    *expected;
    gboolean  match;

    if (topic == NULL || *topic == '\0' ||
        friendly_name == NULL || *friendly_name == '\0')
        return FALSE;

    expected = g_strdup_printf ("%s/%s", PN_ZIGBEE_BASE_TOPIC, friendly_name);
    match    = (g_strcmp0 (topic, expected) == 0);
    g_free (expected);
    return match;
}

/** Pull a string `data.payload.state` value off @message.  Z2M
 *  publishes a JSON object payload (`{"state":"ON","linkquality":...}`),
 *  so `data.payload` is itself a structured JsonNode object rather
 *  than the bare-string form Tasmota uses.  Returns a borrowed
 *  pointer into the payload (valid for as long as @message is alive)
 *  or %NULL when the payload has no usable string `state` member. */
static const gchar *
get_payload_state_string (PnMessage *message)
{
    JsonNode   *payload_node;
    JsonObject *payload_obj;
    JsonNode   *state_node;

    payload_node = pn_message_get_member (message, "payload");
    if (payload_node == NULL || !JSON_NODE_HOLDS_OBJECT (payload_node))
        return NULL;

    payload_obj = json_node_get_object (payload_node);
    if (payload_obj == NULL)
        return NULL;
    if (!json_object_has_member (payload_obj, "state"))
        return NULL;

    state_node = json_object_get_member (payload_obj, "state");
    if (state_node == NULL || !JSON_NODE_HOLDS_VALUE (state_node))
        return NULL;
    if (json_node_get_value_type (state_node) != G_TYPE_STRING)
        return NULL;
    return json_node_get_string (state_node);
}

/** Complete override of the base receive vfunc (does *not* chain to
 *  parent).  An inbound Z2M state publish authoritatively describes
 *  the device's current state; we mirror it on the latch by writing
 *  the "on" property (which dispatches the apply_visual_state vfunc
 *  and notifies, the same path a programmatic set goes through) and
 *  stop.  Nothing is emitted downstream because:
 *
 *    * The inbound is a raw MQTT envelope -- forwarding it would
 *      leak broker bytes into nodes (LEDs, graphs) that expect the
 *      canonical data.value shape.
 *
 *    * Even after decoding, re-emitting would close a loop straight
 *      back through PnMqttSink to the broker, commanding the device
 *      to do what it already does.  The base PnSwitch's latch-
 *      equality storm-breaker is implicit here: if the inbound state
 *      matches the current latch, nothing happens; if it differs, we
 *      only update internal state, never emit.  Either way the cycle
 *      cannot form. */
static void
pn_zigbee_switch_receive (
        PnNode    *node,
        PnMessage *message)
{
    PnZigbeeSwitch *self = PN_ZIGBEE_SWITCH (node);
    PnSwitch       *base = PN_SWITCH (node);
    const gchar    *state;
    const gchar    *topic;
    gboolean        want_on;

    if (zigbee_switch_target (self) == NULL)
        return;

    topic = pn_message_get_topic (message);
    if (self->friendly_name != NULL && *self->friendly_name != '\0'
        ? !topic_matches_zigbee_state (topic, self->friendly_name)
        : !zb_device_matches (message, self->device))
        return;

    state = get_payload_state_string (message);
    if (state == NULL)
        return;

    /* Only the literal "ON" / "OFF" strings move the latch; Z2M can
     * also emit "TOGGLE" through some converters, and richer endpoints
     * publish state objects that have no top-level "state" member at
     * all -- both fall through here so a noise burst cannot synthesise
     * a false transition. */
    if (g_ascii_strcasecmp (state, "ON") == 0)
        want_on = TRUE;
    else if (g_ascii_strcasecmp (state, "OFF") == 0)
        want_on = FALSE;
    else
    {
        /* A present-but-non-binary state (e.g. "TOGGLE") is worth a
         * line; the no-state-member case is filtered upstream as
         * state == NULL and stays quiet, since Z2M publishes every
         * attribute update on this same topic (PLUGINS §12, channel 3). */
        pn_node_log_info (node, "ignoring unrecognized state \"%s\" for %s",
                          state, zigbee_switch_target (self));
        return;
    }

    if (want_on != pn_switch_get_on (base))
    {
        /* g_object_set on the "on" property goes through the base
         * class's set_property, which updates internal state, calls
         * the apply_visual_state vfunc (dispatching to our override)
         * and notifies listeners -- without emitting.  Exactly the
         * silent-latch-sync semantics this branch needs. */
        g_object_set (base, "on", want_on, NULL);
    }

    state_reported (self, message, want_on);
}

/* ------------------------------------------------------------------ */
/*  Property plumbing                                                  */
/* ------------------------------------------------------------------ */

static void
zigbee_switch_set_name (
        PnZigbeeSwitch *self,
        const gchar    *name)
{
    /* Normalise NULL / "" so both forms produce the same unconfigured
     * state, but round-trip whatever the caller passed so the dialog
     * sees a stable value on notify::friendly-name. */
    gchar *replacement = (name != NULL) ? g_strdup (name) : NULL;

    g_free (self->friendly_name);
    self->friendly_name = replacement;

    target_changed (self);

    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_FRIENDLY_NAME]);
}

static void
pn_zigbee_switch_get_property (
        GObject    *object,
        guint       prop_id,
        GValue     *value,
        GParamSpec *pspec)
{
    PnZigbeeSwitch *self = PN_ZIGBEE_SWITCH (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        g_value_set_string (value, self->friendly_name);
        break;
    case PROP_DEVICE:
        g_value_set_string (value, self->device);
        break;
    case PROP_ENFORCE_ON_STARTUP:
        /* Backed directly by the base #PnSwitch announce flag -- the
         * property *is* the switch's startup-announce control, just
         * surfaced with a device-flavoured name. */
        g_value_set_boolean (value,
                pn_switch_get_announce_on_startup (PN_SWITCH (object)));
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
pn_zigbee_switch_set_property (
        GObject      *object,
        guint         prop_id,
        const GValue *value,
        GParamSpec   *pspec)
{
    PnZigbeeSwitch *self = PN_ZIGBEE_SWITCH (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        zigbee_switch_set_name (self, g_value_get_string (value));
        break;
    case PROP_DEVICE:
        g_free (self->device);
        self->device = zb_device_normalize (g_value_get_string (value));
        target_changed (self);
        g_object_notify_by_pspec (object, props[PROP_DEVICE]);
        break;
    case PROP_ENFORCE_ON_STARTUP:
    {
        gboolean enforce = g_value_get_boolean (value);
        if (pn_switch_get_announce_on_startup (PN_SWITCH (self)) != enforce)
        {
            pn_switch_set_announce_on_startup (PN_SWITCH (self), enforce);
            g_object_notify_by_pspec (object, props[PROP_ENFORCE_ON_STARTUP]);
        }
        break;
    }
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

/* ------------------------------------------------------------------ */
/*  GObject lifecycle                                                  */
/* ------------------------------------------------------------------ */

static void
pn_zigbee_switch_dispose (GObject *object)
{
    stop_waiting (PN_ZIGBEE_SWITCH (object));

    G_OBJECT_CLASS (pn_zigbee_switch_parent_class)->dispose (object);
}

static void
pn_zigbee_switch_finalize (GObject *object)
{
    PnZigbeeSwitch *self = PN_ZIGBEE_SWITCH (object);

    g_clear_pointer (&self->friendly_name, g_free);
    g_clear_pointer (&self->device, g_free);

    G_OBJECT_CLASS (pn_zigbee_switch_parent_class)->finalize (object);
}

static void
pn_zigbee_switch_class_init (PnZigbeeSwitchClass *klass)
{
    GObjectClass  *object_class = G_OBJECT_CLASS (klass);
    PnNodeClass   *node_class   = PN_NODE_CLASS (klass);
    PnSwitchClass *switch_class = PN_SWITCH_CLASS (klass);

    object_class->get_property = pn_zigbee_switch_get_property;
    object_class->set_property = pn_zigbee_switch_set_property;
    object_class->dispose      = pn_zigbee_switch_dispose;
    object_class->finalize     = pn_zigbee_switch_finalize;

    /* Complete override of the base receive vfunc (no chaining). */
    node_class->receive = pn_zigbee_switch_receive;

    /* Hook into the two #PnSwitch extension points so the slider
     * widget, hit-testing and the worksheet's click routing keep
     * working unmodified while the visual scheme and the outbound
     * message shape become Zigbee-flavoured. */
    switch_class->apply_visual_state     = pn_zigbee_switch_apply_visual_state;
    switch_class->build_outbound_message = pn_zigbee_switch_build_outbound_message;

    node_class->palette_icon = PN_ZIGBEE_SWITCH_ICON;
    node_class->class_name   = "Zigbee Switch";
    node_class->icon         = PN_ZIGBEE_SWITCH_ICON;
    node_class->color        = (PnColor){ 0.78, 0.27, 0.60, 1.0 };
    node_class->category     = "Zigbee";
    node_class->has_input    = TRUE;
    node_class->has_output   = TRUE;

    props[PROP_FRIENDLY_NAME] = g_param_spec_string (
            "friendly-name", "Friendly name",
            "Zigbee2MQTT friendly name the node binds to.  Inbound: "
            "only publishes whose envelope topic is exactly "
            "zigbee2mqtt/<friendly-name> (the canonical Z2M state "
            "topic, no /set or /availability suffix) sync the latch.  "
            "Outbound: stamped into the command envelope as "
            "zigbee2mqtt/<friendly-name>/set with a JSON "
            "{\"state\":\"ON\"|\"OFF\"} payload so a downstream MQTT "
            "Sink publishes straight to the right Zigbee endpoint.  "
            "Empty, with no Device either, marks the node as needing "
            "configuration and rejects "
            "every inbound message -- mandatory by design, since "
            "silently defaulting would risk reading or flipping the "
            "wrong physical device.",
            NULL,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_DEVICE] = g_param_spec_string (
            "device", "Device",
            "IEEE address of the device (e.g. 0xa4c13860befb28ec), as "
            "worksheets from peth-nodes give it.  Used only while the "
            "friendly name is empty.  A renamed device is recognised by "
            "the address an upstream Zigbee Source injects as "
            "data.payload.device.ieeeAddr.  Commands "
            "then go to zigbee2mqtt/<address>/set.",
            NULL,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_ENFORCE_ON_STARTUP] = g_param_spec_boolean (
            "enforce-on-startup", "Enforce on startup",
            "When TRUE, the node commands the device to its saved latch "
            "position once shortly after the worksheet loads, emitting a "
            "zigbee2mqtt/<friendly-name>/set message "
            "({\"state\":\"ON\"|\"OFF\"}) so a downstream MQTT Sink forces "
            "the physical device to match the worksheet on startup.  "
            "Default FALSE: opening a worksheet never actuates the device "
            "-- the latch instead tracks the device's reported state via "
            "inbound zigbee2mqtt/<friendly-name> publishes.  Enabling this "
            "is the right choice when the worksheet, not the device, is "
            "the source of truth for the desired state.",
            FALSE,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
pn_zigbee_switch_init (PnZigbeeSwitch *self)
{
    self->friendly_name = NULL;

    /* Default the base #PnSwitch startup announce OFF: our
     * build_outbound_message() emits a Z2M *set* command
     * (zigbee2mqtt/<friendly_name>/set = {"state":"ON"|"OFF"}), so
     * announcing on load would actuate the physical device every time
     * a worksheet opens.  The safe default is to leave the device
     * alone and let its true state arrive via inbound
     * zigbee2mqtt/<friendly_name> publishes (see
     * pn_zigbee_switch_receive).  Users who do want the worksheet to
     * force the device to its saved state on load opt back in through
     * the "enforce-on-startup" property, which drives this same
     * flag. */
    pn_switch_set_announce_on_startup (PN_SWITCH (self), FALSE);

    /* Start in the unconfigured (red ❗) state so a freshly-dropped
     * node visibly refuses to operate until the user fills in the
     * friendly-name field.  apply_visual_state inspects friendly_name
     * directly, so this picks up the correct red glyph. */
    PN_SWITCH_GET_CLASS (self)->apply_visual_state (PN_SWITCH (self));
}

PnZigbeeSwitch *
pn_zigbee_switch_new (void)
{
    return g_object_new (PN_TYPE_ZIGBEE_SWITCH, NULL);
}
