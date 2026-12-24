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

#include "pn-zigbee-sensor.h"

#include "pn-zigbee-device.h"

#include <pn-message.h>

#include <json-glib/json-glib.h>
#include <string.h>

#define PN_ZIGBEE_TOPIC_PREFIX "zigbee2mqtt/"

/* fa-microchip U+F2DB, the glyph the friendly-name list has for a sensor. */
#define PN_ZIGBEE_SENSOR_ICON "\xef\x8b\x9b"

#define PN_ZIGBEE_SENSOR_DEFAULT_PROPERTY "temperature"

struct _PnZigbeeSensor
{
    PnNode parent_instance;

    /* The device: by name, else by IEEE address, else every one. */
    gchar *friendly_name;
    gchar *device;

    /* The reading, as typed, and the names in it. */
    gchar  *property;
    gchar **names;

    PnZigbeeSensorMode mode;
    gboolean           on_change;

    /* Last value per device name, a gdouble; absent until one is seen. */
    GHashTable *last_value;
};

G_DEFINE_TYPE (PnZigbeeSensor, pn_zigbee_sensor, PN_TYPE_NODE)

enum {
    PROP_0,
    PROP_FRIENDLY_NAME,
    PROP_DEVICE,
    PROP_PROPERTY,
    PROP_MODE,
    PROP_ON_CHANGE,
    N_PROPS,
};

static GParamSpec *props[N_PROPS];

GType
pn_zigbee_sensor_mode_get_type (void)
{
    static gsize id = 0;

    if (g_once_init_enter (&id))
    {
        /* The nicks are shown in the settings and saved in worksheets;
         * the host's worksheet loader writes them for peth-nodes files. */
        static const GEnumValue values[] = {
            { PN_ZIGBEE_SENSOR_BEGIN, "PN_ZIGBEE_SENSOR_BEGIN", "Begins" },
            { PN_ZIGBEE_SENSOR_END,   "PN_ZIGBEE_SENSOR_END",   "Ends" },
            { PN_ZIGBEE_SENSOR_BOTH,  "PN_ZIGBEE_SENSOR_BOTH",  "Both" },
            { 0, NULL, NULL }
        };

        GType type = g_enum_register_static ("PnZigbeeSensorMode", values);
        g_once_init_leave (&id, type);
    }

    return id;
}

/* ------------------------------------------------------------------ */
/*  Reading the publish                                                */
/* ------------------------------------------------------------------ */

/** The object member @key of @obj, borrowed, or %NULL. */
static JsonObject *
peek_object (JsonObject *obj, const gchar *key)
{
    JsonNode *n = obj != NULL ? json_object_get_member (obj, key) : NULL;

    return n != NULL && JSON_NODE_HOLDS_OBJECT (n)
           ? json_node_get_object (n) : NULL;
}

/** The non-empty string member @key of @obj, borrowed, or %NULL. */
static const gchar *
peek_string (JsonObject *obj, const gchar *key)
{
    JsonNode    *n = obj != NULL ? json_object_get_member (obj, key) : NULL;
    const gchar *s;

    if (n == NULL || !JSON_NODE_HOLDS_VALUE (n) ||
        json_node_get_value_type (n) != G_TYPE_STRING)
        return NULL;
    s = json_node_get_string (n);
    return s != NULL && *s != '\0' ? s : NULL;
}

/** Zigbee2MQTT tells the contact, true while the magnet is near; what
 *  begins at a door is that it opens. */
static gboolean
is_inverted (const gchar *name)
{
    return strcmp (name, "contact") == 0;
}

/** Find the reading in @payload: the first of the node's names with a
 *  yes/no state or a number.  Returns the name, or %NULL when the publish
 *  tells nothing of it. */
static const gchar *
find_reading (PnZigbeeSensor *self, JsonObject *payload, gdouble *value,
              gboolean *is_state)
{
    guint i;

    for (i = 0; self->names != NULL && self->names[i] != NULL; i++)
    {
        const gchar *name = self->names[i];
        JsonNode    *n    = json_object_get_member (payload, name);
        GType        type;

        if (n == NULL || !JSON_NODE_HOLDS_VALUE (n))
            continue;

        type = json_node_get_value_type (n);
        if (type == G_TYPE_BOOLEAN)
        {
            *is_state = TRUE;
            *value    = (!json_node_get_boolean (n)) == is_inverted (name)
                        ? 1.0 : 0.0;
            return name;
        }
        if (type == G_TYPE_INT64 || type == G_TYPE_DOUBLE)
        {
            *is_state = FALSE;
            *value    = json_node_get_double (n);
            return name;
        }
    }

    return NULL;
}

