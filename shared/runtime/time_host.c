/* nn::time for the functions main imports, backed by the host clock and time zone.
   User and network system clocks both follow the (NTP-synchronised) host wall clock; the steady clock
   counts seconds of host continuous time with one source id per process. ClockSnapshot uses the public
   0xD0-byte layout because game code may read its fields through inline accessors. */
#include "runtime.h"
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct { int64_t value; uint8_t source[16]; } SteadyClockTimePoint;
typedef struct { int64_t offset; SteadyClockTimePoint point; } SystemClockContext;
typedef struct { int16_t year; int8_t month, day, hour, minute, second, pad; } CalendarTime;
typedef struct { int32_t day_of_week, day_of_year; char name[8]; uint8_t dst, pad[3]; int32_t utc_offset; } CalendarAdditionalInfo;
typedef struct {
    SystemClockContext user, network; int64_t user_time, network_time;
    CalendarTime user_calendar, network_calendar; CalendarAdditionalInfo user_info, network_info;
    SteadyClockTimePoint steady; char location[0x24]; uint8_t automatic_correction, type, pad[2];
} ClockSnapshot;
_Static_assert(sizeof(SteadyClockTimePoint) == 0x18 && sizeof(CalendarTime) == 8 && sizeof(CalendarAdditionalInfo) == 0x18, "nn::time types");
_Static_assert(sizeof(ClockSnapshot) == 0xd0, "nn::time::ClockSnapshot");

#define R_INVALID 0x74u          /* time module 116: invalid argument family */
#define R_SOURCE_MISMATCH 0x18074u
static uint8_t source_id[16];
static int initialized;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static void make_source(void) { arc4random_buf(source_id, sizeof source_id); }

static int64_t steady_seconds(void) {
    mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    return (int64_t)((__uint128_t)mach_continuous_time() * tb.numer / tb.denom / 1000000000u);
}
static SteadyClockTimePoint steady_now(void) { pthread_once(&once, make_source); SteadyClockTimePoint p = {steady_seconds(), {0}}; memcpy(p.source, source_id, 16); return p; }
static long time_offset(void) {   /* diagnostic: shift the clock the game sees (seconds) */
    static long off = -1; if (off < 0) { const char *e = getenv("TOTK_TIME_OFFSET"); off = e ? atol(e) : 0; if (off < 0) off = 0; }
    return off;
}
static int64_t posix_now(void) { return (int64_t)time(NULL) + time_offset(); }

static unsigned initialize(void) { initialized = 1; pthread_once(&once, make_source); return 0; }
static unsigned finalize(void) { initialized = 0; return 0; }
static unsigned char is_initialized(void) { return (unsigned char)initialized; }
static unsigned user_time(int64_t *out) { if (!out) return R_INVALID; *out = posix_now(); return 0; }
/* StandardSteadyClock::now() returns the chrono-style time_point: the int64 seconds value only, 0 without a source
   (sdk+0x3d1d88 returns it in x0; returning the 0x18-byte struct made the host write through the caller's stale x8). */
static int64_t steady_clock_now(void) { return steady_now().value; }
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD)
#elif defined(GAME_XCX)
/* This SDK's libc++ system_clock uses signed microseconds since the Unix epoch
   (verified from its now()/to_time_t() ABI); use that exact guest unit. */
static int64_t system_clock_now(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME, &t)) runtime_fail("host realtime clock");
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
#else
#if defined(GAME_ACNH) || defined(GAME_KIRBY)
#else
/* StandardUserSystemClock::now() (The Witcher 3): the time point in seconds since 1970, as GetCurrentTime gives it. */
static int64_t user_clock_now(void) { return posix_now(); }
/* nn::time::Get{Standard,Adjustable}UserSystemClockCurrentTimespec. Once nntimeStartup has run, the SDK's libc reads
   CLOCK_REALTIME through one of them: clock_gettime, and time() and gettimeofday() through it (Tears of the Kingdom NS2:
   nntimeStartup at sdk+0x553660 stores the standard one in the hook at sdk+0xe00018). The SDK's own versions answer 0x74
   until the SDK's nn::time::Initialize, which the host replaces, has set up their clock object, so clock_gettime failed
   and left the timespec unwritten; time() returned whatever was on the stack, and the porter NRO aborted on the
   nanoseconds. Both give the user clock's second (GetCurrentTime above) with the Mac's nanoseconds; the SDK's timespec is
   two 64-bit words, as its own tick clock stores them (sdk+0x92848). */
