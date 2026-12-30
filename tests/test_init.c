// Regression tests for init.c background loading, rebuild transaction, preview errors.
#pragma warning(disable:4273)

#include "lilith_is_all_you_need.h"
BOOL WINAPI test_SetWindowPos(HWND, HWND, int, int, int, int, UINT);
BOOL WINAPI test_UpdateLayeredWindow(HWND, HDC, POINT*, SIZE*, HDC, POINT*, COLORREF, BLENDFUNCTION*, DWORD);
#define SetWindowPos test_SetWindowPos
#define UpdateLayeredWindow test_UpdateLayeredWindow
#include "init.c"
#undef SetWindowPos
#undef UpdateLayeredWindow

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, msg); } \
} while (0)

static BOOL WINAPI test_SetWindowPos(HWND hWnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
    (void)hWnd; (void)after; (void)x; (void)y; (void)cx; (void)cy; (void)flags;
    return TRUE;
}
static BOOL WINAPI test_UpdateLayeredWindow(HWND hWnd, HDC dst, POINT* pt, SIZE* sz,
                                            HDC src, POINT* spt, COLORREF key,
                                            BLENDFUNCTION* blend, DWORD flags) {
    (void)hWnd; (void)dst; (void)pt; (void)sz; (void)src; (void)spt; (void)key;
    (void)blend; (void)flags;
    return TRUE;
}

static wchar_t g_out_text[512];
static int g_out_count = 0;
void out(const wchar_t* str, int opt) {
    (void)opt;
    g_out_count++;
    if (str) StringCchCopyW(g_out_text, ARRAYSIZE(g_out_text), str);
    else g_out_text[0] = 0;
}

LRESULT CALLBACK lilith_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)hwnd; (void)msg; (void)wp; (void)lp;
    return 0;
}
INT_PTR CALLBACK dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)hwnd; (void)msg; (void)wp; (void)lp;
    return 0;
}

static bool make_dir(const wchar_t* path) {
    return CreateDirectoryW(path, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

static wchar_t g_root[MAX_PATH];

static void remove_tree(const wchar_t* path) {
    size_t n = wcslen(g_root);
    if (n == 0 || path == NULL) return;
    if (!(_wcsnicmp(path, g_root, n) == 0 && (path[n] == L'\\' || path[n] == L'\0'))) return;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) { DeleteFileW(path); return; }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        wchar_t pattern[MAX_PATH];
        StringCchPrintfW(pattern, MAX_PATH, L"%s\\*", path);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                wchar_t child[MAX_PATH];
                StringCchPrintfW(child, MAX_PATH, L"%s\\%s", path, fd.cFileName);
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(child);
                    else DeleteFileW(child);
                }
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(child);
                else DeleteFileW(child);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(path);
    }
    else DeleteFileW(path);
}

static bool write_bmp(const wchar_t* path) {
    #pragma pack(push, 1)
    struct {
        unsigned short bfType;
        unsigned int bfSize;
        unsigned short r1, r2;
        unsigned int bfOffBits;
        unsigned int biSize;
        int biWidth, biHeight;
        unsigned short biPlanes, biBitCount;
        unsigned int biCompression, biSizeImage;
        int biXPelsPerMeter, biYPelsPerMeter;
        unsigned int biClrUsed, biClrImportant;
    } hdr;
    #pragma pack(pop)
    unsigned char pixels[8 * 8 * 3];
    for (int i = 0; i < 8 * 8; i++) {
        pixels[i * 3 + 0] = (unsigned char)(i * 7);       // B
        pixels[i * 3 + 1] = (unsigned char)(200 - i);     // G
        pixels[i * 3 + 2] = (unsigned char)(i * 3);       // R
    }
    ZeroMemory(&hdr, sizeof(hdr));
    hdr.bfType = 0x4D42; // 'BM'
    hdr.bfSize = (unsigned int)(sizeof(hdr) + sizeof(pixels));
    hdr.bfOffBits = sizeof(hdr);
    hdr.biSize = 40;
    hdr.biWidth = 8;
    hdr.biHeight = 8;
    hdr.biPlanes = 1;
    hdr.biBitCount = 24;
    hdr.biSizeImage = sizeof(pixels);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, &hdr, sizeof(hdr), &written, NULL);
    if (ok) ok = WriteFile(h, pixels, sizeof(pixels), &written, NULL);
    CloseHandle(h);
    return ok != FALSE;
}

static void setup_ctx(struct context* ctx, HDC* out_dc) {
    ZeroMemory(ctx, sizeof(*ctx));
    ctx->scale_percent = 100;
    ctx->window_x = 0; ctx->window_y = 0;
    ctx->window_hwnd = (HWND)(ULONG_PTR)0x1234; // SetWindowPos/UpdateLayeredWindow are stubbed
    ctx->hdc = CreateCompatibleDC(NULL);
    *out_dc = ctx->hdc;
}

