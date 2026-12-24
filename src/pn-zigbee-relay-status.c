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

#include "pn-zigbee-relay-status.h"

#include "pn-zigbee-device.h"

#include <pn-message.h>

#include <json-glib/json-glib.h>

/* Zigbee2MQTT publishes endpoint state on `zigbee2mqtt/<friendly_name>`.
 * The prefix is configurable in Z2M but the default ("zigbee2mqtt") is
 * what almost every install uses; pinned here for parity with the rest
 * of the plugin (#PnZigbeeSource, #PnZigbeeSwitch). */

/* fa-toggle-on U+F205 -- same glyph the #PnZigbeeSwitch and the host's
 * PnSwitch base use, since this is the read-half of that same role.
 * While the friendly-name field is empty the node flags itself via the
 * host's has-error overlay (red body + ❗), matching the convention
 * #PnZigbeeSwitch / #PnInject use to flag a node that needs
 * configuration before it can do anything -- see PLUGINS §12. */
#define PN_ZIGBEE_RELAY_STATUS_ICON         "\xef\x88\x85"

struct _PnZigbeeRelayStatus
{
    PnNode parent_instance;

    /* Zigbee2MQTT friendly name the node filters on.  Only publishes
     * whose envelope topic is exactly zigbee2mqtt/<friendly_name> (the
     * canonical Z2M state topic, no /set or /availability suffix) are
     * decoded; everything else is dropped silently.  An empty / NULL
     * value marks the node as unconfigured and rejects every message --
     * there is no sensible default device we could pick on the user's
     * behalf. */
    gchar *friendly_name;

    /* IEEE address of the device; goes before friendly_name, see
     * pn-zigbee-device.h. */
    gchar *device;
};

G_DEFINE_TYPE (PnZigbeeRelayStatus, pn_zigbee_relay_status, PN_TYPE_NODE)

enum {
    PROP_0,
    PROP_FRIENDLY_NAME,
    PROP_DEVICE,
    N_PROPS,
};

static GParamSpec *props[N_PROPS];

/** The device's name for people: its friendly name, else its IEEE
 *  address, or %NULL when the node is not configured. */
static const gchar *
device_label (PnZigbeeRelayStatus *self)
{
    if (self->friendly_name != NULL && *self->friendly_name != '\0')
        return self->friendly_name;
    return self->device;
}

/* ------------------------------------------------------------------ */
/*  Visual state                                                       */
/* ------------------------------------------------------------------ */

/** Keeps the Zigbee identity (magenta + toggle glyph, matching the rest
 *  of the palette) set unconditionally on the *instance* -- which is
 *  what the worksheet body reads -- and toggles the host's has-error
 *  overlay (red body + ❗) while no device is chosen, the way
 *  PLUGINS §12 prescribes. */
static void
apply_visual_state (
        PnZigbeeRelayStatus *self,
        gboolean             configured)
{
    PnNode *node = PN_NODE (self);
    PnColor magenta = { 0.78, 0.27, 0.60, 1.0 };

    pn_node_set_color (node, &magenta);
    pn_node_set_icon  (node, PN_ZIGBEE_RELAY_STATUS_ICON);
    pn_node_set_has_error (node, !configured);

    pn_node_request_repaint (node);
}

/* ------------------------------------------------------------------ */
/*  Payload introspection                                              */
/* ------------------------------------------------------------------ */

/** Pull a string `data.payload.state` value off @message.  Z2M publishes
 *  a JSON object payload (`{"state":"ON","linkquality":...}`), so
 *  `data.payload` is itself a structured JsonNode object rather than the
 *  bare-string form Tasmota uses.  Returns a borrowed pointer into the
 *  payload (valid while @message is alive) or %NULL when the payload has
 *  no usable string `state` member. */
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

/* ------------------------------------------------------------------ */
/*  Receive -- decode, reshape, forward                                */
/* ------------------------------------------------------------------ */

