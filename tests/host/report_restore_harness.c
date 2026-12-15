/*
 * Hosted harness for the reporting-table restore path (SDK patch P8).
 * tools/test_glsd301p_report_restore.py fills the two markers with the real
 * pinned SDK types and the real function bodies: zcl_reportingTab_restore()
 * (pristine or P8-patched zcl_nv.c), zcl_reportingTabInit() and the target's
 * glsd301p_report_restore_accept() hook. Only the NV read and the attribute
 * lookup are fakes.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "glsd301p_reporting.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define TRUE 1
#define FALSE 0
#define _attribute_packed_
#define _CODE_ZCL_
#define NV_ENABLE 1
#define NV_MODULE_ZCL 6
#define NV_ITEM_ZCL_REPORT 0x40

/* TARGET_DEFINES */

zcl_reportingTab_t reportingTab;
static u16 g_report_restore_failures;

/* Fake flash: one stored image of the table and a read status. */
static zcl_reportingTab_t g_nv_image;
static nv_sts_t g_nv_status;
static unsigned g_nv_reads;

static nv_sts_t nv_flashReadNew(u8 single, u8 module, u8 item, u16 len, u8 *buf)
{
    assert(single == 1u && module == NV_MODULE_ZCL && item == NV_ITEM_ZCL_REPORT);
    assert(len == sizeof(zcl_reportingTab_t));
    g_nv_reads++;
    if (g_nv_status == NV_SUCC) {
        memcpy(buf, &g_nv_image, len);
    }
    return g_nv_status;
}

/* Endpoint 11 data model as registered by the target. */
static u8 g_onoff, g_level, g_diag[65];
static zclAttrInfo_t g_attrs[] = {
    {0x0000u, 0x10u, ACCESS_CONTROL_READ | ACCESS_CONTROL_REPORTABLE, &g_onoff},
    {0x0000u, 0x20u, ACCESS_CONTROL_READ | ACCESS_CONTROL_REPORTABLE, &g_level},
    {0xFF12u, 0x41u, ACCESS_CONTROL_READ, g_diag},
};

static zclAttrInfo_t *zcl_findAttribute(u8 endpoint, u16 clusterId, u16 attrId)
{
    if (endpoint != 11u) {
        return NULL;
    }
    if (clusterId == 0x0006u && attrId == 0x0000u) {
        return &g_attrs[0];
    }
    if (clusterId == 0x0008u && attrId == 0x0000u) {
        return &g_attrs[1];
    }
    if (clusterId == 0x0000u && attrId == 0xFF12u) {
        return &g_attrs[2];
    }
    return NULL;
}

u8 glsd301p_report_restore_accept(u8 readStatus);

/* TARGET_BODIES */

static void entry(reportCfgInfo_t *e, u16 cluster, u16 attr, u8 type,
                  u16 min_s, u16 max_s)
{
    memset(e, 0, sizeof(*e));
    e->profileID = 0x0104u;
    e->clusterID = cluster;
    e->attrID = attr;
    e->minIntDft = min_s;
    e->maxIntDft = max_s;
    e->minInterval = min_s;
    e->maxInterval = max_s;
    e->endPoint = 11u;
    e->dataType = type;
    memset(e->prevData, 0x5A, sizeof(e->prevData));
    e->used = 1u;
}

/* ED-009 shaped table: OnOff and CurrentLevel configured by a coordinator. */
static void ed009_table(void)
{
    memset(&g_nv_image, 0, sizeof(g_nv_image));
    entry(&g_nv_image.reportCfgInfo[0], 0x0006u, 0x0000u, 0x10u, 0u, 3600u);
    entry(&g_nv_image.reportCfgInfo[1], 0x0008u, 0x0000u, 0x20u, 1u, 3600u);
    g_nv_image.reportNum = 2u;
}

static bool table_clear(void)
{
    static const zcl_reportingTab_t zero;
    return memcmp(&reportingTab, &zero, sizeof(zero)) == 0;
}

static void boot(nv_sts_t status)
{
    memset(&reportingTab, 0xA5, sizeof(reportingTab));
    g_nv_status = status;
    zcl_reportingTabInit();
}

static int run_overflow(void)
{
    /* Corrupt/foreign item: reportNum far beyond the 8-entry table. */
    ed009_table();
    g_nv_image.reportNum = 200u;
    boot(NV_SUCC);
    printf("REPORT_RESTORE_OVERFLOW_SURVIVED failures=%u\n",
           (unsigned)g_report_restore_failures);
    return (reportingTab.reportNum == 0u && table_clear()) ? 0 : 3;
}

