/* studio_rl_scan.c — 直播页(/rl)的数据: 只读盘, 不碰模型、不起子进程。总述见 studio_rl.c。
 * 读哪些(都是自学习循环 gguf-tools/scripts/vstep_loop_spark.sh 自己写的, 这里不另存一份):
 *   gguf/go-onebit/evo/vloop/ledger.tsv     一轮一行: 判(接力/起点/丢/留出升/无ckpt/料失败)+ 四把尺 + 时间; 第 0 行 = 循环起点(基线)
 *   gguf/go-onebit/evo/vloop/loop.log       脚本的 M() 行; 只取 "== 轮 N" 的时间当停模型窗口的起点(账本只有结束时间)
 *   gguf/go-onebit/evo/vloop/rNNN/          本轮的料: rows.log / raw.log 的题数, 各子目录 raw.jsonl 里官方 API 返回的 usage, *.log 里的 API_USAGE 行(出题)
 *   gguf/v41/posttrain/pt-<标签>/train.log  训练器逐步落的: step(损失/梯度范数/秒)、step 0 与 epoch 行的留出、decision 行的决策位
 * 花费 = 官方 API 用量 × 官方价(下面 PRICE_*), 高峰/空闲按文件最后写入的北京时间分(一轮的调用在一两分钟里打完); 法定节假日不认(按工作日算, 只会多算)。
 *   出题调用(api_round.py)11-04 之前没记用量, 那部分不在账里; 本机算力(训练、FP 锚、判决尺)不是钱, 页面报的是机时。
 * 出错会怎样: 哪个文件没有就少那几个数(JSON 里是 null), 不报错 —— 页面是给人看的, 一轮料失败不该让整页打不开。 */
#include "studio_internal.h"
#include "studio_rl_scan_read.h"
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>

/* 官方价(元 / 百万 token, api-docs.deepseek.com/zh-cn/quick_start/pricing, 2026-11-04 抄): deepseek-flash 高峰 命中 0.04 / 未命中 2 / 输出 8, 空闲减半。
 * 高峰 = 北京时间周一至周五 9:00-12:00、14:00-18:00。官方调价就改这里。 */
#define PRICE_HIT 0.04
#define PRICE_MISS 2.0
#define PRICE_OUT 8.0

static bool peak_bj(long t) {
    const time_t b = (time_t)(t + BJ_OFFSET); struct tm tm; gmtime_r(&b, &tm);
    return tm.tm_wday >= 1 && tm.tm_wday <= 5 && ((tm.tm_hour >= 9 && tm.tm_hour < 12) || (tm.tm_hour >= 14 && tm.tm_hour < 18));
}

/* "11-04 15:53" / "11-04 15:53:13"(北京时间, 不带年)→ 秒。年取现在的; 算出来比现在晚一天以上就是去年(跨年那几天) */

/* ---- 官方 API 用量: 每个文件扫一遍记下来, 大小与修改时间不变就不再扫(rows/raw.jsonl 带 top-20 logprob, 32 轮合计 600+ MB) ---- */
typedef struct { char path[TR_PATH]; long size, mt; double hit, miss, out; int calls; } use_ent;
#define USE_MAX 4096
static use_ent *g_use; static int g_nuse;
static pthread_mutex_t g_use_mu = PTHREAD_MUTEX_INITIALIZER;

