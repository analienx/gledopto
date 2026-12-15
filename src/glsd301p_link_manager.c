#include "glsd301p_link_manager.h"

#include <stddef.h>
#include <string.h>

#include "glsd301p_timebase.h"

static const uint32_t g_link_retry_ms[] = {5000u, 15000u, 60000u};

/* Wrap-safe "deadline reached": due is never more than 2^31 ms ahead. */
static bool glsd301p_link_reached(uint32_t due_ms, uint32_t now_ms)
{
    return (uint32_t)(now_ms - due_ms) < 0x80000000u;
}

static uint16_t glsd301p_link_sat_inc_u16(uint16_t value)
{
    return value == 0xFFFFu ? value : (uint16_t)(value + 1u);
}

bool glsd301p_link_addr_valid(uint16_t addr)
{
    return addr < 0xFFF8u;
}

void glsd301p_link_init(glsd301p_link_t *link, bool adaptive_available)
{
    if (link == NULL) {
        return;
    }
    memset(link, 0, sizeof(*link));
    link->adaptive_available = adaptive_available;
    link->parent_short = GLSD301P_LINK_ADDR_UNKNOWN;
    link->previous_parent_short = GLSD301P_LINK_ADDR_UNKNOWN;
    link->last_lost_parent = GLSD301P_LINK_ADDR_UNKNOWN;
}

void glsd301p_link_note_joined(glsd301p_link_t *link, uint16_t parent,
                               uint32_t now_ms)
{
    if (link == NULL) {
        return;
    }
    if (!glsd301p_link_addr_valid(parent)) {
        parent = GLSD301P_LINK_ADDR_UNKNOWN;
    }

    if (link->joined) {
        /* A parent change without a reported loss is still a change. */
        if (glsd301p_link_addr_valid(parent) &&
            parent != link->parent_short) {
            if (glsd301p_link_addr_valid(link->parent_short)) {
                link->previous_parent_short = link->parent_short;
                link->parent_changes =
                    glsd301p_sat_inc_u32(link->parent_changes);
            }
            link->parent_short = parent;
            link->parent_since_ms = now_ms;
        }
        return;
    }

    link->joined = true;
    link->last_join_ms = now_ms;
    link->parent_since_ms = now_ms;
    if (link->recovery_active) {
        uint32_t took = glsd301p_timebase_age_ms(link->recovery_started_ms,
                                                 now_ms);
        link->recovery_active = false;
        link->last_recovery_ms = took;
        if (took > link->max_recovery_ms) {
            link->max_recovery_ms = took;
        }
        if (glsd301p_link_addr_valid(parent) &&
            parent == link->last_lost_parent) {
            link->same_parent_rejoins =
                glsd301p_sat_inc_u32(link->same_parent_rejoins);
        }
    }
    if (glsd301p_link_addr_valid(parent) &&
        glsd301p_link_addr_valid(link->parent_short) &&
        parent != link->parent_short) {
        link->previous_parent_short = link->parent_short;
        link->parent_changes = glsd301p_sat_inc_u32(link->parent_changes);
    }
    if (glsd301p_link_addr_valid(parent)) {
        link->parent_short = parent;
    }
    /* Recovery finished: the next one starts with the SDK default again. */
    link->adaptive_rejoin = false;
    link->keepalive_verified = false;
    link->poll_in_flight = false;
    link->retry_step = 0u;
    link->keepalive_due_ms = now_ms;
}

