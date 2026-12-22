#include "glsd301p_control.h"

#include <stddef.h>
#include <string.h>

#include "glsd301p_hw_io.h"
#include "glsd301p_timebase.h"
#include "glsd301p_timer_events.h"

#define GLSD301P_ZCL_ONOFF_ON 0x01u
#define GLSD301P_ZCL_ONOFF_OFF 0x00u

static bool glsd301p_control_ready(const glsd301p_control_ctx_t *ctx)
{
    return ctx != NULL && ctx->runtime != NULL &&
           glsd301p_runtime_core_is_ready(ctx->runtime);
}

static void glsd301p_control_sync_from_runtime(glsd301p_control_ctx_t *ctx)
{
    if (ctx == NULL || ctx->runtime == NULL) {
        return;
    }
    if (ctx->onoff_mirror != NULL) {
        *ctx->onoff_mirror = ctx->runtime->logical_output_enabled
                                 ? GLSD301P_ZCL_ONOFF_ON
                                 : GLSD301P_ZCL_ONOFF_OFF;
    }
    if (ctx->level != NULL) {
        ctx->level->current_level = ctx->runtime->current_level;
    }
}

void glsd301p_control_init(glsd301p_control_ctx_t *ctx,
                           glsd301p_runtime_core_t *runtime,
                           glsd301p_uart_transport_t *transport,
                           glsd301p_uart_service_t *uart,
                           glsd301p_level_state_t *level,
                           uint8_t *onoff_mirror,
                           uint8_t min_level,
                           uint8_t max_level,
                           uint8_t boot_level,
                           uint8_t boot_min)
{
    if (ctx == NULL) {
        return;
    }

    ctx->runtime = runtime;
    ctx->transport = transport;
    ctx->uart = uart;
    ctx->level = level;
    ctx->onoff_mirror = onoff_mirror;
    ctx->min_level = min_level;
    ctx->max_level = max_level;
    ctx->boot_level = boot_level;
    ctx->boot_min = boot_min;
    ctx->boot_on = false;
    ctx->io_serviced_once = false;
    ctx->io_last_ms = 0u;
    ctx->io_max_gap_ms = 0u;
    glsd301p_identify_init(&ctx->identify);
    ctx->identify_store = NULL;
    ctx->identify_ep = 0u;
    ctx->reset_press_count = 0u;
    ctx->reset_last_press_ms = 0u;
    ctx->network_reset_requested = false;
    memset(&ctx->stats, 0, sizeof(ctx->stats));
    ctx->stats.last_src_addr = 0xFFFFu;

    if (level != NULL) {
        level->mode = GLSD301P_LEVEL_IDLE;
        level->target = boot_level;
        level->rate = 0u;
        level->rate_accum_milli = 0u;
        level->direction_up = 0u;
        level->target_dir = 0;
        level->with_onoff = 0u;
        level->current_level = boot_level;
        level->remaining_time = 0u;
        level->trans_origin = boot_level;
        level->trans_start_ms = 0u;
        level->trans_dur_ms = 0u;
        level->move_last_ms = 0u;
    }
    if (onoff_mirror != NULL) {
        *onoff_mirror = GLSD301P_ZCL_ONOFF_OFF;
    }
}

bool glsd301p_control_boot_off(glsd301p_control_ctx_t *ctx, uint32_t now_ms)
{
    uint8_t frame[GLSD301P_CONTROL_FRAME_SIZE];

    if (ctx == NULL || ctx->runtime == NULL || ctx->uart == NULL) {
        return false;
    }
    if (glsd301p_runtime_core_boot_off(ctx->runtime, frame) !=
        GLSD301P_RUNTIME_FRAME_READY) {
        return false;
    }
    /* Single bounded attempt: no spin, no allocation, no busy-gate (the TX
     * DONE flag state right after UART init is not a reliable idle signal). */
    if (!glsd301p_hw_uart_send_frame(frame)) {
        return false;
    }

    glsd301p_uart_service_note_boot_sent(ctx->uart, now_ms);
    return true;
}

