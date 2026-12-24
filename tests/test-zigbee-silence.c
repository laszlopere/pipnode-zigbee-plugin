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

/* Unit tests for PnZigbeeSilence, the offline alarm.  The hours are not
 * waited for: pn_zigbee_silence_check() is told a later time. */

#include "pn-test.h"

#include "pn-zigbee-silence.h"

#include <json-glib/json-glib.h>
#include <string.h>

#define ADDRESS "0xa4c13860befb28ec"
#define HOUR    (3600 * (gint64) G_USEC_PER_SEC)

/* What each output sent. */
typedef struct {
    guint      count[PN_ZIGBEE_SILENCE_N_OUTPUTS];
    PnMessage *last[PN_ZIGBEE_SILENCE_N_OUTPUTS];
} Sent;

static void
on_message (PnNode *node, PnMessage *message, gpointer user_data)
{
    Sent *sent = user_data;
    gint  out  = pn_node_current_output ();

    (void) node;
    sent->count[out]++;
    g_set_object (&sent->last[out], message);
}

/* An alarm for the device @name (may be NULL), sending to @sent. */
static PnNode *
alarm_for (const char *name, Sent *sent)
{
    PnNode *node = PN_NODE (pn_zigbee_silence_new ());

    memset (sent, 0, sizeof *sent);
    g_object_set (node, "friendly-name", name, NULL);
    g_signal_connect (node, "message", G_CALLBACK (on_message), sent);
    return node;
}

static void
done (PnNode *node, Sent *sent)
{
    g_object_unref (node);
    g_clear_object (&sent->last[0]);
    g_clear_object (&sent->last[1]);
}

static void
feed_full (PnNode *node, const char *topic, const char *json,
           gboolean retained)
{
    PnMessage *msg = pn_message_new (NULL, topic);

    pn_message_set_member (msg, "payload", json_from_string (json, NULL));
    pn_message_set_boolean (msg, "retained", retained);
    pn_node_receive_message (node, msg);
    g_object_unref (msg);
}

static void
feed (PnNode *node, const char *topic, const char *json)
{
    feed_full (node, topic, json, FALSE);
}

/* A report last seen @hours ago, as an ISO time or in milliseconds. */
static void
feed_seen (PnNode *node, double hours, gboolean iso, gboolean retained)
{
    gint64  at   = g_get_real_time () - (gint64) (hours * HOUR);
    char   *seen;
    char   *json;

    if (iso)
    {
        GDateTime *time = g_date_time_new_from_unix_utc (at / G_USEC_PER_SEC);
        seen = g_date_time_format (time, "\"%Y-%m-%dT%H:%M:%S.000Z\"");
        g_date_time_unref (time);
    }
    else
        seen = g_strdup_printf ("%" G_GINT64_FORMAT, at / 1000);
    json = g_strdup_printf ("{\"battery\":90,\"last_seen\":%s}", seen);
    feed_full (node, "zigbee2mqtt/hall", json, retained);
    g_free (json);
    g_free (seen);
}

/* The check @hours from now. */
static void
check_in (PnNode *node, double hours)
{
    pn_zigbee_silence_check (PN_ZIGBEE_SILENCE (node),
                             g_get_monotonic_time () + (gint64) (hours * HOUR));
}

static double
value (Sent *sent, int out)
{
    return json_object_get_double_member (
            pn_message_get_data (sent->last[out]), "value");
}

static const char *
text (Sent *sent, int out, const char *key)
{
    return json_object_get_string_member_with_default (
            pn_message_get_data (sent->last[out]), key, NULL);
}

