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

#include "pn-zigbee-silence.h"

#include "pn-zigbee-device.h"

#include <pn-message.h>

#include <json-glib/json-glib.h>
#include <string.h>

#define PN_ZIGBEE_TOPIC_PREFIX "zigbee2mqtt/"

/* fa-chain-broken U+F127 -- the link to the device is lost. */
#define PN_ZIGBEE_SILENCE_ICON "\xef\x84\xa7"

/* Zigbee2MQTT's own limit for battery devices: they check in at least
 * once a day. */
#define PN_ZIGBEE_SILENCE_DEFAULT_HOURS 25.0
#define PN_ZIGBEE_SILENCE_MIN_HOURS     1.0
#define PN_ZIGBEE_SILENCE_MAX_HOURS     720.0

struct _PnZigbeeSilence
{
    PnNode parent_instance;

    /* The device: by name, else by IEEE address.  Without either there is
     * nothing to watch. */
    gchar *friendly_name;
    gchar *device;

    gdouble             hours;
    PnZigbeeSilenceMode mode;

    /* When the device was last heard; until then, when the node started
     * to listen.  On the monotonic clock, which neither a change of the
     * computer's time nor a night asleep moves: hours in which nothing
     * could be heard do not count as the device's silence. */
    gint64 heard;

    /* The same as Unix time in microseconds, for the message; 0 until the
     * device is heard. */
    gint64 heard_at;

    /* The alarm has been raised, and the device not heard since. */
    gboolean silent;

    guint timer_id;
};

G_DEFINE_TYPE (PnZigbeeSilence, pn_zigbee_silence, PN_TYPE_NODE)

enum {
    PROP_0,
    PROP_FRIENDLY_NAME,
    PROP_DEVICE,
    PROP_HOURS,
    PROP_MODE,
    N_PROPS,
};

static GParamSpec *props[N_PROPS];

GType
pn_zigbee_silence_mode_get_type (void)
{
    static gsize id = 0;

    if (g_once_init_enter (&id))
    {
        /* The nicks are shown in the settings and saved in worksheets,
         * those of peth-nodes included. */
        static const GEnumValue values[] = {
            { PN_ZIGBEE_SILENCE_BEGIN, "PN_ZIGBEE_SILENCE_BEGIN",
              "Goes silent" },
            { PN_ZIGBEE_SILENCE_END,   "PN_ZIGBEE_SILENCE_END",
              "Heard again" },
            { PN_ZIGBEE_SILENCE_BOTH,  "PN_ZIGBEE_SILENCE_BOTH",  "Both" },
            { 0, NULL, NULL }
        };

        GType type = g_enum_register_static ("PnZigbeeSilenceMode", values);
        g_once_init_leave (&id, type);
    }

    return id;
}

/* ------------------------------------------------------------------ */
/*  Sending                                                            */
/* ------------------------------------------------------------------ */

/** Send the present state on @output. */
static void
send_state (PnZigbeeSilence *self, gint output)
{
    PnNode      *node    = PN_NODE (self);
    PnMessage   *message = pn_message_new (node, NULL);
    const gchar *name    = self->friendly_name != NULL ? self->friendly_name
                                                       : self->device;
    GDateTime   *utc     = NULL;
    GDateTime   *at      = NULL;
    gchar       *text;

    if (self->heard_at != 0)
        utc = g_date_time_new_from_unix_utc (self->heard_at / G_USEC_PER_SEC);
    if (utc != NULL)
        at = g_date_time_to_local (utc);

    if (!self->silent)
        text = g_strdup_printf ("%s is heard%s", name,
                                output == PN_ZIGBEE_SILENCE_OUT_ALARM
                                ? " again" : "");
    else if (at != NULL)
    {
        gchar *when = g_date_time_format (at, "%Y-%m-%d %H:%M");

        text = g_strdup_printf ("%s has been silent for over %g h, "
                                "last heard %s", name, self->hours, when);
        g_free (when);
    }
    else
        text = g_strdup_printf ("%s was never heard in %g h", name,
                                self->hours);

    /* The alarm is no failure of this node: success stays true. */
    pn_message_set_boolean (message, "success", TRUE);
    pn_message_set_double  (message, "value",   self->silent ? 1.0 : 0.0);
    pn_message_set_string  (message, "output",  text);
    pn_message_set_string  (message, "device",  name);
    pn_message_set_boolean (message, "silent",  self->silent);
    if (at != NULL)
    {
        gchar *iso = g_date_time_format (at, "%Y-%m-%dT%H:%M:%S%:z");

        pn_message_set_string (message, "last_heard", iso);
        g_free (iso);
    }

    pn_node_emit_message_on_output (node, message, output);

    g_object_unref (message);
    g_free (text);
    g_clear_pointer (&at, g_date_time_unref);
    g_clear_pointer (&utc, g_date_time_unref);
}