typedef struct { int64_t sec, nsec; } GuestTimespec;
static unsigned user_timespec(GuestTimespec *out) {
    if (!out) return R_INVALID;
    struct timespec now; clock_gettime(CLOCK_REALTIME, &now);
    *out = (GuestTimespec){(int64_t)now.tv_sec + time_offset(), (int64_t)now.tv_nsec};
    return 0;
}
#ifdef GAME_BOTW
/* SDK 7 (Breath of the Wild 1.6.0, botw.md): the steady clock is read into a time point, and a span is only defined between
   points of the same clock source. */
static uint32_t steady_time_point(SteadyClockTimePoint *out) { if (!out) runtime_fail("steady clock time point"); *out = steady_now(); return 0; }
static uint32_t span_between_points(int64_t *out, const SteadyClockTimePoint *a, const SteadyClockTimePoint *b) {
    if (!out || !a || !b) runtime_fail("time span between points");
    if (memcmp(a->source, b->source, 16)) return 0x2a6u;          /* time: not comparable (different clock sources) */
    *out = b->value - a->value; return 0;
}
#endif
#endif
#endif

static void fill_calendar(CalendarTime *c, CalendarAdditionalInfo *info, int64_t posix, int local) {
    time_t t = (time_t)posix; struct tm tm;
    if (!(local ? localtime_r(&t, &tm) : gmtime_r(&t, &tm))) runtime_fail("calendar conversion");
    *c = (CalendarTime){(int16_t)(tm.tm_year + 1900), (int8_t)(tm.tm_mon + 1), (int8_t)tm.tm_mday, (int8_t)tm.tm_hour, (int8_t)tm.tm_min, (int8_t)tm.tm_sec, 0};
    if (info) {
        memset(info, 0, sizeof *info);
        info->day_of_week = tm.tm_wday; info->day_of_year = tm.tm_yday;
        snprintf(info->name, sizeof info->name, "%s", local && tm.tm_zone ? tm.tm_zone : "UTC");
        info->dst = local && tm.tm_isdst > 0; info->utc_offset = local ? (int32_t)tm.tm_gmtoff : 0;
    }
}
static unsigned to_calendar(CalendarTime *c, CalendarAdditionalInfo *info, const int64_t *posix) {
    if (!c || !posix) return R_INVALID; fill_calendar(c, info, *posix, 1); return 0;
}
static CalendarTime to_calendar_utc(const int64_t *posix) { CalendarTime c; fill_calendar(&c, NULL, posix ? *posix : 0, 0); return c; }
static int64_t to_posix_utc(const CalendarTime *c) {
    struct tm tm = {0}; tm.tm_year = c->year - 1900; tm.tm_mon = c->month - 1; tm.tm_mday = c->day; tm.tm_hour = c->hour; tm.tm_min = c->minute; tm.tm_sec = c->second;
    return (int64_t)timegm(&tm);
}

static void location_name(char out[0x24]) {
    memset(out, 0, 0x24); char link[512]; ssize_t n = readlink("/etc/localtime", link, sizeof link - 1);
    if (n > 0) { link[n] = 0; const char *z = strstr(link, "zoneinfo/"); snprintf(out, 0x24, "%s", z ? z + 9 : "UTC"); }
    else snprintf(out, 0x24, "UTC");
}
static void snapshot_init(ClockSnapshot *s) { memset(s, 0, sizeof *s); }
static unsigned snapshot_create(ClockSnapshot *s) {
    if (!s) return R_INVALID;
    SteadyClockTimePoint steady = steady_now(); int64_t now = posix_now();
    memset(s, 0, sizeof *s);
    s->user = (SystemClockContext){now - steady.value, steady}; s->network = s->user;
    s->user_time = now; s->network_time = now;
    fill_calendar(&s->user_calendar, &s->user_info, now, 1); fill_calendar(&s->network_calendar, &s->network_info, now, 1);
    s->steady = steady; location_name(s->location); s->automatic_correction = 1; s->type = 0;
    return 0;
}
#if defined(GAME_XCX)
/* Periodic benefit claim (the daily bonus the game claims when Continue loads a save): without the
   Switch time service the SDK aborts (its service state never exists on the host), so answer
   "nothing claimed". The game's wrapper (main+0x13d9dc0) maps every non-success result to one
   failure kind and main+0x57bc80 skips the bonus on it — the same state as a save whose bonus was
   already claimed on a real console. The out context stays untouched, as on the SDK failure paths. */
