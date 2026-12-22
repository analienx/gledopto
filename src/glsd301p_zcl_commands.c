#include "glsd301p_zcl_commands.h"

#include <string.h>

#include "glsd301p_output_guard.h"
#include "glsd301p_timebase.h"
#include "zcl_include.h"

uint8_t glsd301p_zcl_onoff_command(glsd301p_zcl_ctx_t *ctx,
                                  uint8_t dst_ep,
                                  uint8_t cmd_id,
                                  void *payload)
{
    bool requested;
    uint8_t frame[GLSD301P_CONTROL_FRAME_SIZE];

    if (ctx == NULL || ctx->runtime == NULL || ctx->control == NULL ||
        ctx->level == NULL || ctx->on_time == NULL ||
        ctx->off_wait_time == NULL) {
        return ZCL_STA_FAILURE;
    }
    if (dst_ep != ctx->endpoint) {
        return ZCL_STA_INVALID_FIELD;
    }

    /*
     * F9: only the two defined effect ids map to OFF; reserved ids are
     * rejected before any state change (no cancel, no emit).
     */
    if (cmd_id == ZCL_CMD_OFF_WITH_EFFECT) {
        zcl_onoff_offWithEffectCmd_t *cmd =
            (zcl_onoff_offWithEffectCmd_t *)payload;
        if (cmd == NULL ||
            (cmd->effectId != ZCL_OFF_EFFECT_DELAYED_ALL_OFF &&
             cmd->effectId != ZCL_OFF_EFFECT_DYING_LIGHT)) {
            return ZCL_STA_INVALID_FIELD;
        }
    }

    switch (cmd_id) {
    case ZCL_CMD_ONOFF_OFF:
    case ZCL_CMD_OFF_WITH_EFFECT:
        requested = false;
        break;
    case ZCL_CMD_ONOFF_ON:
    case ZCL_CMD_ON_WITH_RECALL_GLOBAL_SCENE:
        requested = true;
        break;
    case ZCL_CMD_ONOFF_TOGGLE:
        requested = !ctx->runtime->logical_output_enabled;
        break;
    default:
        return ZCL_STA_UNSUP_CLUSTER_COMMAND;
    }

    /*
     * Refusal leaves any running transition untouched. OFF already holds by
     * construction while not ready, so it still reports success.
     */
    if (!glsd301p_runtime_core_is_ready(ctx->runtime)) {
        return requested ? ZCL_STA_FAILURE : ZCL_STA_SUCCESS;
    }

    glsd301p_control_level_cancel(ctx->control);

    if (!glsd301p_control_emit(
            ctx->control,
            glsd301p_runtime_core_apply_state(ctx->runtime, requested,
                                              ctx->level->current_level,
                                              ctx->min_level, false, frame),
            frame, glsd301p_timebase_now_ms())) {
        return ZCL_STA_FAILURE;
    }

    *ctx->on_time = 0u;
    if (!requested) {
        *ctx->off_wait_time = 0u;
    }
    return ZCL_STA_SUCCESS;
}

static uint16_t glsd301p_zcl_sat_inc_u16(uint16_t value)
{
    return value == 0xFFFFu ? value : (uint16_t)(value + 1u);
}

static bool glsd301p_zcl_level_is_dup(glsd301p_level_stats_t *stats,
                                      const glsd301p_level_cmd_key_t *key,
                                      uint32_t now_ms)
{
    uint8_t i;

    for (i = 0u; i < GLSD301P_LEVEL_DEDUP_SLOTS; i++) {
        glsd301p_level_cmd_key_t *slot = &stats->dedup[i];
        if (!slot->used) {
            continue;
        }
        /* Expire now: an idle slot would match again after the ms wrap. */
        if (glsd301p_timebase_age_ms(slot->at_ms, now_ms) >
            GLSD301P_LEVEL_DEDUP_MS) {
            slot->used = 0u;
            continue;
        }
        if (slot->src_addr == key->src_addr && slot->src_ep == key->src_ep &&
            slot->cmd_id == key->cmd_id && slot->tsn == key->tsn &&
            memcmp(slot->payload, key->payload, sizeof(key->payload)) == 0) {
            return true;
        }
    }
    return false;
}

