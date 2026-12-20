/* studio_rl_scan_read.c — rl 页只读盘解析(从 studio_rl_scan.c 拆出)。 */

#include "studio_rl_scan_read.h"

long bj_time(const char *s) {
    int mo, d, h, mi, se = 0;
    if (sscanf(s, "%d-%d %d:%d:%d", &mo, &d, &h, &mi, &se) < 4) return 0;
    const time_t now = time(NULL) + BJ_OFFSET; struct tm tm; gmtime_r(&now, &tm);
    for (int back = 0; back < 2; back++) {
        struct tm t = { 0 }; t.tm_year = tm.tm_year - back; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi; t.tm_sec = se;
        const long v = (long)timegm(&t) - BJ_OFFSET;
        if (v <= (long)time(NULL) + 86400) return v;
    }
    return 0;
}

/* "2026-11-23T16:55:41+08:00"(北京时间 ISO-8601)→ 秒 */
long iso_time(const char *s) {
    int y, mo, d, h, mi, se;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    struct tm t = { 0 }; t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi; t.tm_sec = se;
    return (long)timegm(&t) - BJ_OFFSET;
}

long mtime_of(const char *p) { struct stat st; return stat(p, &st) ? 0 : (long)st.st_mtime; }
long size_of(const char *p) { struct stat st; return stat(p, &st) ? 0 : (long)st.st_size; }
double cell_num(const char *c) { return (c && *c && *c != '-' && *c != '?') ? atof(c) : RL_NONE; }
/* ckpt / 起点路径 → 标签: .../pt-vl029/ckpt_e01 → vl029; .../vstep-v17/ckpt_v04 → v17; .../vloop/r196a-... → r196a */
void path_tag(const char *p, char *out, size_t n) {
    out[0] = 0;
    const char *s = strstr(p, "posttrain/");
    if (s) {
        s += 10; if (!strncmp(s, "pt-", 3)) s += 3; else if (!strncmp(s, "vstep-", 6)) s += 6;
        snprintf(out, n, "%.*s", (int)strcspn(s, "/"), s);
        return;
    }
    if ((s = strstr(p, "vloop/"))) {
        s += 6;
        snprintf(out, n, "%.*s", (int)strcspn(s, "/"), s);
    }
}
const char *verdict_key(const char *v) {
    static const char *const M[][2] = { { "接力", "relay" }, { "起点", "chain" }, { "丢", "drop" }, { "留出升", "holdout" }, { "无ckpt", "nockpt" },
                                        { "料失败", "datafail" }, { "prep失败", "prepfail" }, { "当前最好", "base" } };
    for (size_t i = 0; i < sizeof M / sizeof M[0]; i++) if (!strcmp(v, M[i][0])) return M[i][1];
    if (!strncmp(v, "丢/", strlen("丢/"))) return "drop";
    return "other";
}
rl_round *round_slot(rl_state *s, int n) {
    for (int i = 0; i < s->nr; i++) if (s->r[i].n == n) return &s->r[i];
    if (s->nr >= RL_MAX_ROUNDS) return NULL;
    rl_round *r = &s->r[s->nr++]; clear_round(r); r->n = n; snprintf(r->tag, sizeof r->tag, "vl%03d", n);
    return r;
}
void read_ledger(rl_state *s, const char *vl) {
    char p[TR_PATH + 64]; snprintf(p, sizeof p, "%.960s/ledger.tsv", vl);
    FILE *f = fopen(p, "rb"); char *ln = NULL; size_t cap = 0;
    while (f && getline(&ln, &cap, f) > 0) {
        ln[strcspn(ln, "\r\n")] = 0;
        char *c[20] = { 0 }; int nc = 0;
        for (char *q = ln; nc < 20; ) { c[nc++] = q; char *t = strchr(q, '\t'); if (!t) break; *t = 0; q = t + 1; }
        if (nc < 6 || c[0][0] < '0' || c[0][0] > '9') continue;   /* 表头 */
        const int n = atoi(c[0]);
        rl_round *r = n == 0 ? &s->base : round_slot(s, n);
        if (!r) continue;
        if (n == 0) { clear_round(r); s->has_base = true; }
        else { const int keep = r->n; clear_round(r); r->n = keep; }   /* 同一轮重跑过: 后一行为准 */
        snprintf(r->tag, sizeof r->tag, "%s", c[1]); snprintf(r->kind, sizeof r->kind, "%s", c[3]);
        snprintf(r->verdict, sizeof r->verdict, "%s", verdict_key(c[5]));
        const char *ck = nc > 4 ? c[4] : "", *e = strstr(ck, "ckpt_e"); if (e) r->ep = atoi(e + 6);
        if (n == 0) path_tag(ck, r->tag, sizeof r->tag);   /* 第 0 行的标签是写时的 vl000/v17, 按 ckpt 认 */
        if (nc > 6) path_tag(c[6], r->from, sizeof r->from);
        if (nc > 8) { r->kld = cell_num(c[7]); r->same = cell_num(c[8]); }
        if (nc > 11) { r->smin = cell_num(c[9]); r->wkld = cell_num(c[10]); r->wsame = cell_num(c[11]); }
        if (nc > 13) r->end = bj_time(c[13]);
        if (nc > 15) { r->think = cell_num(c[14]); r->dec = cell_num(c[15]); }
    }
    free(ln); if (f) fclose(f);
}

