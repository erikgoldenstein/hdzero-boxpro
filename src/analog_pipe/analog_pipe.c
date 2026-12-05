#include "analog_pipe.h"

#include <math.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

void ap_noise_model_default(ap_noise_model_t *m) {
    if (!m)
        return;
    m->gpadc_floor = 620.0f;   /* ~0.27-0.5 V noise floor */
    m->gpadc_per_db = 95.0f;   /* ~95 ADC codes per dB across 0..25 dB */
    m->sigma_y_floor = 1.8f;   /* High-SNR quantization + thermal floor (LSB) */
    m->sigma_y_c1 = 420.0f;    /* Variance scale at 0 dB */
    m->sigma_y_alpha = 0.24f;  /* Exponential decay per dB */
    m->chroma_var_k = 4.5f;    /* f^2 parabolic FM PSD penalty at f_sc */
    m->click_c2 = 0.45f;       /* Rice click rate scale */
    m->click_pi_max = 0.28f;   /* Cap click prior */
}

float ap_gpadc_to_cnr_db(const ap_noise_model_t *m, uint16_t raw) {
    if (!m || m->gpadc_per_db <= 1e-6f)
        return 0.0f;
    float cnr = ((float)raw - m->gpadc_floor) / m->gpadc_per_db;
    if (cnr < 0.0f)
        cnr = 0.0f;
    if (cnr > 30.0f)
        cnr = 30.0f;
    return cnr;
}

void ap_noise_model_eval(const ap_noise_model_t *m, float cnr_db, ap_frame_meta_t *meta) {
    if (!m || !meta)
        return;
    if (cnr_db < 0.0f)
        cnr_db = 0.0f;
    meta->cnr_db = cnr_db;

    float var_y = m->sigma_y_floor * m->sigma_y_floor + m->sigma_y_c1 * expf(-m->sigma_y_alpha * cnr_db);
    meta->sigma_y = sqrtf(var_y);
    meta->sigma_uv = sqrtf(var_y * m->chroma_var_k);

    /* Rice click prior: proportional to erfc(sqrt(CNR_linear)) */
    float cnr_lin = powf(10.0f, cnr_db * 0.1f);
    float pi_c = m->click_c2 * erfcf(sqrtf(cnr_lin * 0.45f));
    if (pi_c > m->click_pi_max)
        pi_c = m->click_pi_max;
    if (pi_c < 1e-5f)
        pi_c = 1e-5f;
    meta->pi_click = pi_c;
}

int ap_pipeline_init(ap_pipeline_t *pipe, uint32_t width, uint32_t height) {
    if (!pipe || width == 0 || height == 0)
        return -1;
    memset(pipe, 0, sizeof(*pipe));
    pipe->width = width;
    pipe->height = height;
    ap_noise_model_default(&pipe->noise_model);
    return 0;
}

void ap_pipeline_destroy(ap_pipeline_t *pipe) {
    if (!pipe)
        return;
    for (size_t i = 0; i < pipe->count; i++) {
        ap_module_t *mod = pipe->modules[i];
        if (mod && mod->ops && mod->ops->destroy) {
            mod->ops->destroy(mod);
        }
        pipe->modules[i] = NULL;
    }
    pipe->count = 0;
}

void ap_pipeline_reset(ap_pipeline_t *pipe) {
    if (!pipe)
        return;
    for (size_t i = 0; i < pipe->count; i++) {
        ap_module_t *mod = pipe->modules[i];
        if (mod && mod->ops && mod->ops->reset) {
            mod->ops->reset(mod);
        }
    }
}

int ap_pipeline_insert(ap_pipeline_t *pipe, size_t index, ap_module_t *mod) {
    if (!pipe || !mod || !mod->ops || !mod->ops->name)
        return -1;
    if (pipe->count >= AP_MAX_MODULES)
        return -1;
    if (index > pipe->count)
        index = pipe->count;

    if (!mod->initialized && mod->ops->init) {
        if (mod->ops->init(mod, pipe->width, pipe->height) != 0)
            return -1;
        mod->initialized = true;
    }
    mod->enabled = true;

    for (size_t i = pipe->count; i > index; i--) {
        pipe->modules[i] = pipe->modules[i - 1];
    }
    pipe->modules[index] = mod;
    pipe->count++;
    return 0;
}

int ap_pipeline_add(ap_pipeline_t *pipe, ap_module_t *mod) {
    if (!pipe)
        return -1;
    return ap_pipeline_insert(pipe, pipe->count, mod);
}

ap_module_t *ap_pipeline_remove(ap_pipeline_t *pipe, const char *name) {
    if (!pipe || !name)
        return NULL;
    for (size_t i = 0; i < pipe->count; i++) {
        ap_module_t *mod = pipe->modules[i];
        if (mod && mod->ops && mod->ops->name && strcmp(mod->ops->name, name) == 0) {
            for (size_t j = i; j + 1 < pipe->count; j++) {
                pipe->modules[j] = pipe->modules[j + 1];
            }
            pipe->modules[pipe->count - 1] = NULL;
            pipe->count--;
            return mod;
        }
    }
    return NULL;
}

