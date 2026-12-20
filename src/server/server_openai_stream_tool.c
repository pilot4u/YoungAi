/* server_openai_stream_tool.c — OpenAI 工具调用流式输出(从 server_openai_stream.c 拆出)。 */

#include "server_internal.h"
#include "server_openai_stream_tool.h"

void openai_tool_stream_free(openai_tool_stream *ts) {
    if (!ts) return;
    for (int i = 0; i < ts->ids_cap; i++) free(ts->ids[i]);
    free(ts->ids);
    ts->ids = NULL;
    ts->ids_cap = 0;
}
bool openai_tool_stream_has_id(const openai_tool_stream *ts,
                                      const char *id, int upto) {
    if (!ts || !id || !id[0]) return false;
    if (upto > ts->ids_cap) upto = ts->ids_cap;
    for (int i = 0; i < upto; i++) {
        if (ts->ids[i] && !strcmp(ts->ids[i], id)) return true;
    }
    return false;
}

const char *openai_tool_stream_id(server *s, openai_tool_stream *ts,
                                         int index) {
    if (!ts || index < 0) return "";
    if (index >= ts->ids_cap) {
        int old = ts->ids_cap;
        int cap = old ? old : 4;
        while (cap <= index) cap *= 2;
        ts->ids = xrealloc(ts->ids, (size_t)cap * sizeof(ts->ids[0]));
        memset(ts->ids + old, 0, (size_t)(cap - old) * sizeof(ts->ids[0]));
        ts->ids_cap = cap;
    }
    if (!ts->ids[index]) {
        char id[64];
        for (;;) {
            random_tool_id(id, sizeof(id), API_OPENAI);
            if (!openai_tool_stream_has_id(ts, id, index) &&
                !tool_memory_has_id(s, id)) break;
        }
        ts->ids[index] = xstrdup(id);
    }
    return ts->ids[index];
}

