#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "glsd301p_link_diagnostics.h"
#include "glsd301p_link_manager.h"

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void test_keepalive_verify_keep_faster_and_set(void)
{
    glsd301p_link_t l;

    glsd301p_link_init(&l, true);
    /* Not joined: never touches the poll rate. */
    assert(!glsd301p_link_tick(&l, false, 0u));

    glsd301p_link_note_joined(&l, 0x1234u, 1000u);
    assert(l.joined && l.parent_short == 0x1234u);
    /* Verified immediately after the join. */
    assert(glsd301p_link_tick(&l, false, 1000u));
    /* A faster valid SDK rate is kept. */
    assert(glsd301p_link_note_poll_rate(&l, 1000u, 1000u) == 0u);
    assert(l.keepalive_verified && l.poll_rate_ms == 1000u);
    /* Re-verified every 60 s, not before. */
    assert(!glsd301p_link_tick(&l, false, 60999u));
    assert(glsd301p_link_tick(&l, false, 61000u));
    /* Exactly the ceiling is kept. */
    assert(glsd301p_link_note_poll_rate(&l, 60000u, 61000u) == 0u);
    /* Missing or slower rate: replaced by 60 s. */
    assert(glsd301p_link_tick(&l, false, 121000u));
    assert(glsd301p_link_note_poll_rate(&l, 0u, 121000u) ==
           GLSD301P_LINK_KEEPALIVE_MAX_MS);
    glsd301p_link_note_poll_set(&l, 60000u, true, 121000u);
    assert(l.keepalive_verified && l.poll_rate_ms == 60000u);
    assert(glsd301p_link_note_poll_rate(&l, 300000u, 181000u) ==
           GLSD301P_LINK_KEEPALIVE_MAX_MS);
}

static void test_keepalive_retry_backoff(void)
{
    glsd301p_link_t l;
    uint32_t t = 5000u;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0x0000u, t);
    assert(glsd301p_link_tick(&l, false, t));
    glsd301p_link_note_poll_set(&l, 60000u, false, t);
    assert(!l.keepalive_verified && l.poll_set_failures == 1u);
    assert(!glsd301p_link_tick(&l, false, t + 4999u));
    assert(glsd301p_link_tick(&l, false, t + 5000u));
    t += 5000u;
    glsd301p_link_note_poll_set(&l, 60000u, false, t);
    assert(!glsd301p_link_tick(&l, false, t + 14999u));
    assert(glsd301p_link_tick(&l, false, t + 15000u));
    t += 15000u;
    glsd301p_link_note_poll_set(&l, 60000u, false, t);
    assert(glsd301p_link_tick(&l, false, t + 60000u));
    t += 60000u;
    /* Stays at 60 s. */
    glsd301p_link_note_poll_set(&l, 60000u, false, t);
    assert(!glsd301p_link_tick(&l, false, t + 59999u));
    assert(glsd301p_link_tick(&l, false, t + 60000u));
    assert(l.poll_set_failures == 4u);
    /* Success resets the ladder. */
    glsd301p_link_note_poll_set(&l, 60000u, true, t + 60000u);
    assert(l.retry_step == 0u && l.keepalive_verified);
}

static void test_keepalive_suspended_busy_and_ota(void)
{
    glsd301p_link_t l;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0x2222u, 0u);
    assert(!glsd301p_link_tick(&l, true, 0u));
    glsd301p_link_note_ota(&l, true);
    assert(!glsd301p_link_tick(&l, false, 100000u));
    glsd301p_link_note_ota(&l, false);
    assert(glsd301p_link_tick(&l, false, 100000u));
    glsd301p_link_note_unjoined(&l);
    assert(!glsd301p_link_tick(&l, false, 200000u));

    /* OTA start, parent lost, rejoin with no OTA callback: keepalive
     * must resume instead of staying suspended until reboot. */
    glsd301p_link_note_joined(&l, 0x2222u, 300000u);
    glsd301p_link_note_ota(&l, true);
    assert(!glsd301p_link_tick(&l, false, 400000u));
    (void)glsd301p_link_note_parent_lost(&l, 400000u);
    assert(!l.ota_active);
    glsd301p_link_note_joined(&l, 0x3333u, 410000u);
    assert(glsd301p_link_tick(&l, false, 410000u));
}

static void test_keepalive_wraps(void)
{
    glsd301p_link_t l;
    const uint32_t t = 0xFFFFF000u;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0x0001u, t);
    assert(glsd301p_link_note_poll_rate(&l, 1000u, t) == 0u);
    /* Due = t + 60 s wraps past zero; not due early, due on time. */
    assert(!glsd301p_link_tick(&l, false, t + 59999u));
    assert(glsd301p_link_tick(&l, false, t + 60000u));
}