void glsd301p_control_boot_failed(glsd301p_control_ctx_t *ctx, uint32_t now_ms)
{
    uint8_t off[GLSD301P_CONTROL_FRAME_SIZE];

    if (ctx == NULL || ctx->runtime == NULL || ctx->transport == NULL) {
        return;
    }

    (void)glsd301p_runtime_core_latch_fault(ctx->runtime, off);
    (void)glsd301p_uart_transport_offer(ctx->transport, off, now_ms);
    glsd301p_control_sync_from_runtime(ctx);
}

bool glsd301p_control_emit(glsd301p_control_ctx_t *ctx,
                           glsd301p_runtime_result_t result,
                           uint8_t frame[GLSD301P_CONTROL_FRAME_SIZE],
                           uint32_t now_ms)
{
    uint8_t off[GLSD301P_CONTROL_FRAME_SIZE];

    if (ctx == NULL || ctx->runtime == NULL || ctx->transport == NULL) {
        return false;
    }
    if (result == GLSD301P_RUNTIME_NO_FRAME) {
        return true;
    }
    if (result == GLSD301P_RUNTIME_INVALID_ARGUMENT || frame == NULL) {
        return false;
    }

    /*
     * Not-ready output refuses without latching: logical OFF already holds
     * by construction, so there is nothing to force and no fault to record.
     * In particular a command arriving between Zigbee init and boot-OFF
     * completion must not permanently wedge the runtime.
     */
    if (!glsd301p_runtime_core_is_ready(ctx->runtime)) {
        return false;
    }

    if (result == GLSD301P_RUNTIME_FORCED_OFF) {
        /* An impossible internal state while ready fails closed. */
        (void)glsd301p_runtime_core_latch_fault(ctx->runtime, off);
        (void)glsd301p_uart_transport_offer(ctx->transport, off, now_ms);
        glsd301p_control_sync_from_runtime(ctx);
        return false;
    }

    if (!glsd301p_uart_transport_offer(ctx->transport, frame, now_ms)) {
        (void)glsd301p_runtime_core_latch_fault(ctx->runtime, off);
        (void)glsd301p_uart_transport_offer(ctx->transport, off, now_ms);
        glsd301p_control_sync_from_runtime(ctx);
        return false;
    }

    glsd301p_control_sync_from_runtime(ctx);
    return true;
}

uint16_t glsd301p_control_proportional_time(uint16_t requested_span,
                                            uint16_t moved_span,
                                            uint16_t duration)
{
    uint32_t scaled;

    if (duration == 0u || duration == 0xFFFFu) {
        return duration;
    }
    if (requested_span == 0u || moved_span == 0u ||
        moved_span >= requested_span) {
        return duration;
    }
    /* Ceil keeps a clipped move at or under the requested rate. */
    scaled = (uint32_t)duration * (uint32_t)moved_span +
             (uint32_t)(requested_span - 1u);
    return (uint16_t)(scaled / (uint32_t)requested_span);
}

uint8_t glsd301p_control_clamp_level(const glsd301p_control_ctx_t *ctx,
                                     uint16_t level)
{
    uint8_t min_level;
    uint8_t max_level;

    if (ctx == NULL) {
        return (uint8_t)(level > 0xFEu ? 0xFEu : level);
    }
    min_level = ctx->min_level;
    max_level = ctx->max_level;
    if (level < min_level) {
        return min_level;
    }
    if (level > max_level) {
        return max_level;
    }
    return (uint8_t)level;
}

