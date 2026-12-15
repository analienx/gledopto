#include "glsd301p_link_diagnostics.h"

#include <stddef.h>
#include <string.h>

#include "glsd301p_timebase.h"

static void glsd301p_diag_put_u16(uint8_t out[], uint16_t value)
{
    out[0] = (uint8_t)(value & 0xFFu);
    out[1] = (uint8_t)(value >> 8);
}

static void glsd301p_diag_put_u32(uint8_t out[], uint32_t value)
{
    out[0] = (uint8_t)(value & 0xFFu);
    out[1] = (uint8_t)((value >> 8) & 0xFFu);
    out[2] = (uint8_t)((value >> 16) & 0xFFu);
    out[3] = (uint8_t)(value >> 24);
}

static uint16_t glsd301p_diag_sat_u16(uint32_t value)
{
    return value > 0xFFFFu ? 0xFFFFu : (uint16_t)value;
}

void glsd301p_link_diag_encode(const glsd301p_link_t *link,
                               const glsd301p_level_stats_t *stats,
                               const glsd301p_link_diag_inputs_t *in,
                               uint32_t now_ms,
                               uint8_t out[GLSD301P_LINK_DIAG_SIZE])
{
    uint8_t flags = 0u;
    bool parent_valid;

    if (out == NULL) {
        return;
    }
    memset(out, 0, GLSD301P_LINK_DIAG_SIZE);
    out[0] = GLSD301P_LINK_DIAG_VERSION;

    if (in != NULL) {
        if (in->rx_on_idle) {
            flags |= GLSD301P_LINK_DIAG_FLAG_RX_ON_IDLE;
        }
        if (in->reporting_init) {
            flags |= GLSD301P_LINK_DIAG_FLAG_REPORTING;
        }
        glsd301p_diag_put_u32(out + 8u, in->uptime_ms);
        glsd301p_diag_put_u16(out + 42u, in->report_restore_failures);
        out[59] = in->brightness;
    }

    glsd301p_diag_put_u16(out + 2u, GLSD301P_LINK_ADDR_UNKNOWN);
    glsd301p_diag_put_u16(out + 4u, GLSD301P_LINK_ADDR_UNKNOWN);
    glsd301p_diag_put_u16(out + 6u, GLSD301P_LINK_ADDR_UNKNOWN);
    glsd301p_diag_put_u16(out + 54u, GLSD301P_LINK_ADDR_UNKNOWN);

    if (link != NULL) {
        parent_valid = link->joined &&
                       glsd301p_link_addr_valid(link->parent_short);
        if (link->joined) {
            flags |= GLSD301P_LINK_DIAG_FLAG_JOINED;
            glsd301p_diag_put_u32(out + 16u,
                                  glsd301p_timebase_age_ms(
                                      link->parent_since_ms, now_ms));
        }
        if (link->keepalive_verified) {
            flags |= GLSD301P_LINK_DIAG_FLAG_KEEPALIVE;
        }
        if (link->adaptive_rejoin) {
            flags |= GLSD301P_LINK_DIAG_FLAG_ALT_PARENT;
        }
        if (link->recovery_active) {
            flags |= GLSD301P_LINK_DIAG_FLAG_RECOVERY;
        }
        if (link->ota_active) {
            flags |= GLSD301P_LINK_DIAG_FLAG_OTA;
        }
        if (parent_valid) {
            flags |= GLSD301P_LINK_DIAG_FLAG_PARENT_VALID;
            glsd301p_diag_put_u16(out + 2u, link->parent_short);
        }
        glsd301p_diag_put_u16(out + 4u, link->previous_parent_short);
        glsd301p_diag_put_u16(out + 6u, link->last_lost_parent);
        glsd301p_diag_put_u32(out + 12u,
                              glsd301p_link_ack_age_ms(link, now_ms));
        glsd301p_diag_put_u32(out + 20u, link->last_recovery_ms);
        glsd301p_diag_put_u32(out + 24u, link->max_recovery_ms);
        glsd301p_diag_put_u32(out + 28u, link->loss_episodes);
        glsd301p_diag_put_u32(out + 32u, link->parent_changes);
        glsd301p_diag_put_u32(out + 36u, link->same_parent_rejoins);
        glsd301p_diag_put_u16(out + 40u, link->poll_failures);
    }

    if (stats != NULL) {
        glsd301p_diag_put_u16(out + 44u, stats->move);
        glsd301p_diag_put_u16(out + 46u, stats->step);
        glsd301p_diag_put_u16(out + 48u, stats->move_to_level);
        glsd301p_diag_put_u16(out + 50u, stats->stop);
        glsd301p_diag_put_u16(out + 52u, stats->dup_suppressed);
        glsd301p_diag_put_u16(out + 54u, stats->last_src_addr);
        out[56] = stats->last_src_ep;
        out[57] = stats->last_cmd_id;
        out[58] = stats->last_tsn;
        glsd301p_diag_put_u16(out + 60u,
                              glsd301p_diag_sat_u16(stats->max_interp_gap_ms));
        glsd301p_diag_put_u16(
            out + 62u, glsd301p_diag_sat_u16(stats->max_cmd_to_output_ms));
    }
    out[1] = flags;
}