static unsigned claim_benefit(void *context, const ClockSnapshot *snapshot, const int64_t *period, const int64_t *window, const void *callback) {
    (void)context; (void)snapshot; (void)period; (void)window; (void)callback;
    return 1;
}
/* Async network-clock task (the game also imports its methods): the host answers it directly,
   the pattern shared/runtime/time_host.c uses for the other ports (from Pokopia, e349d140).
   The finish event is pre-signalled so a wait on it never blocks. */
static uint8_t clock_task_event[0x80] __attribute__((aligned(16)));
static void clock_task_noop(void *self) { (void)self; }
static unsigned clock_task_ok(void *self) { (void)self; return 0; }
static void *clock_task_event_get(void *self) { (void)self; static int bound; if (!bound) { bound = 1; hle_bind_system_event(clock_task_event, 0); hle_signal_system_event(clock_task_event); } return clock_task_event; }
#endif
static unsigned span_between(int64_t *out_ns, const ClockSnapshot *a, const ClockSnapshot *b) {
    if (!out_ns || !a || !b) return R_INVALID;
    if (memcmp(a->steady.source, b->steady.source, 16)) return R_SOURCE_MISMATCH;
    *out_ns = (b->steady.value - a->steady.value) * 1000000000LL; return 0;
}
/* Change of the user clock offset between snapshots, i.e. manual adjustments, as a TimeSpan. */
static int64_t user_difference(const ClockSnapshot *a, const ClockSnapshot *b) {
    if (memcmp(a->user.point.source, b->user.point.source, 16)) return 0;
    return (b->user.offset - a->user.offset) * 1000000000LL;
}

#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_XCX)
#else
#if defined(GAME_ACNH)
static void adjustable_adjust(void) { }
static unsigned get_user_clock_context(SystemClockContext *out) {
    if (!out) return R_INVALID;
    SteadyClockTimePoint steady = steady_now(); int64_t now = posix_now();
    *out = (SystemClockContext){now - steady.value, steady};
    return 0;
}
static unsigned get_device_location(char out[0x24]) {
    if (!out) return R_INVALID;
    location_name(out);
    return 0;
}
static unsigned load_timezone_rule(void *rule, const char loc[0x24]) {
    (void)loc;
    if (!rule) return R_INVALID;
    memset(rule, 0, 0x4000);
    return 0;
}
static unsigned to_calendar_rule(CalendarTime *c, CalendarAdditionalInfo *info, const int64_t *posix, const void *rule) {
    (void)rule;
    return to_calendar(c, info, posix);
}
static unsigned steady_time_point(SteadyClockTimePoint *out) {
    if (!out) return R_INVALID;
    *out = steady_now();
    return 0;
}
static unsigned elapsed_seconds(int64_t *out, const SteadyClockTimePoint *a, const SteadyClockTimePoint *b) {
    if (!out || !a || !b) return R_INVALID;
    if (memcmp(a->source, b->source, 16)) return R_SOURCE_MISMATCH;
    *out = b->value - a->value;
    return 0;
}
static unsigned char is_valid_date(int y, int m, int d) {
    if (y < 1 || m < 1 || m > 12 || d < 1 || d > 31) return 0;
    return 1;
}
static int day_of_week(int y, int m, int d) {
    struct tm tm = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d };
    timegm(&tm);
    return tm.tm_wday;
}
static unsigned char location_equal(const char a[0x24], const char b[0x24]) {
    return (unsigned char)(!strncmp(a, b, 0x24));
}
static int calendar_cmp(const CalendarTime *a, const CalendarTime *b) {
    if (a->year != b->year) return a->year < b->year ? -1 : 1;
    if (a->month != b->month) return a->month < b->month ? -1 : 1;
    if (a->day != b->day) return a->day < b->day ? -1 : 1;
    if (a->hour != b->hour) return a->hour < b->hour ? -1 : 1;
    if (a->minute != b->minute) return a->minute < b->minute ? -1 : 1;
    if (a->second != b->second) return a->second < b->second ? -1 : 1;
    return 0;
}
static unsigned char calendar_le(const CalendarTime *a, const CalendarTime *b) {
    return (unsigned char)(calendar_cmp(a, b) <= 0);
}
static unsigned char calendar_lt(const CalendarTime *a, const CalendarTime *b) {
    return (unsigned char)(calendar_cmp(a, b) < 0);
}
static const char *snapshot_location(const ClockSnapshot *s) {
    return s ? s->location : "UTC";
}