static void
test_alarm (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);

    /* The first word tells the state, and is no alarm. */
    feed (node, "zigbee2mqtt/hall", "{\"battery\":90}");
    CHECK_INT_EQ (sent.count[0], 0);
    CHECK_INT_EQ (sent.count[1], 1);
    CHECK_NEAR (value (&sent, 1), 0.0);
    CHECK_STR_EQ (text (&sent, 1, "output"), "hall is heard");

    check_in (node, 24.9);
    CHECK_INT_EQ (sent.count[0], 0);

    /* One alarm, however long it lasts. */
    check_in (node, 25.1);
    check_in (node, 60);
    CHECK_INT_EQ (sent.count[0], 1);
    CHECK_INT_EQ (sent.count[1], 2);
    CHECK_NEAR (value (&sent, 0), 1.0);
    CHECK_NEAR (value (&sent, 1), 1.0);
    CHECK (g_str_has_prefix (text (&sent, 0, "output"),
                             "hall has been silent for over 25 h, last heard "));
    CHECK_STR_EQ (text (&sent, 0, "device"), "hall");
    CHECK_NOT_NULL (text (&sent, 0, "last_heard"));
    CHECK (json_object_get_boolean_member (
            pn_message_get_data (sent.last[0]), "silent"));
    CHECK (json_object_get_boolean_member (
            pn_message_get_data (sent.last[0]), "success"));
    CHECK_INT_EQ (t_log_count (node, PN_LOG_LEVEL_WARNING), 1);

    /* One message when it is back. */
    feed (node, "zigbee2mqtt/hall", "{\"battery\":90}");
    feed (node, "zigbee2mqtt/hall", "{\"battery\":90}");
    CHECK_INT_EQ (sent.count[0], 2);
    CHECK_INT_EQ (sent.count[1], 3);
    CHECK_NEAR (value (&sent, 0), 0.0);
    CHECK_STR_EQ (text (&sent, 0, "output"), "hall is heard again");

    /* And the next silence is told again. */
    check_in (node, 26);
    CHECK_INT_EQ (sent.count[0], 3);

    done (node, &sent);
}

static void
test_never_heard (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);

    check_in (node, 24);
    CHECK_INT_EQ (sent.count[1], 0);
    check_in (node, 26);
    CHECK_INT_EQ (sent.count[0], 1);
    CHECK_STR_EQ (text (&sent, 0, "output"), "hall was never heard in 25 h");
    CHECK_NULL (text (&sent, 0, "last_heard"));

    done (node, &sent);
}

static void
test_modes (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);

    g_object_set (node, "mode", PN_ZIGBEE_SILENCE_BEGIN, NULL);
    check_in (node, 26);
    CHECK_INT_EQ (sent.count[0], 1);
    feed (node, "zigbee2mqtt/hall", "{}");
    CHECK_INT_EQ (sent.count[0], 1);

    g_object_set (node, "mode", PN_ZIGBEE_SILENCE_END, NULL);
    check_in (node, 26);
    CHECK_INT_EQ (sent.count[0], 1);
    feed (node, "zigbee2mqtt/hall", "{}");
    CHECK_INT_EQ (sent.count[0], 2);
    CHECK_NEAR (value (&sent, 0), 0.0);

    /* The other output has them all. */
    CHECK_INT_EQ (sent.count[1], 4);

    done (node, &sent);
}

static void
test_last_seen (void)
{
    int iso;

    for (iso = 0; iso < 2; iso++)
    {
        Sent    sent;
        PnNode *node = alarm_for ("hall", &sent);

        /* The time told counts, also of a stored report. */
        feed_seen (node, 20, iso, TRUE);
        CHECK_INT_EQ (sent.count[1], 1);
        check_in (node, 4.9);
        CHECK_INT_EQ (sent.count[0], 0);
        check_in (node, 5.1);
        CHECK_INT_EQ (sent.count[0], 1);

        /* An old report again does not end the silence. */
        feed_seen (node, 30, iso, FALSE);
        CHECK_INT_EQ (sent.count[0], 1);
        feed_seen (node, 0, iso, FALSE);
        CHECK_INT_EQ (sent.count[0], 2);
        CHECK_NEAR (value (&sent, 0), 0.0);

        /* A time to come is taken as now. */
        feed_seen (node, -50, iso, FALSE);
        check_in (node, 25.1);
        CHECK_INT_EQ (sent.count[0], 3);

        done (node, &sent);
    }
}

