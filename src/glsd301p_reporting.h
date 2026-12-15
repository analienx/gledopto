#ifndef GLSD301P_REPORTING_H
#define GLSD301P_REPORTING_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ED-010 attribute reporting policy, SDK-independent. The target restores
 * the SDK reporting table (ZCL_REPORTING_TABLE_NUM = 8 entries), installs
 * these defaults only where no entry exists (a coordinator's Configure
 * Reporting always wins), and services the SDK report_handler from the
 * owned 1 s tick while joined and idle, never per Level tick.
 *
 * Restore hardening (SDK patch P8 in zcl_nv.c) validates a table read
 * from flash before the reporting engine may touch it: read success,
 * reportNum within capacity and equal to the used entries (gaps from
 * removed entries are allowed), Home Automation profile, sane current and
 * default intervals, no duplicate (endpoint, cluster, attribute), and
 * every attribute must exist, be reportable and match its data type.
 * Anything else starts a clean RAM table and counts a restore failure;
 * nothing is written back. An accepted table restarts its countdowns from
 * the configured intervals and re-arms change detection on every slot.
 */

#define GLSD301P_REPORT_DEFAULTS 2u

typedef struct {
    uint16_t cluster;
    uint16_t attr;
    uint16_t min_s;
    uint16_t max_s;
    uint8_t change;
} glsd301p_report_default_t;

/* OnOff: 0 s / 600 s / any change. CurrentLevel: 1 s / 600 s / 1 step. */
extern const glsd301p_report_default_t
    glsd301p_report_defaults[GLSD301P_REPORT_DEFAULTS];

/* Minimal view of one restored SDK reportCfgInfo_t entry. */
typedef struct {
    uint8_t used;
    uint8_t endpoint;
    uint16_t profile;
    uint16_t cluster;
    uint16_t attr;
    uint8_t data_type;
    uint16_t min_s;
    uint16_t max_s;
    uint16_t min_dft_s;
    uint16_t max_dft_s;
} glsd301p_report_entry_t;

/* True when (endpoint, cluster, attr) exists, is reportable and has data_type. */
typedef bool (*glsd301p_report_attr_ok_fn)(uint8_t endpoint, uint16_t cluster,
                                           uint16_t attr, uint8_t data_type);

bool glsd301p_reporting_table_valid(uint8_t report_num,
                                    const glsd301p_report_entry_t *entries,
                                    uint8_t capacity,
                                    glsd301p_report_attr_ok_fn attr_ok);

/* Report handler gate: reporting initialised, joined, no recovery running. */
bool glsd301p_reporting_should_service(bool initialised, bool joined,
                                       bool connectivity_idle);

#ifdef __cplusplus
}
#endif

#endif /* GLSD301P_REPORTING_H */