void glsd301p_control_level_cancel(glsd301p_control_ctx_t *ctx)
{
    if (ctx == NULL || ctx->level == NULL) {
        return;
    }

    ctx->level->mode = GLSD301P_LEVEL_IDLE;
    ctx->level->rate_accum_milli = 0u;
    ctx->level->target_dir = 0;
    ctx->level->remaining_time = 0u;
    ctx->level->trans_dur_ms = 0u;
    ctx->level->move_last_ms = 0u;
    ctx->stats.tick_valid = false;
    glsd301p_timer_level_stop();
}

void glsd301p_control_identify_bind_store(glsd301p_control_ctx_t *ctx,
                                          uint16_t *store, uint8_t endpoint)
{
    if (ctx == NULL) {
        return;
    }
    ctx->identify_store = store;
    ctx->identify_ep = endpoint;
    glsd301p_identify_write_observer_bind(&ctx->identify, store, endpoint);
}

static uint8_t glsd301p_control_apply_level(glsd301p_control_ctx_t *ctx,
                                            uint8_t level,
                                            uint8_t with_onoff,
                                            int8_t direction,
                                            uint32_t now_ms,
                                            bool skip_same)
{
    uint8_t frame[GLSD301P_CONTROL_FRAME_SIZE];
    bool output;
    uint8_t ok;

    if (ctx == NULL || ctx->runtime == NULL) {
        return 0u;
    }
    output = ctx->runtime->logical_output_enabled;

    /*
     * 0xFF is Zigbee's reserved/unknown Level value. Never normalize it
     * into an energizing value; an impossible internal state fails closed.
     */
    if (level == GLSD301P_ZCL_LEVEL_UNKNOWN) {
        (void)glsd301p_runtime_core_latch_fault(ctx->runtime, frame);
        if (ctx->transport != NULL) {
            (void)glsd301p_uart_transport_offer(ctx->transport, frame, now_ms);
        }
        glsd301p_control_sync_from_runtime(ctx);
        return 0u;
    }

    level = glsd301p_control_clamp_level(ctx, level);
    /*
     * R9: With On/Off follows the retained command direction only.
     * +1 (real increase) applies ON at onset; -1 preserves output
     * until the sample reaches minimum, then OFF; 0 (equality)
     * preserves unconditionally and never invents an increase. The
     * sample value alone must not energize: above-minimum samples of
     * a decrease from OFF stay OFF.
     */
    if (with_onoff) {
        if (direction > 0) {
            output = true;
        } else if (direction < 0) {
            if (level <= ctx->min_level) {
                output = false;
            }
        }
    }

    /* Interpolation samples that change nothing send no UART frame. */
    if (skip_same && output == ctx->runtime->logical_output_enabled &&
        level == ctx->runtime->current_level) {
        ok = 1u;
    } else {
        ok = glsd301p_control_emit(
                 ctx,
                 glsd301p_runtime_core_apply_state(ctx->runtime, output, level,
                                                   ctx->min_level, false,
                                                   frame),
                 frame, now_ms)
                 ? 1u
                 : 0u;
    }
    /* Command-to-output: admission until the first applied sample. */
    if (ok != 0u && ctx->stats.cmd_pending) {
        uint32_t delay = glsd301p_timebase_age_ms(ctx->stats.cmd_ms, now_ms);
        ctx->stats.cmd_pending = false;
        if (delay > ctx->stats.max_cmd_to_output_ms) {
            ctx->stats.max_cmd_to_output_ms = delay;
        }
    }
    return ok;
}