/* Too old from the first: the node's own timer tells it at once. */
static void
test_timer (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);
    gint64  end  = g_get_monotonic_time () + 5 * G_USEC_PER_SEC;

    feed_seen (node, 30, TRUE, TRUE);
    CHECK_INT_EQ (sent.count[0], 0);
    while (sent.count[0] == 0 && g_get_monotonic_time () < end)
        g_main_context_iteration (NULL, FALSE);
    CHECK_INT_EQ (sent.count[0], 1);
    CHECK_FALSE (g_main_context_pending (NULL));

    /* Deleted with the timer set. */
    feed_seen (node, 0, TRUE, FALSE);
    done (node, &sent);
    CHECK_FALSE (g_main_context_pending (NULL));
}

static void
test_dropped (void)
{
    Sent       sent;
    PnNode    *node = alarm_for ("hall", &sent);
    PnMessage *bare = pn_message_new (NULL, "zigbee2mqtt/hall");

    /* None of these is a word from the device. */
    feed_full (node, "zigbee2mqtt/hall", "{\"battery\":90}", TRUE);
    feed_full (node, "zigbee2mqtt/hall", "{\"last_seen\":\"N/A\"}", TRUE);
    feed_full (node, "zigbee2mqtt/hall", "{\"last_seen\":null}", TRUE);
    feed (node, "zigbee2mqtt/hall/set", "{\"state\":\"ON\"}");
    feed (node, "zigbee2mqtt/hall/get", "{\"state\":\"\"}");
    feed (node, "zigbee2mqtt/hall/availability", "{\"state\":\"offline\"}");
    feed (node, "zigbee2mqtt/bridge/event", "{\"friendly_name\":\"hall\"}");
    feed (node, "zigbee2mqtt/hall2", "{\"battery\":90}");
    feed (node, "zigbee2mqtt/hall", "\"online\"");
    pn_node_receive_message (node, bare);
    g_object_unref (bare);
    CHECK_INT_EQ (sent.count[1], 0);
    CHECK_INT_EQ (t_log_total (node), 0);

    done (node, &sent);
}

static void
test_device (void)
{
    Sent    sent;
    PnNode *node = alarm_for (NULL, &sent);

    /* Without a device there is nothing to watch. */
    CHECK (pn_node_get_has_error (node));
    feed (node, "zigbee2mqtt/hall", "{}");
    check_in (node, 100);
    CHECK_INT_EQ (sent.count[1], 0);

    g_object_set (node, "device", " " ADDRESS " ", NULL);
    CHECK_FALSE (pn_node_get_has_error (node));
    feed (node, "zigbee2mqtt/hall", "{}");
    CHECK_INT_EQ (sent.count[1], 0);
    feed (node, "zigbee2mqtt/hall", "{\"device\":{\"friendlyName\":\"hall\","
          "\"ieeeAddr\":\"" ADDRESS "\"}}");
    CHECK_INT_EQ (sent.count[1], 1);
    CHECK_STR_EQ (text (&sent, 1, "device"), ADDRESS);

    /* Another device is a new start. */
    check_in (node, 26);
    CHECK_INT_EQ (sent.count[0], 1);
    g_object_set (node, "friendly-name", "door", "device", NULL, NULL);
    feed (node, "zigbee2mqtt/" ADDRESS, "{}");
    CHECK_INT_EQ (sent.count[1], 2);
    feed (node, "zigbee2mqtt/door", "{}");
    CHECK_INT_EQ (sent.count[0], 1);
    CHECK_INT_EQ (sent.count[1], 3);
    CHECK_STR_EQ (text (&sent, 1, "output"), "door is heard");

    done (node, &sent);
}

/* A renamed device is still heard, and learning its address does not start
 * the watch anew. */
static void
test_renamed (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);

    feed (node, "zigbee2mqtt/hall", "{\"device\":{\"friendlyName\":\"hall\","
          "\"ieeeAddr\":\"" ADDRESS "\"}}");
    check_in (node, 26);
    CHECK_INT_EQ (sent.count[0], 1);
    feed (node, "zigbee2mqtt/porch", "{\"device\":{\"friendlyName\":\"porch\","
          "\"ieeeAddr\":\"" ADDRESS "\"}}");
    CHECK_INT_EQ (sent.count[0], 2);
    CHECK_STR_EQ (text (&sent, 0, "output"), "hall is heard again");

    done (node, &sent);
}