/** The device went silent, or is heard again: tell it. */
static void
turn (PnZigbeeSilence *self, gboolean silent)
{
    const gchar *name = self->friendly_name != NULL ? self->friendly_name
                                                    : self->device;

    self->silent = silent;
    if (silent)
        pn_node_log_warning (PN_NODE (self), "%s is silent for over %g h",
                             name, self->hours);
    else
        pn_node_log_info (PN_NODE (self), "%s is heard again", name);

    if (self->mode == PN_ZIGBEE_SILENCE_BOTH ||
        self->mode == (silent ? PN_ZIGBEE_SILENCE_BEGIN
                              : PN_ZIGBEE_SILENCE_END))
        send_state (self, PN_ZIGBEE_SILENCE_OUT_ALARM);
    send_state (self, PN_ZIGBEE_SILENCE_OUT_OFFLINE);
}

/* ------------------------------------------------------------------ */
/*  The timer                                                          */
/* ------------------------------------------------------------------ */

/** Is there a device to watch, and is the node to watch it? */
static gboolean
is_watching (PnZigbeeSilence *self)
{
    return (self->friendly_name != NULL || self->device != NULL) &&
           !pn_node_get_disabled (PN_NODE (self));
}

/** Microseconds left at @now until the device counts as silent. */
static gint64
time_left (PnZigbeeSilence *self, gint64 now)
{
    return self->heard + (gint64) (self->hours * 3600.0 * G_USEC_PER_SEC)
           - now;
}

static gboolean
on_timer (gpointer user_data)
{
    PnZigbeeSilence *self = PN_ZIGBEE_SILENCE (user_data);

    self->timer_id = 0;
    pn_zigbee_silence_check (self, g_get_monotonic_time ());
    return G_SOURCE_REMOVE;
}

/** Set the timer anew, for when the state may have to change next.  Never
 *  sends anything itself, so a change of the settings can call it. */
static void
schedule (PnZigbeeSilence *self, gint64 now)
{
    gint64 left;

    if (self->timer_id != 0)
    {
        g_source_remove (self->timer_id);
        self->timer_id = 0;
    }
    if (!is_watching (self))
        return;

    left = time_left (self, now);
    if (self->silent)
    {
        /* Only a message ends the silence, or a longer time set. */
        if (left <= 0)
            return;
        left = 0;
    }

    /* The most hours there can be still fit in the milliseconds. */
    self->timer_id = g_timeout_add ((guint) ((MAX (left, 0) + 999) / 1000),
                                    on_timer, self);
}

void
pn_zigbee_silence_check (PnZigbeeSilence *self, gint64 now)
{
    g_return_if_fail (PN_IS_ZIGBEE_SILENCE (self));

    if (is_watching (self))
    {
        const gboolean overdue = time_left (self, now) <= 0;

        if (overdue && !self->silent)
            turn (self, TRUE);
        else if (!overdue && self->silent)
        {
            /* A longer time was set.  Nothing was heard, so there is
             * nothing to tell but the state. */
            self->silent = FALSE;
            send_state (self, PN_ZIGBEE_SILENCE_OUT_OFFLINE);
        }
    }

    schedule (self, now);
}

/** Begin anew: nothing is known of the device yet. */
static void
restart (PnZigbeeSilence *self)
{
    self->heard    = g_get_monotonic_time ();
    self->heard_at = 0;
    self->silent   = FALSE;
    schedule (self, self->heard);
}

/** A disabled node hears nothing, so the time it was disabled does not
 *  count.  A silence told before stays, to be ended by a message. */
static void
on_disabled_changed (PnZigbeeSilence *self)
{
    const gint64 now = g_get_monotonic_time ();

    if (!self->silent)
        self->heard = now;
    schedule (self, now);
}

/* ------------------------------------------------------------------ */
/*  Receive                                                            */
/* ------------------------------------------------------------------ */

/** Is @message a report of the watched device? */
static gboolean
is_from_device (PnZigbeeSilence *self, PnMessage *message,
                JsonObject *payload)
{
    const gchar *topic = pn_message_get_topic (message);
    JsonNode    *n;

    /* The bridge's own messages, and commands to the device. */
    if (topic != NULL &&
        (g_str_has_prefix (topic, PN_ZIGBEE_TOPIC_PREFIX "bridge/") ||
         g_str_has_suffix (topic, "/set") ||
         g_str_has_suffix (topic, "/get")))
        return FALSE;

    if (self->friendly_name == NULL)
        return zb_device_matches (message, self->device);

    if (topic != NULL && g_str_has_prefix (topic, PN_ZIGBEE_TOPIC_PREFIX) &&
        strcmp (topic + strlen (PN_ZIGBEE_TOPIC_PREFIX),
                self->friendly_name) == 0)
        return TRUE;

    /* The name in the device block a Zigbee Source adds. */
    n = json_object_get_member (payload, "device");
    if (n == NULL || !JSON_NODE_HOLDS_OBJECT (n))
        return FALSE;
    n = json_object_get_member (json_node_get_object (n), "friendlyName");
    return n != NULL && JSON_NODE_HOLDS_VALUE (n) &&
           json_node_get_value_type (n) == G_TYPE_STRING &&
           strcmp (json_node_get_string (n), self->friendly_name) == 0;
}

