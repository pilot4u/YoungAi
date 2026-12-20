/* server_openai_stream_tool.h — OpenAI 工具调用流式输出接口(从 server_openai_stream.c 拆出)。 */
#ifndef DS4_SERVER_OPENAI_STREAM_TOOL_H
#define DS4_SERVER_OPENAI_STREAM_TOOL_H

#include "server_internal.h"

void openai_tool_stream_free(openai_tool_stream *ts);
bool openai_tool_stream_update(int fd, server *s, const request *r, const char *id,
                               openai_tool_stream *ts,
                               const char *raw, size_t raw_len);

#endif
