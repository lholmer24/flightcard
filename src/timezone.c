/*
 * Flightcard - timezone rules.
 *
 * SPDX-License-Identifier: MIT
 */
#include "timezone.h"
#include "log.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "timezone_data.inc"

#define R_DAY 86400u

static int64_t days_from_civil(int y, unsigned m, unsigned d);

static const char *const WEEKDAYS[7] = {
    "SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY",
    "THURSDAY", "FRIDAY", "SATURDAY",
};
static const char *const MONTHS[12] = {
    "JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY", "JUNE",
    "JULY", "AUGUST", "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER",
};

static bool tz_warned;

const char *fc_weekday_name(int wday)
{
    if (wday < 0 || wday > 6) return "";
    return WEEKDAYS[wday];
}

const char *fc_month_name(int mon)
{
    if (mon < 1 || mon > 12) return "";
    return MONTHS[mon - 1];
}

static int days_in_month(int year, int month)
{
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2) {
        bool leap = (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0);
        return leap ? 29 : 28;
    }
    if (month < 1 || month > 12) return 0;
    return days[month - 1];
}

/* 0 = Sunday ... 6 = Saturday (Sakamoto's algorithm). */
static int weekday_sunday0(int year, int month, int day)
{
    static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3) year--;
    return (year + year / 4 - year / 100 + year / 400
            + offsets[month - 1] + day) % 7;
}

int fc_last_sunday(int year, int month)
{
    int day = days_in_month(year, month);
    return day - weekday_sunday0(year, month, day);
}

bool fc_uk_dst_active(const struct tm *utc)
{
    int year = utc->tm_year + 1900;
    int start_day = fc_last_sunday(year, 3);
    int end_day = fc_last_sunday(year, 10);

    /* Compare as civil tuples: [start, end). */
    long now = ((long)(utc->tm_mon + 1) * 100 + utc->tm_mday) * 10000L
               + utc->tm_hour * 100L + utc->tm_min;
    long start = (3L * 100 + start_day) * 10000L + 100L; /* 01:00 */
    long end = (10L * 100 + end_day) * 10000L + 100L;
    return now >= start && now < end;
}

bool fc_parse_fixed_offset(const char *text, int *seconds_east)
{
    if (text == NULL || seconds_east == NULL) return false;

    char buf[40];
    size_t n = 0;
    while (*text && n + 1 < sizeof(buf)) {
        char c = *text++;
        if (!isspace((unsigned char)c)) buf[n++] = (char)toupper((unsigned char)c);
    }
    buf[n] = '\0';
    if (n == 0) {
        *seconds_east = 0;
        return true;
    }
    if (strcmp(buf, "UTC") == 0 || strcmp(buf, "GMT") == 0) {
        *seconds_east = 0;
        return true;
    }
    char *p = buf;
    if (strncmp(p, "UTC", 3) == 0) p += 3;
    else if (strncmp(p, "GMT", 3) == 0) p += 3;
    if (*p == '\0') {
        *seconds_east = 0;
        return true;
    }

    int sign = 1;
    if (*p == '+' || *p == '-') {
        if (*p == '-') sign = -1;
        p++;
    }
    if (*p == '\0') return false;

    if (strchr(p, ':') != NULL) {
        char *end = NULL;
        long hours = strtol(p, &end, 10);
        if (end == p || *end != ':') return false;
        p = end + 1;
        long minutes = strtol(p, &end, 10);
        if (end == p) return false;
        while (*end && isspace((unsigned char)*end)) end++;
        if (*end != '\0') return false;
        if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59) return false;
        *seconds_east = (int)(sign * (hours * 3600 + minutes * 60));
        return true;
    }

    char *end = NULL;
    double hours = strtod(p, &end);
    if (end == p) return false;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != '\0') return false;
    if (!isfinite(hours) || hours < -24.0 || hours > 24.0) return false;
    *seconds_east = (int)lround(sign * hours * 3600.0);
    return true;
}

typedef struct {
    int kind;       /* 0 = Mm.w.d, 1 = Jn, 2 = n */
    int month;
    int week;
    int day;
    int seconds;
} tz_transition_t;

typedef struct {
    int std_offset;
    int dst_offset;
    bool has_dst;
    tz_transition_t start;
    tz_transition_t end;
} tz_spec_t;