static double num_after(const char *p, const char *end, const char *key) {
    const char *k = strstr(p, key);
    if (!k || k > end) return -1;
    return atof(k + strlen(key));
}
/* 一行里的 usage 对象(json.dumps 的 "usage": {...}; 前面是反斜杠 = 字符串里的字面文本, 不算) */
static bool line_usage(const char *ln, double *hit, double *miss, double *out) {
    for (const char *p = ln; (p = strstr(p, "\"usage\": {")); p++) {
        if (p > ln && p[-1] == '\\') continue;
        const char *end = p + 600, *z = strchr(p, '}'); if (z && z < end) end = z;
        const double h = num_after(p, end, "\"prompt_cache_hit_tokens\": "), m = num_after(p, end, "\"prompt_cache_miss_tokens\": ");
        const double o = num_after(p, end, "\"completion_tokens\": "), pt = num_after(p, end, "\"prompt_tokens\": ");
        if (o < 0) return false;
        *hit += h > 0 ? h : 0; *miss += m >= 0 ? m : (pt > 0 ? pt : 0); *out += o;
        return true;
    }
    return false;
}
static void file_usage(const char *path, double *hit, double *miss, double *out, int *calls, double *cny) {
    struct stat st; if (stat(path, &st)) return;
    use_ent *e = NULL;
    pthread_mutex_lock(&g_use_mu);
    if (!g_use) g_use = calloc(USE_MAX, sizeof *g_use);
    for (int i = 0; g_use && i < g_nuse; i++) if (!strcmp(g_use[i].path, path)) { e = &g_use[i]; break; }
    if (g_use && (!e || e->size != (long)st.st_size || e->mt != (long)st.st_mtime)) {
        if (!e && g_nuse < USE_MAX) { e = &g_use[g_nuse++]; snprintf(e->path, sizeof e->path, "%s", path); }
        if (e) {
            e->hit = e->miss = e->out = 0; e->calls = 0; e->size = (long)st.st_size; e->mt = (long)st.st_mtime;
            FILE *f = fopen(path, "rb"); char *ln = NULL; size_t cap = 0;
            /* .log 里只认 API_USAGE 行(api_round.py 每次调用打一行); jsonl 每行是一次调用 */
            const bool log = strlen(path) > 4 && !strcmp(path + strlen(path) - 4, ".log");
            while (f && getline(&ln, &cap, f) > 0) {
                if (log && strncmp(ln, "API_USAGE ", 10)) continue;
                if (line_usage(ln, &e->hit, &e->miss, &e->out)) e->calls++;
            }
            free(ln); if (f) fclose(f);
        }
    }
    if (e) {
        const double k = peak_bj(e->mt) ? 1.0 : 0.5;
        *hit += e->hit; *miss += e->miss; *out += e->out; *calls += e->calls;
        *cny += k * (e->hit * PRICE_HIT + e->miss * PRICE_MISS + e->out * PRICE_OUT) / 1e6;
    }
    pthread_mutex_unlock(&g_use_mu);
}
/* 一轮目录: 各子目录的 raw.jsonl / api_raw.jsonl(作答、裸续写、思考轨迹、agent 头两步) + 本目录 *.log 的 API_USAGE 行 */
void round_cost(const char *rdir, rl_round *r) {
    DIR *d = opendir(rdir); struct dirent *de;
    while (d && (de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[TR_PATH * 2]; snprintf(p, sizeof p, "%s/%s", rdir, de->d_name);
        struct stat st; if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            static const char *const F[] = { "raw.jsonl", "api_raw.jsonl" };
            for (int i = 0; i < 2; i++) { char q[TR_PATH * 2 + 32]; snprintf(q, sizeof q, "%s/%s", p, F[i]); file_usage(q, &r->hit, &r->miss, &r->out, &r->calls, &r->cny); }
        } else if (strlen(de->d_name) > 4 && !strcmp(de->d_name + strlen(de->d_name) - 4, ".log")) file_usage(p, &r->hit, &r->miss, &r->out, &r->calls, &r->cny);
    }
    if (d) closedir(d);
}

/* ---- 账本 ---- */
void clear_round(rl_round *r) {
    memset(r, 0, sizeof *r);
    r->kld = r->same = r->smin = r->wkld = r->wsame = r->think = r->dec = RL_NONE;
    r->secs = r->eval0 = r->eval1 = r->gain = r->se = r->gen0 = r->gen1 = r->dec0 = r->dec1 = r->rows = RL_NONE;
}

/* ---- 实验目录(rNNN / rNNN-*): 兜底补齐 train.log、eval am.txt、data cfg ---- */
typedef struct { int n, score; long mt; char path[TR_PATH]; } rdir_ent;

static rdir_ent *rdir_find(rdir_ent *rd, int nr, int n) {
    for (int i = 0; i < nr; i++) if (rd[i].n == n) return &rd[i];
    return NULL;
}

static int rdir_score(const char *dir, long *mt_out) {
    char p[TR_PATH + 32]; int sc = 0; long mt = 0, t;
    snprintf(p, sizeof p, "%.980s/out/train.log", dir); if (size_of(p) > 0) { sc += 4; if ((t = mtime_of(p)) > mt) mt = t; }
    snprintf(p, sizeof p, "%.980s/train.log", dir); if (size_of(p) > 0) { sc += 3; if ((t = mtime_of(p)) > mt) mt = t; }
    snprintf(p, sizeof p, "%.980s/eval", dir); if ((t = mtime_of(p))) { sc += 2; if (t > mt) mt = t; }
    snprintf(p, sizeof p, "%.980s/GEN_DONE", dir); if ((t = mtime_of(p))) { sc += 1; if (t > mt) mt = t; }
    snprintf(p, sizeof p, "%.980s/rows.log", dir); if ((t = mtime_of(p))) { sc += 1; if (t > mt) mt = t; }
    *mt_out = mt ? mt : mtime_of(dir);
    return sc;
}