static void glsd301p_zcl_level_note(glsd301p_level_stats_t *stats,
                                    const glsd301p_zcl_src_t *src,
                                    uint8_t cmd_id)
{
    stats->last_cmd_id = cmd_id;
    if (src != NULL) {
        stats->last_src_addr = src->src_addr;
        stats->last_src_ep = src->src_ep;
        stats->last_tsn = src->tsn;
    }
}

uint8_t glsd301p_zcl_level_command(glsd301p_zcl_ctx_t *ctx,
                                  uint8_t dst_ep,
                                  uint8_t cmd_id,
                                  void *payload)
{
    return glsd301p_zcl_level_command_from(ctx, NULL, dst_ep, cmd_id, payload);
}

uint8_t glsd301p_zcl_level_command_from(glsd301p_zcl_ctx_t *ctx,
                                       const glsd301p_zcl_src_t *src,
                                       uint8_t dst_ep,
                                       uint8_t cmd_id,
                                       void *payload)
{
    glsd301p_level_stats_t *stats;
    glsd301p_level_cmd_key_t key;
    uint32_t now_ms;
    bool started;

    if (ctx == NULL || ctx->control == NULL || ctx->level == NULL) {
        return ZCL_STA_FAILURE;
    }
    if (dst_ep != ctx->endpoint) {
        return ZCL_STA_INVALID_FIELD;
    }
    stats = &ctx->control->stats;
    now_ms = glsd301p_timebase_now_ms();
    memset(&key, 0, sizeof(key));
    key.used = 1u;
    key.cmd_id = cmd_id;
    key.at_ms = now_ms;
    if (src != NULL) {
        key.src_addr = src->src_addr;
        key.src_ep = src->src_ep;
        key.tsn = src->tsn;
    }

    /*
     * Validation first: an invalid command is rejected before any state
     * change, so a running transition stays untouched.
     */
    switch (cmd_id) {
    case ZCL_CMD_LEVEL_MOVE_TO_LEVEL:
    case ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF: {
        moveToLvl_t *cmd = (moveToLvl_t *)payload;
        if (cmd == NULL || cmd->level == GLSD301P_ZCL_LEVEL_UNKNOWN) {
            return ZCL_STA_INVALID_FIELD;
        }
        key.payload[0] = cmd->level;
        key.payload[1] = (uint8_t)(cmd->transitionTime & 0xFFu);
        key.payload[2] = (uint8_t)(cmd->transitionTime >> 8);
        break;
    }
    case ZCL_CMD_LEVEL_STEP:
    case ZCL_CMD_LEVEL_STEP_WITH_ON_OFF: {
        step_t *cmd = (step_t *)payload;
        if (cmd == NULL) {
            return ZCL_STA_INVALID_FIELD;
        }
        /* F8: reserved step modes rejected before any state change. */
        if (cmd->stepMode != LEVEL_STEP_UP &&
            cmd->stepMode != LEVEL_STEP_DOWN) {
            return ZCL_STA_INVALID_FIELD;
        }
        key.payload[0] = cmd->stepMode;
        key.payload[1] = cmd->stepSize;
        key.payload[2] = (uint8_t)(cmd->transitionTime & 0xFFu);
        key.payload[3] = (uint8_t)(cmd->transitionTime >> 8);
        break;
    }
    case ZCL_CMD_LEVEL_MOVE:
    case ZCL_CMD_LEVEL_MOVE_WITH_ON_OFF: {
        move_t *cmd = (move_t *)payload;
        if (cmd == NULL) {
            return ZCL_STA_INVALID_FIELD;
        }
        /*
         * F8: reserved move modes and rate 0 are rejected before the
         * control layer can cancel the running transition.
         */
        if (cmd->moveMode != LEVEL_MOVE_UP &&
            cmd->moveMode != LEVEL_MOVE_DOWN) {
            return ZCL_STA_INVALID_FIELD;
        }
        if (cmd->rate == 0u) {
            return ZCL_STA_INVALID_FIELD;
        }
        key.payload[0] = cmd->moveMode;
        key.payload[1] = cmd->rate;
        break;
    }
    case ZCL_CMD_LEVEL_STOP:
    case ZCL_CMD_LEVEL_STOP_WITH_ON_OFF:
        /*
         * Stop is never suppressed: it advances the transition to the
         * release moment, emits that level if it changed, and freezes.
         */
        stats->stop = glsd301p_zcl_sat_inc_u16(stats->stop);
        glsd301p_zcl_level_note(stats, src, cmd_id);
        glsd301p_control_level_freeze(ctx->control);
        /* A command stopped before its first output has no latency. */
        stats->cmd_pending = false;
        return ZCL_STA_SUCCESS;
    default:
        return ZCL_STA_UNSUP_CLUSTER_COMMAND;
    }

    if (src != NULL && glsd301p_zcl_level_is_dup(stats, &key, now_ms)) {
        stats->dup_suppressed = glsd301p_zcl_sat_inc_u16(stats->dup_suppressed);
        return ZCL_STA_SUCCESS;
    }

    stats->cmd_pending = true;
    stats->cmd_ms = now_ms;
    switch (cmd_id) {
    case ZCL_CMD_LEVEL_MOVE_TO_LEVEL:
    case ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF: {
        moveToLvl_t *cmd = (moveToLvl_t *)payload;
        if (cmd_id == ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF) {
            glsd301p_control_level_wake(ctx->control, cmd->level);
        }
        started = glsd301p_control_level_start_target(
            ctx->control, cmd->level, cmd->transitionTime,
            (uint8_t)(cmd_id == ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF ? 1u : 0u));
        if (started) {
            stats->move_to_level = glsd301p_zcl_sat_inc_u16(stats->move_to_level);
        }
        break;
    }
    case ZCL_CMD_LEVEL_STEP:
    case ZCL_CMD_LEVEL_STEP_WITH_ON_OFF: {
        step_t *cmd = (step_t *)payload;
        uint16_t target;
        uint8_t clipped;
        uint8_t current;
        uint16_t moved;
        uint16_t duration;

        if (ctx->runtime == NULL ||
            !glsd301p_runtime_core_is_ready(ctx->runtime)) {
            started = false;
            break;
        }
        /* Steps start from the level reached now, not the last tick. */
        glsd301p_control_level_freeze(ctx->control);
        target = ctx->level->current_level;
        if (cmd->stepMode == LEVEL_STEP_UP) {
            target = (uint16_t)(target + cmd->stepSize);
        } else {
            target = (target > cmd->stepSize) ? (uint16_t)(target - cmd->stepSize) : ctx->min_level;
        }
        clipped = glsd301p_control_clamp_level(ctx->control, target);
        current = ctx->level->current_level;
        moved = clipped > current ? (uint16_t)(clipped - current)
                                  : (uint16_t)(current - clipped);
        duration = glsd301p_control_proportional_time(
            cmd->stepSize, moved, cmd->transitionTime);
        started = glsd301p_control_level_start_target(
            ctx->control, clipped, duration,
            (uint8_t)(cmd_id == ZCL_CMD_LEVEL_STEP_WITH_ON_OFF ? 1u : 0u));
        if (started) {
            stats->step = glsd301p_zcl_sat_inc_u16(stats->step);
        }
        break;
    }
    default: {
        move_t *cmd = (move_t *)payload;
        started = glsd301p_control_level_start_move(
            ctx->control,
            (uint8_t)(cmd->moveMode == LEVEL_MOVE_UP ? 1u : 0u), cmd->rate,
            (uint8_t)(cmd_id == ZCL_CMD_LEVEL_MOVE_WITH_ON_OFF ? 1u : 0u));
        if (started) {
            stats->move = glsd301p_zcl_sat_inc_u16(stats->move);
        }
        break;
    }
    }

    if (!started) {
        stats->cmd_pending = false;
        return ZCL_STA_FAILURE;
    }
    glsd301p_zcl_level_note(stats, src, cmd_id);
    if (src != NULL) {
        stats->dedup[stats->dedup_next] = key;
        stats->dedup_next =
            (uint8_t)((stats->dedup_next + 1u) % GLSD301P_LEVEL_DEDUP_SLOTS);
    }
    return ZCL_STA_SUCCESS;
}