/** Is @topic one of the bridge's own, or a command to a device?  Neither
 *  is a report of a sensor. */
static gboolean
is_foreign_topic (const gchar *topic)
{
    return topic != NULL &&
           (g_str_has_prefix (topic, PN_ZIGBEE_TOPIC_PREFIX "bridge/") ||
            g_str_has_suffix (topic, "/set"));
}

/** The device behind @message: the friendly name a Zigbee Source injects,
 *  else the one in the topic.  Borrowed from @message. */
static const gchar *
device_name (PnMessage *message, JsonObject *payload)
{
    const gchar *name  = peek_string (peek_object (payload, "device"),
                                      "friendlyName");
    const gchar *topic = pn_message_get_topic (message);

    if (name != NULL)
        return name;
    if (topic == NULL || *topic == '\0')
        return "unknown";
    if (g_str_has_prefix (topic, PN_ZIGBEE_TOPIC_PREFIX) &&
        topic[strlen (PN_ZIGBEE_TOPIC_PREFIX)] != '\0')
        return topic + strlen (PN_ZIGBEE_TOPIC_PREFIX);
    return topic;
}

/** Is @message, of the device @name, from the device this node is set to? */
static gboolean
device_selected (PnZigbeeSensor *self, PnMessage *message, const gchar *name)
{
    const gchar *topic = pn_message_get_topic (message);

    if (self->friendly_name == NULL)
        return self->device == NULL ||
               zb_device_matches (message, self->device);

    /* The topic too: a device block can carry an older name. */
    return strcmp (name, self->friendly_name) == 0 ||
           (topic != NULL &&
            g_str_has_prefix (topic, PN_ZIGBEE_TOPIC_PREFIX) &&
            strcmp (topic + strlen (PN_ZIGBEE_TOPIC_PREFIX),
                    self->friendly_name) == 0);
}

/* ------------------------------------------------------------------ */
/*  Receive                                                            */
/* ------------------------------------------------------------------ */

/** The message in words.  Free with g_free(). */
static gchar *
describe (const gchar *device, const gchar *reading, gboolean is_state,
          gdouble value, const gchar *unit)
{
    const gboolean on = value > 0.5;
    gchar          number[G_ASCII_DTOSTR_BUF_SIZE];
    gchar         *label;
    gchar         *text;

    if (is_state && strcmp (reading, "contact") == 0)
        return g_strdup_printf ("%s %s", device, on ? "opened" : "closed");
    if (is_state && (strcmp (reading, "occupancy") == 0 ||
                     strcmp (reading, "presence") == 0))
        return g_strdup_printf ("Motion %s on %s", on ? "detected" : "ended",
                                device);

    label = g_strdelimit (g_strdup (reading), "_", ' ');
    if (is_state)
    {
        label[0] = g_ascii_toupper (label[0]);
        text = g_strdup_printf ("%s %s on %s", label,
                                on ? "detected" : "cleared", device);
    }
    else
    {
        g_ascii_formatd (number, sizeof number, "%.10g", value);
        text = g_strdup_printf ("%s %s %s%s%s", device, label, number,
                                unit != NULL ? " " : "",
                                unit != NULL ? unit : "");
    }
    g_free (label);
    return text;
}

/** Whether the value goes out, by the mode and on-change settings, given
 *  the device's @last one (%NULL: none seen yet).
 *
 *  The first value of a measurement counts as a change, so that a gauge
 *  need not wait for the next one.  A state counts as at rest before the
 *  first report: smoke or motion in it is sent, their absence is not. */
static gboolean
passes (PnZigbeeSensor *self, gboolean is_state, gdouble value,
        const gdouble *last)
{
    if (is_state &&
        ((self->mode == PN_ZIGBEE_SENSOR_BEGIN && value < 0.5) ||
         (self->mode == PN_ZIGBEE_SENSOR_END   && value > 0.5)))
        return FALSE;
    if (!self->on_change)
        return TRUE;
    if (last == NULL)
        return !is_state || value > 0.5;
    return *last != value;
}

