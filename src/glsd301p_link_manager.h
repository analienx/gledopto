#ifndef GLSD301P_LINK_MANAGER_H
#define GLSD301P_LINK_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * RAM-only parent-link bookkeeping for the GL-SD-301P RX-on-idle End
 * Device (ED-010). SDK-independent: the target feeds observations (joins,
 * parent losses, poll-rate reads) and executes the few actions returned.
 * The module never sends traffic of its own and never switches parent
 * proactively; it lives in RAM and restarts empty on every boot.
 *
 * Keepalive: an RX-on-idle End Device still renews its parent child entry
 * through MAC data polls. The poll interval is verified right after every
 * join and every 60 s. A disabled (0) or slower-than-60 s rate is replaced
 * by 60 s; any faster valid SDK rate is kept. A refused set retries after
 * 5 s, 15 s, then every 60 s. Verification is suspended while
 * commissioning, recovery or an OTA transfer runs.
 *
 * Adaptive parent: two losses of the same parent, or three losses of any
 * parent, inside 10 minutes ask the next rejoin to skip the SDK's
 * previous-parent-first preference, but only when the build proved that
 * the SDK honours it (adaptive_available). A successful join restores the
 * default; 30 minutes of stable membership clear the loss history.
 *
 * Episodes: repeated loss/failure reports during one recovery count once.
 * A loss episode ends at the next joined observation, which records the
 * recovery duration. Times use the wrap-safe millisecond timebase;
 * counters saturate.
 */

#define GLSD301P_LINK_ADDR_UNKNOWN 0xFFFFu
#define GLSD301P_LINK_KEEPALIVE_MAX_MS 60000u
#define GLSD301P_LINK_VERIFY_MS 60000u
#define GLSD301P_LINK_LOSS_WINDOW_MS 600000u
#define GLSD301P_LINK_STABLE_CLEAR_MS 1800000u
#define GLSD301P_LINK_LOSS_HISTORY 8u
#define GLSD301P_LINK_SAME_PARENT_LOSSES 2u
#define GLSD301P_LINK_ANY_PARENT_LOSSES 3u

typedef struct {
    uint16_t parent;
    uint32_t at_ms;
} glsd301p_link_loss_t;

typedef struct {
    bool joined;
    bool recovery_active;
    bool keepalive_verified;
    bool ota_active;
    bool adaptive_available;
    bool adaptive_rejoin;
    uint16_t parent_short;
    uint16_t previous_parent_short;
    uint16_t last_lost_parent;
    uint32_t parent_since_ms;
    uint32_t last_loss_ms;
    uint32_t last_join_ms;
    uint32_t recovery_started_ms;
    uint32_t last_recovery_ms;
    uint32_t max_recovery_ms;
    uint32_t loss_episodes;
    uint32_t parent_changes;
    uint32_t same_parent_rejoins;
    uint32_t poll_rate_ms;
    uint16_t poll_set_failures;
    uint8_t retry_step;
    uint32_t keepalive_due_ms;
    uint8_t loss_count;
    glsd301p_link_loss_t loss_history[GLSD301P_LINK_LOSS_HISTORY];
} glsd301p_link_t;

void glsd301p_link_init(glsd301p_link_t *link, bool adaptive_available);

/*
 * Joined observation with the stack's current parent short address
 * (0x0000 is the coordinator and valid; 0xFFF8..0xFFFF are unknown).
 * Idempotent while joined except for a parent change, which is recorded.
 * The not-joined -> joined edge ends any recovery episode, restores the
 * default parent preference and schedules an immediate keepalive check.
 */
void glsd301p_link_note_joined(glsd301p_link_t *link, uint16_t parent,
                               uint32_t now_ms);

/*
 * Parent-loss observation. Returns true when a new loss episode began;
 * further losses before the next join belong to the same episode.
 */
bool glsd301p_link_note_parent_lost(glsd301p_link_t *link, uint32_t now_ms);

/* Not joined without a loss event (leave, factory new): no episode. */
void glsd301p_link_note_unjoined(glsd301p_link_t *link);

void glsd301p_link_note_ota(glsd301p_link_t *link, bool active);

/* Value for the SDK previous-parent-first rejoin preference. */
bool glsd301p_link_prefer_previous_parent(const glsd301p_link_t *link);

/*
 * 1 s tick. busy covers commissioning and recovery activity. Returns true
 * when the caller must read the SDK poll rate now and report it through
 * glsd301p_link_note_poll_rate().
 */
bool glsd301p_link_tick(glsd301p_link_t *link, bool busy, uint32_t now_ms);

/*
 * Report the SDK's current poll rate. Returns the rate the caller must
 * request (then report via glsd301p_link_note_poll_set()), or 0 to keep.
 */
uint32_t glsd301p_link_note_poll_rate(glsd301p_link_t *link,
                                      uint32_t current_ms, uint32_t now_ms);

void glsd301p_link_note_poll_set(glsd301p_link_t *link, uint32_t rate_ms,
                                 bool ok, uint32_t now_ms);

/* 0x0000..0xFFF7 are assignable short addresses. */
bool glsd301p_link_addr_valid(uint16_t addr);

#ifdef __cplusplus
}
#endif

#endif /* GLSD301P_LINK_MANAGER_H */