bool glsd301p_control_level_start_target(glsd301p_control_ctx_t *ctx,
                                         uint8_t target,
                                         uint16_t transition_time,
                                         uint8_t with_onoff)
{
    if (ctx == NULL || ctx->level == NULL) {
        return false;
    }
    /* Refusal leaves any running transition untouched. */
    if (!glsd301p_control_ready(ctx)) {
        return false;
    }

    glsd301p_control_level_freeze(ctx);
    if (!glsd301p_control_ready(ctx)) {
        return false;
    }
    {
        /*
         * R20: below-min requests still clip here, but an accepted Move
         * to Level keeps its requested finite duration. Proportional
         * timing belongs to clipped Steps only (applied at Step
         * dispatch in zcl_commands.c, not here).
         */
        uint8_t current = ctx->level->current_level;

        target = glsd301p_control_clamp_level(ctx, target);
        /* R9: retained actual direction; equality is 0, never up. */
        ctx->level->target_dir = (target > current) ? 1
                                 : ((target < current) ? -1 : 0);
    }

    /*
     * Duration policy: 0 means immediate; reserved 0xFFFF ("as fast as
     * possible") is also immediate; an already-reached target applies
     * once for its with_onoff side effects. Anything else interpolates.
     */
    if (transition_time == 0u || transition_time == 0xFFFFu ||
        target == ctx->level->current_level) {
        return glsd301p_control_apply_level(
                   ctx, target, with_onoff, ctx->level->target_dir,
                   glsd301p_timebase_now_ms(), false) != 0u;
    }

    ctx->level->mode = GLSD301P_LEVEL_TARGET;
    ctx->level->target = target;
    ctx->level->with_onoff = with_onoff;
    ctx->level->remaining_time = transition_time;
    ctx->level->trans_origin = ctx->level->current_level;
    ctx->level->trans_start_ms = glsd301p_timebase_now_ms();
    ctx->level->trans_dur_ms = (uint32_t)transition_time * 100u;
    if (with_onoff && (ctx->level->target_dir > 0) &&
        !ctx->runtime->logical_output_enabled) {
        /*
         * R21: a real accepted increase takes effect at admission,
         * before dispatch returns — not at the first Level timer
         * callback. Best-effort through the guarded path, mirroring
         * MOVE onset; equality/downward/plain commands never onset.
         */
        (void)glsd301p_control_apply_level(ctx, ctx->level->current_level,
                                           1u, 1,
                                           glsd301p_timebase_now_ms(), false);
    }
    ctx->stats.tick_valid = true;
    ctx->stats.last_tick_ms = ctx->level->trans_start_ms;
    if (!glsd301p_timer_level_start(glsd301p_control_level_cb, ctx)) {
        glsd301p_control_level_cancel(ctx);
        return false;
    }
    return true;
}

bool glsd301p_control_level_start_move(glsd301p_control_ctx_t *ctx,
                                       uint8_t direction_up,
                                       uint8_t rate,
                                       uint8_t with_onoff)
{
    if (ctx == NULL || ctx->level == NULL) {
        return false;
    }
    if (!glsd301p_control_ready(ctx)) {
        return false;
    }

    glsd301p_control_level_freeze(ctx);
    if (!glsd301p_control_ready(ctx)) {
        return false;
    }
    if (rate == 0u) {
        return true;
    }

    ctx->level->mode = GLSD301P_LEVEL_MOVE;
    ctx->level->direction_up = direction_up;
    ctx->level->rate = rate;
    ctx->level->rate_accum_milli = 0u;
    ctx->level->with_onoff = with_onoff;
    ctx->level->move_last_ms = glsd301p_timebase_now_ms();
    ctx->level->remaining_time = 0xFFFFu;

    if (with_onoff && direction_up && !ctx->runtime->logical_output_enabled) {
        (void)glsd301p_control_apply_level(
            ctx, ctx->level->current_level, 1u, 1,
            glsd301p_timebase_now_ms(), false);
    }

    ctx->stats.tick_valid = true;
    ctx->stats.last_tick_ms = ctx->level->move_last_ms;
    if (!glsd301p_timer_level_start(glsd301p_control_level_cb, ctx)) {
        glsd301p_control_level_cancel(ctx);
        return false;
    }
    return true;
}

/*
 * Sample the running transition at now_ms without emitting. Sets *done
 * when this sample completes it (target reached or MOVE bound). MOVE
 * consumes the elapsed time into its accumulator.
 */