#elif defined(GAME_KIRBY)
#else
/* Time zone rules (SDK 20, Pokemon Pokopia): the device's location is the Mac's zone, and conversions with a rule use the
   Mac's local time as the rule-less ones do (the rule the game loads stays unused). */
void hle_signal_system_event(void *event);
static unsigned device_location(char *out) {
    if (!out) return R_INVALID;
    char link[256] = {0}; ssize_t n = readlink("/etc/localtime", link, sizeof link - 1);
    const char *zone = n > 0 && strstr(link, "zoneinfo/") ? strstr(link, "zoneinfo/") + 9 : "UTC";
    memset(out, 0, 0x24); snprintf(out, 0x24, "%s", zone); return 0;
}
static unsigned load_zone_rule(void *rule, const char *location) { (void)rule; (void)location; return 0; }
static unsigned to_calendar_rule(CalendarTime *c, CalendarAdditionalInfo *info, const int64_t *posix, const void *rule) { (void)rule; return to_calendar(c, info, posix); }
static unsigned to_posix_rule(int *count, int64_t *out, int n, const CalendarTime *c, const void *rule) {
    (void)rule; if (!c) return R_INVALID;
    struct tm tm = {0}; tm.tm_year = c->year - 1900; tm.tm_mon = c->month - 1; tm.tm_mday = c->day; tm.tm_hour = c->hour; tm.tm_min = c->minute; tm.tm_sec = c->second; tm.tm_isdst = -1;
    time_t v = mktime(&tm); if (count) *count = n > 0; if (n > 0 && out) out[0] = (int64_t)v; return 0;
}
static int64_t network_clock_now(void) { return (int64_t)time(NULL); }   /* StandardNetworkSystemClock::now: the Mac's clock, as GetCurrentTime */
/* AsyncEnsureNetworkClockAvailabilityTask: the network clock is the Mac's, available at once; its finish event is signalled. */
static uint8_t clock_task_event[0x80] __attribute__((aligned(16)));
static void clock_task_noop(void *self) { (void)self; }
static unsigned clock_task_ok(void *self) { (void)self; return 0; }
static void *clock_task_event_get(void *self) { (void)self; static int bound; if (!bound) { bound = 1; hle_bind_system_event(clock_task_event, 0); hle_signal_system_event(clock_task_event); } return clock_task_event; }

