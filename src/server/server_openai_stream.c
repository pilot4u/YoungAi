/* server_openai_stream.c — 机械拆分自 ds4_server.c (5629-5814, 6233-6579 行): OpenAI 流式输出。 */

#include "server_internal.h"
#include "server_openai_stream_tool.h"

void openai_stream_start(const request *r, openai_stream *st) {
    memset(st, 0, sizeof(*st));
    st->active = true;
    st->mode = ds4_think_mode_enabled(r->think_mode) ? OPENAI_STREAM_THINKING : OPENAI_STREAM_TEXT;
}


void openai_stream_free(openai_stream *st) {
    if (!st) return;
    openai_tool_stream_free(&st->tool);
}
bool openai_sse_stream_update(int fd, server *s, const request *r, const char *id,
                                     openai_stream *st,
                                     const char *raw, size_t raw_len,
                                     bool final) {
    if (!st->active || !raw) return true;

    if (st->mode == OPENAI_STREAM_THINKING) {
        if (!st->checked_think_prefix) {
            const char *open = "<think>";
            const size_t open_len = strlen(open);
            if (raw_len < open_len && !strncmp(raw, open, raw_len) && !final) {
                return true;
            }
            if (raw_len >= open_len && !strncmp(raw, open, open_len)) {
                st->emit_pos = open_len;
            }
            st->checked_think_prefix = true;
        }

        const char *close = strstr(raw + st->emit_pos, "</think>");
        size_t limit;
        if (close) {
            limit = (size_t)(close - raw);
        } else if (final) {
            limit = raw_len;
        } else {
            const size_t hold = strlen("</think>") - 1;
            limit = raw_len > hold ? raw_len - hold : st->emit_pos;
            limit = utf8_stream_safe_len(raw, st->emit_pos, limit, false);
        }

        if (limit > st->emit_pos) {
            if (!sse_chat_delta_n(fd, r, id, "reasoning_content",
                                  raw + st->emit_pos,
                                  limit - st->emit_pos)) return false;
            st->sent_reasoning = true;
            st->emit_pos = limit;
        }

        if (close) {
            st->emit_pos = (size_t)(close - raw) + strlen("</think>");
            st->mode = OPENAI_STREAM_TEXT;
        } else if (final) {
            st->mode = OPENAI_STREAM_SUPPRESS;
            return true;
        } else {
            return true;
        }
    }

    if (st->mode == OPENAI_STREAM_TEXT) {
        for (size_t cut; text_stream_stray_think(raw, st->emit_pos, raw_len, r->has_tools, &cut); st->emit_pos = cut + 8) {
            if (cut > st->emit_pos && !sse_chat_delta_n(fd, r, id, "content", raw + st->emit_pos, cut - st->emit_pos)) return false;
            if (cut > st->emit_pos) st->sent_content = true;
        }
        const char *tool = r->has_tools ? find_any_tool_start(raw + st->emit_pos) : NULL;
        size_t limit = text_stream_safe_limit(raw, st->emit_pos, raw_len,
                                              r->has_tools, final);

        if (limit > st->emit_pos) {
            if (!sse_chat_delta_n(fd, r, id, "content",
                                  raw + st->emit_pos,
                                  limit - st->emit_pos)) return false;
            st->sent_content = true;
            st->emit_pos = limit;
        }

        if (tool) {
            st->emit_pos = (size_t)(tool - raw);
            /* 工具块在生成期一律扣住: DSML 块可能先被流式认出调用头,
             * 最终解析却判整块无效(写坏的闭标签/参数)。 OpenAI 流没法撤回
             * 已露出的调用头, 因此结构化调用只在收尾解析通过后再发, 坏块
             * 退回正文而不是 error 事件(客户端不把正文当可重试的 API 错误)。 */
            st->mode = OPENAI_STREAM_SUPPRESS;
        } else if (final) {
            st->mode = OPENAI_STREAM_SUPPRESS;
        }
    }

    if (st->mode == OPENAI_STREAM_TOOL) {
        if (!openai_tool_stream_update(fd, s, r, id, &st->tool, raw, raw_len)) return false;
        if (!st->tool.active) st->mode = OPENAI_STREAM_SUPPRESS;
    }
    return true;
}

bool openai_sse_finish_live(int fd, server *s, const request *r, const char *id,
                                   openai_stream *st, const char *raw,
                                   size_t raw_len, const char *recovered_content,
                                   const tool_calls *calls,
                                   const char *finish, int prompt_tokens,
                                   int completion_tokens) {
    if (!openai_sse_stream_update(fd, s, r, id, st, raw, raw_len, true)) return false;
    /* 流上已经露出的调用必须与最终解析逐个对上(投影干净走完整块、个数相同); 对不上 = 客户端手里有服务端不认的调用,
     * 只能报错让它作废这一轮(OpenAI SDK 见 error 抛 APIError; 助理 model_llm.c 见 error 整轮不执行)。
     * 10-16 实撞: 模型写裸 </invoke>, 投影当时不认、最终解析也不认, 却已发出调用头和 "{", 收尾还报正常结束。
     * 标签规则两边同一套(server_dsml_alias.c)后正常输出不会走到这里, 剩下的是模型把块写坏了。 */
    const int ncalls = calls ? calls->len : 0;
    if (st->tool.emitted_any && (st->tool.state != DSML_TOOL_DONE || st->tool.index != ncalls)) {
        bool ok = sse_error_event(fd, r, "model produced a malformed tool call; the partial call already streamed is void") &&
                  send_all(fd, "data: [DONE]\n\n", 14);
        return ok;
    }
    /* 工具块还没露出任何调用就被最终解析否决(recovered_content 非空): 整段退回正文, 与非流式回的 content 一致。
     * 扣住的尾巴从流游标起补成 content(游标而非 recovered_content: 它从 <think> 起, 那段已作 reasoning 发过; 同 responses_sse_finish_live) */
    if (recovered_content && raw && !st->tool.emitted_any && st->emit_pos < raw_len) {
        if (!sse_chat_delta_n(fd, r, id, "content", raw + st->emit_pos, raw_len - st->emit_pos)) return false;
        st->sent_content = true;
        st->emit_pos = raw_len;
    }

    buf b = {0};
    long now = (long)time(NULL);
    if (calls && calls->len && !st->tool.emitted_any) {
        ds4_buf_printf(&b, "data: {\"id\":\"%s\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":", id, now);
        json_escape(&b, r->model);
        ds4_buf_puts(&b, ",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":");
        append_tool_call_deltas_json(&b, calls, id, &r->tool_orders);
        ds4_buf_puts(&b, "},\"finish_reason\":null}]}\n\n");
    }
    ds4_buf_printf(&b, "data: {\"id\":\"%s\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":", id, now);
    json_escape(&b, r->model);
    ds4_buf_puts(&b, ",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":");
    json_escape(&b, finish);
    ds4_buf_puts(&b, "}]}\n\n");

    bool ok = send_all(fd, b.ptr, b.len) &&
              sse_done(fd, r, id, prompt_tokens, completion_tokens);
    ds4_buf_free(&b);
    return ok;
}

bool request_uses_openai_live_stream(const request *r) {
    return r->stream && r->api == API_OPENAI && r->kind == REQ_CHAT;
}

bool request_uses_responses_live_stream(const request *r) {
    return r->stream && r->api == API_RESPONSES && r->kind == REQ_CHAT;
}

bool request_uses_structured_stream(const request *r) {
    return r->stream && (r->api == API_ANTHROPIC ||
                         r->api == API_RESPONSES ||
                         request_uses_openai_live_stream(r));
}