bool glsd301p_link_note_parent_lost(glsd301p_link_t *link, uint32_t now_ms)
{
    uint8_t i;
    uint8_t same = 0u;
    uint8_t any = 0u;

    if (link == NULL) {
        return false;
    }
    if (!link->joined && link->recovery_active) {
        return false;
    }

    link->joined = false;
    link->keepalive_verified = false;
    link->poll_in_flight = false;
    /* No transfer survives without a parent; never let a missed OTA
     * callback hold keepalive off. */
    link->ota_active = false;
    link->recovery_active = true;
    link->recovery_started_ms = now_ms;
    link->last_loss_ms = now_ms;
    link->last_lost_parent = link->parent_short;
    link->loss_episodes = glsd301p_sat_inc_u32(link->loss_episodes);

    if (link->loss_count == GLSD301P_LINK_LOSS_HISTORY) {
        memmove(&link->loss_history[0], &link->loss_history[1],
                sizeof(link->loss_history[0]) *
                    (GLSD301P_LINK_LOSS_HISTORY - 1u));
        link->loss_count--;
    }
    link->loss_history[link->loss_count].parent = link->parent_short;
    link->loss_history[link->loss_count].at_ms = now_ms;
    link->loss_count++;

    for (i = 0u; i < link->loss_count; i++) {
        if (glsd301p_timebase_age_ms(link->loss_history[i].at_ms, now_ms) >
            GLSD301P_LINK_LOSS_WINDOW_MS) {
            continue;
        }
        any++;
        if (glsd301p_link_addr_valid(link->parent_short) &&
            link->loss_history[i].parent == link->parent_short) {
            same++;
        }
    }
    if (link->adaptive_available &&
        (same >= GLSD301P_LINK_SAME_PARENT_LOSSES ||
         any >= GLSD301P_LINK_ANY_PARENT_LOSSES)) {
        link->adaptive_rejoin = true;
    }
    return true;
}

void glsd301p_link_note_unjoined(glsd301p_link_t *link)
{
    if (link == NULL) {
        return;
    }
    link->joined = false;
    link->keepalive_verified = false;
    link->poll_in_flight = false;
    link->ota_active = false;
}

void glsd301p_link_note_ota(glsd301p_link_t *link, bool active)
{
    if (link != NULL) {
        link->ota_active = active;
    }
}

bool glsd301p_link_prefer_previous_parent(const glsd301p_link_t *link)
{
    return link == NULL || !link->adaptive_rejoin;
}

static void glsd301p_link_poll_failed(glsd301p_link_t *link, uint32_t now_ms)
{
    uint8_t last = (uint8_t)(sizeof(g_link_retry_ms) /
                             sizeof(g_link_retry_ms[0]) - 1u);

    link->poll_in_flight = false;
    link->poll_failures = glsd301p_link_sat_inc_u16(link->poll_failures);
    link->keepalive_verified = false;
    link->keepalive_due_ms = now_ms + g_link_retry_ms[link->retry_step];
    if (link->retry_step < last) {
        link->retry_step++;
    }
}

bool glsd301p_link_tick(glsd301p_link_t *link, bool busy, uint32_t now_ms)
{
    if (link == NULL) {
        return false;
    }
    if (link->joined && link->loss_count != 0u &&
        glsd301p_timebase_age_ms(link->last_join_ms, now_ms) >=
            GLSD301P_LINK_STABLE_CLEAR_MS) {
        link->loss_count = 0u;
    }
    /* The SDK drops the confirm while it rejoins: never wait forever. */
    if (link->poll_in_flight &&
        glsd301p_timebase_age_ms(link->poll_sent_ms, now_ms) >=
            GLSD301P_LINK_CONFIRM_TIMEOUT_MS) {
        glsd301p_link_poll_failed(link, now_ms);
    }
    if (!link->joined || busy || link->ota_active || link->poll_in_flight) {
        return false;
    }
    return glsd301p_link_reached(link->keepalive_due_ms, now_ms);
}

void glsd301p_link_note_poll_sent(glsd301p_link_t *link, bool accepted,
                                  uint32_t now_ms)
{
    if (link == NULL) {
        return;
    }
    if (!accepted) {
        glsd301p_link_poll_failed(link, now_ms);
        return;
    }
    link->poll_in_flight = true;
    link->poll_sent_ms = now_ms;
    link->keepalive_due_ms = now_ms + GLSD301P_LINK_KEEPALIVE_MAX_MS;
}

void glsd301p_link_note_poll_confirm(glsd301p_link_t *link, bool parent_acked,
                                     uint32_t now_ms)
{
    if (link == NULL || !link->poll_in_flight) {
        return;
    }
    if (!parent_acked) {
        glsd301p_link_poll_failed(link, now_ms);
        return;
    }
    link->poll_in_flight = false;
    link->poll_acked = true;
    link->last_ack_ms = now_ms;
    link->keepalive_verified = true;
    link->retry_step = 0u;
}

uint32_t glsd301p_link_ack_age_ms(const glsd301p_link_t *link,
                                  uint32_t now_ms)
{
    if (link == NULL || !link->poll_acked) {
        return 0xFFFFFFFFu;
    }
    return glsd301p_timebase_age_ms(link->last_ack_ms, now_ms);
}