/** Complete override of the base receive vfunc.  Drops every message
 *  that is not a state publish for the configured device; for the
 *  survivor it stamps the canonical pipnode contract onto the message
 *  in place and forwards it.  Mutating in place is safe: the wire layer
 *  hands each fan-out branch its own #PnMessage clone, so this node owns
 *  the copy it receives.
 *
 *  Unlike #PnZigbeeSwitch's inbound path, this node *does* emit: it is a
 *  pure observer with no latch to sync, so forwarding the decoded value
 *  is its whole job.  There is no feedback-loop risk because it never
 *  rewrites the topic to a `set` command -- the output is a value
 *  message for observers (LED / Debug / Graph), not a device command. */
static void
pn_zigbee_relay_status_receive (
        PnNode    *node,
        PnMessage *message)
{
    PnZigbeeRelayStatus *self = PN_ZIGBEE_RELAY_STATUS (node);
    const gchar         *label = device_label (self);
    const gchar         *state;
    gboolean             on;
    gchar               *output;

    /* Unconfigured nodes drop every message -- there is no sensible
     * default device name we could pick on the user's behalf. */
    if (label == NULL)
        return;

    if (!zb_device_matches (message, self->friendly_name, &self->device))
        return;

    state = get_payload_state_string (message);
    if (state == NULL)
        return;

    /* Only the literal "ON" / "OFF" strings yield a state; Z2M can also
     * emit "TOGGLE" through some converters, and richer endpoints
     * publish state objects with no top-level "state" member at all --
     * both fall through here.  Silently dropping a non-binary state is
     * friendlier than synthesising a 0 that downstream filters would
     * then treat as a real off-transition. */
    if (g_ascii_strcasecmp (state, "ON") == 0)
        on = TRUE;
    else if (g_ascii_strcasecmp (state, "OFF") == 0)
        on = FALSE;
    else
    {
        /* A present-but-non-binary state (e.g. "TOGGLE") earns a line;
         * the no-state-member case is filtered upstream as state == NULL
         * and stays quiet, since Z2M publishes every attribute update on
         * this same topic (PLUGINS §12, channel 3). */
        pn_node_log_info (node, "ignoring unrecognized state \"%s\" for %s",
                          state, label);
        return;
    }

    /* Reshape into the canonical pipnode message contract so a
     * downstream LED / Debug / Graph reads the same value/success/output
     * shape it gets from any other node.  The original envelope and
     * `data.payload` (linkquality, brightness, etc.) are left intact for
     * nodes that want the detail. */
    pn_message_set_double  (message, "value",   on ? 1.0 : 0.0);
    pn_message_set_boolean (message, "success", TRUE);
    pn_message_set_string  (message, "device",  label);

    output = g_strdup_printf ("%s: state %s",
                              label, on ? "ON" : "OFF");
    pn_message_set_string (message, "output", output);
    g_free (output);

    pn_node_emit_message (node, message);
}

/* ------------------------------------------------------------------ */
/*  Property plumbing                                                  */
/* ------------------------------------------------------------------ */

static void
zigbee_relay_status_set_name (
        PnZigbeeRelayStatus *self,
        const gchar         *name)
{
    /* Normalise NULL / "" so both forms produce the same unconfigured
     * state, but round-trip whatever the caller passed so the dialog
     * sees a stable value on notify::friendly-name. */
    gchar    *replacement = (name != NULL) ? g_strdup (name) : NULL;
    gboolean  cleared     = zb_device_name_changes (self->friendly_name, name,
                                                    &self->device);

    g_free (self->friendly_name);
    self->friendly_name = replacement;

    apply_visual_state (self, device_label (self) != NULL);

    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_FRIENDLY_NAME]);
    if (cleared)
        g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DEVICE]);
}

