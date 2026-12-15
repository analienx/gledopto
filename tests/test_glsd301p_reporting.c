#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "glsd301p_reporting.h"

#define CAP 8u

/* Endpoint 11 data model: OnOff (BOOLEAN) and CurrentLevel (UINT8) are
 * reportable; Basic:0xFF12 exists but is read-only. */
static bool attr_ok(uint8_t ep, uint16_t cluster, uint16_t attr, uint8_t type)
{
    if (ep != 11u) {
        return false;
    }
    if (cluster == 0x0006u && attr == 0x0000u) {
        return type == 0x10u;
    }
    if (cluster == 0x0008u && attr == 0x0000u) {
        return type == 0x20u;
    }
    return false;
}

static void put(glsd301p_report_entry_t *e, uint16_t cluster, uint8_t type,
                uint16_t min_s, uint16_t max_s)
{
    e->used = 1u;
    e->endpoint = 11u;
    e->cluster = cluster;
    e->attr = 0u;
    e->data_type = type;
    e->profile = 0x0104u;
    e->min_s = min_s;
    e->max_s = max_s;
    e->min_dft_s = min_s;
    e->max_dft_s = max_s;
}

int main(void)
{
    glsd301p_report_entry_t t[CAP];

    /* Defaults are exactly the ED-010 policy. */
    assert(glsd301p_report_defaults[0].cluster == 0x0006u);
    assert(glsd301p_report_defaults[0].min_s == 0u);
    assert(glsd301p_report_defaults[0].max_s == 600u);
    assert(glsd301p_report_defaults[1].cluster == 0x0008u);
    assert(glsd301p_report_defaults[1].min_s == 1u);
    assert(glsd301p_report_defaults[1].max_s == 600u);
    assert(glsd301p_report_defaults[1].change == 1u);

    /* Empty table. */
    memset(t, 0, sizeof(t));
    assert(glsd301p_reporting_table_valid(0u, t, CAP, attr_ok));
    assert(!glsd301p_reporting_table_valid(1u, t, CAP, attr_ok));

    /* ED-009 style table written by a coordinator's Configure Reporting. */
    put(&t[0], 0x0006u, 0x10u, 0u, 3600u);
    put(&t[1], 0x0008u, 0x20u, 1u, 3600u);
    assert(glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    /* reportNum beyond capacity (the pristine SDK overflow). */
    assert(!glsd301p_reporting_table_valid(200u, t, CAP, attr_ok));
    assert(!glsd301p_reporting_table_valid(9u, t, CAP, attr_ok));
    /* reportNum not matching the used entries. */
    assert(!glsd301p_reporting_table_valid(3u, t, CAP, attr_ok));
    /* Erased flash (0xFF) is not a used flag. */
    t[2].used = 0xFFu;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    t[2].used = 0u;
    /* Disabled entry (maxInterval 0xFFFF) stays valid. */
    t[1].max_s = 0xFFFFu;
    t[1].min_s = 30u;
    assert(glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    /* min above max is corrupt. */
    t[1].max_s = 10u;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    t[1].max_s = 600u;
    /* Foreign profile: reports would carry it verbatim. */
    t[1].profile = 0xC05Eu;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    t[1].profile = 0x0104u;
    /* Corrupt default intervals (used by "back to default"). */
    t[1].min_dft_s = 900u;
    t[1].max_dft_s = 600u;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    t[1].min_dft_s = 1u;
    /* A gap left by a removed entry is a valid table. */
    t[5] = t[1];
    t[1].used = 0u;
    assert(glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    t[1] = t[5];
    memset(&t[5], 0, sizeof(t[5]));
    assert(glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    /* Duplicate (endpoint, cluster, attribute). */
    put(&t[2], 0x0006u, 0x10u, 0u, 600u);
    assert(!glsd301p_reporting_table_valid(3u, t, CAP, attr_ok));
    /* Wrong data type, unknown endpoint, diagnostic attribute. */
    put(&t[2], 0x0008u, 0x21u, 1u, 600u);
    t[1].used = 0u;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    put(&t[2], 0x0008u, 0x20u, 1u, 600u);
    t[2].endpoint = 1u;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    put(&t[2], 0x0000u, 0x41u, 0u, 600u);
    t[2].attr = 0xFF12u;
    assert(!glsd301p_reporting_table_valid(2u, t, CAP, attr_ok));
    /* Null inputs. */
    assert(!glsd301p_reporting_table_valid(0u, NULL, CAP, attr_ok));
    assert(!glsd301p_reporting_table_valid(0u, t, CAP, NULL));

    /* Service gate. */
    assert(glsd301p_reporting_should_service(true, true, true));
    assert(!glsd301p_reporting_should_service(false, true, true));
    assert(!glsd301p_reporting_should_service(true, false, true));
    assert(!glsd301p_reporting_should_service(true, true, false));

    puts("test_glsd301p_reporting: PASS");
    return 0;
}