static uint8_t glsd301p_control_level_sample(glsd301p_control_ctx_t *ctx,
                                             uint32_t now_ms, bool *done)
{
    glsd301p_level_state_t *lv = ctx->level;
    uint8_t next = lv->current_level;

    *done = false;
    if (lv->mode == GLSD301P_LEVEL_TARGET) {
        /*
         * R4: bounded integer interpolation on elapsed time. Floor keeps
         * the offset strictly below diff until the duration elapses, so
         * small deltas cannot finish early and nothing overshoots:
         * diff * elapsed <= 254 * 6553499 < 2^32, offset <= 254.
         */
        uint32_t elapsed = glsd301p_timebase_age_ms(lv->trans_start_ms,
                                                    now_ms);
        uint16_t diff = lv->trans_origin > lv->target
                            ? (uint16_t)(lv->trans_origin - lv->target)
                            : (uint16_t)(lv->target - lv->trans_origin);
        uint32_t offset;

        if (lv->current_level == lv->target ||
            elapsed >= lv->trans_dur_ms) {
            lv->remaining_time = 0u;
            *done = true;
            return lv->target;
        }
        offset = (uint32_t)diff * elapsed / lv->trans_dur_ms;
        next = lv->trans_origin > lv->target
                   ? (uint8_t)((uint32_t)lv->trans_origin - offset)
                   : (uint8_t)((uint32_t)lv->trans_origin + offset);
        lv->remaining_time =
            (uint16_t)((lv->trans_dur_ms - elapsed + 99u) / 100u);
        *done = (next == lv->target);
        return next;
    }

    if (lv->mode == GLSD301P_LEVEL_MOVE) {
        /*
         * R4: the ZCL rate (levels/second) integrates over elapsed ms
         * with a milli-level remainder, so a 40 ms cadence loses no
         * fraction. Divide-first keeps every product in u32 for any gap:
         * whole seconds * rate <= 4294967 * 255 < 2^32. Delta saturates
         * at 0xFF: any larger step hits a bound below.
         */
        uint32_t elapsed = glsd301p_timebase_age_ms(lv->move_last_ms,
                                                    now_ms);
        uint32_t delta = (elapsed / 1000u) * (uint32_t)lv->rate;
        uint8_t step;

        lv->move_last_ms = now_ms;
        lv->rate_accum_milli += (uint32_t)lv->rate * (elapsed % 1000u);
        delta += lv->rate_accum_milli / 1000u;
        lv->rate_accum_milli %= 1000u;
        step = delta > 0xFFu ? 0xFFu : (uint8_t)delta;
        if (lv->direction_up) {
            next = glsd301p_control_clamp_level(
                ctx, (uint16_t)lv->current_level + step);
        } else {
            next = (uint16_t)lv->current_level > (uint16_t)ctx->min_level + step
                       ? (uint8_t)(lv->current_level - step)
                       : ctx->min_level;
        }
        *done = (lv->direction_up && next >= ctx->max_level) ||
                (!lv->direction_up && next <= ctx->min_level);
        return next;
    }

    *done = true;
    return next;
}

/*
 * Apply one sample of the running transition. Returns false when the
 * transition ended here (finished, or the guarded emit failed); the
 * transition is then already cancelled.
 */
static bool glsd301p_control_level_advance(glsd301p_control_ctx_t *ctx,
                                           uint32_t now_ms)
{
    bool done;
    uint8_t next;
    int8_t direction;

    if (ctx->level->mode == GLSD301P_LEVEL_IDLE) {
        glsd301p_control_level_cancel(ctx);
        return false;
    }
    next = glsd301p_control_level_sample(ctx, now_ms, &done);
    direction = ctx->level->mode == GLSD301P_LEVEL_TARGET
                    ? ctx->level->target_dir
                    : (ctx->level->direction_up ? 1 : -1);
    if (glsd301p_control_apply_level(ctx, next, ctx->level->with_onoff,
                                     direction, now_ms, true) == 0u ||
        done) {
        glsd301p_control_level_cancel(ctx);
        return false;
    }
    return true;
}

