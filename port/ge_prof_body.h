/* b711 p4_ge_prof (see ge_prof.h): the list side and the accounting. Included after world_direct.h (cd_at). */
static const unsigned *gc_list_start; /* the list the state below belongs to (0: none yet this frame) */
static unsigned *gc_mark;             /* start of the open piece (after the last signal that stays) */
static int gc_open;                   /* the kind of the open piece's words */
static unsigned *gc_slot;             /* a signal written when a kind ended; taken back if nothing follows it */
static int gc_after;                  /* the kind of the words after that slot */
static unsigned gc_signals, gc_taken_back, gc_skipped;
static int gc_list_ok(void)
{
    if (!in_frame || !gu_list || flip_thread < 0 || !p4_pipeline || !p4_list_double)
        return 0;
    if (!gate_closed || gu_object_stack_depth != 1 || sl_recording || sk_recording) /* inside an object or a recording */
        return gc_skipped++, 0;
    return list_used() < LIST_CAP - LIST_RESERVE;
}
/* SIGNAL (mode 2: the GE goes on after the handler) + END, the two words sceGuSignal writes, without its stall move */
static void gc_emit(unsigned label)
{
    unsigned *p = gu_list->current;
    p[0] = 0x0Eu << 24 | 2u << 16 | (label & 0xffff);
    p[1] = 0x0Cu << 24;
    gu_list->current = p + 2;
    if (cd_at == p) /* the clump path's "nothing written since": a signal changes no GE state */
        cd_at = p + 2;
    gc_signals++;
}
static void gc_frame_check(void)
{
    if (gc_list_start != gu_list->start)
        gc_list_start = gu_list->start, gc_mark = gu_list->start, gc_open = GC_IMM, gc_slot = 0;
}
/* the pending slot: taken back when nothing was written after it, else it stays and its words' kind is open */
static void gc_settle(void)
{
    if (!gc_slot)
        return;
    if (gu_list->current == gc_slot + 2) {
        gu_list->current = gc_slot;
        if (cd_at == gc_slot + 2)
            cd_at = gc_slot;
        gc_signals--, gc_taken_back++;
    } else
        gc_mark = gc_slot + 2, gc_open = gc_after;
    gc_slot = 0;
}
static void ge_cat_set(int c, int pop)
{
    if (!gc_list_ok())
        return; /* the words keep the open kind */
    gc_frame_check();
    gc_settle();
    unsigned *cur = gu_list->current;
    if (c == gc_open)
        return;
    if (cur == gc_mark) { /* nothing of the open kind yet: it just changes kind */
        gc_open = c;
        return;
    }
    if (pop) /* back to the outer kind: maybe nothing more follows before the next inner piece */
        gc_slot = cur, gc_after = c, gc_emit(gc_open);
    else
        gc_emit(gc_open), gc_mark = gu_list->current, gc_open = c;
}
static void ge_prof_edge(int section, int begin)
{
#ifdef P4_HW_PROFILE
    int c;
    switch (section) {
    case PROF_ASL: case PROF_AFP: case PROF_AIB: c = GC_LIST; break;
    case PROF_WPASS: c = GC_WORLD; break;
    case PROF_GESKIN: c = GC_SKIN; break;
    case PROF_ENVP: c = GC_ENV; break;
    case PROF_2D: c = GC_2D; break;
    case PROF_PTANK: c = GC_PTANK; break;
    default: return;
    }
    if (begin)
        ge_cat_push(c);
    else
        ge_cat_pop();
#else
    (void)section, (void)begin;
#endif
}

/* interrupt side */
static volatile unsigned gp_last, gp_end_time, gp_end_n, gp_sig_n;
static volatile unsigned gp_cat_us[GC_N];
static void on_ge_signal(int id)
{
    unsigned now = tl_now(), c = (unsigned)id & 0xff;
    if (c < GC_N)
        gp_cat_us[c] += now - gp_last;
    gp_last = now;
    gp_sig_n++;
    if (id & GE_SIG_END)
        gp_end_time = now, gp_end_n++;
}

