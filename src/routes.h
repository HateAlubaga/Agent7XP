#ifndef A7_ROUTES_H
#define A7_ROUTES_H

typedef enum { ROUTE_DIRECT, ROUTE_SYSTEM, ROUTE_CUSTOM, ROUTE_PUBLIC } Route;
typedef struct { Route steps[4]; int count; } RoutePlan;

static inline RoutePlan route_plan(int mode, int system_proxy, int custom,
                                   int public_enabled, int https, int local)
{
    RoutePlan p = {{0}, 0};
    if (mode == 2) {
        p.steps[p.count++] = ROUTE_CUSTOM;
        return p;
    }
    if (!mode && !local && system_proxy) p.steps[p.count++] = ROUTE_SYSTEM;
    p.steps[p.count++] = ROUTE_DIRECT;
    if (!mode && !local && https) {
        if (custom) p.steps[p.count++] = ROUTE_CUSTOM;
        if (public_enabled) p.steps[p.count++] = ROUTE_PUBLIC;
    }
    return p;
}

int proxy_list_add(char proxies[][128], int count, int max, const char *line);
#endif