void glsd301p_control_level_freeze(glsd301p_control_ctx_t *ctx)
{
    if (ctx == NULL || ctx->level == NULL) {
        return;
    }
    if (ctx->level->mode != GLSD301P_LEVEL_IDLE && glsd301p_control_ready(ctx)) {
        /* The freeze sample ends the old transition; it is not the first
         * output of a command being admitted now. */
        bool pending = ctx->stats.cmd_pending;

        ctx->stats.cmd_pending = false;
        (void)glsd301p_control_level_advance(ctx, glsd301p_timebase_now_ms());
        ctx->stats.cmd_pending = pending;
    }
    glsd301p_control_level_cancel(ctx);
}

void glsd301p_control_level_wake(glsd301p_control_ctx_t *ctx, uint8_t target)
{
    if (ctx == NULL || ctx->level == NULL || !glsd301p_control_ready(ctx)) {
        return;
    }
    glsd301p_control_level_freeze(ctx);
    if (!glsd301p_control_ready(ctx) || ctx->runtime->logical_output_enabled) {
        return;
    }
    target = glsd301p_control_clamp_level(ctx, target);
    if (target > ctx->min_level && target <= ctx->runtime->current_level) {
        ctx->runtime->current_level = ctx->min_level;
        glsd301p_control_sync_from_runtime(ctx);
    }
}

int glsd301p_control_level_cb(void *data)
{
    glsd301p_control_ctx_t *ctx = (glsd301p_control_ctx_t *)data;
    uint32_t now_ms;

    if (ctx == NULL || ctx->level == NULL) {
        return 0;
    }
    now_ms = glsd301p_timebase_now_ms();

    /* No stale transition may survive: every stop resets the mode. */
    if (!glsd301p_runtime_core_is_ready(ctx->runtime)) {
        glsd301p_control_level_cancel(ctx);
        return -1;
    }
    if (ctx->stats.tick_valid) {
        uint32_t gap = glsd301p_timebase_age_ms(ctx->stats.last_tick_ms,
                                                now_ms);
        if (gap > ctx->stats.max_interp_gap_ms) {
            ctx->stats.max_interp_gap_ms = gap;
        }
    }
    ctx->stats.last_tick_ms = now_ms;
    return glsd301p_control_level_advance(ctx, now_ms) ? 0 : -1;
}