#endif
#endif
void *runtime_time_override(const char *name) {
    static const struct { const char *name; void *fn; } map[] = {
#if defined(GAME_XCX)
        {"_ZNSt3__16chrono12system_clock3nowEv", system_clock_now},
#endif
        {"_ZN2nn4time10InitializeEv", initialize}, {"_ZN2nn4time8FinalizeEv", finalize}, {"_ZN2nn4time13IsInitializedEv", is_initialized},
        {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", user_time},
        {"_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", user_time},
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_XCX)
#else
#if defined(GAME_ACNH)
        {"_ZN2nn4time25AdjustableUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", user_time},
        {"_ZN2nn4time25AdjustableUserSystemClock6AdjustEv", adjustable_adjust},
        {"_ZN2nn4time23StandardUserSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", get_user_clock_context},
        {"_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", get_device_location},
        {"_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE", load_timezone_rule},
        {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeERKNS0_12TimeZoneRuleE", to_calendar_rule},
        {"_ZN2nn4time38GetStandardSteadyClockCurrentTimePointEPNS0_20SteadyClockTimePointE", steady_time_point},
        {"_ZN2nn4time24GetElapsedSecondsBetweenEPlRKNS0_20SteadyClockTimePointES4_", elapsed_seconds},
        {"_ZN2nn4time11IsValidDateEiii", is_valid_date},
        {"_ZN2nn4time12GetDayOfWeekEiii", day_of_week},
        {"_ZN2nn4timeeqERKNS0_12LocationNameES3_", location_equal},
        {"_ZN2nn4timeleERKNS0_12CalendarTimeES3_", calendar_le},
        {"_ZN2nn4timeltERKNS0_12CalendarTimeES3_", calendar_lt},
        {"_ZNK2nn4time13ClockSnapshot15GetLocationNameEv", snapshot_location},
#endif
#endif
        {"_ZN2nn4time19StandardSteadyClock3nowEv", steady_clock_now},
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_XCX)
#else
#if defined(GAME_ACNH) || defined(GAME_KIRBY)
#else
        {"_ZN2nn4time23StandardUserSystemClock3nowEv", user_clock_now},
        {"_ZN2nn4time41GetStandardUserSystemClockCurrentTimespecEP8timespec", user_timespec},
        {"_ZN2nn4time43GetAdjustableUserSystemClockCurrentTimespecEP8timespec", user_timespec},
#ifdef GAME_BOTW
        {"_ZN2nn4time19StandardSteadyClock19GetCurrentTimePointEPNS0_20SteadyClockTimePointE", steady_time_point},
        {"_ZN2nn4time14GetSpanBetweenEPlRKNS0_20SteadyClockTimePointES4_", span_between_points},
#endif
#endif
#endif
        {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE", to_calendar},
        {"_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE", to_calendar_utc},
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD)
        {"_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE", to_posix_utc},
        {"_ZN2nn4time13ClockSnapshotC1Ev", snapshot_init},
        {"_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_", snapshot_create},
        {"_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_", span_between},
        {"_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_", user_difference},
#elif defined(GAME_XCX)
        {"_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE", to_posix_utc},
        {"_ZN2nn4time13ClockSnapshotC1Ev", snapshot_init},
        {"_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_", snapshot_create},
        {"_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_", span_between},
        {"_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_", user_difference},
        {"_ZN2nn4time39ClaimPeriodicBenefitWithUserSystemClockEPNS0_27PeriodicBenefitClaimContextERKNS0_13ClockSnapshotERKNS_8TimeSpanES8_PKNS0_25CheckCalendarTimeCallbackE", claim_benefit},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskC1Ev", clock_task_noop}, {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskD1Ev", clock_task_noop},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE", clock_task_ok},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv", clock_task_ok},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv", clock_task_ok},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask14GetFinishEventEv", clock_task_event_get},
#else
#if defined(GAME_ACNH) || defined(GAME_KIRBY)
#else
        {"_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", device_location},
        {"_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE", load_zone_rule},
        {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeERKNS0_12TimeZoneRuleE", to_calendar_rule},
        {"_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeERKNS0_12TimeZoneRuleE", to_posix_rule},
        {"_ZN2nn4time26StandardNetworkSystemClock3nowEv", network_clock_now},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskC1Ev", clock_task_noop}, {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskD1Ev", clock_task_noop},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE", clock_task_ok},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv", clock_task_ok},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv", clock_task_ok},
        {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask14GetFinishEventEv", clock_task_event_get},
#endif
        {"_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE", to_posix_utc},
        {"_ZN2nn4time13ClockSnapshotC1Ev", snapshot_init},
        {"_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_", snapshot_create},
        {"_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_", span_between},
        {"_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_", user_difference},
#endif
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (!strcmp(name, map[i].name)) return map[i].fn;
    return NULL;
}