static void teardown_ctx(struct context* ctx, HDC dc) {
    if (ctx->bitmap) DeleteObject(ctx->bitmap);
    if (ctx->img_pixels) stbi_image_free(ctx->img_pixels);
    if (dc) DeleteDC(dc);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc; (void)argv;
    wchar_t dir[MAX_PATH];
    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp) == 0) return 2;
    StringCchPrintfW(dir, MAX_PATH, L"%sjyb_test_init_%lu_%lu", tmp,
                     (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount64());
    StringCchCopyW(g_root, MAX_PATH, dir);
    make_dir(dir);
    wchar_t bmp_path[MAX_PATH], missing_path[MAX_PATH], dir_as_path[MAX_PATH];
    StringCchPrintfW(bmp_path, MAX_PATH, L"%s\\valid.bmp", dir);
    StringCchPrintfW(missing_path, MAX_PATH, L"%s\\missing.png", dir);
    StringCchPrintfW(dir_as_path, MAX_PATH, L"%s.directory", dir);
    make_dir(dir_as_path);
    CHECK(write_bmp(bmp_path), "write valid test BMP");

    // 1) Missing custom path at startup: fall back to built-in image, preserve configured path.
    struct context ctx; HDC dc = NULL;
    setup_ctx(&ctx, &dc);
    StringCchCopyW(ctx.background_path, MAX_PATH, missing_path);
    ctx.scale_percent = 10;
    CHECK(load_background_image(&ctx) == true, "missing custom image falls back to built-in");
    CHECK(ctx.img_pixels != NULL && ctx.img_x > 0 && ctx.img_y > 0, "fallback image loaded");
    CHECK(wcscmp(ctx.background_path, missing_path) == 0, "configured path preserved for disk consistency");
    teardown_ctx(&ctx, dc);

    // 2) Unreadable path (directory) at startup also falls back safely.
    setup_ctx(&ctx, &dc);
    StringCchCopyW(ctx.background_path, MAX_PATH, dir_as_path);
    ctx.scale_percent = 10;
    CHECK(load_background_image(&ctx) == true, "directory path falls back to built-in");
    CHECK(wcscmp(ctx.background_path, dir_as_path) == 0, "directory path preserved");
    teardown_ctx(&ctx, dc);

    // 3) Valid custom image loads with expected dimensions and scale.
    setup_ctx(&ctx, &dc);
    StringCchCopyW(ctx.background_path, MAX_PATH, bmp_path);
    ctx.scale_percent = 100;
    CHECK(load_background_image(&ctx) == true, "valid custom image loads");
    CHECK(ctx.img_x == 8 && ctx.img_y == 8 && ctx.img_pixels != NULL, "custom image natural size");
    teardown_ctx(&ctx, dc);

    setup_ctx(&ctx, &dc);
    StringCchCopyW(ctx.background_path, MAX_PATH, bmp_path);
    ctx.scale_percent = 200;
    CHECK(load_background_image(&ctx) == true, "scaled custom image loads");
    CHECK(ctx.img_x == 16 && ctx.img_y == 16, "custom image scaled 200%");
    teardown_ctx(&ctx, dc);

    // 4) Rebuild with missing custom path fails transactionally: old image kept, values restored.
    setup_ctx(&ctx, &dc);
    StringCchCopyW(ctx.committed_background_path, MAX_PATH, bmp_path);
    ctx.committed_scale_percent = 100;
    StringCchCopyW(ctx.background_path, MAX_PATH, bmp_path);
    ctx.scale_percent = 100;
    CHECK(load_background_image(&ctx) == true, "seed old background");
    unsigned char* old_pixels = ctx.img_pixels;
    int old_w = ctx.img_x, old_h = ctx.img_y;
    unsigned char first_pixel[4];
    CHECK(old_pixels != NULL, "seed image supplies pixels for rollback");
    if (!old_pixels) {
        teardown_ctx(&ctx, dc);
        remove_tree(dir);
        return 1;
    }
    memcpy(first_pixel, old_pixels, 4);
    ctx.window_width = old_w;
    ctx.window_height = old_h;
    // Simulate control_panel.c having written new edit values before calling rebuild.
    StringCchCopyW(ctx.background_path, MAX_PATH, missing_path);
    ctx.scale_percent = 150;
    CHECK(rebuild_background(&ctx) == false, "rebuild rejects missing image");
    CHECK(ctx.img_pixels == old_pixels && ctx.img_x == old_w && ctx.img_y == old_h,
          "failed rebuild preserves old pixels and dimensions");
    CHECK(ctx.img_pixels && memcmp(ctx.img_pixels, first_pixel, 4) == 0, "old pixel content untouched");
    CHECK(wcscmp(ctx.background_path, bmp_path) == 0 && ctx.scale_percent == 100,
          "failed rebuild restores committed path/scale");
    CHECK(ctx.window_width == old_w && ctx.window_height == old_h,
          "window size not corrupted on failed rebuild");
    // Retry with valid new image succeeds and swaps DIB.
    StringCchCopyW(ctx.background_path, MAX_PATH, bmp_path);
    ctx.scale_percent = 200;
    CHECK(rebuild_background(&ctx) == true, "rebuild with valid image succeeds");
    CHECK(ctx.img_x == 16 && ctx.img_y == 16 && ctx.img_pixels != NULL, "rebuild updates image size");
    CHECK(ctx.img_pixels != old_pixels, "rebuild replaces old pixel buffer");
    CHECK(ctx.bitmap != NULL && ctx.bits != NULL, "rebuild installs new DIB");
    CHECK(ctx.window_width == 16 && ctx.window_height == 16, "window size follows new image");
    teardown_ctx(&ctx, dc);

    // 5) Preview of missing/unreadable path fails explicitly instead of silently using built-in.
    g_out_count = 0; g_out_text[0] = 0;
    show_preview_window(missing_path, 100);
    CHECK(g_out_count == 1 && wcsstr(g_out_text, L"预览失败") != NULL &&
          wcsstr(g_out_text, L"无法加载") != NULL, "preview missing image reports failure");
    g_out_count = 0; g_out_text[0] = 0;
    show_preview_window(dir_as_path, 100);
    CHECK(g_out_count == 1 && wcsstr(g_out_text, L"预览失败") != NULL, "preview directory path reports failure");

    remove_tree(dir);
    printf("test_init: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