void glsd301p_control_io_step(glsd301p_control_ctx_t *ctx,
                              bool pc2_high,
                              bool pb4_high,
                              uint32_t now_ms)
{
    glsd301p_runtime_result_t result;
    glsd301p_uart_service_event_t ev;
    uint8_t frame[GLSD301P_CONTROL_FRAME_SIZE];
    bool took_control = false;

    if (ctx == NULL || ctx->runtime == NULL || ctx->transport == NULL ||
        ctx->uart == NULL) {
        return;
    }

    /* Delayed IO gaps are recorded honestly, never interpolated. */
    if (ctx->io_serviced_once) {
        uint32_t gap = glsd301p_timebase_age_ms(ctx->io_last_ms, now_ms);
        if (gap > ctx->io_max_gap_ms) {
            ctx->io_max_gap_ms = gap;
        }
    } else {
        ctx->io_serviced_once = true;
    }
    ctx->io_last_ms = now_ms;

    /*
     * R17/R18: the always-on household tick polls the Identify
     * countdown. A NULL store (never bound) skips; the countdown
     * itself never emits.
     */
    if (ctx->identify_store != NULL) {
        glsd301p_identify_tick(&ctx->identify, ctx->identify_store, now_ms);
    }

    /* Both physical inputs are sampled before the UART transport moves. */
    result = glsd301p_runtime_core_poll_push_ex(ctx->runtime, pc2_high,
                                                &took_control, frame);
    if (took_control) {
        glsd301p_control_level_cancel(ctx);
        glsd301p_control_note_push_event(ctx, ctx->runtime->last_push_event,
                                         now_ms);
    }
    if (result != GLSD301P_RUNTIME_NO_FRAME) {
        (void)glsd301p_control_emit(ctx, result, frame, now_ms);
    }

    result = glsd301p_runtime_core_poll_pb4(ctx->runtime, pb4_high, frame);
    if (result != GLSD301P_RUNTIME_NO_FRAME) {
        (void)glsd301p_control_emit(ctx, result, frame, now_ms);
    }

    ev = glsd301p_uart_service_step(ctx->uart, ctx->transport, now_ms);
    if (ev.fault_raised) {
        (void)glsd301p_runtime_core_latch_fault(ctx->runtime, frame);
        (void)glsd301p_uart_transport_offer(ctx->transport, frame, now_ms);
        /* R1: a faulted device must not keep a transition alive that could
         * re-energize later; the OFF above is the only recovery traffic. */
        glsd301p_control_level_cancel(ctx);
        glsd301p_control_sync_from_runtime(ctx);
    }
    if (ev.boot_completed) {
        /*
         * ON readiness is unreachable unless the essential IO event is
         * registered; reaching this step proves it, and the check below
         * keeps that ordering explicit for future edits.
         */
        if (!glsd301p_timer_io_registered()) {
            return;
        }
        result = glsd301p_runtime_core_restore_state(
            ctx->runtime, ctx->boot_on, ctx->boot_level, ctx->boot_min, false,
            frame);
        if (result == GLSD301P_RUNTIME_FRAME_READY) {
            (void)glsd301p_control_emit(ctx, result, frame, now_ms);
        } else {
            (void)glsd301p_runtime_core_latch_fault(ctx->runtime, frame);
            (void)glsd301p_uart_transport_offer(ctx->transport, frame,
                                                now_ms);
            glsd301p_control_sync_from_runtime(ctx);
        }
    }
}

void glsd301p_control_note_push_event(glsd301p_control_ctx_t *ctx,
                                      uint8_t event,
                                      uint32_t now_ms)
{
    if (ctx == NULL) {
        return;
    }
    if (event != (uint8_t)GLSD301P_PUSH_EVENT_TOGGLE) {
        /* A hold (dimming) or anything else is never part of the gesture. */
        if (event != (uint8_t)GLSD301P_PUSH_EVENT_NONE) {
            ctx->reset_press_count = 0u;
        }
        return;
    }
    if (ctx->reset_press_count != 0u &&
        glsd301p_timebase_age_ms(ctx->reset_last_press_ms, now_ms) <=
            GLSD301P_RESET_GESTURE_GAP_MS) {
        ctx->reset_press_count++;
    } else {
        ctx->reset_press_count = 1u;
    }
    ctx->reset_last_press_ms = now_ms;
    if (ctx->reset_press_count >= GLSD301P_RESET_GESTURE_PRESSES) {
        ctx->reset_press_count = 0u;
        ctx->network_reset_requested = true;
    }
}

bool glsd301p_control_take_network_reset_request(glsd301p_control_ctx_t *ctx)
{
    bool requested;

    if (ctx == NULL) {
        return false;
    }
    requested = ctx->network_reset_requested;
    ctx->network_reset_requested = false;
    return requested;
}

int glsd301p_control_io_cb(void *data)
{
    glsd301p_control_ctx_t *ctx = (glsd301p_control_ctx_t *)data;
    bool pc2;
    bool pb4;

    if (ctx == NULL) {
        return 0;
    }
    pc2 = glsd301p_hw_gpio_pc2_high();
    pb4 = glsd301p_hw_gpio_pb4_high();
    glsd301p_control_io_step(ctx, pc2, pb4, glsd301p_timebase_now_ms());
    return 0;
}
