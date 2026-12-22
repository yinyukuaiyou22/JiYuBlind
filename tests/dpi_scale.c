#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static const UINT32 g_dpi_vals[] = { 100,125,150,175,200,225,250,300,350,400,450,500 };

enum { DI_GET_DPI_SCALE = -3, DI_SET_DPI_SCALE = -4 };

typedef struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    INT32 minScaleRel;
    INT32 curScaleRel;
    INT32 maxScaleRel;
} DPI_GET;

typedef struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    INT32 scaleRel;
} DPI_SET;

static int dpi_get_index(UINT32 pct) {
    for (int i = 0; i < (int)(sizeof(g_dpi_vals)/sizeof(g_dpi_vals[0])); i++) {
        if (g_dpi_vals[i] == pct) return i;
    }
    return -1;
}

static int get_scale_info(LUID adapter, UINT32 source, int* minRel, int* curRel, int* maxRel) {
    DPI_GET g;
    ZeroMemory(&g, sizeof(g));
    g.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)DI_GET_DPI_SCALE;
    g.header.size = (UINT32)sizeof(g);
    g.header.adapterId = adapter;
    g.header.id = source;
    LONG rc = DisplayConfigGetDeviceInfo(&g.header);
    if (rc != ERROR_SUCCESS) return 0;
    *minRel = g.minScaleRel;
    *curRel = g.curScaleRel;
    *maxRel = g.maxScaleRel;
    return 1;
}

int main(int argc, char** argv) {
    UINT32 num_paths = 0, num_modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &num_paths, &num_modes) != ERROR_SUCCESS) {
        printf("GetDisplayConfigBufferSizes failed\n");
        return 2;
    }
    DISPLAYCONFIG_PATH_INFO* paths = (DISPLAYCONFIG_PATH_INFO*)calloc(num_paths, sizeof(DISPLAYCONFIG_PATH_INFO));
    DISPLAYCONFIG_MODE_INFO* modes = (DISPLAYCONFIG_MODE_INFO*)calloc(num_modes, sizeof(DISPLAYCONFIG_MODE_INFO));
    if (!paths || !modes) return 2;
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &num_paths, paths, &num_modes, modes, NULL) != ERROR_SUCCESS) {
        printf("QueryDisplayConfig failed\n");
        return 2;
    }
    int target = 0;
    if (argc >= 2 && (strcmp(argv[1], "list") == 0)) {
        for (UINT32 i = 0; i < num_paths; i++) {
            int mn=0, cur=0, mx=0;
            if (get_scale_info(paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id, &mn, &cur, &mx)) {
                int absmin = mn < 0 ? -mn : mn;
                printf("display %u current=%u recommended=%u min=%u max=%u\n", i,
                       g_dpi_vals[absmin + cur], g_dpi_vals[absmin],
                       g_dpi_vals[absmin + mn], g_dpi_vals[absmin + mx]);
            }
        }
        return 0;
    }
    if (argc >= 2 && (strcmp(argv[1], "get") == 0)) {
        if (argc >= 3) target = atoi(argv[2]);
        if (target < 0 || (UINT32)target >= num_paths) { printf("invalid display\n"); return 2; }
        int mn=0, cur=0, mx=0;
        if (!get_scale_info(paths[target].sourceInfo.adapterId, paths[target].sourceInfo.id, &mn, &cur, &mx)) {
            printf("get failed\n"); return 2;
        }
        int absmin = mn < 0 ? -mn : mn;
        printf("%u\n", g_dpi_vals[absmin + cur]);
        return 0;
    }
    if (argc >= 2 && (strcmp(argv[1], "set") == 0)) {
        if (argc < 3) { printf("usage: set <percent> [display]\n"); return 2; }
        UINT32 want = (UINT32)atoi(argv[2]);
        if (argc >= 4) target = atoi(argv[3]);
        if (target < 0 || (UINT32)target >= num_paths) { printf("invalid display\n"); return 2; }
        int mn=0, cur=0, mx=0;
        if (!get_scale_info(paths[target].sourceInfo.adapterId, paths[target].sourceInfo.id, &mn, &cur, &mx)) {
            printf("get failed\n"); return 2;
        }
        int absmin = mn < 0 ? -mn : mn;
        int idx_want = dpi_get_index(want);
        int idx_rec = dpi_get_index(g_dpi_vals[absmin]);
        if (idx_want < 0 || idx_rec < 0) { printf("unsupported percent\n"); return 2; }
        DPI_SET s;
        ZeroMemory(&s, sizeof(s));
        s.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)DI_SET_DPI_SCALE;
        s.header.size = (UINT32)sizeof(s);
        s.header.adapterId = paths[target].sourceInfo.adapterId;
        s.header.id = paths[target].sourceInfo.id;
        s.scaleRel = idx_want - idx_rec;
        LONG rc = DisplayConfigSetDeviceInfo(&s.header);
        if (rc != ERROR_SUCCESS) {
            printf("set failed rc=%ld\n", (long)rc);
            return 1;
        }
        Sleep(300);
        int mn2=0, cur2=0, mx2=0;
        get_scale_info(paths[target].sourceInfo.adapterId, paths[target].sourceInfo.id, &mn2, &cur2, &mx2);
        absmin = mn2 < 0 ? -mn2 : mn2;
        printf("now=%u\n", g_dpi_vals[absmin + cur2]);
        return 0;
    }
    printf("usage: get [index] | set <percent> [index] | list\n");
    return 1;
}
