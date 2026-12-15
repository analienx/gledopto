#include "glsd301p_reporting.h"

#include <stddef.h>

/* ZCL cluster/attribute ids; this unit binds no SDK header. */
#define GLSD301P_CLUSTER_ON_OFF 0x0006u
#define GLSD301P_CLUSTER_LEVEL 0x0008u
#define GLSD301P_ATTR_ON_OFF 0x0000u
#define GLSD301P_ATTR_CURRENT_LEVEL 0x0000u
#define GLSD301P_HA_PROFILE 0x0104u

/* maxInterval 0xFFFF means "not maintained"; min above max is corrupt. */
static bool glsd301p_report_intervals_ok(uint16_t min_s, uint16_t max_s)
{
    return max_s == 0u || max_s == 0xFFFFu || min_s <= max_s;
}

const glsd301p_report_default_t
    glsd301p_report_defaults[GLSD301P_REPORT_DEFAULTS] = {
        {GLSD301P_CLUSTER_ON_OFF, GLSD301P_ATTR_ON_OFF, 0u, 600u, 0u},
        {GLSD301P_CLUSTER_LEVEL, GLSD301P_ATTR_CURRENT_LEVEL, 1u, 600u, 1u},
};

bool glsd301p_reporting_table_valid(uint8_t report_num,
                                    const glsd301p_report_entry_t *entries,
                                    uint8_t capacity,
                                    glsd301p_report_attr_ok_fn attr_ok)
{
    uint8_t i;
    uint8_t j;
    uint8_t used = 0u;

    if (entries == NULL || attr_ok == NULL || report_num > capacity) {
        return false;
    }
    for (i = 0u; i < capacity; i++) {
        const glsd301p_report_entry_t *e = &entries[i];

        if (e->used == 0u) {
            continue;
        }
        if (e->used != 1u) {
            return false;
        }
        used++;
        /* Outgoing reports carry this profile id verbatim. */
        if (e->profile != GLSD301P_HA_PROFILE ||
            !glsd301p_report_intervals_ok(e->min_s, e->max_s) ||
            !glsd301p_report_intervals_ok(e->min_dft_s, e->max_dft_s)) {
            return false;
        }
        if (!attr_ok(e->endpoint, e->cluster, e->attr, e->data_type)) {
            return false;
        }
        for (j = 0u; j < i; j++) {
            if (entries[j].used == 1u && entries[j].endpoint == e->endpoint &&
                entries[j].cluster == e->cluster &&
                entries[j].attr == e->attr) {
                return false;
            }
        }
    }
    return used == report_num;
}

bool glsd301p_reporting_should_service(bool initialised, bool joined,
                                       bool connectivity_idle)
{
    return initialised && joined && connectivity_idle;
}