/* loop.log: "[vloop 11-04 16:01:43] == 轮 32(vl032, …" → 这一轮停模型窗口的起点。同一轮起过几次(重跑)取最后一次 */
void read_loop_log(rl_state *s, const char *vl) {
    char p[TR_PATH + 64]; snprintf(p, sizeof p, "%.960s/loop.log", vl);
    FILE *f = fopen(p, "rb"); char *ln = NULL; size_t cap = 0;
    while (f && getline(&ln, &cap, f) > 0) {
        if (strncmp(ln, "[vloop ", 7)) continue;
        const long t = bj_time(ln + 7);
        if (t && (!s->camp_start || t < s->camp_start)) s->camp_start = t;
        const char *m = strstr(ln, "] == 轮 ");
        if (!m) continue;
        rl_round *r = round_slot(s, atoi(m + strlen("] == 轮 ")));
        if (r && t > r->start) r->start = t;
    }
    free(ln); if (f) fclose(f);
}

bool step_push(rl_step **st, int *ns, int *cap, rl_step v) {
    if (*ns >= *cap) {
        int nc = *cap ? *cap * 2 : 4096;
        rl_step *nst = realloc(*st, (size_t)nc * sizeof **st);
        if (!nst) return false;
        *st = nst; *cap = nc;
    }
    (*st)[(*ns)++] = v;
    return true;
}

/* train.log(core_ptrain.c 的 lf): 同一标签重跑会追加, 遇到新的 "step 0 " 就从头记; 也兜底读 rNNN-* 目录的 out/train.log */
void read_train_log(rl_state *s, rl_round *r, const char *rdir, rl_step **st, int *ns, int *cap) {
    char p[TR_PATH + 64]; snprintf(p, sizeof p, "%s/pt-%s/train.log", tr_ftd, r->tag);
    long mt = mtime_of(p);
    if (!mt) { snprintf(p, sizeof p, "%s/vstep-%s/train.log", tr_ftd, r->tag); mt = mtime_of(p); }
    if (!mt && rdir && rdir[0]) { snprintf(p, sizeof p, "%.980s/out/train.log", rdir); mt = mtime_of(p); }
    if (!mt && rdir && rdir[0]) { snprintf(p, sizeof p, "%.980s/train.log", rdir); mt = mtime_of(p); }
    FILE *f = mt ? fopen(p, "rb") : NULL;
    if (!f) return;
    const int first = *ns; char ln[512]; double tlast = 0; int ep_seen = 0;
    while (fgets(ln, sizeof ln, f)) {
        unsigned step, ep, moved; float loss, gn, t; double a, b, c, g, se, rows, gk; unsigned nq; int k;
        if ((k = sscanf(ln, "step 0 eval_kl %lf train_kl %lf hold_kl %lf gen_kl %lf", &a, &b, &c, &gk)) >= 3) {
            *ns = first; r->steps = 0; ep_seen = 0; tlast = 0;
            r->eval0 = a; r->gen0 = k == 4 ? gk : RL_NONE; r->eval1 = r->gen1 = r->gain = r->se = r->rows = r->dec1 = RL_NONE; r->nq = 0;
        } else if (sscanf(ln, "step %u ep %u loss %f gnorm %f t %f", &step, &ep, &loss, &gn, &t) == 5) {
            if (!step_push(st, ns, cap, (rl_step){ r->n, (int)step, loss, gn, (long)t })) break;   /* t 先存相对秒, 读完再换墙上时间 */
            r->steps = (int)step; tlast = t;
        } else if (sscanf(ln, "vround %u eval_kl %lf moved %u pred %lf batch_loss %lf after %lf frac %lf", &step, &a, &moved, &b, &c, &g, &se) == 7) {
            r->eval1 = a;
        } else if ((k = sscanf(ln, "epoch %u eval_kl %lf train_kl %lf hold_kl %lf gain %lf se %lf nq %u rows %lf gen_kl %lf", &ep, &a, &b, &c, &g, &se, &nq, &rows, &gk)) >= 8) {
            ep_seen = (int)ep;
            if (!r->ep || (int)ep <= r->ep) { r->eval1 = a; r->gain = g; r->se = se; if (k == 9) r->gen1 = gk; }   /* 选中的那轮(ckpt_eNN)的读数; 没选中信息就取最后一轮 */
            r->nq += (int)nq; r->rows = (r->rows > RL_NONE / 2 ? r->rows : 0) + rows;
        } else if (sscanf(ln, "decision e%u kl %lf", &ep, &a) == 2) {
            if (ep == 0) r->dec0 = a; else if (!r->ep || (int)ep <= r->ep) r->dec1 = a;
        }
    }
    fclose(f);
    (void)ep_seen;
    r->train_end = mt;
    if (tlast > 0) {
        r->secs = tlast;
        if (!r->start && mt > (long)tlast) r->start = mt - (long)tlast;
        for (int i = first; i < *ns; i++) (*st)[i].t = mt - (long)(tlast - (double)(*st)[i].t);   /* 最后一步 ≈ 文件最后写入; 往前按相对秒推 */
    } else if (*ns > first) {
        const int cnt = *ns - first; const long t0 = r->start && mt > r->start ? r->start : 0; const long dur = t0 ? mt - t0 : 0;
        if (dur > 0) r->secs = (double)dur;
        for (int i = 0; i < cnt; i++) (*st)[first + i].t = dur > 0 ? (t0 + (long)((double)(i + 1) / (double)cnt * (double)dur)) : mt;
    } else r->secs = RL_NONE;
    (void)s;
}

