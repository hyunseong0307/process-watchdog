#include "watchdog.h"

#include <stdio.h>
#include <time.h>

enum decision record_failure(struct policy *p, const struct failure *event)
{
    size_t retained = 0;
    for (size_t i = 0; i < p->count; ++i) {
        if (event->time_ms - p->events[i].time_ms <= FAILURE_WINDOW_MS)
            p->events[retained++] = p->events[i];
    }
    if (retained == FAILURE_LIMIT)
        return BLOCK;

    p->events[retained] = *event;
    p->count = retained + 1;
    return p->count >= FAILURE_LIMIT ? BLOCK : RESTART;
}

const char *cause_name(enum cause cause)
{
    switch (cause) {
    case EXIT_CODE: return "exit";
    case EXIT_SIGNAL: return "signal";
    case RSS_LIMIT: return "RSS_LIMIT";
    }
    return "unknown";
}

void wall_time_now(char text[32])
{
    time_t now = time(NULL);
    struct tm utc;
    if (gmtime_r(&now, &utc) && strftime(text, 32, "%Y-%m-%dT%H:%M:%SZ", &utc))
        return;
    snprintf(text, 32, "unknown-time");
}