static void parse_am_txt(const char *path, double *kld, double *same, double *smin) {
    size_t n = 0; char *t = tr_slurp(path, &n);
    if (!t) return;
    const char *q;
    if (kld && *kld <= RL_NONE / 2 && (q = strstr(t, "Mean KLD"))) {
        const char *eq = strchr(q, '=');
        if (eq) { const double v = atof(eq + 1); if (v > 0 && v < 10.0) *kld = v; }
    }
    if (same && *same <= RL_NONE / 2 && (q = strstr(t, "Same top token"))) {
        const char *eq = strchr(q, '=');
        if (eq) { const double v = atof(eq + 1); if (v > 0 && v <= 100.0) *same = v; }
    }
    if (smin && *smin <= RL_NONE / 2 && (q = strstr(t, "Σmin = "))) {
        const double v = atof(q + strlen("Σmin = "));
        if (v > 0 && v <= 1.0) *smin = v;
    }
    free(t);
}

static void read_rdir_meta(rl_round *r, const rdir_ent *rd) {
    char p[TR_PATH + 64], pat[32];
    snprintf(pat, sizeof pat, "r%d", r->n);
    if (!r->from[0]) {
        snprintf(p, sizeof p, "%.980s/data", rd->path);
        DIR *d = opendir(p); struct dirent *de;
        while (d && (de = readdir(d))) {
            const size_t L = strlen(de->d_name);
            if (L <= 4 || strcmp(de->d_name + L - 4, ".cfg")) continue;
            char cp[TR_PATH + 128]; snprintf(cp, sizeof cp, "%.960s/%.120s", p, de->d_name);
            size_t n = 0; char *t = tr_slurp(cp, &n);
            if (t) {
                for (char *ln = t, *nl; ln && *ln; ln = nl ? nl + 1 : NULL) {
                    nl = strchr(ln, '\n'); if (nl) *nl = 0;
                    if (!strncmp(ln, "init=", 5)) { path_tag(ln + 5, r->from, sizeof r->from); break; }
                }
                free(t);
            }
            if (r->from[0]) break;
        }
        if (d) closedir(d);
    }
    if (r->kld <= RL_NONE / 2 || r->same <= RL_NONE / 2 || r->smin <= RL_NONE / 2
        || r->wkld <= RL_NONE / 2 || r->wsame <= RL_NONE / 2) {
        char ev[TR_PATH + 32]; snprintf(ev, sizeof ev, "%.980s/eval", rd->path);
        DIR *d = opendir(ev); struct dirent *de;
        char best_cj[TR_PATH + 128] = "", best_wt[TR_PATH + 128] = "";
        long cj_mt = 0, wt_mt = 0; int cj_pri = -1, wt_pri = -1;
        while (d && (de = readdir(d))) {
            const size_t L = strlen(de->d_name);
            if (L <= 7 || strcmp(de->d_name + L - 7, ".am.txt")) continue;
            if (strstr(de->d_name, "_init") || strstr(de->d_name, "grclamp")) continue;
            char fp[TR_PATH + 128]; snprintf(fp, sizeof fp, "%.960s/%.120s", ev, de->d_name);
            const long mt = mtime_of(fp);
            const int pri = strstr(de->d_name, pat) ? 1 : 0;
            if (strstr(de->d_name, "code_judge")) {
                if (pri > cj_pri || (pri == cj_pri && mt > cj_mt)) { cj_pri = pri; cj_mt = mt; snprintf(best_cj, sizeof best_cj, "%s", fp); }
            } else if (strstr(de->d_name, "wt2")) {
                if (pri > wt_pri || (pri == wt_pri && mt > wt_mt)) { wt_pri = pri; wt_mt = mt; snprintf(best_wt, sizeof best_wt, "%s", fp); }
            }
        }
        if (d) closedir(d);
        if (best_cj[0]) parse_am_txt(best_cj, &r->kld, &r->same, &r->smin);
        if (best_wt[0]) parse_am_txt(best_wt, &r->wkld, &r->wsame, NULL);
    }
    if (!r->kind[0] && (r->steps > 0 || r->kld > RL_NONE / 2)) snprintf(r->kind, sizeof r->kind, "pt");
}