/* ---- 独立复验目录(verify-vlNNN-*): diag=* / V 步补齐 timing.env / phases.log / train.log / verdict.txt ---- */

bool kv_num(const char *s, const char *key, double *out) {
    const size_t kl = strlen(key);
    for (const char *k = s; (k = strstr(k, key)); k += kl) {
        if (k > s && ((k[-1] >= 'a' && k[-1] <= 'z') || (k[-1] >= 'A' && k[-1] <= 'Z') || (k[-1] >= '0' && k[-1] <= '9') || k[-1] == '_')) continue;
        char *end = NULL; double v = strtod(k + kl, &end);
        if (end != k + kl) { *out = v; return true; }
    }
    return false;
}

vdir_ent *vdir_find(vdir_ent *vd, int nv, int n) {
    for (int i = 0; i < nv; i++) if (vd[i].n == n) return &vd[i];
    return NULL;
}

int vdir_score(const char *dir, long *mt_out) {
    char p[TR_PATH + 32]; int sc = 0; long mt = 0, t;
    snprintf(p, sizeof p, "%.990s/train.log", dir); if (size_of(p) > 0) { sc += 4; if ((t = mtime_of(p)) > mt) mt = t; }
    snprintf(p, sizeof p, "%.990s/verdict.txt", dir); if ((t = mtime_of(p))) { sc += 2; if (t > mt) mt = t; }
    snprintf(p, sizeof p, "%.990s/result.json", dir); if ((t = mtime_of(p))) { sc += 2; if (t > mt) mt = t; }
    snprintf(p, sizeof p, "%.990s/phases.log", dir); if ((t = mtime_of(p))) { sc += 1; if (t > mt) mt = t; }
    snprintf(p, sizeof p, "%.990s/timing.env", dir); if (mtime_of(p)) sc += 1;
    *mt_out = mt ? mt : mtime_of(dir);
    return sc;
}