static void lose(glsd301p_link_t *l, uint32_t at, uint16_t rejoin_parent,
                 uint32_t back)
{
    assert(glsd301p_link_note_parent_lost(l, at));
    /* Duplicate PARENT_LOST in the same episode is not a new episode. */
    assert(!glsd301p_link_note_parent_lost(l, at + 1u));
    if (back != 0u) {
        glsd301p_link_note_joined(l, rejoin_parent, at + back);
    }
}

static void test_adaptive_same_parent_two_losses(void)
{
    glsd301p_link_t l;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0x1111u, 0u);
    lose(&l, 1000u, 0x1111u, 0u);
    assert(glsd301p_link_prefer_previous_parent(&l));
    glsd301p_link_note_joined(&l, 0x1111u, 4000u);
    assert(l.same_parent_rejoins == 1u && l.last_recovery_ms == 3000u);
    /* Second loss of the same parent within 10 min: alternate parent. */
    assert(glsd301p_link_note_parent_lost(&l, 300000u));
    assert(!glsd301p_link_prefer_previous_parent(&l));
    assert(l.loss_episodes == 2u);
    /* Rejoin restores the SDK default for the next recovery. */
    glsd301p_link_note_joined(&l, 0x3333u, 310000u);
    assert(glsd301p_link_prefer_previous_parent(&l));
    assert(l.parent_changes == 1u && l.previous_parent_short == 0x1111u);
    assert(l.max_recovery_ms == 10000u);
}

static void test_adaptive_any_parent_three_losses(void)
{
    glsd301p_link_t l;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0x1001u, 0u);
    lose(&l, 1000u, 0x1002u, 2000u);
    lose(&l, 60000u, 0x1003u, 2000u);
    assert(glsd301p_link_prefer_previous_parent(&l));
    assert(glsd301p_link_note_parent_lost(&l, 120000u));
    assert(!glsd301p_link_prefer_previous_parent(&l));
}

static void test_adaptive_window_and_stable_clear(void)
{
    glsd301p_link_t l;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0x1111u, 0u);
    lose(&l, 1000u, 0x1111u, 1000u);
    /* Second same-parent loss after > 10 min: outside the window. */
    assert(glsd301p_link_note_parent_lost(&l, 1000u + 600001u));
    assert(glsd301p_link_prefer_previous_parent(&l));
    glsd301p_link_note_joined(&l, 0x1111u, 700000u);
    /* 30 min of stability clears the history. */
    (void)glsd301p_link_tick(&l, false, 700000u + 1799999u);
    assert(l.loss_count == 2u);
    (void)glsd301p_link_tick(&l, false, 700000u + 1800000u);
    assert(l.loss_count == 0u);
    lose(&l, 2600000u, 0x1111u, 1000u);
    assert(glsd301p_link_note_parent_lost(&l, 2700000u));
    assert(!glsd301p_link_prefer_previous_parent(&l));
}

static void test_adaptive_unavailable_never_switches(void)
{
    glsd301p_link_t l;
    uint32_t i;

    glsd301p_link_init(&l, false);
    glsd301p_link_note_joined(&l, 0x1111u, 0u);
    for (i = 1u; i <= 8u; i++) {
        lose(&l, i * 10000u, 0x1111u, 1000u);
    }
    assert(glsd301p_link_note_parent_lost(&l, 100000u));
    assert(glsd301p_link_prefer_previous_parent(&l));
    /* History is a bounded ring; the episode counter keeps counting. */
    assert(l.loss_episodes == 9u && l.loss_count == GLSD301P_LINK_LOSS_HISTORY);
    assert(l.loss_history[GLSD301P_LINK_LOSS_HISTORY - 1u].at_ms == 100000u);
    assert(l.loss_history[0].at_ms == 20000u);
}

static void test_silent_parent_change_and_invalid_parent(void)
{
    glsd301p_link_t l;

    glsd301p_link_init(&l, true);
    glsd301p_link_note_joined(&l, 0xFFFFu, 0u);
    assert(l.joined && l.parent_short == GLSD301P_LINK_ADDR_UNKNOWN);
    glsd301p_link_note_joined(&l, 0x4444u, 100u);
    assert(l.parent_short == 0x4444u && l.parent_changes == 0u);
    glsd301p_link_note_joined(&l, 0x5555u, 200u);
    assert(l.parent_changes == 1u && l.previous_parent_short == 0x4444u);
    assert(l.parent_since_ms == 200u);
    /* Same parent again: nothing changes. */
    glsd301p_link_note_joined(&l, 0x5555u, 300u);
    assert(l.parent_changes == 1u && l.parent_since_ms == 200u);
}

