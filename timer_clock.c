#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification.h>
#include <notification/notification_messages.h>
#include <stdlib.h>
#include <stdio.h>

#define TAG "TimerClock"
#define TICK_MS 100U
#define MAX_SECONDS (99U * 3600U + 59U * 60U + 59U)

typedef enum {
    ModeCountUp,
    ModeCountDown,
} TimerMode;

typedef enum {
    EditHours,
    EditMinutes,
    EditSeconds,
    EditCount,
} EditField;

typedef struct {
    FuriMutex* mutex;
    FuriTimer* timer;
    NotificationApp* notifications;

    TimerMode mode;
    bool running;
    bool finished;
    bool editing;
    EditField edit_field;

    uint32_t elapsed_ms;      /* Used in ModeCountUp */
    uint32_t remaining_ms;    /* Used in ModeCountDown */
    uint32_t preset_seconds;  /* Target duration for ModeCountDown */
} TimerApp;

static void timer_clock_notify_done(TimerApp* app) {
    if(!app->notifications) return;

    static const NotificationSequence seq_done = {
        &message_red_255,
        &message_vibro_on,
        &message_note_a5,
        &message_delay_250,
        &message_sound_off,
        &message_vibro_off,
        &message_delay_50,
        &message_red_255,
        &message_vibro_on,
        &message_note_a5,
        &message_delay_250,
        &message_sound_off,
        &message_vibro_off,
        &message_blink_stop,
        NULL,
    };

    notification_message(app->notifications, &seq_done);
}

static void timer_clock_tick_cb(void* ctx) {
    TimerApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    if(app->running) {
        if(app->mode == ModeCountUp) {
            uint32_t max_ms = MAX_SECONDS * 1000U;
            if(app->elapsed_ms + TICK_MS >= max_ms) {
                app->elapsed_ms = max_ms;
                app->running = false;
            } else {
                app->elapsed_ms += TICK_MS;
            }
        } else {
            if(app->remaining_ms <= TICK_MS) {
                app->remaining_ms = 0;
                app->running = false;
                app->finished = true;
                timer_clock_notify_done(app);
            } else {
                app->remaining_ms -= TICK_MS;
            }
        }
    }

    furi_mutex_release(app->mutex);
}

static void timer_clock_adjust_field(TimerApp* app, int delta) {
    uint32_t h = app->preset_seconds / 3600U;
    uint32_t m = (app->preset_seconds % 3600U) / 60U;
    uint32_t s = app->preset_seconds % 60U;

    if(app->edit_field == EditHours) {
        int nh = ((int)h + delta) % 100;
        if(nh < 0) nh += 100;
        h = (uint32_t)nh;
    } else if(app->edit_field == EditMinutes) {
        int nm = ((int)m + delta) % 60;
        if(nm < 0) nm += 60;
        m = (uint32_t)nm;
    } else if(app->edit_field == EditSeconds) {
        int ns = ((int)s + delta) % 60;
        if(ns < 0) ns += 60;
        s = (uint32_t)ns;
    }

    app->preset_seconds = h * 3600U + m * 60U + s;
    if(app->preset_seconds == 0) {
        app->preset_seconds = 60U; /* Keep a sensible non-zero default */
    }
    app->remaining_ms = app->preset_seconds * 1000U;
    app->finished = false;
}

static void timer_clock_draw_cb(Canvas* canvas, void* ctx) {
    TimerApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    /* Header */
    canvas_set_font(canvas, FontSecondary);
    const char* mode_label = (app->mode == ModeCountUp) ? "MODE: COUNT UP" : "MODE: COUNT DOWN";
    canvas_draw_str(canvas, 2, 10, mode_label);

    const char* state_label = app->finished ? "DONE" : (app->running ? "RUN" : (app->editing ? "EDIT" : "IDLE"));
    canvas_draw_str_aligned(canvas, 126, 10, AlignRight, AlignBottom, state_label);

    canvas_draw_line(canvas, 0, 13, 128, 13);

    /* Compute displayed time */
    uint32_t total_ms = (app->mode == ModeCountUp) ? app->elapsed_ms : app->remaining_ms;
    uint32_t tenths = (total_ms / 100U) % 10U;
    uint32_t total_sec = total_ms / 1000U;
    uint32_t hours = total_sec / 3600U;
    uint32_t mins = (total_sec % 3600U) / 60U;
    uint32_t secs = total_sec % 60U;

    char clock_buf[24];
    snprintf(clock_buf, sizeof(clock_buf), "%02lu:%02lu:%02lu.%lu",
             (unsigned long)hours,
             (unsigned long)mins,
             (unsigned long)secs,
             (unsigned long)tenths);

    canvas_set_font(canvas, FontBigNumbers);
    canvas_draw_str_aligned(canvas, 64, 36, AlignCenter, AlignCenter, clock_buf);

    /* Edit field indicator underline */
    if(app->mode == ModeCountDown && app->editing) {
        canvas_set_font(canvas, FontSecondary);
        const char* field_hint = "Field: ";
        const char* field_name = (app->edit_field == EditHours) ? "HH" :
                                 (app->edit_field == EditMinutes) ? "MM" : "SS";
        char hint_buf[24];
        snprintf(hint_buf, sizeof(hint_buf), "%s%s (Left/Right)", field_hint, field_name);
        canvas_draw_str_aligned(canvas, 64, 50, AlignCenter, AlignCenter, hint_buf);
    }

    /* Footer controls */
    canvas_set_font(canvas, FontSecondary);
    if(app->editing) {
        canvas_draw_str(canvas, 2, 62, "U/D:Adj L/R:Fld OK:Save");
    } else if(app->mode == ModeCountDown) {
        canvas_draw_str(canvas, 2, 62, "OK:Run L/R:Mode U:Edit D:Rst");
    } else {
        canvas_draw_str(canvas, 2, 62, "OK:Run L/R:Mode D:Reset");
    }

    furi_mutex_release(app->mutex);
}