void read_verify_meta(rl_round *r, vdir_ent *vd) {
    char p[TR_PATH + 32]; size_t n = 0; char *t;
    snprintf(p, sizeof p, "%.990s/timing.env", vd->path);
    if ((t = tr_slurp(p, &n))) {
        double v = 0;
        if (!r->start && (kv_num(t, "START_TS=", &v) || kv_num(t, "START=", &v)) && v > 1e9) r->start = (long)v;
        free(t);
    }
    snprintf(p, sizeof p, "%.990s/train.cfg", vd->path);
    const bool has_cfg = mtime_of(p) > 0;
    if (!r->from[0] && (t = tr_slurp(p, &n))) {
        for (char *ln = t, *nl; ln && *ln; ln = nl ? nl + 1 : NULL) {
            nl = strchr(ln, '\n'); if (nl) *nl = 0;
            if (!strncmp(ln, "init=", 5)) { path_tag(ln + 5, r->from, sizeof r->from); break; }
        }
        free(t);
    }
    snprintf(p, sizeof p, "%.990s/phases.log", vd->path);
    if ((t = tr_slurp(p, &n))) {
        for (char *ln = t, *nl; ln && *ln; ln = nl ? nl + 1 : NULL) {
            nl = strchr(ln, '\n'); if (nl) *nl = 0;
            const long ts = iso_time(ln);
            if (ts && !r->start) r->start = ts;
            const char *ph = strstr(ln, "phase=");
            if (ph) {
                ph += 6;
                snprintf(vd->phase, sizeof vd->phase, "%.*s", (int)strcspn(ph, " \t\r\n"), ph);
                if (!strncmp(vd->phase, "train", 5) && ts > vd->train_start) vd->train_start = ts;
            }
        }
        free(t);
    }
    snprintf(p, sizeof p, "%.990s/result.json", vd->path);
    const long res_mt = mtime_of(p);
    snprintf(p, sizeof p, "%.990s/verdict.txt", vd->path);
    const long vd_mt = mtime_of(p);
    if (vd_mt && (t = tr_slurp(p, &n))) {
        char *nl = strchr(t, '\n'); if (nl) *nl = 0;
        double cand = 0, tot = 0, kl = 0, d0 = 0, d1 = 0;
        if (r->same <= RL_NONE / 2 && (kv_num(t, "candidate=", &cand) || kv_num(t, "cand_fp4=", &cand) || kv_num(t, "cand_full=", &cand))
            && kv_num(t, "total=", &tot) && tot > 0 && cand >= 1 && cand <= tot) r->same = 100.0 * cand / tot;
        if (r->kld <= RL_NONE / 2 && (kv_num(t, "main_kl=", &kl) || kv_num(t, "fp4_kl=", &kl) || kv_num(t, "full_kl=", &kl)) && kl > 0) r->kld = kl;
        if (r->eval0 <= RL_NONE / 2 && kv_num(t, "dev_base=", &d0) && d0 > 0) r->eval0 = d0;
        if (r->eval1 <= RL_NONE / 2 && kv_num(t, "dev_candidate=", &d1) && d1 > 0) r->eval1 = d1;
        if (!r->verdict[0]) {
            if (!strncmp(t, "REJECT", 6)) snprintf(r->verdict, sizeof r->verdict, "drop");
            else if (!strncmp(t, "DIAGNOSTIC", 10) || strstr(t, "diagnostic=")) snprintf(r->verdict, sizeof r->verdict, "other");
            else if (!strncmp(t, "REVIEW_READY", 12) && res_mt) snprintf(r->verdict, sizeof r->verdict, "drop");
        }
        free(t);
    }
    if (!r->verdict[0] && res_mt) {
        const char *vk = "other"; snprintf(p, sizeof p, "%.990s/result.json", vd->path);
        if ((t = tr_slurp(p, &n))) {
            if (strstr(t, "TRUST_REGION_REVERT")) vk = "holdout";
            else if (strstr(t, "TIMEOUT") || strstr(t, "MEM_WATCHDOG")) vk = "nockpt";
            else if (strstr(t, "\"REJECT")) vk = "drop";
            free(t);
        }
        snprintf(r->verdict, sizeof r->verdict, "%s", vk);
    }
    if (r->smin <= RL_NONE / 2) {
        static const char *const MF[] = { "main_fp4.metrics", "main_candidate.metrics" };
        for (int mi = 0; mi < 2 && r->smin <= RL_NONE / 2; mi++) {
            snprintf(p, sizeof p, "%.990s/%s", vd->path, MF[mi]);
            if ((t = tr_slurp(p, &n))) {
                const char *q = strstr(t, "Σmin = ");
                if (q) { const double v = atof(q + strlen("Σmin = ")); if (v > 0 && v <= 1.0) r->smin = v; }
                free(t);
            }
        }
    }
    if (r->verdict[0] && !r->end) r->end = res_mt ? res_mt : vd_mt;
    if (!r->kind[0]) snprintf(r->kind, sizeof r->kind, "%s", has_cfg ? "pt" : "diag");
    if (!r->verdict[0] && !res_mt) {
        snprintf(p, sizeof p, "%.990s/entry.pid", vd->path);
#ifdef _WIN32
        if ((t = tr_slurp(p, &n))) { const int pid = atoi(t); free(t); if (pid > 1 && ds4_win_pid_alive((long)pid)) vd->alive = true; }
#else
        if ((t = tr_slurp(p, &n))) { const int pid = atoi(t); free(t); if (pid > 1 && kill((pid_t)pid, 0) == 0) vd->alive = true; }
#endif
    }
}