/** When the bridge last heard the device, by the `last_seen` in @payload:
 *  milliseconds or an ISO 8601 time, as its advanced.last_seen option is
 *  set.  Unix time in microseconds, or 0 when it is not told. */
static gint64
last_seen (JsonObject *payload)
{
    JsonNode *n = json_object_get_member (payload, "last_seen");
    GType     type;

    if (n == NULL || !JSON_NODE_HOLDS_VALUE (n))
        return 0;

    type = json_node_get_value_type (n);
    if (type == G_TYPE_INT64 || type == G_TYPE_DOUBLE)
    {
        const gdouble ms = json_node_get_double (n);

        /* Up to the year 5138; more is no time, and would overflow. */
        return ms > 0.0 && ms < 1e14 ? (gint64) (ms * 1000.0) : 0;
    }
    if (type == G_TYPE_STRING)
    {
        GTimeZone *zone = g_time_zone_new_local ();
        GDateTime *time = g_date_time_new_from_iso8601 (
                json_node_get_string (n), zone);
        gint64     at   = 0;

        if (time != NULL)
        {
            at = g_date_time_to_unix (time) * G_USEC_PER_SEC;
            g_date_time_unref (time);
        }
        g_time_zone_unref (zone);
        return MAX (at, 0);
    }
    return 0;
}

/** Did the broker deliver @message from its store, on connecting? */
static gboolean
is_retained (PnMessage *message)
{
    JsonNode *n = pn_message_get_member (message, "retained");

    return n != NULL && JSON_NODE_HOLDS_VALUE (n) &&
           json_node_get_value_type (n) == G_TYPE_BOOLEAN &&
           json_node_get_boolean (n);
}

/** Take note that the device was heard.  Everything else on the wire is
 *  dropped without a word: it is the broker's routine traffic. */
static void
pn_zigbee_silence_receive (PnNode *node, PnMessage *message)
{
    PnZigbeeSilence *self = PN_ZIGBEE_SILENCE (node);
    JsonNode        *payload_node = pn_message_get_member (message, "payload");
    JsonObject      *payload;
    const gint64     now      = g_get_monotonic_time ();
    const gint64     wall_now = g_get_real_time ();
    const gboolean   first    = self->heard_at == 0;
    gint64           at;
    gint64           heard;
    gboolean         newer;

    if (!is_watching (self) || payload_node == NULL ||
        !JSON_NODE_HOLDS_OBJECT (payload_node))
        return;
    payload = json_node_get_object (payload_node);
    if (!is_from_device (self, message, payload))
        return;

    at = last_seen (payload);
    if (at == 0)
    {
        /* A stored report may be of any age: no sign of life. */
        if (is_retained (message))
            return;
        at = wall_now;
    }
    at    = MIN (at, wall_now);
    heard = now - (wall_now - at);

    /* The first word may well be of before the node started. */
    newer = first || heard > self->heard;
    if (newer)
    {
        self->heard    = heard;
        self->heard_at = at;
    }

    if (newer && time_left (self, now) > 0)
    {
        if (self->silent)
            turn (self, FALSE);
        else if (first)
            send_state (self, PN_ZIGBEE_SILENCE_OUT_OFFLINE);
    }
    schedule (self, now);
}

/* ------------------------------------------------------------------ */
/*  Properties                                                         */
/* ------------------------------------------------------------------ */

/** Set @field, the name or the address of the device, to @value. */
static void
set_device (PnZigbeeSilence *self, gchar **field, const gchar *value)
{
    gchar *copy = zb_device_normalize (value);

    if (g_strcmp0 (copy, *field) == 0)
    {
        g_free (copy);
        return;
    }
    g_free (*field);
    *field = copy;

    pn_node_set_has_error (PN_NODE (self), self->friendly_name == NULL &&
                                           self->device == NULL);
    restart (self);
}