static void test_diag_layout(void)
{
    glsd301p_link_t l;
    glsd301p_level_stats_t st;
    glsd301p_link_diag_inputs_t in;
    uint8_t out[GLSD301P_LINK_DIAG_SIZE];

    /* Fresh boot: all addresses unknown, only version/flags/uptime set. */
    glsd301p_link_init(&l, true);
    memset(&in, 0, sizeof(in));
    in.rx_on_idle = true;
    in.uptime_ms = 0x01020304u;
    glsd301p_link_diag_encode(&l, NULL, &in, 0u, out);
    assert(out[0] == 1u);
    assert(out[1] == GLSD301P_LINK_DIAG_FLAG_RX_ON_IDLE);
    assert(rd16(out + 2) == 0xFFFFu && rd16(out + 4) == 0xFFFFu);
    assert(rd16(out + 6) == 0xFFFFu && rd16(out + 54) == 0xFFFFu);
    assert(rd32(out + 8) == 0x01020304u);

    glsd301p_link_note_joined(&l, 0x0000u, 1000u);
    (void)glsd301p_link_note_poll_rate(&l, 60000u, 1000u);
    memset(&st, 0, sizeof(st));
    st.move = 3u;
    st.step = 4u;
    st.move_to_level = 5u;
    st.stop = 6u;
    st.dup_suppressed = 7u;
    st.last_src_addr = 0x0000u;
    st.last_src_ep = 1u;
    st.last_cmd_id = 0x05u;
    st.last_tsn = 0x99u;
    st.max_interp_gap_ms = 70000u;
    st.max_cmd_to_output_ms = 12u;
    in.reporting_init = true;
    in.report_restore_failures = 2u;
    in.brightness = 0x80u;
    glsd301p_link_diag_encode(&l, &st, &in, 4000u, out);
    assert(out[1] == (GLSD301P_LINK_DIAG_FLAG_JOINED |
                      GLSD301P_LINK_DIAG_FLAG_RX_ON_IDLE |
                      GLSD301P_LINK_DIAG_FLAG_KEEPALIVE |
                      GLSD301P_LINK_DIAG_FLAG_REPORTING |
                      GLSD301P_LINK_DIAG_FLAG_PARENT_VALID));
    /* 0x0000 (coordinator) is a valid parent. */
    assert(rd16(out + 2) == 0x0000u);
    assert(rd32(out + 12) == 60000u);
    assert(rd32(out + 16) == 3000u);
    assert(rd16(out + 42) == 2u);
    assert(rd16(out + 44) == 3u && rd16(out + 46) == 4u);
    assert(rd16(out + 48) == 5u && rd16(out + 50) == 6u);
    assert(rd16(out + 52) == 7u && rd16(out + 54) == 0x0000u);
    assert(out[56] == 1u && out[57] == 0x05u && out[58] == 0x99u);
    assert(out[59] == 0x80u);
    assert(rd16(out + 60) == 0xFFFFu && rd16(out + 62) == 12u);

    /* Loss: recovery flag, parent hidden but kept as last lost parent. */
    (void)glsd301p_link_note_parent_lost(&l, 5000u);
    glsd301p_link_note_ota(&l, true);
    glsd301p_link_diag_encode(&l, &st, &in, 6000u, out);
    assert((out[1] & GLSD301P_LINK_DIAG_FLAG_RECOVERY) != 0u);
    assert((out[1] & GLSD301P_LINK_DIAG_FLAG_OTA) != 0u);
    assert((out[1] & (GLSD301P_LINK_DIAG_FLAG_JOINED |
                      GLSD301P_LINK_DIAG_FLAG_PARENT_VALID)) == 0u);
    assert(rd16(out + 2) == 0xFFFFu && rd16(out + 6) == 0x0000u);
    assert(rd32(out + 16) == 0u && rd32(out + 28) == 1u);
}

int main(void)
{
    test_keepalive_verify_keep_faster_and_set();
    test_keepalive_retry_backoff();
    test_keepalive_suspended_busy_and_ota();
    test_keepalive_wraps();
    test_adaptive_same_parent_two_losses();
    test_adaptive_any_parent_three_losses();
    test_adaptive_window_and_stable_clear();
    test_adaptive_unavailable_never_switches();
    test_silent_parent_change_and_invalid_parent();
    test_diag_layout();
    puts("test_glsd301p_link_manager: PASS");
    return 0;
}