static void timer_clock_input_cb(InputEvent* event, void* ctx) {
    FuriMessageQueue* queue = ctx;
    if(event->type == InputTypeShort || event->type == InputTypeRepeat) {
        furi_message_queue_put(queue, event, 0);
    }
}

int32_t timer_clock_app(void* p) {
    UNUSED(p);

    TimerApp* app = malloc(sizeof(TimerApp));
    memset(app, 0, sizeof(TimerApp));

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->notifications = furi_record_open(RECORD_NOTIFICATION);
    app->mode = ModeCountDown;
    app->preset_seconds = 5U * 60U; /* Default 00:05:00 */
    app->remaining_ms = app->preset_seconds * 1000U;
    app->edit_field = EditMinutes;

    FuriMessageQueue* input_queue = furi_message_queue_alloc(16, sizeof(InputEvent));

    ViewPort* view_port = view_port_alloc();
    view_port_draw_callback_set(view_port, timer_clock_draw_cb, app);
    view_port_input_callback_set(view_port, timer_clock_input_cb, input_queue);

    Gui* gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(gui, view_port, GuiLayerFullscreen);

    app->timer = furi_timer_alloc(timer_clock_tick_cb, FuriTimerTypePeriodic, app);
    furi_timer_start(app->timer, furi_kernel_get_tick_frequency() / (1000U / TICK_MS));

    InputEvent event;
    bool running_app = true;

    while(running_app) {
        if(furi_message_queue_get(input_queue, &event, 100) == FuriStatusOk) {
            furi_mutex_acquire(app->mutex, FuriWaitForever);

            if(event.key == InputKeyBack) {
                if(app->editing) {
                    app->editing = false;
                } else {
                    running_app = false;
                }
            } else if(app->editing) {
                if(event.key == InputKeyLeft) {
                    app->edit_field = (app->edit_field + EditCount - 1) % EditCount;
                } else if(event.key == InputKeyRight) {
                    app->edit_field = (app->edit_field + 1) % EditCount;
                } else if(event.key == InputKeyUp) {
                    timer_clock_adjust_field(app, 1);
                } else if(event.key == InputKeyDown) {
                    timer_clock_adjust_field(app, -1);
                } else if(event.key == InputKeyOk) {
                    app->editing = false;
                }
            } else {
                if(event.key == InputKeyOk) {
                    if(app->mode == ModeCountDown && app->remaining_ms == 0) {
                        app->remaining_ms = app->preset_seconds * 1000U;
                        app->finished = false;
                    }
                    app->running = !app->running;
                } else if(event.key == InputKeyLeft || event.key == InputKeyRight) {
                    app->running = false;
                    app->finished = false;
                    app->mode = (app->mode == ModeCountUp) ? ModeCountDown : ModeCountUp;
                    if(app->mode == ModeCountDown && app->remaining_ms == 0) {
                        app->remaining_ms = app->preset_seconds * 1000U;
                    }
                } else if(event.key == InputKeyUp && app->mode == ModeCountDown) {
                    app->running = false;
                    app->editing = true;
                } else if(event.key == InputKeyDown) {
                    app->running = false;
                    app->finished = false;
                    if(app->mode == ModeCountUp) {
                        app->elapsed_ms = 0;
                    } else {
                        app->remaining_ms = app->preset_seconds * 1000U;
                    }
                }
            }

            furi_mutex_release(app->mutex);
        }

        view_port_update(view_port);
    }

    furi_timer_stop(app->timer);
    furi_timer_free(app->timer);

    gui_remove_view_port(gui, view_port);
    view_port_free(view_port);
    furi_message_queue_free(input_queue);

    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_NOTIFICATION);
    furi_mutex_free(app->mutex);
    free(app);

    return 0;
}