/* present side: called after the wait for list N-1 to be shown (the GE is idle) and right before list N is released */
static unsigned gp_rel, gp_rel_n, gp_frames, gp_lost, gp_busy, gp_busy_max, gp_over, gp_cpu, gp_period, gp_mode;
static unsigned long long gp_busy_sq;
static void ge_prof_present(unsigned wait_from, int pipe)
{
    unsigned now = tl_now();
    if (gp_pending) { /* list N-1: released at gp_rel, its last word reached at gp_end_time */
        gp_pending = 0;
        if (gp_end_n == gp_rel_n) {
            unsigned busy = gp_end_time - gp_rel;
            /* the CPU worked on list N from N-1's release until it began to wait at this present (wait_from) */
            unsigned until = (int)(gp_end_time - wait_from) < 0 ? gp_end_time : wait_from;
            gp_busy += busy, gp_busy_sq += (unsigned long long)busy * busy;
            gp_over += (int)(until - gp_rel) > 0 ? until - gp_rel : 0;
            gp_cpu += (int)(wait_from - gp_rel) > 0 ? wait_from - gp_rel : 0;
            gp_period += now - gp_rel;
            if (busy > gp_busy_max)
                gp_busy_max = busy;
            gp_frames++;
        } else
            gp_lost++;
    }
    if (gp_frames >= 128) { /* the GE is idle here: no handler runs while its sums are read */
        unsigned n = gp_frames, busy = gp_busy / n, over = gp_over / n, period = gp_period / n;
        unsigned mean_sq = (unsigned)(gp_busy_sq / n), sd = 0;
        if (mean_sq > busy * busy)
            sd = (unsigned)sqrtf((float)(mean_sq - busy * busy));
        p4_log("ge prof %u: frames %u lost %u; us a frame: period %u, GE busy %u (sd %u, max %u) = with the CPU working %u + CPU waiting %u; GE idle %u; CPU work %u\n",
               gp_mode, n, gp_lost, period, busy, sd, gp_busy_max, over, busy - over, period > busy ? period - busy : 0, gp_cpu / n);
        if (gp_mode >= 2) {
            p4_log("ge prof split us a frame: imm %u list %u world %u clump %u skin %u env %u 2d %u ptank %u; signals %u a frame, taken back %u, skipped (recording) %u\n",
                   gp_cat_us[GC_IMM] / n, gp_cat_us[GC_LIST] / n, gp_cat_us[GC_WORLD] / n, gp_cat_us[GC_CLUMP] / n, gp_cat_us[GC_SKIN] / n,
                   gp_cat_us[GC_ENV] / n, gp_cat_us[GC_2D] / n, gp_cat_us[GC_PTANK] / n, gp_sig_n / n, gc_taken_back / n, gc_skipped / n);
        }
        gp_frames = gp_lost = gp_busy = gp_busy_max = gp_over = gp_cpu = gp_period = 0, gp_busy_sq = 0;
        for (int c = 0; c < GC_N; c++)
            gp_cat_us[c] = 0;
        gp_sig_n = gc_signals = gc_taken_back = gc_skipped = 0;
    }
    if (p4_ge_prof && pipe && in_frame && gu_list && p4_list_double) {
        int label = GC_IMM;
        if (p4_ge_prof >= 2 && gc_list_start == gu_list->start) {
            gc_settle();
            label = gc_open;
        }
        if (gp_mode != (unsigned)p4_ge_prof) /* a new mode: a new window */
        {
            gp_mode = p4_ge_prof, gp_frames = gp_lost = 0, gp_busy = gp_over = gp_cpu = gp_period = gp_busy_max = 0, gp_busy_sq = 0;
            for (int c = 0; c < GC_N; c++)
                gp_cat_us[c] = 0;
            gp_sig_n = gc_signals = gc_taken_back = gc_skipped = 0;
        }
        gc_emit(GE_SIG_END | label);
        gp_rel_n++, gp_pending = 1;
        gp_rel = gp_last = tl_now(); /* gate_poll moves the stall right after this */
    }
    gc_list_start = 0, gc_slot = 0, gc_depth = 0, gc_now = GC_IMM;
}