static void lower_name(const char *tz, char *out, size_t cap)
{
    size_t n = 0;
    while (tz[n] && n + 1 < cap) {
        out[n] = (char)tolower((unsigned char)tz[n]);
        n++;
    }
    out[n] = '\0';
}

static const tz_zone_t *find_zone(const char *lower)
{
    size_t lo = 0;
    size_t hi = TZ_ZONE_COUNT;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int cmp = strcmp(lower, TZ_ZONES[mid].name);
        if (cmp == 0) return &TZ_ZONES[mid];
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

static bool parse_int(const char **pp, int *out)
{
    const char *p = *pp;
    if (!isdigit((unsigned char)*p)) return false;
    int value = 0;
    while (isdigit((unsigned char)*p)) {
        if (value > 100000) return false;
        value = value * 10 + (*p - '0');
        p++;
    }
    *pp = p;
    *out = value;
    return true;
}

/* Parse a POSIX TZ name: three or more letters, or <...>. */
static bool parse_tz_name(const char **pp)
{
    const char *p = *pp;
    if (*p == '<') {
        p++;
        const char *start = p;
        while (isalnum((unsigned char)*p) || *p == '+' || *p == '-') p++;
        if (p == start || *p != '>') return false;
        *pp = p + 1;
        return true;
    }

    const char *start = p;
    while (isalpha((unsigned char)*p)) p++;
    if (p - start < 3) return false;
    *pp = p;
    return true;
}

/* Parse [+|-]hh[:mm[:ss]] into signed seconds. */
static bool parse_hms(const char **pp, int *seconds)
{
    const char *p = *pp;
    int sign = 1;
    if (*p == '+' || *p == '-') {
        if (*p == '-') sign = -1;
        p++;
    }

    int hours;
    if (!parse_int(&p, &hours)) return false;
    int minutes = 0;
    int secs = 0;
    if (*p == ':') {
        p++;
        if (!parse_int(&p, &minutes)) return false;
    }
    if (*p == ':') {
        p++;
        if (!parse_int(&p, &secs)) return false;
    }
    if (minutes > 59 || secs > 59) return false;

    long total = (long)sign * ((long)hours * 3600L + minutes * 60L + secs);
    if (total < -7L * (long)R_DAY || total > 7L * (long)R_DAY) return false;
    *seconds = (int)total;
    *pp = p;
    return true;
}

/* POSIX offsets are positive west of UTC; return seconds east. */
static bool parse_tz_offset(const char **pp, int *seconds_east)
{
    int west;
    if (!parse_hms(pp, &west)) return false;
    if (west < -24 * 3600 || west > 24 * 3600) return false;
    *seconds_east = -west;
    return true;
}

static bool parse_transition(const char **pp, tz_transition_t *transition)
{
    const char *p = *pp;
    memset(transition, 0, sizeof(*transition));
    transition->seconds = 2 * 3600;

    if (*p == 'M') {
        p++;
        if (!parse_int(&p, &transition->month) || *p != '.') return false;
        p++;
        if (!parse_int(&p, &transition->week) || *p != '.') return false;
        p++;
        if (!parse_int(&p, &transition->day)) return false;
        if (transition->month < 1 || transition->month > 12
            || transition->week < 1 || transition->week > 5
            || transition->day < 0 || transition->day > 6) {
            return false;
        }
        transition->kind = 0;
    } else if (*p == 'J') {
        p++;
        if (!parse_int(&p, &transition->day)) return false;
        if (transition->day < 1 || transition->day > 365) return false;
        transition->kind = 1;
    } else {
        if (!parse_int(&p, &transition->day)) return false;
        if (transition->day < 0 || transition->day > 365) return false;
        transition->kind = 2;
    }

    if (*p == '/') {
        p++;
        if (!parse_hms(&p, &transition->seconds)) return false;
    }
    *pp = p;
    return true;
}

static bool parse_tz_spec(const char *text, tz_spec_t *spec)
{
    memset(spec, 0, sizeof(*spec));
    const char *p = text;

    if (!parse_tz_name(&p)) return false;
    if (!parse_tz_offset(&p, &spec->std_offset)) return false;
    if (*p == '\0') return true;

    if (!parse_tz_name(&p)) return false;
    spec->has_dst = true;
    spec->dst_offset = spec->std_offset + 3600;
    if (*p != '\0' && *p != ',') {
        if (!parse_tz_offset(&p, &spec->dst_offset)) return false;
    }
    if (*p == '\0') {
        spec->has_dst = false;
        return true;
    }
    if (*p != ',') return false;
    p++;

    if (!parse_transition(&p, &spec->start)) return false;
    if (*p != ',') return false;
    p++;
    if (!parse_transition(&p, &spec->end)) return false;
    return *p == '\0';
}

static bool is_leap_year(int year)
{
    return (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0);
}

/* Local civil timestamp of a POSIX transition in the supplied year. */
static int64_t transition_epoch(int year, const tz_transition_t *transition)
{
    int64_t days;
    if (transition->kind == 0) {
        int first = weekday_sunday0(year, transition->month, 1);
        int mday = 1 + ((transition->day - first + 7) % 7)
                   + (transition->week - 1) * 7;
        int dim = days_in_month(year, transition->month);
        while (mday > dim) mday -= 7;
        days = days_from_civil(year, (unsigned)transition->month,
                               (unsigned)mday);
    } else {
        int doy = transition->day;
        if (transition->kind == 1) {
            doy = transition->day - 1;
            if (is_leap_year(year) && transition->day >= 60) doy++;
        }
        days = days_from_civil(year, 1, 1) + doy;
    }
    return days * R_DAY + transition->seconds;
}

static bool posix_offset_at(const char *rule, uint32_t epoch, int *offset_out)
{
    tz_spec_t spec;
    if (!parse_tz_spec(rule, &spec)) return false;

    time_t t = (time_t)epoch;
    struct tm utc;
    if (gmtime_r(&t, &utc) == NULL) return false;

    int offset = spec.std_offset;
    if (spec.has_dst) {
        int year = utc.tm_year + 1900;
        int64_t start = transition_epoch(year, &spec.start) - spec.std_offset;
        int64_t end = transition_epoch(year, &spec.end) - spec.dst_offset;
        int64_t now = (int64_t)epoch;

        bool dst;
        if (start < end) {
            dst = now >= start && now < end;
        } else if (start > end) {
            dst = now >= start || now < end;
        } else {
            dst = false;
        }
        if (dst) offset = spec.dst_offset;
    }

    *offset_out = offset;
    return true;
}

bool fc_timezone_valid(const char *tz)
{
    if (tz == NULL || *tz == '\0') return false;

    int offset;
    if (fc_parse_fixed_offset(tz, &offset)) return true;

    char lower[40];
    lower_name(tz, lower, sizeof(lower));
    return find_zone(lower) != NULL;
}

int fc_tz_offset_at(uint32_t epoch, const char *tz)
{
    if (tz == NULL || *tz == '\0') tz = "UTC";

    char lower[40];
    lower_name(tz, lower, sizeof(lower));

    const tz_zone_t *zone = find_zone(lower);
    int offset;
    if (zone != NULL
        && posix_offset_at(TZ_RULE_STRINGS[zone->rule], epoch, &offset)) {
        return offset;
    }
    if (fc_parse_fixed_offset(tz, &offset)) {
        return offset;
    }

    if (!tz_warned) {
        tz_warned = true;
        LOG_W("timezone '%s' not recognised; using UTC", tz);
    }
    return 0;
}

void fc_localtime(uint32_t epoch, const char *tz, struct tm *out)
{
    if (out == NULL) return;
    int offset = fc_tz_offset_at(epoch, tz);
    time_t t = (time_t)((int64_t)epoch + offset);
    if (gmtime_r(&t, out) == NULL) {
        memset(out, 0, sizeof(*out));
        out->tm_year = 100;
        out->tm_mday = 1;
    }
}

static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

uint32_t fc_epoch_from_utc(const struct tm *tm)
{
    if (tm == NULL) return 0;
    int year = tm->tm_year + 1900;
    unsigned month = (unsigned)(tm->tm_mon + 1);
    unsigned day = (unsigned)tm->tm_mday;
    if (month < 1 || month > 12 || day < 1 || day > 31) return 0;
    int64_t days = days_from_civil(year, month, day);
    int64_t secs = days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec;
    if (secs < 0 || secs > 0xFFFFFFFFll) return 0;
    return (uint32_t)secs;
}