static int cmp_round(const void *a, const void *b) { return ((const rl_round *)a)->n - ((const rl_round *)b)->n; }

/* 正在跑的那一轮在哪一步: 料 → (FP 锚) → 装载与第 0 步评估 → 训练 → 判决(轮末评估 + 四把尺)。只看文件, 不看进程内部 */
static void live_phase(rl_state *s, const char *vl, vdir_ent *vd, int nv, rdir_ent *rd_arr, int nrd) {
    rl_round *r = NULL; vdir_ent *rvd = NULL;
    for (int i = 0; i < s->nr; i++) {
        if (s->r[i].verdict[0]) continue;
        vdir_ent *v = vdir_find(vd, nv, s->r[i].n);
        if (v && v->alive) { r = &s->r[i]; rvd = v; break; }
        if (!r || s->r[i].train_end > r->train_end || (s->r[i].train_end == r->train_end && s->r[i].n > r->n)) { r = &s->r[i]; rvd = v; }
    }
    if (!r) return;
    rdir_ent *rde = rdir_find(rd_arr, nrd, r->n);
    char rd[TR_PATH + 64], p[TR_PATH * 2];
    if (rde) snprintf(rd, sizeof rd, "%s", rde->path); else snprintf(rd, sizeof rd, "%.960s/r%03d", vl, r->n);
    s->live_n = r->n; snprintf(s->live_tag, sizeof s->live_tag, "%s", r->tag);
    s->live_eval0 = r->eval0;
    const char *ph = "data";
    if (rvd) {
        ph = "load";
        if (!strncmp(rvd->phase, "margin", 6) || !strncmp(rvd->phase, "eval", 4) || !strncmp(rvd->phase, "main", 4) || !strncmp(rvd->phase, "promote", 7)) ph = "judge";
        else if (r->steps > 0 || rvd->active) ph = "train";
        else if (rvd->phase[0] && strncmp(rvd->phase, "train", 5)) ph = "eval0";
        for (int i = s->ns - 1; i >= 0; i--) if (s->st[i].n == r->n) { s->live_step = s->st[i].step; s->live_loss = s->st[i].loss; break; }
        s->live_t = r->secs > RL_NONE / 2 ? r->secs : (rvd->train_start && time(NULL) > rvd->train_start ? (double)(time(NULL) - rvd->train_start) : 0);
        s->live_chunks = rvd->chunks;
        if (rvd->vstep) snprintf(s->live_mode, sizeof s->live_mode, "vstep");
    } else {
        snprintf(p, sizeof p, "%s/GEN_DONE", rd);
        const bool has_gen = mtime_of(p) > 0;
        snprintf(p, sizeof p, "%s/onpolicy/fp.log", rd);
        const bool has_fp = size_of(p) > 0;
        if (has_gen || has_fp || (r->train_end && r->train_end >= r->start)) {   /* 复验复用旧料, 没有本轮 GEN_DONE, 但已有训练日志或 FP 锚日志。 */
            ph = has_fp && !r->train_end ? "anchor" : "load";
            snprintf(p, sizeof p, "%s/fp/anchor.log", rd); const long an = mtime_of(p);
            snprintf(p, sizeof p, "%s/fp/teacher.ptf", rd);
            if (an && !mtime_of(p) && !r->train_end) ph = "anchor";
            if (r->train_end && (!r->start || r->train_end >= r->start)) {
                ph = r->steps ? (r->eval1 > RL_NONE / 2 ? "judge" : "train") : "eval0";
                for (int i = s->ns - 1; i >= 0; i--) if (s->st[i].n == r->n) { s->live_step = s->st[i].step; s->live_loss = s->st[i].loss; break; }
                s->live_t = r->secs > RL_NONE / 2 ? r->secs : 0;
            }
        }
    }
    snprintf(s->live_phase, sizeof s->live_phase, "%s", ph);
    s->live_since = r->start;
}

