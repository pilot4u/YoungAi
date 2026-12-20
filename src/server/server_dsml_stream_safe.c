/* server_dsml_stream_safe.c — DSML 流式值的安全切长(从 server_dsml_stream.c 拆出)。 */

#include "server_internal.h"

size_t dsml_entity_stream_safe_len(const dsml_syntax *syn, const char *raw,
                                          size_t start, size_t limit) {
    static const char *ents[] = {"&amp;", "&lt;", "&gt;", "&quot;", "&apos;"};
    char sentinel[64];
    snprintf(sentinel, sizeof(sentinel), "&lt;%s", syn->param_end + 1);
    const char *raw_ents[] = {sentinel};
    const char **list = syn->entity_values ? ents : raw_ents;
    const size_t n = syn->entity_values ? sizeof(ents) / sizeof(ents[0]) : 1;
    const size_t max_ent = syn->entity_values ? 6 : strlen(sentinel);
    size_t scan = limit > start + max_ent ? limit - max_ent : start;
    for (size_t i = limit; i > scan; i--) {
        if (raw[i - 1] != '&') continue;
        size_t amp = i - 1;
        size_t tail = limit - amp;
        for (size_t ei = 0; ei < n; ei++) {
            size_t elen = strlen(list[ei]);
            if (tail < elen && !memcmp(raw + amp, list[ei], tail)) return amp;
        }
        break;
    }
    return limit;
}

size_t dsml_pseudo_value_stream_safe_len(const char *raw, size_t start,
                                               size_t raw_len, const dsml_syntax *syn,
                                               const char *name, bool is_string) {
    (void)name;   /* 完整闭标签由 update 先经 dsml_tag_close_find 认出; 这里只看还没写完的任意 <... 标签 */
    /* 伪 XML 参数的闭标签是 </名字>, 不是 syn->param_end: 值体尾巴停在 "</名字" 的前半截时扣住,
     * 也不发一个还没写完的任意 <... 标签(下一块才能判是不是闭标签)。完整闭标签由 update 先经 dsml_tag_close_find 认出。 */
    size_t limit = raw_len;
    size_t scan = raw_len > start + 64 ? raw_len - 64 : start;
    for (size_t i = raw_len; i > scan; i--) {
        if (raw[i - 1] != '<') continue;
        size_t marker = i - 1;
        if (memchr(raw + marker, '>', raw_len - marker) == NULL) limit = marker;
        break;
    }
    if (is_string) limit = dsml_entity_stream_safe_len(syn, raw, start, limit);
    return utf8_stream_safe_len(raw, start, limit, false);
}

size_t tool_param_value_stream_safe_len(const char *raw, size_t start,
                                               size_t raw_len, const dsml_syntax *syn,
                                               bool is_string) {
    size_t limit = raw_len;
    const size_t end_len = strlen(syn->param_end);   /* 两种闭标签里 DSML 的更长, 往回扫这么多就够 */
    size_t scan = raw_len > start + end_len ? raw_len - end_len : start;
    for (size_t i = raw_len; i > scan; i--) {
        if (raw[i - 1] != '<') continue;
        size_t marker = i - 1;
        if (dsml_param_close_partial(syn, raw, raw_len, marker, 1)) limit = marker;   /* 尾巴像闭标签的开头: 扣住不发 */
        break;
    }
    if (is_string) limit = dsml_entity_stream_safe_len(syn, raw, start, limit);
    return utf8_stream_safe_len(raw, start, limit, false);
}
