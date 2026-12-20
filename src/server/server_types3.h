/* server_types3.h — 服务器尾段共享类型/全局(从 server_types2.h 拆出)。 */

#ifndef DS4_SERVER_TYPES3_H
#define DS4_SERVER_TYPES3_H

typedef struct {
    bool inside;
    char tail[8]; /* Long enough for "</think>". */
    int tail_len;
} thinking_state;

/* ---- guided copy-constrained decode (tool-primer v1) ----------------------
 * Feasibility oracle for the primer's free-content regions: a candidate token
 * may be emitted iff its text bytes extend at least one active span of the
 * copy source (byte-level, so it is tokenizer-boundary agnostic). Before the
 * first emitted token any source offset may start a span (anchored mode
 * restricts starts to positions right after a \x01 separator — used for the
 * declared-tool-name list); afterwards only continuations of live spans
 * survive. Rationale: coding-agent tool argument values are almost always
 * verbatim spans of the prompt, while a 2-bit base model's free greedy
 * continuation of `parameter name="file_path">` is a documentation-style
 * placeholder ($FILE_PATH) — constraining decode turns "copy the value"
 * from a probability hope into a structural guarantee (fable5 判决链). */
/* 候选位置容量: 超过即停止搜集(server_primer.c 会打一次性 warning)。截断的后果
 * 不是崩, 而是位置集不全 → 可行续写被误判 infeasible → 走 best-logit 另选 token。 */
#define PRIMER_COPY_MAX_POS 64

typedef struct {
    const char *src;
    size_t      len;
    size_t      pos[PRIMER_COPY_MAX_POS];   /* offsets AFTER the matched prefix */
    int         n_pos;
    bool        anchored;    /* first token must start right after a \x01 */
    bool        started;
    bool        dead;        /* escape hatch tripped: constraint disabled */
} primer_copy;

typedef struct {
    char method[8];
    char path[256];
    char query[256]; char conv[64];   /* '?' 后面的原文; conv = X-DS4-Conversation(agent/session 归属, Pi skill 发) */
    bool accept_text;     /* 请求头 Accept 带 text/plain 或 application/openmetrics-text: Prometheus 抓取 /metrics 的问法 */
    char *body;
    size_t body_len;
} http_request;

typedef struct {
    server *srv;
    int fd;
} client_arg;

typedef struct {
    ds4_engine_options engine;
    const char *host;
    int port;
    int ctx_size;
    int batch_max;             /* --batch: 并发合批上限(0=关, 钳到 DS4_SERVER_BATCH_LANES) */
    bool tool_primer;
    bool force_nothink;
    int max_output_tokens;
    float dry_multiplier, dry_base; int dry_allowed_length;   /* 见 server_config 同名字段 */
    int default_tokens;
    const char *chdir_path;
    const char *trace_path;
    const char *render_list;   /* --render-anthropic <清单>: 不起服, 把清单里每个 Anthropic 请求体按部署同一套渲染成提示文本 + ids 就退出(server_main.c render_batch) */
    const char *asr_dir;       /* --asr: 语音识别模型目录(model.safetensors + config.json + tokenizer.json) */
    const char *kv_disk_dir;
    uint64_t kv_disk_space_mb;
    kv_cache_options kv_cache;
    bool kv_cache_reject_different_quant, kv_cache_shutdown_delete;
    bool disable_exact_dsml_tool_replay;
    int tool_memory_max_ids;
    bool enable_cors;
} server_config;

/* 跨文件全局 (定义在各自 .c 里) */

extern volatile sig_atomic_t g_stop_requested;

extern bool g_force_nothink;

/* --base-native: base 底模用母语骨架渲染(# User:/# Assistant:)替代 chat 角色帧。 */
extern int g_base_native;

/* --primer-compact: 引导注入只把语义锚点送进 KV(对外 text 仍是完整合法 DSML)。 */
extern bool g_primer_compact;

extern volatile sig_atomic_t g_listen_fd;

extern char *g_soul_text;

extern int g_knowledge_n;

extern int g_req_mode;

/* 解析侧四种写法都认; 渲染侧只用其中一种(dsml_render_syntax)。下标顺序与 server_dsml_stream.c 定义处一致。 */
enum { DSML_SYN_LONG, DSML_SYN_SHORT, DSML_SYN_PLAIN, DSML_SYN_SPACED, DSML_SYN_COUNT };
extern const dsml_syntax dsml_syntaxes[DSML_SYN_COUNT];

#endif /* DS4_SERVER_TYPES3_H */
