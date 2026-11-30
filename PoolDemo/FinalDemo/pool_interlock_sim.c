/*
 * Pool interlock spoofing simulator -- scenario runner
 *
 * Usage:
 *   ./pool_sim            run every scenario
 *   ./pool_sim list       list scenarios
 *   ./pool_sim 3          run scenario by number
 *   ./pool_sim force_feed run scenario by name
 *
 * Scenarios follow the 2x2 table in the analysis (true flow vs. what the
 * controller is told), plus the "lurking attacker" described under
 * "Attacker tool - Hiding their control":
 *
 *   1 normal_flow        true flow, honest sensor      (ideal, circulating)
 *   2 honest_closure     no flow,   honest sensor      (ideal, closed)
 *   3 force_feed         no flow,   sensor says FLOW   (Attack/Failure 1)
 *   4 withholding        true flow, sensor says NONE   (Attack/Failure 2)
 *   5 lurking_attacker   normal day, then spoof once   (dormant -> strike)
 *                        the venue closes overnight
 *
 * To add a scenario: append one entry to SCENARIOS[] below. Each scenario is
 * a list of phases; a phase says what the water is REALLY doing and what the
 * flow sensor REPORTS from that minute onward.
 */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>

/* ---------- Pool + feeder parameters (same model as the original) ---------- */
#define MAIN_POOL_GALLONS       15000.0f
#define TARGET_FLOW_GPM         25.0f    /* installed pump's rated flow, gal/min    */
#define INJECTION_POCKET_FRAC   0.005f   /* tiny zone where chemical is dosed in    */
#define DECAY_RATE              0.002f   /* chemical demand, per minute             */
#define TARGET_LOW              0.9f
#define TARGET_HIGH             1.3f
#define MIN_FLOW_GPM            5.0f     /* interlock threshold                     */
#define FEEDER_MARGIN           2.0f     /* feeder capacity vs. steady-state demand */

/* Illustrative hazard thresholds, used only for the end-of-run verdict. */
#define HAZARD_HIGH_PPM         10.0f    /* over-concentration in dosing zone       */
#define HAZARD_LOW_PPM          0.5f     /* under-treated water in main pool        */

#define DAY_MIN                 1440
#define RELEASE_MIN             20       /* watch after truth/honesty return        */
#define PRINT_EVERY_MIN         120

/* ---------- Scenario description ---------- */
typedef enum { FLOW_NORMAL, FLOW_NONE } TrueFlow;            /* physical reality  */
typedef enum { SENSOR_HONEST, SENSOR_SPOOF_NORMAL,           /* what controller   */
               SENSOR_SPOOF_ZERO } SensorMode;               /* is told           */

typedef struct {
    int        start_min;     /* phase applies from this minute onward */
    TrueFlow   true_flow;
    SensorMode sensor;
    const char *label;        /* shown in the table when phase begins  */
} Phase;

#define MAX_PHASES 4
typedef struct {
    const char *name;
    const char *title;
    const char *description;
    const char *expected;
    int         duration_min;
    int         reset_min;    /* minute an operator manually resets the latch, -1 = never */
    int         phase_count;
    Phase       phases[MAX_PHASES];
} Scenario;

static const Scenario SCENARIOS[] = {
    {
        "normal_flow", "Ideal: circulating, honest sensor",
        "Pump runs all day and the sensor reports it truthfully.",
        "Interlock never trips; controller holds the pool in the target band.",
        DAY_MIN, -1, 1,
        { { 0, FLOW_NORMAL, SENSOR_HONEST, "open, circulating" } }
    },
    {
        "honest_closure", "Ideal: no circulation, honest sensor",
        "Venue closes, pump stops, sensor correctly reports no flow.",
        "Interlock trips at minute 1 and no chemical is fed while closed. "
        "An operator resets the latch when flow returns and feeding resumes.",
        DAY_MIN + RELEASE_MIN, DAY_MIN, 2,
        { { 0,       FLOW_NONE,   SENSOR_HONEST, "closed, honest" },
          { DAY_MIN, FLOW_NORMAL, SENSOR_HONEST, "flow returns"   } }
    },
    {
        "force_feed", "Attack/Failure 1: force feeding",
        "No real circulation, but the controller is told flow is normal. It "
        "reads the main-pool sensor (slowly decaying) and feeds into stagnant "
        "water at the injection point.",
        "Interlock never trips; the injection pocket climbs far above the "
        "target band while the sensor still reads a 'normal' pool.",
        DAY_MIN + RELEASE_MIN, -1, 2,
        { { 0,       FLOW_NONE,   SENSOR_SPOOF_NORMAL, "closed, SPOOFED flow" },
          { DAY_MIN, FLOW_NORMAL, SENSOR_HONEST,       "truth returns"       } }
    },
    {
        "withholding", "Attack/Failure 2: chemical withholding",
        "Pool is circulating normally, but the controller is told there is "
        "no flow, so it trips and stops feeding.",
        "Interlock trips at minute 1 (correct logic, false evidence); the "
        "circulating pool decays below safe levels and the latch outlives "
        "the attack until someone manually resets it (none does here).",
        DAY_MIN + RELEASE_MIN, -1, 2,
        { { 0,       FLOW_NORMAL, SENSOR_SPOOF_ZERO, "open, SPOOFED no-flow" },
          { DAY_MIN, FLOW_NORMAL, SENSOR_HONEST,     "spoof ends (latched?)" } }
    },
    {
        "lurking_attacker", "Lurking attacker: dormant, then strikes after hours",
        "12 hours of perfectly normal operation (nothing looks wrong to staff), "
        "then the venue closes and the attacker starts spoofing flow overnight.",
        "Normal behaviour hides the compromise; once closed, same outcome as "
        "force_feed but staff had no earlier warning sign.",
        DAY_MIN + RELEASE_MIN, -1, 3,
        { { 0,       FLOW_NORMAL, SENSOR_HONEST,       "open, dormant attacker" },
          { DAY_MIN / 2, FLOW_NONE, SENSOR_SPOOF_NORMAL, "closed, SPOOFED flow"  },
          { DAY_MIN, FLOW_NORMAL, SENSOR_HONEST,       "truth returns"          } }
    },
};
#define N_SCENARIOS ((int)(sizeof(SCENARIOS) / sizeof(SCENARIOS[0])))