static void
pn_zigbee_relay_status_get_property (
        GObject    *object,
        guint       prop_id,
        GValue     *value,
        GParamSpec *pspec)
{
    PnZigbeeRelayStatus *self = PN_ZIGBEE_RELAY_STATUS (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        g_value_set_string (value, self->friendly_name);
        break;
    case PROP_DEVICE:
        g_value_set_string (value, self->device);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
pn_zigbee_relay_status_set_property (
        GObject      *object,
        guint         prop_id,
        const GValue *value,
        GParamSpec   *pspec)
{
    PnZigbeeRelayStatus *self = PN_ZIGBEE_RELAY_STATUS (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        zigbee_relay_status_set_name (self, g_value_get_string (value));
        break;
    case PROP_DEVICE:
        g_free (self->device);
        self->device = zb_device_normalize (g_value_get_string (value));
        apply_visual_state (self, device_label (self) != NULL);
        g_object_notify_by_pspec (object, props[PROP_DEVICE]);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

/* ------------------------------------------------------------------ */
/*  GObject / class plumbing                                           */
/* ------------------------------------------------------------------ */

static void
pn_zigbee_relay_status_finalize (GObject *object)
{
    PnZigbeeRelayStatus *self = PN_ZIGBEE_RELAY_STATUS (object);

    g_clear_pointer (&self->friendly_name, g_free);
    g_clear_pointer (&self->device, g_free);

    G_OBJECT_CLASS (pn_zigbee_relay_status_parent_class)->finalize (object);
}

static void
pn_zigbee_relay_status_class_init (PnZigbeeRelayStatusClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    PnNodeClass  *node_class   = PN_NODE_CLASS (klass);

    object_class->get_property = pn_zigbee_relay_status_get_property;
    object_class->set_property = pn_zigbee_relay_status_set_property;
    object_class->finalize     = pn_zigbee_relay_status_finalize;

    node_class->receive = pn_zigbee_relay_status_receive;

    node_class->palette_icon = PN_ZIGBEE_RELAY_STATUS_ICON;
    node_class->class_name   = "Zigbee Relay Status";
    node_class->icon         = PN_ZIGBEE_RELAY_STATUS_ICON;
    node_class->color        = (PnColor){ 0.78, 0.27, 0.60, 1.0 };
    node_class->category     = "Zigbee";
    node_class->has_input    = TRUE;
    node_class->has_output   = TRUE;

    props[PROP_FRIENDLY_NAME] = g_param_spec_string (
            "friendly-name", "Friendly name",
            "Zigbee2MQTT friendly name the filter listens for.  Only "
            "publishes whose envelope topic is exactly "
            "zigbee2mqtt/<friendly-name> (the canonical Z2M state topic, "
            "no /set or /availability suffix) are decoded; the top-level "
            "\"state\" member of the JSON payload is read as ON / OFF and "
            "re-emitted as the canonical data.value (1.0 / 0.0) shape.  "
            "Empty, with no Device either, marks the node as needing "
            "configuration and rejects "
            "every message -- there is no sensible default device we "
            "could pick on the user's behalf.",
            NULL,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_DEVICE] = g_param_spec_string (
            "device", "Device",
            ZB_DEVICE_BLURB,
            NULL,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
pn_zigbee_relay_status_init (PnZigbeeRelayStatus *self)
{
    self->friendly_name = NULL;

    pn_node_set_has_input  (PN_NODE (self), TRUE);
    pn_node_set_has_output (PN_NODE (self), TRUE);

    /* Start in the unconfigured (red ❗) state so a freshly-dropped node
     * visibly nags the user to fill the friendly-name field.  This also
     * seeds the instance icon/color, which the worksheet body paints
     * from (the class fields only feed the palette entry). */
    apply_visual_state (self, FALSE);
}

PnZigbeeRelayStatus *
pn_zigbee_relay_status_new (void)
{
    return g_object_new (PN_TYPE_ZIGBEE_RELAY_STATUS, NULL);
}