/* diag=* / V 步的实时输出在 verify-vlNNN-<desc>/train.log: 识别 [tail] / [keep] / [optcheck] / [V步] 与实时前向块数 */
void read_verify_train_log(rl_round *r, vdir_ent *vd, rl_step **st, int *ns, int *cap, bool want_steps, bool want_live) {
    char p[TR_PATH + 32]; snprintf(p, sizeof p, "%.990s/train.log", vd->path);
    const long mt = mtime_of(p);
    if (!mt || size_of(p) <= 0) return;
    FILE *f = fopen(p, "rb");
    if (!f) return;
    const int first = *ns; char *ln = NULL; size_t lcap = 0;
    int kstep = 0; double total_tok = 0;
    while (getline(&ln, &lcap, f) > 0) {
        const char *q;
        if (!vd->active && (strstr(ln, "[keep]") || strstr(ln, "[tail]") || strstr(ln, "[optcheck]") || strstr(ln, "[v41] pos "))) vd->active = true;
        if (!vd->vstep && strstr(ln, "[V步]")) vd->vstep = true;
        if (want_live) for (q = ln; (q = strstr(q, "L39 ok ")); q += 7) vd->chunks++;
        if (!r->nq && (q = strstr(ln, "ds4: [ptrain] 料:"))) { const char *tr = strstr(q, "训练 "); if (tr) r->nq = atoi(tr + strlen("训练 ")); }
        if (!want_steps) continue;
        if ((q = strstr(ln, "[keep] frozen_base ")) || (q = strstr(ln, "[tail] baseline="))) kv_num(q, "total=", &total_tok);
        if ((q = strstr(ln, "[tail] step="))) {
            double snum = 0, loss = 0, gn = 0;
            if (kv_num(q, "step=", &snum) && kv_num(q, "after=", &loss) && kv_num(q, "gnorm=", &gn) && snum > 0) {
                if (!step_push(st, ns, cap, (rl_step){ r->n, (int)snum, (float)loss, (float)gn, 0 })) break;
                r->steps = (int)snum;
            }
        } else if ((q = strstr(ln, "[keep] candidate objective_before="))) {
            double loss = 0, gn = 0;
            if (kv_num(q, "after=", &loss) && kv_num(q, "gnorm=", &gn)) {
                if (!step_push(st, ns, cap, (rl_step){ r->n, ++kstep, (float)loss, (float)gn, 0 })) break;
                r->steps = kstep;
            }
        } else if ((q = strstr(ln, "[optcheck] arm=1 step="))) {
            double snum = 0, loss = 0, gn = 0;
            if (kv_num(q, "step=", &snum) && kv_num(q, "loss=", &loss) && kv_num(q, "gnorm=", &gn) && snum > 0) {
                if (!step_push(st, ns, cap, (rl_step){ r->n, (int)snum, (float)loss, (float)gn, 0 })) break;
                r->steps = (int)snum;
            }
        }
    }
    free(ln); fclose(f);
    const long t0 = vd->train_start ? vd->train_start : r->start;
    const long dur = (t0 && mt > t0) ? (mt - t0) : 0;
    if (mt > r->train_end) r->train_end = mt;
    if (dur > 0 && (r->secs <= RL_NONE / 2 || want_live)) r->secs = (double)dur;
    if (want_steps) {
        if (r->rows <= RL_NONE / 2 && total_tok > 0 && r->steps > 0) r->rows = total_tok * (double)r->steps;
        const int cnt = *ns - first;
        for (int i = 0; i < cnt; i++) (*st)[first + i].t = (t0 && dur > 0) ? (t0 + (long)((double)(i + 1) / (double)cnt * (double)dur)) : mt;
    }
}

/* 料的题数: rows.log "短行: 题 60 / ok 47" ; raw.log "→ 11 篇" */
void read_data_counts(rl_round *r, const char *rdir) {
    char p[TR_PATH * 2], *t; size_t n;
    snprintf(p, sizeof p, "%s/rows.log", rdir);
    if ((t = tr_slurp(p, &n))) { const char *m = strstr(t, "短行: 题 "); if (m) sscanf(m + strlen("短行: 题 "), "%d / ok %d", &r->q, &r->ok); free(t); }
    snprintf(p, sizeof p, "%s/raw.log", rdir);
    if ((t = tr_slurp(p, &n))) { const char *m = strstr(t, "裸续写流: "); m = m ? strstr(m, "→ ") : NULL; if (m) r->docs = atoi(m + strlen("→ ")); free(t); }
}