ap_module_t *ap_pipeline_find(ap_pipeline_t *pipe, const char *name) {
    if (!pipe || !name)
        return NULL;
    for (size_t i = 0; i < pipe->count; i++) {
        ap_module_t *mod = pipe->modules[i];
        if (mod && mod->ops && mod->ops->name && strcmp(mod->ops->name, name) == 0) {
            return mod;
        }
    }
    return NULL;
}

int ap_pipeline_set_enabled(ap_pipeline_t *pipe, const char *name, bool enabled) {
    ap_module_t *mod = ap_pipeline_find(pipe, name);
    if (!mod)
        return -1;
    mod->enabled = enabled;
    return 0;
}

int ap_pipeline_process(ap_pipeline_t *pipe, ap_nv21_frame_t *frame, ap_frame_meta_t *meta) {
    if (!pipe || !frame || !meta)
        return -1;

    meta->clicks_detected = 0;
    meta->lines_unslipped = 0;
    meta->mv_valid = false;
    meta->agc_gain_applied = 1.0f;
    meta->agc_offset_applied = 0.0f;

    for (size_t i = 0; i < pipe->count; i++) {
        ap_module_t *mod = pipe->modules[i];
        if (!mod || !mod->enabled || !mod->ops || !mod->ops->process)
            continue;
        double t0 = now_ms();
        int rc = mod->ops->process(mod, frame, meta);
        double dt = now_ms() - t0;
        mod->last_ms = dt;
        if (dt > mod->max_ms)
            mod->max_ms = dt;
        mod->total_ms += dt;
        mod->frames_processed++;
        if (rc != 0)
            return rc;
    }
    return 0;
}

void ap_predict_live_latency(const ap_module_selection_t *sel, ap_latency_estimate_t *out) {
    if (!sel || !out)
        return;
    memset(out, 0, sizeof(*out));

    bool any_t2 = sel->t2_agc_norm || sel->t2_line_slip || sel->t2_click_map ||
                  sel->t2_mc_temporal || sel->t2_chroma_map;
    out->uses_v536_path = any_t2;
    out->subopt_mc_noclick = (sel->t2_mc_temporal && !sel->t2_click_map);

    if (!any_t2) {
        /* FPGA direct pass-through: Tier 1 runs purely on I2C control plane (0 ms added) */
        out->added_live_ms = 0.0f;
        out->cpu_ms = 0.0f;
        return;
    }

    float frame_ms = sel->is_pal ? 20.0f : (1000.0f / 60.0f);
    float cpu_ms = 1.5f; /* ION cache invalidate/clean + VI/VO sync overhead */
    if (sel->t2_agc_norm)
        cpu_ms += 0.3f;
    if (sel->t2_line_slip)
        cpu_ms += 0.7f;
    if (sel->t2_click_map)
        cpu_ms += 3.5f;
    if (sel->t2_mc_temporal)
        cpu_ms += 5.5f;
    if (sel->t2_chroma_map)
        cpu_ms += 1.5f;

    /* V536 VI capture (1 frame) + CPU compute + VO V-sync scanout (1 frame) */
    float extra_stall = (cpu_ms > frame_ms) ? frame_ms : 0.0f;
    out->cpu_ms = cpu_ms;
    out->added_live_ms = 2.0f * frame_ms + cpu_ms + extra_stall;
}

static const char *const AP_LOAD_SHED_ORDER[] = {
    "mc_temporal", "chroma_map", "click_map", "line_slip", "agc_norm",
};
#define AP_LOAD_SHED_COUNT (sizeof(AP_LOAD_SHED_ORDER) / sizeof(AP_LOAD_SHED_ORDER[0]))

void ap_load_guard_init(ap_load_guard_t *g, float budget_ms) {
    if (!g)
        return;
    memset(g, 0, sizeof(*g));
    g->budget_ms = budget_ms > 0.0f ? budget_ms : 12.5f;
}

bool ap_load_guard_allows(const ap_load_guard_t *g, const char *name) {
    if (!g || !name)
        return true;
    for (size_t i = 0; i < AP_LOAD_SHED_COUNT; i++) {
        if (strcmp(AP_LOAD_SHED_ORDER[i], name) == 0)
            return (g->shed_mask & (1u << i)) == 0;
    }
    return true;
}

const char *ap_load_guard_update(ap_load_guard_t *g, ap_pipeline_t *pipe, float frame_ms) {
    if (!g || !pipe)
        return NULL;
    g->ema_ms = (g->ema_ms <= 0.0f) ? frame_ms : (0.7f * g->ema_ms + 0.3f * frame_ms);

    /* Shed after 4 consecutive over-budget frames, or at once on a frame that
     * blows 3x the budget (avoids multi-second stalls on very slow modules). */
    bool over = g->ema_ms > g->budget_ms;
    g->over_count = over ? g->over_count + 1 : 0;
    if (!(g->over_count >= 4 || frame_ms > 3.0f * g->budget_ms))
        return NULL;

    for (size_t i = 0; i < AP_LOAD_SHED_COUNT; i++) {
        if (g->shed_mask & (1u << i))
            continue;
        ap_module_t *mod = ap_pipeline_find(pipe, AP_LOAD_SHED_ORDER[i]);
        if (!mod || !mod->enabled)
            continue;
        g->shed_mask |= (1u << i);
        mod->enabled = false;
        g->over_count = 0;
        g->ema_ms = 0.0f; /* re-measure without the shed module */
        return AP_LOAD_SHED_ORDER[i];
    }
    return NULL;
}