static int run_all(void)
{
    unsigned i;

    /* First boot: no item. Clean table, not a fault. */
    boot(NV_ITEM_NOT_FOUND);
    assert(table_clear() && g_report_restore_failures == 0u);

    /* Failed read. */
    boot(NV_CHECK_SUM_ERROR);
    assert(table_clear() && g_report_restore_failures == 1u);

    /* Overflow attempt is rejected before the SDK loop runs. */
    assert(run_overflow() == 0 && g_report_restore_failures == 2u);

    /* ED-009 table survives the upgrade: kept, prevData re-armed. */
    ed009_table();
    boot(NV_SUCC);
    assert(g_report_restore_failures == 2u);
    assert(reportingTab.reportNum == 2u);
    assert(reportingTab.reportCfgInfo[0].used == 1u &&
           reportingTab.reportCfgInfo[0].maxInterval == 3600u);
    assert(reportingTab.reportCfgInfo[1].clusterID == 0x0008u);
    for (i = 0u; i < sizeof(reportingTab.reportCfgInfo[0].prevData); i++) {
        assert(reportingTab.reportCfgInfo[0].prevData[i] == 0xFFu);
        assert(reportingTab.reportCfgInfo[1].prevData[i] == 0xFFu);
    }

    /* Duplicate entry. */
    ed009_table();
    entry(&g_nv_image.reportCfgInfo[2], 0x0006u, 0x0000u, 0x10u, 0u, 600u);
    g_nv_image.reportNum = 3u;
    boot(NV_SUCC);
    assert(table_clear() && g_report_restore_failures == 3u);

    /* Diagnostic attribute is never reportable. */
    ed009_table();
    entry(&g_nv_image.reportCfgInfo[2], 0x0000u, 0xFF12u, 0x41u, 1u, 60u);
    g_nv_image.reportNum = 3u;
    boot(NV_SUCC);
    assert(table_clear() && g_report_restore_failures == 4u);

    /* Data type that does not match the attribute. */
    ed009_table();
    g_nv_image.reportCfgInfo[1].dataType = 0x21u;
    boot(NV_SUCC);
    assert(table_clear() && g_report_restore_failures == 5u);

    /* Foreign profile id. */
    ed009_table();
    g_nv_image.reportCfgInfo[1].profileID = 0xC05Eu;
    boot(NV_SUCC);
    assert(table_clear() && g_report_restore_failures == 6u);

    /* Gap from a removed entry: the slot behind it is re-armed too, and
     * stale saved countdowns restart from the configured intervals. */
    ed009_table();
    g_nv_image.reportCfgInfo[3] = g_nv_image.reportCfgInfo[1];
    memset(&g_nv_image.reportCfgInfo[1], 0, sizeof(reportCfgInfo_t));
    g_nv_image.reportCfgInfo[0].minIntCnt = 0u;
    g_nv_image.reportCfgInfo[0].maxIntCnt = 0u;
    g_nv_image.reportCfgInfo[3].minIntCnt = 0xFFFFu;
    boot(NV_SUCC);
    assert(g_report_restore_failures == 6u && reportingTab.reportNum == 2u);
    assert(reportingTab.reportCfgInfo[3].used == 1u);
    for (i = 0u; i < sizeof(reportingTab.reportCfgInfo[3].prevData); i++) {
        assert(reportingTab.reportCfgInfo[3].prevData[i] == 0xFFu);
    }
    assert(reportingTab.reportCfgInfo[0].minIntCnt == 0xFFFFu &&
           reportingTab.reportCfgInfo[0].maxIntCnt == 3600u);
    assert(reportingTab.reportCfgInfo[3].minIntCnt == 1u &&
           reportingTab.reportCfgInfo[3].maxIntCnt == 3600u);

    /* Erased-flash pattern. */
    memset(&g_nv_image, 0xFF, sizeof(g_nv_image));
    boot(NV_SUCC);
    assert(table_clear() && g_report_restore_failures == 7u);

    printf("REPORT_RESTORE_P8=PASS reads=%u failures=%u\n", g_nv_reads,
           (unsigned)g_report_restore_failures);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "overflow") == 0) {
        return run_overflow();
    }
    return run_all();
}