void rl_scan(rl_state *s) {
    rl_step *keep = s->st; memset(s, 0, sizeof *s); s->st = keep; s->live_eval0 = RL_NONE;
    clear_round(&s->base);
    char vl[TR_PATH + 64]; snprintf(vl, sizeof vl, "%.900s/gguf/go-onebit/evo/vloop", tr_root);
    read_ledger(s, vl);
    vdir_ent *vd = calloc(RL_MAX_ROUNDS, sizeof *vd); int nv = 0;
    rdir_ent *rd_arr = calloc(RL_MAX_ROUNDS, sizeof *rd_arr); int nrd = 0;
    /* 盘上已有料/实验目录(rNNN / rNNN-*)或复验目录(verify-vlNNN-*)但账本还没这一轮的也列出来 */
    DIR *d = opendir(vl); struct dirent *de;
    while (d && (de = readdir(d))) {
        if (de->d_name[0] == 'r' && de->d_name[1] >= '0' && de->d_name[1] <= '9') {
            char fp[TR_PATH]; snprintf(fp, sizeof fp, "%.700s/%.250s", vl, de->d_name);
            struct stat st; if (stat(fp, &st) || !S_ISDIR(st.st_mode)) continue;
            const int n = atoi(de->d_name + 1);
            if (n <= 0) continue;
            round_slot(s, n);
            if (rd_arr) {
                long mt = 0; const int sc = rdir_score(fp, &mt);
                rdir_ent *e = rdir_find(rd_arr, nrd, n);
                if (!e && nrd < RL_MAX_ROUNDS) { e = &rd_arr[nrd++]; e->n = n; e->score = -1; }
                if (e && (sc > e->score || (sc == e->score && mt > e->mt))) {
                    e->score = sc; e->mt = mt; snprintf(e->path, sizeof e->path, "%s", fp);
                }
            }
        } else if (vd && !strncmp(de->d_name, "verify-vl", 9) && de->d_name[9] >= '0' && de->d_name[9] <= '9') {
            char fp[TR_PATH]; snprintf(fp, sizeof fp, "%.700s/%.250s", vl, de->d_name);
            struct stat st; if (stat(fp, &st) || !S_ISDIR(st.st_mode)) continue;
            long mt = 0; const int sc = vdir_score(fp, &mt);
            if (sc <= 0) continue;
            const int n = atoi(de->d_name + 9);
            if (n <= 0) continue;
            round_slot(s, n);
            vdir_ent *e = vdir_find(vd, nv, n);
            if (!e && nv < RL_MAX_ROUNDS) { e = &vd[nv++]; e->n = n; }
            if (e && (sc > e->score || (sc == e->score && mt > e->mt))) {
                e->score = sc; e->mt = mt; snprintf(e->path, sizeof e->path, "%s", fp);
            }
        }
    }
    if (d) closedir(d);
    read_loop_log(s, vl);
    qsort(s->r, (size_t)s->nr, sizeof s->r[0], cmp_round);
    int cap = 0; s->ns = 0; free(s->st); s->st = NULL;
    bool v_alive = false;
    for (int i = 0; i < s->nr; i++) {
        rl_round *r = &s->r[i];
        rdir_ent *rde = rd_arr ? rdir_find(rd_arr, nrd, r->n) : NULL;
        char rd[TR_PATH + 64];
        if (rde) snprintf(rd, sizeof rd, "%s", rde->path); else snprintf(rd, sizeof rd, "%.960s/r%03d", vl, r->n);
        vdir_ent *v = vd ? vdir_find(vd, nv, r->n) : NULL;
        if (v) { read_verify_meta(r, v); if (v->alive) v_alive = true; }
        read_train_log(s, r, rde ? rde->path : NULL, &s->st, &s->ns, &cap);
        if (v && (r->steps == 0 || !r->verdict[0] || r->secs <= RL_NONE / 2)) read_verify_train_log(r, v, &s->st, &s->ns, &cap, r->steps == 0, !r->verdict[0]);
        if (rde) read_rdir_meta(r, rde);
        read_data_counts(r, rd); round_cost(rd, r);
        if (r->n == 1) { char p[TR_PATH * 2]; snprintf(p, sizeof p, "%s/q.log", rd); const long t = mtime_of(p); if (t && (!s->camp_start || t < s->camp_start)) s->camp_start = t; }
    }
    tr_procs p; tr_proc_scan(&p);   /* 单轮复验直接起训练器或包在 with_model_stopped_spark.sh 里, 判决时才进入 vstep_spark.sh。 */
    s->running = p.training || v_alive || tr_proc_kill("vstep_loop_spark.sh", 0) > 0
                 || tr_proc_kill("vstep_spark.sh", 0) > 0 || tr_proc_kill("with_model_stopped_spark.sh", 0) > 0;
    if (s->running) live_phase(s, vl, vd, nv, rd_arr, nrd);
    free(rd_arr); free(vd);
}
