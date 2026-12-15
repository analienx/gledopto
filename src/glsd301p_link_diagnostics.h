#ifndef GLSD301P_LINK_DIAGNOSTICS_H
#define GLSD301P_LINK_DIAGNOSTICS_H

#include <stdbool.h>
#include <stdint.h>

#include "glsd301p_control.h"
#include "glsd301p_link_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Basic:0xFF12 link and dimming diagnostics (ED-010), a read-only,
 * non-reportable 64-byte little-endian octet string refreshed by the
 * owned 1 s tick. RAM only; restarts at zero on every boot. 0xFF10 and
 * 0xFF11 keep their ED-009 layouts byte for byte.
 *
 * Layout (offset, type, meaning):
 *   0  u8   version (1)
 *   1  u8   flags (bits: 0 joined, 1 RX-on-idle, 2 keepalive verified,
 *               3 alternate-parent rejoin active, 4 recovery active,
 *               5 OTA active, 6 reporting initialised, 7 parent valid)
 *   2  u16  parent short address; 0xFFFF unknown (0x0000 is valid)
 *   4  u16  previous parent
 *   6  u16  last lost parent
 *   8  u32  uptime ms, modulo uint32
 *  12  u32  ms since the parent last acknowledged a keepalive poll;
 *           0xFFFFFFFF none since boot
 *  16  u32  current parent age ms (0 while not joined)
 *  20  u32  last recovery duration ms
 *  24  u32  longest recovery duration ms
 *  28  u32  loss episodes
 *  32  u32  parent changes
 *  36  u32  same-parent rejoins
 *  40  u16  keepalive poll failures (refused, not acknowledged, or no
 *           confirm within 10 s)
 *  42  u16  reporting-table restore failures
 *  44  u16  accepted Move commands
 *  46  u16  accepted Step commands
 *  48  u16  accepted MoveToLevel commands
 *  50  u16  Stop commands
 *  52  u16  suppressed duplicate Level commands
 *  54  u16  last Level command source NWK address (0xFFFF none)
 *  56  u8   last Level command source endpoint
 *  57  u8   last Level command id
 *  58  u8   last Level command ZCL sequence number
 *  59  u8   current brightness (CurrentLevel)
 *  60  u16  longest interpolation tick gap ms, saturated
 *  62  u16  longest command-to-output delay ms, saturated
 */

#define GLSD301P_LINK_DIAG_ATTR_ID 0xFF12u
#define GLSD301P_LINK_DIAG_VERSION 1u
#define GLSD301P_LINK_DIAG_SIZE 64u

#define GLSD301P_LINK_DIAG_FLAG_JOINED (1u << 0)
#define GLSD301P_LINK_DIAG_FLAG_RX_ON_IDLE (1u << 1)
#define GLSD301P_LINK_DIAG_FLAG_KEEPALIVE (1u << 2)
#define GLSD301P_LINK_DIAG_FLAG_ALT_PARENT (1u << 3)
#define GLSD301P_LINK_DIAG_FLAG_RECOVERY (1u << 4)
#define GLSD301P_LINK_DIAG_FLAG_OTA (1u << 5)
#define GLSD301P_LINK_DIAG_FLAG_REPORTING (1u << 6)
#define GLSD301P_LINK_DIAG_FLAG_PARENT_VALID (1u << 7)

typedef struct {
    bool rx_on_idle;
    bool reporting_init;
    uint32_t uptime_ms;
    uint16_t report_restore_failures;
    uint8_t brightness;
} glsd301p_link_diag_inputs_t;

/*
 * Encode one snapshot. NULL link/stats/inputs encode as an empty state
 * (unknown addresses, zero counters); a NULL out is a no-op.
 */
void glsd301p_link_diag_encode(const glsd301p_link_t *link,
                               const glsd301p_level_stats_t *stats,
                               const glsd301p_link_diag_inputs_t *in,
                               uint32_t now_ms,
                               uint8_t out[GLSD301P_LINK_DIAG_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* GLSD301P_LINK_DIAGNOSTICS_H */
