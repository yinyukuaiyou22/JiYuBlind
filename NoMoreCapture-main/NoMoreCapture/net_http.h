#pragma once

#include <windows.h>
#include <stdbool.h>

struct jyb_http_resp {
    DWORD status;
    char* body;        /* NUL 结尾，可为 NULL；调用方用 jyb_http_resp_free 释放 */
    DWORD body_len;
    char  sig[512];    /* 响应头 X-JYB-Sig（base64 签名） */
};

void jyb_http_resp_free(struct jyb_http_resp* r);

/* 通用同步 HTTP(S) 请求：只允许 HTTPS；http 仅允许 localhost/127.0.0.1 便于测试。
   headers 为宽字符头部文本（每行以 \r\n 结尾，可为空）。
   成功发出并收到响应返回 true（哪怕 HTTP 状态是 4xx/5xx），失败返回 false 并写 out_err。 */
bool jyb_http_request(const wchar_t* method,
                      const wchar_t* url,
                      const wchar_t* headers,
                      const void* body,
                      DWORD body_len,
                      DWORD timeout_ms,
                      DWORD max_body,
                      struct jyb_http_resp* out,
                      DWORD* out_err);

bool jyb_http_get(const wchar_t* url, const wchar_t* headers, DWORD timeout_ms,
                  DWORD max_body, struct jyb_http_resp* out, DWORD* out_err);

bool jyb_http_post(const wchar_t* url, const wchar_t* headers, const void* body,
                   DWORD body_len, DWORD timeout_ms, DWORD max_body,
                   struct jyb_http_resp* out, DWORD* out_err);