static void
pn_zigbee_silence_get_property (GObject *object, guint prop_id,
                                GValue *value, GParamSpec *pspec)
{
    PnZigbeeSilence *self = PN_ZIGBEE_SILENCE (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        g_value_set_string (value, self->friendly_name);
        break;
    case PROP_DEVICE:
        g_value_set_string (value, self->device);
        break;
    case PROP_HOURS:
        g_value_set_double (value, self->hours);
        break;
    case PROP_MODE:
        g_value_set_enum (value, self->mode);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
pn_zigbee_silence_set_property (GObject *object, guint prop_id,
                                const GValue *value, GParamSpec *pspec)
{
    PnZigbeeSilence *self = PN_ZIGBEE_SILENCE (object);

    switch (prop_id)
    {
    case PROP_FRIENDLY_NAME:
        set_device (self, &self->friendly_name, g_value_get_string (value));
        break;
    case PROP_DEVICE:
        set_device (self, &self->device, g_value_get_string (value));
        break;
    case PROP_HOURS:
        self->hours = g_value_get_double (value);
        schedule (self, g_get_monotonic_time ());
        break;
    case PROP_MODE:
        self->mode = g_value_get_enum (value);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
pn_zigbee_silence_dispose (GObject *object)
{
    PnZigbeeSilence *self = PN_ZIGBEE_SILENCE (object);

    if (self->timer_id != 0)
    {
        g_source_remove (self->timer_id);
        self->timer_id = 0;
    }

    G_OBJECT_CLASS (pn_zigbee_silence_parent_class)->dispose (object);
}

static void
pn_zigbee_silence_finalize (GObject *object)
{
    PnZigbeeSilence *self = PN_ZIGBEE_SILENCE (object);

    g_clear_pointer (&self->friendly_name, g_free);
    g_clear_pointer (&self->device, g_free);

    G_OBJECT_CLASS (pn_zigbee_silence_parent_class)->finalize (object);
}

static void
pn_zigbee_silence_class_init (PnZigbeeSilenceClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    PnNodeClass  *node_class   = PN_NODE_CLASS (klass);

    object_class->get_property = pn_zigbee_silence_get_property;
    object_class->set_property = pn_zigbee_silence_set_property;
    object_class->dispose      = pn_zigbee_silence_dispose;
    object_class->finalize     = pn_zigbee_silence_finalize;

    node_class->receive = pn_zigbee_silence_receive;

    node_class->palette_icon = PN_ZIGBEE_SILENCE_ICON;
    node_class->class_name   = "Zigbee Offline Alarm";
    node_class->icon         = PN_ZIGBEE_SILENCE_ICON;
    node_class->color        = (PnColor){ 0.78, 0.27, 0.60, 1.0 };
    node_class->category     = "Zigbee";
    node_class->has_input    = TRUE;
    node_class->has_output   = TRUE;

    props[PROP_FRIENDLY_NAME] = g_param_spec_string (
            "friendly-name", "Friendly name",
            "The device to watch, by its Zigbee2MQTT friendly name.  Empty: "
            "the one given as Device.",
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

    props[PROP_HOURS] = g_param_spec_double (
            "hours", "Silent for (hours)",
            "How long without a word from the device before the alarm.  "
            "Longer than the device's own check-in interval, or it alarms "
            "for nothing.",
            PN_ZIGBEE_SILENCE_MIN_HOURS, PN_ZIGBEE_SILENCE_MAX_HOURS,
            PN_ZIGBEE_SILENCE_DEFAULT_HOURS,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    props[PROP_MODE] = g_param_spec_enum (
            "mode", "Mode",
            "What the alarm output sends: that the device went silent "
            "(value 1), that it is heard again (value 0), or both.  The "
            "offline output sends both in every mode.",
            PN_TYPE_ZIGBEE_SILENCE_MODE, PN_ZIGBEE_SILENCE_BOTH,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

    g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
pn_zigbee_silence_init (PnZigbeeSilence *self)
{
    PnNode  *node    = PN_NODE (self);
    PnColor  magenta = { 0.78, 0.27, 0.60, 1.0 };

    self->hours = PN_ZIGBEE_SILENCE_DEFAULT_HOURS;
    self->mode  = PN_ZIGBEE_SILENCE_BOTH;
    self->heard = g_get_monotonic_time ();

    /* The worksheet paints from the instance, not from the class. */
    pn_node_set_icon        (node, PN_ZIGBEE_SILENCE_ICON);
    pn_node_set_color       (node, &magenta);
    pn_node_set_has_input   (node, TRUE);
    pn_node_set_n_outputs   (node, PN_ZIGBEE_SILENCE_N_OUTPUTS);
    pn_node_set_output_name (node, PN_ZIGBEE_SILENCE_OUT_ALARM,   "alarm");
    pn_node_set_output_name (node, PN_ZIGBEE_SILENCE_OUT_OFFLINE, "offline");

    /* No device is chosen yet. */
    pn_node_set_has_error (node, TRUE);

    g_signal_connect (self, "notify::disabled",
                      G_CALLBACK (on_disabled_changed), NULL);
}

PnZigbeeSilence *
pn_zigbee_silence_new (void)
{
    return g_object_new (PN_TYPE_ZIGBEE_SILENCE, NULL);
}