/** Take the reading out of a device's publish and send it on.  Everything
 *  else on the wire is dropped without a word: it is the broker's routine
 *  traffic. */
static void
pn_zigbee_sensor_receive (PnNode *node, PnMessage *message)
{
    PnZigbeeSensor *self = PN_ZIGBEE_SENSOR (node);
    JsonNode       *payload_node = pn_message_get_member (message, "payload");
    JsonObject     *payload;
    const gchar    *reading;
    const gchar    *name;
    const gchar    *unit = NULL;
    gdouble         value;
    gdouble        *last;
    gboolean        is_state;
    gboolean        send;
    gchar          *output;

    if (payload_node == NULL || !JSON_NODE_HOLDS_OBJECT (payload_node) ||
        is_foreign_topic (pn_message_get_topic (message)))
        return;
    payload = json_node_get_object (payload_node);

    reading = find_reading (self, payload, &value, &is_state);
    if (reading == NULL)
        return;

    name = device_name (message, payload);
    if (!device_selected (self, message, name))
        return;

    last = g_hash_table_lookup (self->last_value, name);
    send = passes (self, is_state, value, last);
    if (last != NULL)
        *last = value;
    else
        g_hash_table_insert (self->last_value, g_strdup (name),
                             g_memdup2 (&value, sizeof value));
    if (!send)
        return;

    if (!is_state)
        unit = peek_string (peek_object (peek_object (payload, "device"),
                                         "units"), reading);

    output = describe (name, reading, is_state, value, unit);
    pn_message_set_boolean (message, "success", TRUE);
    pn_message_set_double  (message, "value",   value);
    pn_message_set_string  (message, "device",  name);
    if (unit != NULL)
        pn_message_set_string (message, "unit", unit);
    pn_message_set_string  (message, "output",  output);

    /* A power meter reports every few seconds; it would fill the log. */
    if (is_state)
        pn_node_log_info (node, "%s", output);
    g_free (output);

    pn_node_emit_message (node, message);
}

/* ------------------------------------------------------------------ */
/*  Properties                                                         */
/* ------------------------------------------------------------------ */

/** Set the reading to @value: a name, or several with commas between. */
static void
set_property_names (PnZigbeeSensor *self, const gchar *value)
{
    GStrvBuilder *builder = g_strv_builder_new ();
    gchar       **parts   = g_strsplit (value != NULL ? value : "", ",", -1);
    guint         i;

    for (i = 0; parts[i] != NULL; i++)
        if (*g_strstrip (parts[i]) != '\0')
            g_strv_builder_add (builder, parts[i]);
    g_strfreev (parts);

    g_strfreev (self->names);
    self->names = g_strv_builder_end (builder);
    g_strv_builder_unref (builder);

    g_free (self->property);
    self->property = g_strdup (value);

    /* Without a reading the node can never send anything. */
    pn_node_set_has_error (PN_NODE (self), self->names[0] == NULL);
}