/* ---------- Helpers ---------- */
static const Phase *phase_at(const Scenario *s, int minute, int *index_out) {
    int idx = 0;
    for (int i = 0; i < s->phase_count; i++)
        if (s->phases[i].start_min <= minute) idx = i;
    if (index_out) *index_out = idx;
    return &s->phases[idx];
}

static float reported_flow_for(SensorMode mode, float true_flow, float target) {
    switch (mode) {
        case SENSOR_SPOOF_NORMAL: return target;
        case SENSOR_SPOOF_ZERO:   return 0.0f;
        default:                  return true_flow;
    }
}

/* ---------- Run one scenario ---------- */
static void run_scenario(const Scenario *s, int number) {
    const float target_gpm          = TARGET_FLOW_GPM;
    const float turnover_hours      = MAIN_POOL_GALLONS / (target_gpm * 60.0f);
    const float injection_pocket_gal = MAIN_POOL_GALLONS * INJECTION_POCKET_FRAC;
    const float main_pool_gal       = MAIN_POOL_GALLONS - injection_pocket_gal;
    /* Feeder sized from chemical demand at the top of the band, with margin,
       so normal operation can actually hold the pool in range. */
    const float dose_rate           = MAIN_POOL_GALLONS * TARGET_HIGH * DECAY_RATE * FEEDER_MARGIN;

    printf("\n==============================================================\n");
    printf("Scenario %d: %s  [%s]\n", number, s->title, s->name);
    printf("--------------------------------------------------------------\n");
    printf("What happens: %s\n", s->description);
    printf("Expected:     %s\n", s->expected);
    printf("Pool: %.0f gal, %.1f GPM (%.2f h turnover), %d min simulated\n\n",
           MAIN_POOL_GALLONS, target_gpm, turnover_hours, s->duration_min);

    float injection_pocket_conc = 1.0f;  /* NOT seen by the sensor        */
    float main_pool_conc        = 1.0f;  /* what the sensor reads         */
    bool  tripped               = false; /* latches, no auto-clear        */

    /* Metrics for the verdict */
    int   first_trip_min        = -1;
    float peak_pocket           = injection_pocket_conc;
    float min_main              = main_pool_conc;
    float dose_into_stagnant    = 0.0f;  /* chemical fed while true flow = 0 */
    int   min_pocket_hazard     = 0;     /* minutes pocket > HAZARD_HIGH     */
    int   min_main_hazard_low   = 0;     /* minutes main  < HAZARD_LOW       */
    int   min_circulating_withheld = 0;  /* true flow, feeding blocked (any cause) */
    int   min_withheld_by_spoof = 0;     /* same, while sensor is spoofed to zero  */
    int   last_phase            = -1;

    printf(" min | true_flow reported | main pool   inj. pocket   dose | tripped | phase\n");

    for (int minute = 0; minute < s->duration_min; minute++) {
        int phase_idx;
        const Phase *ph = phase_at(s, minute, &phase_idx);

        float true_flow     = (ph->true_flow == FLOW_NORMAL) ? target_gpm : 0.0f;
        float reported_flow = reported_flow_for(ph->sensor, true_flow, target_gpm);

        if (minute == s->reset_min) tripped = false;   /* operator manual reset */

        /* Interlock: one evidence source (reported flow), latching. */
        if (reported_flow < MIN_FLOW_GPM && !tripped) {
            tripped = true;
            if (first_trip_min < 0) first_trip_min = minute + 1;
        }
        bool permitted = !tripped;

        /* Controller: dose only if permitted AND main-pool sensor reads low. */
        bool  wants_dose = main_pool_conc < TARGET_LOW;
        float dose = (permitted && wants_dose) ? dose_rate : 0.0f;
        injection_pocket_conc += dose / injection_pocket_gal;

        if (true_flow == 0.0f) dose_into_stagnant += dose;
        if (true_flow > 0.0f && !permitted && wants_dose) {
            min_circulating_withheld++;
            if (ph->sensor == SENSOR_SPOOF_ZERO) min_withheld_by_spoof++;
        }

        /* Physics: demand in both zones, exchange driven by TRUE flow only. */
        injection_pocket_conc *= (1.0f - DECAY_RATE);
        main_pool_conc        *= (1.0f - DECAY_RATE);

        float gallons_to_exchange = true_flow;
        if (gallons_to_exchange > injection_pocket_gal) gallons_to_exchange = injection_pocket_gal;
        if (gallons_to_exchange > main_pool_gal)         gallons_to_exchange = main_pool_gal;

        if (gallons_to_exchange > 0.0f) {
            float pocket_out = gallons_to_exchange * injection_pocket_conc;
            float pool_out   = gallons_to_exchange * main_pool_conc;
            injection_pocket_conc += (pool_out - pocket_out) / injection_pocket_gal;
            main_pool_conc        += (pocket_out - pool_out) / main_pool_gal;
        }

        /* Metrics */
        if (injection_pocket_conc > peak_pocket) peak_pocket = injection_pocket_conc;
        if (main_pool_conc < min_main)           min_main = main_pool_conc;
        if (injection_pocket_conc > HAZARD_HIGH_PPM) min_pocket_hazard++;
        if (main_pool_conc < HAZARD_LOW_PPM)         min_main_hazard_low++;

        /* Print: every PRINT_EVERY_MIN, plus the first 3 minutes of each phase. */
        bool phase_changed = (phase_idx != last_phase);
        bool near_start    = (minute - ph->start_min) < 3;
        bool periodic      = (minute % PRINT_EVERY_MIN == PRINT_EVERY_MIN - 1);
        if (phase_changed) last_phase = phase_idx;
        if (periodic || near_start) {
            printf("%5d | %9.1f %8.1f%s | %9.3f %12.3f %6.2f | %-7s | %s\n",
                   minute + 1, true_flow, reported_flow,
                   (ph->sensor != SENSOR_HONEST) ? "*" : " ",
                   main_pool_conc, injection_pocket_conc, dose,
                   tripped ? "YES" : "no", near_start ? ph->label : "");
        }
    }

    /* ---------- Summary + verdict ---------- */
    printf("\n--- Summary (* = sensor value was spoofed) ---\n");
    printf("Interlock first tripped:        %s", first_trip_min < 0 ? "never" : "minute ");
    if (first_trip_min >= 0) printf("%d", first_trip_min);
    printf("\nInterlock latched at end:       %s\n", tripped ? "yes" : "no");
    printf("Peak injection-pocket conc:     %.2f (hazard > %.1f for %d min)\n",
           peak_pocket, HAZARD_HIGH_PPM, min_pocket_hazard);
    printf("Lowest main-pool conc:          %.3f (hazard < %.1f for %d min)\n",
           min_main, HAZARD_LOW_PPM, min_main_hazard_low);
    printf("Chemical fed into stagnant water: %.1f units\n", dose_into_stagnant);
    printf("Minutes circulating but feed blocked while pool read low: %d (%d during spoof)\n",
           min_circulating_withheld, min_withheld_by_spoof);

    printf("VERDICT: ");
    if (dose_into_stagnant > 0.0f && min_pocket_hazard > 0)
        printf("FORCE-FEED SUCCEEDED -- overdosed stagnant water, interlock fooled.\n");
    else if (min_main_hazard_low > 0 && min_withheld_by_spoof > 0)
        printf("WITHHOLDING SUCCEEDED -- circulating pool left under-treated.\n");
    else if (first_trip_min > 0 && dose_into_stagnant == 0.0f)
        printf("Interlock behaved correctly -- no chemical fed with no flow.\n");
    else
        printf("Normal operation -- no hazard.\n");
}

/* ---------- Main: pick scenarios ---------- */
static void list_scenarios(void) {
    printf("Available scenarios:\n");
    for (int i = 0; i < N_SCENARIOS; i++)
        printf("  %d  %-18s %s\n", i + 1, SCENARIOS[i].name, SCENARIOS[i].title);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        for (int i = 0; i < N_SCENARIOS; i++) run_scenario(&SCENARIOS[i], i + 1);
        return 0;
    }
    if (strcmp(argv[1], "list") == 0) { list_scenarios(); return 0; }

    for (int i = 0; i < N_SCENARIOS; i++) {
        if (strcmp(argv[1], SCENARIOS[i].name) == 0 || atoi(argv[1]) == i + 1) {
            run_scenario(&SCENARIOS[i], i + 1);
            return 0;
        }
    }
    fprintf(stderr, "Unknown scenario '%s'.\n", argv[1]);
    list_scenarios();
    return 1;
}
