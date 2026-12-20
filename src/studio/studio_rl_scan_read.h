/* studio_rl_scan_read.h — rl 页只读盘解析的共享接口(从 studio_rl_scan.c 拆出)。 */
#ifndef DS4_STUDIO_RL_SCAN_READ_H
#define DS4_STUDIO_RL_SCAN_READ_H

#include "studio_internal.h"
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>

#define BJ_OFFSET (8 * 3600)

typedef struct {
    int n, score, chunks; long mt, train_start;
    char path[TR_PATH], phase[48];
    bool alive, active, vstep;
} vdir_ent;

long bj_time(const char *s);
long iso_time(const char *s);
long mtime_of(const char *p);
long size_of(const char *p);
double cell_num(const char *c);
void path_tag(const char *p, char *out, size_t n);
const char *verdict_key(const char *v);
rl_round *round_slot(rl_state *s, int n);
void read_ledger(rl_state *s, const char *vl);
void read_loop_log(rl_state *s, const char *vl);
bool step_push(rl_step **st, int *ns, int *cap, rl_step v);
void read_train_log(rl_state *s, rl_round *r, const char *rdir, rl_step **st, int *ns, int *cap);
bool kv_num(const char *s, const char *key, double *out);
vdir_ent *vdir_find(vdir_ent *vd, int nv, int n);
int vdir_score(const char *dir, long *mt_out);
void read_verify_meta(rl_round *r, vdir_ent *vd);
void read_verify_train_log(rl_round *r, vdir_ent *vd, rl_step **st, int *ns, int *cap, bool want_steps, bool want_live);
void read_data_counts(rl_round *r, const char *rdir);
void clear_round(rl_round *r);
void round_cost(const char *rdir, rl_round *r);

#endif