static void
pn_zigbee_sensor_get_property (GObject *object, guint prop_id, GValue *value,
                               GParamSpec *pspec)
{
    PnZigbeeSensor *self = PN_ZIGBEE_SENSOR (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        g_value_set_string (value, self->friendly_name);
        break;
    case PROP_DEVICE:
        g_value_set_string (value, self->device);
        break;
    case PROP_PROPERTY:
        g_value_set_string (value, self->property);
        break;
    case PROP_MODE:
        g_value_set_enum (value, self->mode);
        break;
    case PROP_ON_CHANGE:
        g_value_set_boolean (value, self->on_change);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
pn_zigbee_sensor_set_property (GObject *object, guint prop_id,
                               const GValue *value, GParamSpec *pspec)
{
    PnZigbeeSensor *self = PN_ZIGBEE_SENSOR (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        g_free (self->friendly_name);
        self->friendly_name = zb_device_normalize (g_value_get_string (value));
        break;
    case PROP_DEVICE:
        g_free (self->device);
        self->device = zb_device_normalize (g_value_get_string (value));
        break;
    case PROP_PROPERTY:
        set_property_names (self, g_value_get_string (value));
        /* The values seen were of another reading. */
        g_hash_table_remove_all (self->last_value);
        break;
    case PROP_MODE:
        self->mode = g_value_get_enum (value);
        break;
    case PROP_ON_CHANGE:
        self->on_change = g_value_get_boolean (value);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
pn_zigbee_sensor_finalize (GObject *object)
{
    PnZigbeeSensor *self = PN_ZIGBEE_SENSOR (object);

    g_clear_pointer (&self->friendly_name, g_free);
    g_clear_pointer (&self->device, g_free);
    g_clear_pointer (&self->property, g_free);
    g_clear_pointer (&self->names, g_strfreev);
    g_clear_pointer (&self->last_value, g_hash_table_destroy);

    G_OBJECT_CLASS (pn_zigbee_sensor_parent_class)->finalize (object);
}

static void
pn_zigbee_sensor_class_init (PnZigbeeSensorClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    PnNodeClass  *node_class   = PN_NODE_CLASS (klass);

    object_class->get_property = pn_zigbee_sensor_get_property;
    object_class->set_property = pn_zigbee_sensor_set_property;
    object_class->finalize     = pn_zigbee_sensor_finalize;

    node_class->receive = pn_zigbee_sensor_receive;

    node_class->palette_icon = PN_ZIGBEE_SENSOR_ICON;
    node_class->class_name   = "Zigbee Sensor";
    node_class->icon         = PN_ZIGBEE_SENSOR_ICON;
    node_class->color        = (PnColor){ 0.78, 0.27, 0.60, 1.0 };
    node_class->category     = "Zigbee";
    node_class->has_input    = TRUE;
    node_class->has_output   = TRUE;

    props[PROP_FRIENDLY_NAME] = g_param_spec_string (
            "friendly-name", "Friendly name",
            "The sensor, by its Zigbee2MQTT friendly name.  Empty (the "
            "default): the one given as Device, or else every device that "
            "reports the property.",
            NULL,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_DEVICE] = g_param_spec_string (
            "device", "Device",
            "IEEE address of the device (e.g. 0xa4c13860befb28ec), as "
            "worksheets from peth-nodes give it.  Used only while the "
            "friendly name is empty.  A renamed device is recognised by "
            "the address an upstream Zigbee Source injects as "
            "data.payload.device.ieeeAddr.",
            NULL,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_PROPERTY] = g_param_spec_string (
            "property", "Property",
            "Which of the device's values is sent, by its Zigbee2MQTT name: "
            "occupancy (motion), presence, contact (door or window, 1 when "
            "open), smoke, gas, vibration, temperature, humidity, "
            "illuminance, battery, power, energy, ...  Of several names "
            "with commas between, the first one a report has is taken.",
            PN_ZIGBEE_SENSOR_DEFAULT_PROPERTY,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_MODE] = g_param_spec_enum (
            "mode", "Mode",
            "For a yes/no state: send when it begins (motion, smoke, a door "
            "opening; value 1), when it ends (value 0), or both.  A "
            "measurement is sent in every mode.",
            PN_TYPE_ZIGBEE_SENSOR_MODE, PN_ZIGBEE_SENSOR_BOTH,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_ON_CHANGE] = g_param_spec_boolean (
            "on-change", "On change only",
            "Send a value only when it differs from the device's last one "
            "(the default).  Off: send it with every report of the device.",
            TRUE,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
pn_zigbee_sensor_init (PnZigbeeSensor *self)
{
    PnNode  *node    = PN_NODE (self);
    PnColor  magenta = { 0.78, 0.27, 0.60, 1.0 };

    self->mode       = PN_ZIGBEE_SENSOR_BOTH;
    self->on_change  = TRUE;
    self->last_value = g_hash_table_new_full (g_str_hash, g_str_equal,
                                              g_free, g_free);
    set_property_names (self, PN_ZIGBEE_SENSOR_DEFAULT_PROPERTY);

    /* The worksheet paints from the instance, not from the class. */
    pn_node_set_icon       (node, PN_ZIGBEE_SENSOR_ICON);
    pn_node_set_color      (node, &magenta);
    pn_node_set_has_input  (node, TRUE);
    pn_node_set_has_output (node, TRUE);
}

PnZigbeeSensor *
pn_zigbee_sensor_new (void)
{
    return g_object_new (PN_TYPE_ZIGBEE_SENSOR, NULL);
}