bool sse_chat_delta_n(int fd, const request *r, const char *id,
                             const char *field, const char *text, size_t len) {
    if (len == 0) return true;
    buf b = {0};
    long now = (long)time(NULL);
    ds4_buf_printf(&b, "data: {\"id\":\"%s\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":", id, now);
    json_escape(&b, r->model);
    ds4_buf_puts(&b, ",\"choices\":[{\"index\":0,\"delta\":{");
    json_escape(&b, field);
    ds4_buf_putc(&b, ':');
    json_escape_n(&b, text, len);
    ds4_buf_puts(&b, "},\"finish_reason\":null}]}\n\n");
    bool ok = send_all(fd, b.ptr, b.len);
    ds4_buf_free(&b);
    return ok;
}

/* OpenAI clients can consume function.arguments as a stream of JSON text
 * fragments.  DS4 generates XML-ish DSML instead, so this parser switches to a
 * hidden tool mode at <...tool_calls>, emits the tool header once the invoke tag
 * is complete, then translates each parameter body into argument deltas while
 * holding only tiny tails for partial closing tags, UTF-8, and DSML entities. */
bool sse_chat_tool_call_start_delta(int fd, const request *r, const char *id,
                                           int index, const char *tool_id,
                                           const char *name) {
    buf b = {0};
    long now = (long)time(NULL);
    ds4_buf_printf(&b, "data: {\"id\":\"%s\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":", id, now);
    json_escape(&b, r->model);
    ds4_buf_puts(&b, ",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":");
    ds4_buf_printf(&b, "%d", index);
    ds4_buf_puts(&b, ",\"id\":");
    json_escape(&b, tool_id ? tool_id : "");
    ds4_buf_puts(&b, ",\"type\":\"function\",\"function\":{\"name\":");
    json_escape(&b, name ? name : "");
    ds4_buf_puts(&b, ",\"arguments\":\"\"}}]},\"finish_reason\":null}]}\n\n");
    bool ok = send_all(fd, b.ptr, b.len);
    ds4_buf_free(&b);
    return ok;
}

bool sse_chat_tool_call_args_delta_n(int fd, const request *r, const char *id,
                                            int index, const char *text, size_t len) {
    if (len == 0) return true;
    buf b = {0};
    long now = (long)time(NULL);
    ds4_buf_printf(&b, "data: {\"id\":\"%s\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":", id, now);
    json_escape(&b, r->model);
    ds4_buf_puts(&b, ",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":");
    ds4_buf_printf(&b, "%d", index);
    ds4_buf_puts(&b, ",\"function\":{\"arguments\":");
    json_escape_n(&b, text, len);
    ds4_buf_puts(&b, "}}]},\"finish_reason\":null}]}\n\n");
    bool ok = send_all(fd, b.ptr, b.len);
    ds4_buf_free(&b);
    return ok;
}

bool raw_full_lit(const char *raw, size_t raw_len, size_t pos, const char *lit) {
    size_t n = strlen(lit);
    return pos <= raw_len && raw_len - pos >= n && !memcmp(raw + pos, lit, n);
}

bool raw_partial_lit(const char *raw, size_t raw_len, size_t pos, const char *lit) {
    size_t n = strlen(lit);
    if (pos > raw_len || raw_len - pos >= n) return false;
    return !memcmp(raw + pos, lit, raw_len - pos);
}

bool raw_partial_any(const char *raw, size_t raw_len, size_t pos,
                            const char *a, const char *b) {
    return raw_partial_lit(raw, raw_len, pos, a) || raw_partial_lit(raw, raw_len, pos, b);
}

const char *find_lit_bounded(const char *s, size_t n, const char *lit) {
    size_t m = strlen(lit);
    if (m == 0) return s;
    if (n < m) return NULL;
    for (size_t i = 0; i <= n - m; i++) {
        if (!memcmp(s + i, lit, m)) return s + i;
    }
    return NULL;
}

bool openai_tool_emit_args_fragment(int fd, const request *r, const char *id,
                                           openai_tool_stream *ts,
                                           const char *text, size_t len) {
    return sse_chat_tool_call_args_delta_n(fd, r, id, ts->index, text, len);
}

bool openai_tool_emit_string_value(int fd, const request *r, const char *id,
                                          openai_tool_stream *ts,
                                          const char *text, size_t len) {
    if (len == 0) return true;
    char *raw = xstrndup(text, len);
    char *unescaped = dsml_value_unescape(ts->syn, raw);
    buf frag = {0};
    json_escape_fragment_n(&frag, unescaped, strlen(unescaped));
    bool ok = openai_tool_emit_args_fragment(fd, r, id, ts, frag.ptr ? frag.ptr : "", frag.len);
    ds4_buf_free(&frag);
    free(unescaped);
    free(raw);
    return ok;
}

bool openai_tool_emit_param_prefix(int fd, const request *r, const char *id,
                                          openai_tool_stream *ts,
                                          const char *name, bool is_string) {
    buf frag = {0};
    if (ts->first_param) ts->first_param = false;
    else ds4_buf_putc(&frag, ',');
    json_escape(&frag, name ? name : "");
    ds4_buf_putc(&frag, ':');
    if (is_string) ds4_buf_putc(&frag, '"');
    bool ok = openai_tool_emit_args_fragment(fd, r, id, ts, frag.ptr ? frag.ptr : "", frag.len);
    ds4_buf_free(&frag);
    return ok;
}

bool openai_tool_stream_init(openai_tool_stream *ts, const char *raw,
                                    size_t raw_len, size_t pos) {
    openai_tool_stream_free(ts);
    memset(ts, 0, sizeof(*ts));
    ts->active = true;
    ts->state = DSML_TOOL_BETWEEN_INVOKES;
    for (int i = 0; i < DSML_SYN_COUNT; i++) {
        if (raw_full_lit(raw, raw_len, pos, dsml_syntaxes[i].tool_calls_start)) {
            ts->syn = &dsml_syntaxes[i];
            ts->parse_pos = pos + strlen(ts->syn->tool_calls_start);
            return true;
        }
    }
    ts->active = false;
    ts->state = DSML_TOOL_ERROR;
    return false;
}

bool openai_tool_stream_fail(openai_tool_stream *ts) {
    ts->active = false;
    ts->state = DSML_TOOL_ERROR;
    return true;
}

bool openai_tool_start_invoke(int fd, server *s, const request *r, const char *id,
                                     openai_tool_stream *ts,
                                     const char *raw, size_t raw_len) {
    char *name = NULL;
    size_t tag_end_pos = 0;
    if (raw_full_lit(raw, raw_len, ts->parse_pos, ts->syn->invoke_start)) {
        const char *tag_end = memchr(raw + ts->parse_pos, '>', raw_len - ts->parse_pos);
        if (!tag_end) return true;
        char *tag = xstrndup(raw + ts->parse_pos, (size_t)(tag_end - (raw + ts->parse_pos) + 1));
        name = dsml_attr(tag, "name");
        free(tag);
        if (!name) return openai_tool_stream_fail(ts);
        tag_end_pos = (size_t)(tag_end - raw) + 1;
    } else {
        /* 伪 XML invoke 开标签: <lightpanda_search">(名字后一个多余 " 再 >), 与最终解析同一套标签规则 */
        char pseudo_name[64]; size_t pseudo_end = 0;
        if (!dsml_tag_open_at(raw, raw_len, ts->parse_pos, pseudo_name, sizeof pseudo_name, &pseudo_end))
            return openai_tool_stream_fail(ts);
        name = xstrdup(pseudo_name);
        tag_end_pos = pseudo_end;   /* dsml_tag_open_at 的 end_out 是缓冲里的绝对下标, 不是相对长度 */
        ts->pseudo_invoke = true;
        snprintf(ts->invoke_name, sizeof ts->invoke_name, "%s", pseudo_name);
    }

    const char *tool_id = openai_tool_stream_id(s, ts, ts->index);
    bool ok = sse_chat_tool_call_start_delta(fd, r, id, ts->index, tool_id, name) &&
              openai_tool_emit_args_fragment(fd, r, id, ts, "{", 1);
    free(name);
    if (!ok) return false;

    ts->emitted_any = true;
    ts->args_open = true;
    ts->first_param = true;
    ts->parse_pos = tag_end_pos;
    ts->state = DSML_TOOL_BETWEEN_PARAMS;
    return true;
}

bool openai_tool_start_param(int fd, const request *r, const char *id,
                                    openai_tool_stream *ts,
                                    const char *raw, size_t raw_len) {
    char *name = NULL;
    char *is_string = NULL;
    size_t tag_end_pos = 0;
    if (dsml_param_open_len(ts->syn, raw + ts->parse_pos)) {
        const char *tag_end = memchr(raw + ts->parse_pos, '>', raw_len - ts->parse_pos);
        if (!tag_end) return true;
        char *tag = xstrndup(raw + ts->parse_pos, (size_t)(tag_end - (raw + ts->parse_pos) + 1));
        name = dsml_attr(tag, "name");
        is_string = dsml_attr(tag, "string");
        free(tag);
        if (!name) {
            free(is_string);
            return openai_tool_stream_fail(ts);
        }
        tag_end_pos = (size_t)(tag_end - raw) + 1;
    } else {
        /* 伪 XML 参数开标签 <query>: 无 name/string 属性 -> 参数名就是标签名, string=true */
        char pseudo_name[64]; size_t pseudo_end = 0;
        if (!dsml_tag_open_at(raw, raw_len, ts->parse_pos, pseudo_name, sizeof pseudo_name, &pseudo_end))
            return openai_tool_stream_fail(ts);
        name = xstrdup(pseudo_name);
        is_string = xstrdup("true");
        tag_end_pos = pseudo_end;   /* dsml_tag_open_at 的 end_out 是缓冲里的绝对下标, 不是相对长度 */
        ts->pseudo_param = true;
        snprintf(ts->param_name, sizeof ts->param_name, "%s", pseudo_name);
    }
    bool string_value = !is_string || !strcmp(is_string, "true");   /* 缺 string 属性 = 字符串(与最终解析器一致) */
    bool ok = openai_tool_emit_param_prefix(fd, r, id, ts, name, string_value);
    free(name);
    free(is_string);
    if (!ok) return false;

    ts->param_is_string = string_value;
    ts->parse_pos = tag_end_pos;
    ts->state = DSML_TOOL_PARAM_VALUE;
    return true;
}

bool openai_tool_finish_param(int fd, const request *r, const char *id,
                                     openai_tool_stream *ts,
                                     const char *raw, size_t value_end, size_t end_len) {
    if (value_end > ts->parse_pos) {
        bool ok = ts->param_is_string ?
            openai_tool_emit_string_value(fd, r, id, ts, raw + ts->parse_pos,
                                          value_end - ts->parse_pos) :
            openai_tool_emit_args_fragment(fd, r, id, ts, raw + ts->parse_pos,
                                           value_end - ts->parse_pos);
        if (!ok) return false;
    }
    if (ts->param_is_string &&
        !openai_tool_emit_args_fragment(fd, r, id, ts, "\"", 1)) return false;
    ts->parse_pos = value_end + end_len;
    ts->state = DSML_TOOL_BETWEEN_PARAMS;
    return true;
}

bool openai_tool_stream_update(int fd, server *s, const request *r, const char *id,
                                      openai_tool_stream *ts,
                                      const char *raw, size_t raw_len) {
    while (ts->active && ts->parse_pos < raw_len) {
        if (ts->state == DSML_TOOL_BETWEEN_INVOKES) {
            while (ts->parse_pos < raw_len && isspace((unsigned char)raw[ts->parse_pos])) ts->parse_pos++;
            if (ts->parse_pos >= raw_len) return true;
            if (raw_full_lit(raw, raw_len, ts->parse_pos, ts->syn->tool_calls_end)) {
                ts->parse_pos += strlen(ts->syn->tool_calls_end);
                ts->active = false;
                ts->state = DSML_TOOL_DONE;
                return true;
            }
            if (raw_partial_any(raw, raw_len, ts->parse_pos, ts->syn->tool_calls_end, ts->syn->invoke_start)) return true;
            if (raw_full_lit(raw, raw_len, ts->parse_pos, ts->syn->invoke_start)) {
                size_t before_pos = ts->parse_pos;
                dsml_tool_stream_state before_state = ts->state;
                if (!openai_tool_start_invoke(fd, s, r, id, ts, raw, raw_len)) return false;
                if (ts->parse_pos == before_pos && ts->state == before_state) return true;
                continue;
            }
            /* 伪 XML invoke 开标签 <lightpanda_search">: 与最终解析同一套标签规则 */
            if (dsml_tag_open_at(raw, raw_len, ts->parse_pos, ts->invoke_name, sizeof ts->invoke_name, NULL)) {
                ts->pseudo_invoke = true;
                size_t before_pos = ts->parse_pos;
                dsml_tool_stream_state before_state = ts->state;
                if (!openai_tool_start_invoke(fd, s, r, id, ts, raw, raw_len)) return false;
                if (ts->parse_pos == before_pos && ts->state == before_state) return true;
                continue;
            }
            if (dsml_tag_open_partial(raw, raw_len, ts->parse_pos)) return true;
            return openai_tool_stream_fail(ts);
        }

        if (ts->state == DSML_TOOL_BETWEEN_PARAMS) {
            while (ts->parse_pos < raw_len && isspace((unsigned char)raw[ts->parse_pos])) ts->parse_pos++;
            if (ts->parse_pos >= raw_len) return true;
            const size_t invoke_close = dsml_invoke_close_len(ts->syn, raw, raw_len, ts->parse_pos);   /* 与最终解析同一套标签规则(server_dsml_alias.c) */
            char pseudo_close[64]; size_t pseudo_close_len = 0;
            const bool pseudo_invoke_close =
                dsml_tag_close_at(raw, raw_len, ts->parse_pos, pseudo_close, sizeof pseudo_close, &pseudo_close_len) &&
                ts->pseudo_invoke && !strcmp(pseudo_close, ts->invoke_name);
            if (invoke_close || pseudo_invoke_close || dsml_calls_end_at(ts->syn, raw, raw_len, ts->parse_pos)) {   /* 块闭合直接到了 = 隐式 invoke 闭合, 游标不动 */
                if (ts->args_open &&
                    !openai_tool_emit_args_fragment(fd, r, id, ts, "}", 1)) return false;
                ts->args_open = false;
                if (invoke_close) ts->parse_pos += invoke_close;   /* 相对长度 */
                else if (pseudo_invoke_close) ts->parse_pos = pseudo_close_len;   /* dsml_tag_close_at 的 end_out 是绝对下标 */
                /* 块闭合(隐式 invoke 闭合)不前进, 由外层 BETWEEN_INVOKES 收块 */
                ts->index++;
                ts->pseudo_invoke = false;
                ts->state = DSML_TOOL_BETWEEN_INVOKES;
                continue;
            }
            if (dsml_invoke_close_partial(ts->syn, raw, raw_len, ts->parse_pos) || dsml_param_open_partial(ts->syn, raw, raw_len, ts->parse_pos) ||
                dsml_calls_end_partial(ts->syn, raw, raw_len, ts->parse_pos) ||
                dsml_tag_close_partial(raw, raw_len, ts->parse_pos) ||
                dsml_tag_open_partial(raw, raw_len, ts->parse_pos)) return true;
            if (dsml_param_open_full(ts->syn, raw, raw_len, ts->parse_pos)) {
                size_t before_pos = ts->parse_pos;
                dsml_tool_stream_state before_state = ts->state;
                if (!openai_tool_start_param(fd, r, id, ts, raw, raw_len)) return false;
                if (ts->parse_pos == before_pos && ts->state == before_state) return true;
                continue;
            }
            /* 伪 XML 参数开标签 <query>: 参数名就是标签名, string=true(与最终解析同一套标签规则) */
            if (dsml_tag_open_at(raw, raw_len, ts->parse_pos, ts->param_name, sizeof ts->param_name, NULL)) {
                ts->pseudo_param = true;
                size_t before_pos = ts->parse_pos;
                dsml_tool_stream_state before_state = ts->state;
                if (!openai_tool_start_param(fd, r, id, ts, raw, raw_len)) return false;
                if (ts->parse_pos == before_pos && ts->state == before_state) return true;
                continue;
            }
            return openai_tool_stream_fail(ts);
        }

        if (ts->state == DSML_TOOL_PARAM_VALUE) {
            size_t end_len = 0;
            const char *end = ts->pseudo_param ?
                dsml_tag_close_find(raw + ts->parse_pos, raw_len - ts->parse_pos,
                                    ts->param_name, &end_len) :
                dsml_param_close_find(ts->syn, raw + ts->parse_pos,
                                      raw_len - ts->parse_pos, &end_len);
            if (end) {
                if (!openai_tool_finish_param(fd, r, id, ts, raw,
                                              (size_t)(end - raw), end_len)) return false;
                ts->pseudo_param = false;
                continue;
            }
            size_t limit = ts->pseudo_param ?
                dsml_pseudo_value_stream_safe_len(raw, ts->parse_pos, raw_len,
                                                  ts->syn, ts->param_name, ts->param_is_string) :
                tool_param_value_stream_safe_len(raw, ts->parse_pos,
                                                 raw_len, ts->syn,
                                                 ts->param_is_string);
            if (limit > ts->parse_pos) {
                bool ok = ts->param_is_string ?
                    openai_tool_emit_string_value(fd, r, id, ts, raw + ts->parse_pos,
                                                  limit - ts->parse_pos) :
                    openai_tool_emit_args_fragment(fd, r, id, ts, raw + ts->parse_pos,
                                                   limit - ts->parse_pos);
                if (!ok) return false;
                ts->parse_pos = limit;
            }
            return true;
        }

        return true;
    }
    return true;
}