static void
test_hours (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);

    g_object_set (node, "hours", 2.0, NULL);
    feed_seen (node, 1, FALSE, FALSE);
    check_in (node, 1.1);
    CHECK_INT_EQ (sent.count[0], 1);

    /* A longer time ends the state, but the device was not heard. */
    g_object_set (node, "hours", 10.0, NULL);
    CHECK_INT_EQ (sent.count[1], 2);
    check_in (node, 0);
    CHECK_INT_EQ (sent.count[0], 1);
    CHECK_INT_EQ (sent.count[1], 3);
    CHECK_NEAR (value (&sent, 1), 0.0);
    check_in (node, 9.1);
    CHECK_INT_EQ (sent.count[0], 2);

    done (node, &sent);
}

static void
test_disabled (void)
{
    Sent    sent;
    PnNode *node = alarm_for ("hall", &sent);

    feed_seen (node, 24, FALSE, FALSE);
    pn_node_set_disabled (node, TRUE);
    check_in (node, 100);
    CHECK_INT_EQ (sent.count[0], 0);

    /* The hours count anew. */
    pn_node_set_disabled (node, FALSE);
    check_in (node, 24);
    CHECK_INT_EQ (sent.count[0], 0);
    check_in (node, 25.1);
    CHECK_INT_EQ (sent.count[0], 1);

    /* A silence already told is ended by a message all the same. */
    pn_node_set_disabled (node, TRUE);
    pn_node_set_disabled (node, FALSE);
    feed (node, "zigbee2mqtt/hall", "{}");
    CHECK_INT_EQ (sent.count[0], 2);

    done (node, &sent);
}

/* What worksheets of peth-nodes rely on. */
static void
test_metadata (void)
{
    PnNode     *node = PN_NODE (pn_zigbee_silence_new ());
    GEnumClass *modes = g_type_class_ref (PN_TYPE_ZIGBEE_SILENCE_MODE);
    double      hours;
    int         mode;

    CHECK (pn_node_get_has_input (node));
    CHECK_INT_EQ (pn_node_get_n_outputs (node), 2);
    CHECK_STR_EQ (pn_node_get_output_name (node, 0), "alarm");
    CHECK_STR_EQ (pn_node_get_output_name (node, 1), "offline");
    CHECK_STR_EQ (G_OBJECT_TYPE_NAME (node), "PnZigbeeSilence");
    CHECK_STR_EQ (pn_node_get_class_name (node), "Zigbee Offline Alarm");
    CHECK_STR_EQ (pn_node_get_category (node), "Zigbee");

    g_object_get (node, "hours", &hours, "mode", &mode, NULL);
    CHECK_NEAR (hours, 25.0);
    CHECK_INT_EQ (mode, PN_ZIGBEE_SILENCE_BOTH);
    CHECK_NOT_NULL (g_enum_get_value_by_nick (modes, "Goes silent"));
    CHECK_NOT_NULL (g_enum_get_value_by_nick (modes, "Heard again"));
    CHECK_NOT_NULL (g_enum_get_value_by_nick (modes, "Both"));

    g_type_class_unref (modes);
    g_object_unref (node);
}

int
main (int argc, char **argv)
{
    t_init (&argc, &argv, "pn-zigbee-silence");
    t_add ("alarm",       test_alarm);
    t_add ("never_heard", test_never_heard);
    t_add ("modes",       test_modes);
    t_add ("last_seen",   test_last_seen);
    t_add ("timer",       test_timer);
    t_add ("dropped",     test_dropped);
    t_add ("device",      test_device);
    t_add ("renamed",     test_renamed);
    t_add ("hours",       test_hours);
    t_add ("disabled",    test_disabled);
    t_add ("metadata",    test_metadata);
    return t_run ();
}
