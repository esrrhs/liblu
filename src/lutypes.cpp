#include "lutypes.h"
#include "lu.h"
#include "lusocket.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/time.h>
#include <time.h>
#endif

static int g_lu_log_enabled = 0;

LU_API void setlulog(int enabled) {
    g_lu_log_enabled = enabled ? 1 : 0;
}

void lulog(const char *header, const char *file, const char *func, int pos, const char *fmt, ...) {
    FILE *pLog = NULL;
    time_t clock1;
    struct tm *tptr;
    va_list ap;

    if (!g_lu_log_enabled) {
        return;
    }

    pLog = fopen("liblu.log", "a+");
    if (pLog == NULL) {
        return;
    }

    clock1 = time(0);
    tptr = localtime(&clock1);

    fprintf(pLog, "===========================[%d.%d.%d, %d.%d.%d]%s:%d,%s:===========================\n%s", tptr->tm_year + 1900, tptr->tm_mon + 1, tptr->tm_mday, tptr->tm_hour, tptr->tm_min,
            tptr->tm_sec, file, pos, func, header);

    va_start(ap, fmt);
    vfprintf(pLog, fmt, ap);
    fprintf(pLog, "\n\n");
    va_end(ap);

    fclose(pLog);
}

uint64_t lu_now_ms() {
#if defined(_WIN32)
    return (uint64_t) GetTickCount64();
#elif defined(CLOCK_MONOTONIC)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000ull + (uint64_t) ts.tv_nsec / 1000000ull;
#else
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (uint64_t) tv.tv_sec * 1000ull + (uint64_t) tv.tv_usec / 1000ull;
#endif
}

void *safelumalloc(lu *l, size_t len) {
    if (len > 0) {
        return l->lum(len);
    }
    return 0;
}

void safelufree(lu *l, void *p) {
    if (p) {
        l->luf(p);
    }
}
