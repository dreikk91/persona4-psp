/* Izanagi-style OT-callback 16:9 UI layout for PSP (480x272).
 * Default is P4_UI_FILL (640x448 stretched across 480x272) so existing PSP UI stays readable;
 * registered OT callbacks switch ui_x_scale / ui_x_bias once per node (zero per-vertex cost
 * in put_vertex) to keep 4:3 proportions (CENTER / LEFT / RIGHT). */
#ifndef P4_UI_LAYOUT_H
#define P4_UI_LAYOUT_H

enum {
    P4_UI_FILL = 0,   /* 640x448 stretched to 480x272 (default) */
    P4_UI_CENTER = 1, /* 4:3 proportions centered on 480x272 */
    P4_UI_LEFT = 2,   /* 4:3 proportions anchored to left edge (x = 0) */
    P4_UI_RIGHT = 3,  /* 4:3 proportions anchored to right edge (640 -> 480) */
};

static int ui_layout_mode;
static float ui_x_scale = 1.0f, ui_x_bias = 0.0f;

static inline void p4_ui_layout_apply(int mode)
{
    ui_layout_mode = mode;
    if (mode == P4_UI_FILL) {
        ui_x_scale = 1.0f;
        ui_x_bias = 0.0f;
    } else {
        const float fit = (4.0f * SCREEN_H) / (3.0f * SCREEN_W);
        ui_x_scale = fit;
        if (mode == P4_UI_LEFT)
            ui_x_bias = 0.0f;
        else if (mode == P4_UI_RIGHT)
            ui_x_bias = 640.0f * (1.0f - fit);
        else
            ui_x_bias = 320.0f * (1.0f - fit);
    }
}

/* Issue #72: direct helper kept for calendarDrawBackdrop census hook. */
void p4_ui_aspect_right(int on)
{
    p4_ui_layout_apply(on ? P4_UI_RIGHT : P4_UI_FILL);
}

/* Native OT startCallback targets that switch UI aspect layout in sdkOtFlushBuckets. */
extern void btlAdvantageDrawPanel(void);
extern void calendarDrawBackdrop(void);

int p4_ui_layout_cb_begin(void *cb)
{
    int prev = ui_layout_mode;
    if (cb == (void *)btlAdvantageDrawPanel)
        p4_ui_layout_apply(P4_UI_CENTER);
    else if (cb == (void *)calendarDrawBackdrop)
        p4_ui_layout_apply(P4_UI_RIGHT);
    return prev;
}

void p4_ui_layout_end(int prev)
{
    if (prev != ui_layout_mode)
        p4_ui_layout_apply(prev);
}

#endif
