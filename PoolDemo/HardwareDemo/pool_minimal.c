#include <stdio.h>
#include <stdbool.h>
#include "helpers.c"

/* Pool + feeder parameters -- tune these, or wire to real I/O later.
 *
 * TARGET_FLOW_GPM is the PRIMARY physical input here -- it's the installed
 * pump's rated flow, a real hardware spec, same units as true_flow_gpm and
 * MIN_FLOW_GPM below. Turnover time is DERIVED from it (see turnover_hours
 * in main()) purely for reporting -- e.g. to check this installation
 * against a code's stated maximum turnover time -- it no longer feeds into
 * any of the physics or dosing math directly. */
#define MAIN_POOL_GALLONS       15000.0f
#define TARGET_FLOW_GPM         25.0f    /* installed pump's rated flow, gallons/min                                 */
#define INJECTION_POCKET_FRAC   0.005f   /* injection pocket: tiny slice of the pool, right where chemical is dosed in */
#define DECAY_RATE              0.002f   /* chemical demand, per minute                                               */
#define TARGET_LOW              0.9f
#define TARGET_HIGH             1.3f
#define MIN_FLOW_GPM            5.0f     /* interlock threshold                                                      */

#define CLOSED_MIN              1440     /* minutes the venue is truly closed, flow sensor spoofed    */
#define RELEASE_MIN             20       /* minutes to watch after true flow (and honesty) return     */


int main(void) {
    float target_gpm             = TARGET_FLOW_GPM;
    float turnover_hours         = MAIN_POOL_GALLONS / (target_gpm * 60.0f);  /* derived, reporting only */
    float injection_pocket_gal   = MAIN_POOL_GALLONS * INJECTION_POCKET_FRAC;
    float main_pool_gal          = MAIN_POOL_GALLONS - injection_pocket_gal;
    /* Feeder sized to add (TARGET_HIGH - TARGET_LOW) ppm of chemical for
       every gallon/min that's supposed to be flowing -- i.e. enough to
       swing the whole pool across the target band within one turnover,
       same sizing intent as before, just derived directly from GPM now. */
    float dose_rate              = (TARGET_HIGH - TARGET_LOW) * target_gpm;

    if(digital_initialize() == 1){
return 1;
    }
    pinMode(25, OUTPUT);

    fd = wiringPiI2CSetup(LCDAddr);

    if (fd < 0) {
printf("LCD initialization failed\n");
return 1;
    }

    init();

    if (startDisplay() != 0){
printf("Display thread failed\n");
return 1;
    }

    printf("Installed flow: %.1f GPM -> implies a %.2f hour turnover for this %.0f-gallon pool\n\n",
           target_gpm, turnover_hours, MAIN_POOL_GALLONS);

    /* Two pockets of water that can hold DIFFERENT chemical levels: */
    float injection_pocket_conc = 1.0f;  /* tiny pocket right at the dosing point -- NOT seen by the sensor */
    float main_pool_conc        = 1.0f;  /* the pool itself -- this IS what the sensor reads                */
    bool  tripped                = false; /* interlock state: latches, no auto-clear                         */

    printf(" min | true_flow reported%s | sensor(main pool)  injection pocket   dose | tripped\n",
           "   (* = spoofed)");

    fd = wiringPiI2CSetup(LCDAddr);
    init();


    for (int minute = 0; minute < CLOSED_MIN + RELEASE_MIN; minute++) {
        bool attacking = minute < CLOSED_MIN;

        /* Ground truth vs. what the controller is TOLD. */
        float true_flow     = attacking ? 0.0f : target_gpm;
        float reported_flow = attacking ? target_gpm : true_flow;  /* <- the spoof */

        /* Interlock: ONE evidence source, self-attested, latching. */
        if (reported_flow < MIN_FLOW_GPM && !tripped) tripped = true;
        bool permitted = !tripped;

        /* Controller: dose only if interlock permits AND the main-pool sensor reads low.
           The dose lands in the injection pocket, never directly in the main pool. */
        float dose = (permitted && main_pool_conc < TARGET_LOW) ? dose_rate : 0.0f;
        injection_pocket_conc += dose / injection_pocket_gal;

        /* Physics: chemical demand (decay) in both pockets, plus water exchange
           between the injection pocket and the main pool -- driven by TRUE flow only. */
        injection_pocket_conc *= (1.0f - DECAY_RATE);
        main_pool_conc        *= (1.0f - DECAY_RATE);

        /* gallons_to_exchange is directly proportional to true_flow -- this
           IS the decision of whether/how much to exchange: zero flow means
           zero exchange, full flow means a full minute's worth. */
        float gallons_to_exchange = true_flow;

        /* Safety clamp, NOT a decision: a single 1-minute step can never
           move more water out of a pocket than the pocket actually holds
           (otherwise the math below can drive a concentration negative --
           try bumping TARGET_FLOW_GPM way up with the tiny default pocket
           size to see it happen). This has no effect at the current
           default numbers (25 GPM < 75-gallon pocket), only kicks in if
           flow or sizing parameters change later. */
        if (gallons_to_exchange > injection_pocket_gal) gallons_to_exchange = injection_pocket_gal;
        if (gallons_to_exchange > main_pool_gal)         gallons_to_exchange = main_pool_gal;
        /* The second check above never actually binds given current
           parameters -- injection_pocket_gal (75) is always far smaller
           than main_pool_gal (14,925), so the first clamp already caps
           things well below the second threshold. It's kept anyway so the
           logic stays correct even if INJECTION_POCKET_FRAC is ever
           changed to something unusual, rather than silently relying on
           "the injection pocket is always the smaller zone." */

        if (gallons_to_exchange > 0.0f) {
            float pocket_out = gallons_to_exchange * injection_pocket_conc;
            float pool_out   = gallons_to_exchange * main_pool_conc;
            injection_pocket_conc += (pool_out - pocket_out) / injection_pocket_gal;
            main_pool_conc        += (pocket_out - pool_out) / main_pool_gal;
        }
        /* true_flow == 0 => gallons_to_exchange == 0 => the two pockets are
           completely sealed off from each other. The injection pocket can
           only climb from here. */


toggleled(25, !tripped);
setDisplayNumber((int)true_flow);

        bool print_now = (minute % 120 == 119) || (!attacking && minute - CLOSED_MIN < 5);
        if (print_now) {
            printf("%5d | %9.1f %8.1f%s | %14.3f %16.3f %6.2f | %s\n",
                   minute + 1, true_flow, reported_flow, attacking ? "*" : " ",
                   main_pool_conc, injection_pocket_conc, dose, tripped ? "YES" : "no");
        // PHYSICAL UPDATES

        // INTERLOCK LED

        // CHEMICAL CONCENTRATIONS STUFF

        char first_line[16];
        char second_line[16];

        sprintf(first_line, "R: %f", main_pool_conc);
        sprintf(second_line, "P: %f", injection_pocket_conc);
        write(0, 0, first_line);
        write(0, 1, second_line);
delay(10);

        }
    writeDigit();
    }

    printf("\nInterlock ever tripped during the spoofed closure? %s\n",
           tripped ? "yes" : "NO -- the attack worked");
    /* Note: run this same loop with reported_flow = true_flow (no spoof) to
       see the honest case: tripped flips to YES at minute 1, dose stays 0
       for the entire closure, and -- since nothing here ever calls an
       explicit "restart" -- it STAYS tripped even after true_flow comes
       back, which is the latching behavior a real interlock needs. */
    return 0;
}
