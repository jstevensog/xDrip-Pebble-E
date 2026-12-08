#include <pebble.h>
#include <stdarg.h>
#include "xdrip.h" // set DEBUG_LEVEL in here or on the pebble build command line
#include "constant.h"
#include "debug.h" // must be included after xdrip.h
#include "api/communication.h"
#ifdef ENABLE_TREND_RENDERER
#include "api/trend.h"
#endif
#include "ui/ui_og.h"
#include "ui/ui_gabbro.h"
#include "api/settings.h"

/**
 * Variables
 */
AppState state = {0};
bool global_lock = false;

// Boolean as mutex to prevent use after free 
static bool handling_second = false;
// variables for AppSync
AppSync sync_cgm;

// variables for timers and time
AppTimer *timer_cgm = NULL;
AppTimer *BT_timer = NULL;
AppTimer *health_send_timer = NULL;
AppTimer *stale_data_timer = NULL;
time_t time_now = 0;

// global variable for bluetooth connection
bool bluetooth_connected_cgm = true;

void reset_stale_timer_callback(void);
static void send_cmd_cgm(void);

/**
 * predefines
 */

#ifdef PBL_HEALTH
// health_poll - peek the current heart rate and step total into health_hr /
// health_steps. PebbleOS does not reliably emit HealthEventHeartRateUpdate at
// rest, so we read on demand from health_handler and the minute tick rather
// than keying off a specific event.
void health_poll(void) {

    if (!state.collect_health) return;

    time_t now = time(NULL);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_DIORITE)
    if (health_service_metric_accessible(HealthMetricHeartRateBPM, now, now)
        & HealthServiceAccessibilityMaskAvailable) {
        HealthValue bpm = health_service_peek_current_value(HealthMetricHeartRateBPM);
        if (bpm > 0) state.hbm = bpm;
    }
#endif

    time_t day_start = time_start_of_today();
    if (health_service_metric_accessible(HealthMetricStepCount, day_start, now)
        & HealthServiceAccessibilityMaskAvailable) {
        state.step_count = health_service_sum_today(HealthMetricStepCount);
    }
}


// health_handler - handler to deal with health events
void health_handler(HealthEventType event, void *context) {

    // Which type of event occurred?
    switch(event) {
        case HealthEventSignificantUpdate:
            LOG("health_handler: Significant Update");
        break;

        case HealthEventMovementUpdate:
             LOG("health_handler: Movement Update");
        break;

        case HealthEventMetricAlert:
             LOG("health_handler: Metric Alert");
        break;

        case HealthEventSleepUpdate:
            //LOG("health_handler: Sleep Update");
        break;
        
        case HealthEventHeartRateUpdate:
            LOG("health_handler: Heart rate Update");
        break;
        case HealthEventHRVUpdate:
            LOG("health_handler: Heart rate HRV Update");

    }
    health_poll();
    CALLBACK(state.wf_cb.update_health_displays);
} //end health_handler

void health_send(void *data) {

    health_send_timer = NULL;
    health_send_values(NULL);
}
// health_schedule_send - arm the one-shot send timer. Called from the CGM
// receive path so the reply goes out while the phone is awake.
void health_schedule_send(void) {

    INFO("HEALTH SEND SCHEDULE: %d", state.collect_health);
    if (!state.collect_health) return;
    if (health_send_timer == NULL || !app_timer_reschedule(health_send_timer, 2000)) {
        health_send_timer = app_timer_register(2000, health_send, NULL);
    }
}
#endif


// battery_handler - updates the pebble battery percentage.
static void battery_handler()
{

    BatteryChargeState charge_state = battery_state_service_peek();

    state.battery_is_charging = charge_state.is_charging;
    state.battery_level = charge_state.charge_percent;

    CALLBACK(state.wf_cb.update_battery_state);
} // end battery_handler

static bool alert_in_night_window(void) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);

    uint32_t c = t->tm_hour * 60 + t->tm_min;

    DEBUG("Alert disable window [%d]: now=%d start=%d stop=%d", state.night_window_enabled, state.night_window_start, state.night_window_end, now);

    if (!state.night_window_enabled) return false;

    // allow for both during day and past night transition
    return state.night_window_start < state.night_window_end ? c >= state.night_window_start && c < state.night_window_end : c >= state.night_window_start || c < state.night_window_end;
}

static void alert_handler_cgm(uint8_t alertValue)
{

    TRACE("ALERT HANDLER");
    LOG("alert_handler: alertValue: %d", alertValue);
    // CONSTANTS
    // constants for vibrations patterns; has to be uint32_t, measured in ms, maximum duration 10000ms
    // Vibe pattern: ON, OFF, ON, OFF; ON for 500ms, OFF for 100ms, ON for 100ms;

    // CURRENT PATTERNS
    const uint32_t highalert_fast[] = { 300,100,50,100,300,100,50,100,300,100,50,100,300,100,50,100,300,100,50,100,300,100,50,100,300,100,50,100,300,100,50,100,300 };
    const uint32_t medalert_long[] = { 500,100,100,100,500,100,100,100,500,100,100,100,500,100,100,100,500 };
    const uint32_t lowalert_beebuzz[] = { 75,50,50,50,75,50,50,50,75,50,50,50,75,50,50,50,75,50,50,50,75,50,50,50,75 };

    // PATTERN DURATION
    const uint8_t HIGHALERT_FAST_STRONG = 33;
    const uint8_t HIGHALERT_FAST_SHORT = (33/2);
    const uint8_t MEDALERT_LONG_STRONG = 17;
    const uint8_t MEDALERT_LONG_SHORT = (17/2);
    const uint8_t LOWALERT_BEEBUZZ_STRONG = 25;
    const uint8_t LOWALERT_BEEBUZZ_SHORT = (25/2);


    // CODE START

    if (state.vibrate_off || alert_in_night_window())
    {
        //turn off all vibrations is set, return out here
        return;
    }

    switch (alertValue)
    {

        case 0:
            //No alert
            //Normal (new data, in range, trend okay)
        break;

        case 1:
            ;
            //Low
            LOG("alert_handler: LOW ALERT");
            VibePattern low_alert_pat =
            {
                .durations = lowalert_beebuzz,
                .num_segments = LOWALERT_BEEBUZZ_STRONG,
            };
            if (state.vibrate_strong_off)
            {
                low_alert_pat.num_segments = LOWALERT_BEEBUZZ_SHORT;
            };
            vibes_enqueue_custom_pattern(low_alert_pat);
        break;

        case 2:
        ;
            // Medium Alert
            LOG("alert_handler: MEDIUM ALERT");
            VibePattern med_alert_pat =
            {
                .durations = medalert_long,
                .num_segments = MEDALERT_LONG_STRONG,
            };
            if (state.vibrate_strong_off)
            {
                med_alert_pat.num_segments = MEDALERT_LONG_SHORT;
            };
            vibes_enqueue_custom_pattern(med_alert_pat);
        break;

        case 3:
        ;
        // High Alert
            LOG("alert_handler: HIGH ALERT");
            VibePattern high_alert_pat =
            {
                .durations = highalert_fast,
                .num_segments = HIGHALERT_FAST_STRONG,
            };
            if (state.vibrate_strong_off)
            {
                high_alert_pat.num_segments = HIGHALERT_FAST_SHORT;
            };
            vibes_enqueue_custom_pattern(high_alert_pat);
        break;

    } // switch alertValue

} // end alert_handler_cgm

void BT_timer_callback(void *data);

void handle_bluetooth_cgm(bool bt_connected)
{

    TRACE("HANDLE BT: ENTER CODE");

    state.bluetooth_is_connected = bt_connected;

    if (bt_connected == false)
    {

        // Check state.bluetooth_alert for extended Bluetooth outage; if so, do nothing
        if (state.bluetooth_alert)
        {
            //Already vibrated and set message; out
            return;
        }

        // Check to see if the BT_timer needs to be set; if BT_timer is not null we're still waiting
        if (BT_timer == NULL)
        {
            // check to see if timer has popped
            if (!state.bluetooth_timer_pop)
            {
                //set timer
                BT_timer = app_timer_register((BT_ALERT_WAIT_SECS*MS_IN_A_SECOND), BT_timer_callback, NULL);
                // have set timer; next time we come through we will see that the timer has popped
                return;
            }
        }
        else
        {
            // BT_timer is not null and we're still waiting
            return;
        }

        // timer has popped
        // Vibrate; state.bluetooth_alert takes over until Bluetooth connection comes back on
        LOG("BT HANDLER: TIMER POP, NO BLUETOOTH");
        alert_handler_cgm(BTOUT_VIBE);
        state.bluetooth_alert = true;

        // Reset timer pop
        if(state.vibrate_repeat) 
        {
            state.bluetooth_timer_pop = false;
        }

        TRACE("NO BLUETOOTH");
        if (!state.bluetooth_message_off)
        {
#ifdef PBL_COLOR
            CALLBACK(state.wf_cb.set_delta_colour, GColorRed);
#endif
            CALLBACK(state.wf_cb.set_delta, "NO BLUETOOTH", 12);
            // make sure we get the data we need
            //dirty.need_cgm = 1;
            CALLBACK(state.gl_cb.update_stale_timeout);
            //state.gl_cb.update_stale_timeout();
        }

        // erase cgm and app ago times
        //CALLBACK(state.wf_cb.set_cgmtime, "", 0); //commented out to ensure cgmtime is displayed during bt outage
    }

    else
    {
        // Bluetooth is on, reset state.bluetooth_alert
        TRACE("HANDLE BT: BLUETOOTH ON");
        state.bluetooth_alert = false;
        DEBUG("SEND CGM FROM BT");
        send_cmd_cgm();

        if (BT_timer == NULL)
        {
            // no timer is set, so need to reset timer pop
            state.bluetooth_timer_pop = false;
        }
        // mark data as dirty to prompt hb send
        CALLBACK(state.wf_cb.set_delta, "???", 3);
#ifdef PBL_COLOR
        CALLBACK(state.wf_cb.update_colours);
#endif

    }

    TRACE("state.bluetooth_alert: %i", state.bluetooth_alert);
} // end handle_bluetooth_cgm


void BT_timer_callback(void *data)
{

    TRACE("BT TIMER CALLBACK: ENTER CODE");

    // reset timer pop and timer
    state.bluetooth_timer_pop = TRUE;
    if (BT_timer != NULL)
    {
        BT_timer = NULL;
    }

    // check bluetooth and call handler
    bluetooth_connected_cgm = bluetooth_connection_service_peek();
    handle_bluetooth_cgm(bluetooth_connected_cgm);

} // end BT_timer_callback

// send_cmd_cgm - Function to send dat to xDrip to cause a refresh/update of data.
// Needs to include configuration values that xDrip can read and respond to.
static void send_cmd_cgm(void)
{


    if(state.bluetooth_alert)
    {
        //BT is down rignt now, so don't do anything.
        //Note, we cannot log this, as BT must be up in order to log it.
        return;
    }

    // if bt escapes early (above) outbox_begin MAY NOT be triggered as it will leave the outbox in
    // an unrecoverable state, the entire function must be performed if app_message_outbox_begin succeeds.

    comm_request_heartbeat();

    TRACE("send_cmd_cgm: done");
} // end send_cmd_cgm


bool stale_receiver(Tuple *data) {

    //assume dictionary from xDrip.  So reset the stale_data_timer
    if(data->key == FRAMEWORK_BGL_VALUE || data->key == FRAMEWORK_BGL_SERIES) 
    {
        INFO("Recieved comms from xDrip.  Resetting stale_data_timer to %i minutes", state.stale_data_timeout);
        reset_stale_timer_callback();
        return true;
    }
    return false;
}

AppTimer *deffered_send_cmd_cgm_timer = NULL;
void deferred_send_cmd_cgm(void *data) {

    deffered_send_cmd_cgm_timer = NULL;
    /* WARNING("SEND CGM FROM DEFERRED"); */
    send_cmd_cgm();
}

#define SENSOR_DELAY_TIME 15 // average is about 5-7s for DxOne+
void reset_stale_timer_callback(void) {

    INFO("STALE TIMER RESET");

    int32_t timeout = 0;
    int32_t now = time(NULL);
    int32_t delta = now - state.cgm_time;
    int32_t next_interval = state.cgm_time == 0 ? state.sensor.interval : (state.sensor.interval - (delta % state.sensor.interval)); 
    /**
     * stale data timer logic:
     * data is likely valid, time since last update > stale timer -> report stale message
     * data is valid, we have data and data present is smaller than sensor update interval -> wait till sensor interval + 5s
     * data is valid, time is greater than last known + sensor interval -> request update
     * data is invalid, we have some data and data present is smaller than sensor update interval -> request reset
     * data is invalid, we have no data -> request reset
     */

/*     DEBUG("reset_stale_timer: stale_data_timeout=%d, cgm_time=%d ", state.stale_data_timeout, state.cgm_time); */
/*     DEBUG("reset_stale_timer: stale_data_last_tick_time=%d, now=%d", state.stale_data_last_tick_time, now); */
/*     if (state.cgm_time != 0 && now >= (int32_t) (state.stale_data_last_tick_time + state.stale_data_timeout)) { */
/*         state.stale_data_last_tick_time = (uint32_t)now; */
/*         DEBUG("reset_stale_timer: setting Stale Data and setting timer to %d", state.stale_data_timeout); */
/*         CALLBACK(state.wf_cb.set_delta, "Stale Data!", sizeof("Stale Data!")); // this has no effect if bluetooth is off  */
/*         CALLBACK(state.gl_cb.alert_handler, APPSYNC_ERR_VIBE); */
/*         if (!state.bluetooth_is_connected) { */
/*             CALLBACK(state.wf_cb.set_icon, NO_ANTENNA); */
/*             CALLBACK(state.wf_cb.set_message, "Conn. lost", sizeof("Conn. lost")); */
/*         } */
/*         state.dirty.need_cgm = 1; */
/*         //timeout = 1 * SECONDS_PER_MINUTE * MS_IN_A_SECOND; // this was too agressive, especially overnight.  Best to be the same as the initial timeout. */
/*         timeout = (int32_t) state.stale_data_timeout; */
/*         // defer update a bit, we might have a settings update, if debug wait longer  */
/* #if DEBUG_LEVEL >= DEBUG_LEVEL_INFO */
/*         if (NULL == deffered_send_cmd_cgm_timer) deffered_send_cmd_cgm_timer = app_timer_register(2000, deferred_send_cmd_cgm, NULL); */
/* #else */
/*         if (NULL == deffered_send_cmd_cgm_timer) deffered_send_cmd_cgm_timer = app_timer_register(500, deferred_send_cmd_cgm, NULL); */
/* #endif */
/*     } else if (state.dirty.need_cgm == 0 && interval < state.sensor.interval) { */
/*         DEBUG("reset_stale_timer: Normal reset"); */
/*         timeout = (state.sensor.interval - (now - state.cgm_time) + SENSOR_DELAY_TIME) * MS_IN_A_SECOND; */
/* #<{(|    } else if (state.dirty.need_cgm == 0 && interval > state.sensor.interval && interval < state.sensor.interval + 60) { */
/*         // need to understand this calculation as it comes out way too large.  I think it is the MS_IN_A_SECOND that is causing this.  It should be resetting the timer to around state.stale_data_timeout */
/*         DEBUG("reset_stale_timer: Normal interval"); */
/*         timeout = (state.sensor.interval + SENSOR_DELAY_TIME) * MS_IN_A_SECOND; */
/* |)}>#    } else { */
/*         DEBUG("reset_stale_timer: Invalid data"); */
/*         DEBUG("%d %d %d", state.dirty.need_cgm, interval, state.stale_data_timeout); */
/*         // likely invalid data, request reset */
/*         state.dirty.need_cgm = 1; */
/*         state.dirty.need_cgm_reset = 1; */
/*         if (trend_isinitialized()) trend_reset(); */
/* #if DEBUG_LEVEL >= DEBUG_LEVEL_INFO */
/*         if (NULL == deffered_send_cmd_cgm_timer) deffered_send_cmd_cgm_timer = app_timer_register(2000, deferred_send_cmd_cgm, NULL); */
/* #else */
/*         if (NULL == deffered_send_cmd_cgm_timer) deffered_send_cmd_cgm_timer = app_timer_register(500, deferred_send_cmd_cgm, NULL); */
/* #endif */
/*         timeout = 1 * SECONDS_PER_MINUTE * MS_IN_A_SECOND; */
/*     } */

    // assumptions:
    // all data should be retrieved well within 10 seconds, unless you have a follower. This means that if the timer
    // should fire 10 seconds after the escheduled interval time it should have either already been updated
    // or something went wrong in which case the function checks the current state.
    bool update = false;
    DEBUG("reset_stale_timer: state: %d, cgm_time: %d delta: %ds next_interval: %ds", state.bgl_state, state.cgm_time, delta, next_interval);
    // all is in seconds from here
    // state only gets worse, recovery is checked on data reception
    // the state "machine" makes it more clear what the watch thinks is going on
    switch (state.bgl_state) {
        case BGL_STATE_VALID:
            if (delta < state.sensor.interval + 10) {
                state.stale_counter = 0; // reset stale counter
                // valid next item timeout (next interval)
                break;
            } // else fallthrough to stale, but it will likely recover when deta get's parsed
            state.bgl_state = BGL_STATE_STALE;
            // fallthrough
        case BGL_STATE_STALE:
        // need to test for sensor.warmup and prevent any vibrations if true.  Data is not really stale.
            DEBUG("reset_stale_timer: sensor.interval: %d, delta: %ds stale_data_timeout: %ds cgm_time: %d", state.sensor.interval, delta, (state.stale_data_timeout / 1000), state.cgm_time);
            if (delta > state.sensor.interval + 30 && delta < (int32_t) state.stale_data_timeout / 1000) {
                DEBUG("reset_stale_timer: requesting update, setting need_cgm");
                // request update but do not report as stale
                state.dirty.need_cgm = 1;
                update = true;

                // if the stale data trigger is in the next interval window, trigger then (so it will vibe/do it's thing)
                if (state.stale_data_timeout / 1000 < (uint32_t) delta + next_interval) {
                    DEBUG("reset_stale_timer: stale_data_timeout: %ds, delta: %ds, next_interval: %ds", state.stale_data_timeout / 1000, delta, next_interval);
                    // stale show is done outside the switch
                    //timeout = (state.stale_data_timeout / 1000) - delta + 5;
                    if(!state.sensor.warmup) state.stale_counter =  (uint16_t) (state.stale_data_timeout / 60000);
                    DEBUG("reset_stale_timer: timeout: %ds", timeout);
                }

                break;
            } else if (delta > (int32_t) state.stale_data_timeout / 1000 && state.cgm_time != 0) {
                DEBUG("reset_stale_timer: delta > stale_data_timeout && cgm_time is not 0");
                state.dirty.need_cgm = 1;
                update = true;

                // set timeout for 1 minute
                if (state.stale_counter < 10) timeout = 60; // 60 seconds
                state.stale_counter++;
                DEBUG("reset_stale_timer: timeout: %ds, stale_counter: %d", timeout, state.stale_counter);
                break;
            } else if (delta <= state.sensor.interval + 30) {
                DEBUG("reset_stale_timer: delta <= sensor_inteval + 30 seconds");
                // we somehow did not get to a valid state despite likely  being in one
                // check in a minute
                if (state.stale_counter < 10) timeout = 60; // 60 seconds
                state.stale_counter++;
                DEBUG("reset_stale_timer: timeout: %ds, stale_counter: %d", timeout, state.stale_counter);
                break;
            } // else state is invalid
            // fallthrough
        default:
            state.bgl_state = BGL_STATE_INVALID;
            // fallthrough
        case BGL_STATE_INVALID :
            DEBUG("reset_stale_timer: fell through to BGL_STATE_INVALID");
            state.stale_counter++;
            state.dirty.need_cgm = 1;
            state.dirty.need_cgm_reset = 1;
            update = true;
            if (state.stale_counter < 10) timeout = 60; // 60 seconds
            DEBUG("reset_stale_timer: timeout: %ds, stale_counter: %d", timeout, state.stale_counter);
            break;
    }

    // check if we need to show stale in delta text box
    // First, we do not do this if state.sensor.warmup is true.
    // Then, we do not call this until the value of state.stale_counter * 60 is > state.stale_data_timeout.
    DEBUG("reset_stale_timer: sensor.warmup: %d, stale_counter seconds: %d", state.sensor.warmup, state.stale_counter * 60);
    if (!state.sensor.warmup && state.stale_data_timeout / 1000 <= (uint32_t) (state.stale_counter * 60)) {
        DEBUG("reset_stale_timer: triggerd display Stale Data! and alert vibration");
        //reset state.stale_counter to begin the next interval
        state.stale_counter = 0;
        // report stale, request update 
        CALLBACK(state.wf_cb.set_delta, "Stale Data!", sizeof("Stale Data!")); // this has no effect if bluetooth is off 
        CALLBACK(state.gl_cb.alert_handler, APPSYNC_ERR_VIBE);
        if (!state.bluetooth_is_connected) {
            CALLBACK(state.wf_cb.set_icon, NO_ANTENNA);
            CALLBACK(state.wf_cb.set_message, "Conn. lost", sizeof("Conn. lost"));
        }
    }

    // set for next expected interval + 10s if not alternative timeout has been set
    if (timeout == 0) timeout = next_interval + 10; 

    // send heartbeat to request update
    if ((update && time(NULL) - state.stale_data_last_tick_time > 30) || (!state.use_png && !trend_isinitialized())) {
        state.stale_data_last_tick_time = (int32_t)time(NULL);
        // if we have full debugging enabled, the timeout will trigger faster than the watch can output logs so we take longer
#if defined(DEBUG_LEVEL) && DEBUG_LEVEL >= DEBUG_LEVEL_INFO
        if (NULL == deffered_send_cmd_cgm_timer) deffered_send_cmd_cgm_timer = app_timer_register(2000, deferred_send_cmd_cgm, NULL);
#else
        if (NULL == deffered_send_cmd_cgm_timer) deffered_send_cmd_cgm_timer = app_timer_register(500, deferred_send_cmd_cgm, NULL);
#endif
    }

    if(state.stale_data_last_tick_time == 0) {
        state.stale_data_last_tick_time = (int32_t)time(NULL);
    }
    // make ms
    timeout *= MS_IN_A_SECOND;
    DEBUG("reset_stale_timer: state: %d timeout=%d, stale_data_timer=%d", state.bgl_state, timeout, stale_data_timer);
    if (NULL == stale_data_timer || !app_timer_reschedule(stale_data_timer, timeout)) {
        stale_data_timer = app_timer_register(timeout, handle_stale_data_tick, NULL);
    }
}

// stale data tick handler
void handle_stale_data_tick(void *data)
{

    INFO("handle_stale_data_tick: entered");
    stale_data_timer = NULL;
    reset_stale_timer_callback();
    INFO("handle_stale_data_tick: reset stale_data_timer");
}

// second tick handler, used for seconds display
void handle_second_tick_cgm(struct tm* tick_time_cgm, TimeUnits units_changed_cgm)
{

    TRACE("handle_second_tick_cgm:");
    // CODE START
    handling_second = true;
    CALLBACK(state.wf_cb.seconds_tick, tick_time_cgm, units_changed_cgm);
    handling_second = false;

} // end handle_second_tick_cgm

/**
 * Check minute and day data
 */
void handle_minute_tick_cgm(struct tm* tick_time_cgm, TimeUnits units_changed_cgm)
{
    TRACE("handle_minute_tick_cgm:");

    // CODE START
    if (units_changed_cgm & MINUTE_UNIT)
    {
        LOG("handle_minute_tick_cgm: tick");
#ifdef PBL_HEALTH
        // keep health_hr / health_steps current; the send itself is driven off
        // an incoming CGM push (health_schedule_send), not this tick
        health_poll();
#endif
        CALLBACK(state.wf_cb.minutes_tick, tick_time_cgm, units_changed_cgm);
    }

} // end handle_minute_tick_cgm

static void init_cgm(void)
{

    LOG("init_cgm");
    comm_init();
    settings_init(&state); // register appmg updates and callbacks

    // register app message receivers, comm_receiver is always registered 
    comm_add_receiver(settings_receiver);
#ifdef ENABLE_TREND_RENDERER
    comm_add_receiver(trend_receiver);
#endif
    if (state.use_analogue_wf) {
#ifdef PBL_PLATFORM_GABBRO
        ui_gabbro_init();
#endif
    } else {
        ui_og_init(&state); // register main ui and callbacks
    }
    state.gl_cb.alert_handler = alert_handler_cgm;
    state.gl_cb.update_stale_timeout = reset_stale_timer_callback;
#ifdef PBL_HEALTH
    state.gl_cb.health_poll = health_poll;
    state.gl_cb.health_schedule_send = health_schedule_send;
#endif

    TRACE("INIT CODE IN");

    // subscribe to the tick timer service
    if (state.enable_seconds) tick_timer_service_subscribe(SECOND_UNIT, handle_second_tick_cgm);

    tick_timer_service_subscribe(MINUTE_UNIT, handle_minute_tick_cgm);

    stale_data_timer = app_timer_register(state.stale_data_timeout, handle_stale_data_tick, NULL);

    // subscribe to the bluetooth connection service
    bluetooth_connection_service_subscribe(handle_bluetooth_cgm);

    //subscribe to the battery handler
    battery_state_service_subscribe(battery_handler);
    battery_handler();

#ifdef PBL_HEALTH
    //subscribe to the health service
    if(!health_service_events_subscribe(health_handler, NULL)) {
        LOG("Error subscribing to Health");
    }
    // restore whether the phone last asked us to report health data
    state.collect_health = persist_exists(state.collect_health) ? persist_read_bool(state.collect_health) : false;
    LOG("init_cgm: state.collect_health \"%u\".", state.collect_health);
    if (state.collect_health) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_DIORITE) || defined(PBL_PLATFORM_FLINT) || defined(PBL_PLATFORM_GABBRO)
        health_service_set_heart_rate_sample_period(600);
#endif
        health_poll();
    }
#endif

    // request data is need be
    CALLBACK(state.gl_cb.update_stale_timeout);

    LOG("init_cgm done.");
}    // end init_cgm

static void deinit_cgm(void)
{

    INFO("DEINIT CODE IN");
    // Make sure we are not handling a second tick.
    while (handling_second) {};

    settings_deinit();
    ui_og_deinit();

    TRACE("window_unload_cgm: deinitialise app_sync");
    app_sync_deinit(&sync_cgm);

    // unsubscribe to the tick timer service
    TRACE("DEINIT, UNSUBSCRIBE TICK TIMER");
    tick_timer_service_unsubscribe();

    app_timer_cancel(stale_data_timer);

    // unsubscribe to the bluetooth connection service
    TRACE("DEINIT, UNSUBSCRIBE BLUETOOTH");
    bluetooth_connection_service_unsubscribe();

    battery_state_service_unsubscribe();
#ifdef PBL_HEALTH
    health_service_events_unsubscribe();
    if (health_send_timer != NULL) {
        app_timer_cancel(health_send_timer);
        health_send_timer = NULL;
    }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_DIORITE) || defined(PBL_PLATFORM_FLINT) || defined(PBL_PLATFORM_GABBRO)
    if (state.collect_health) health_service_set_heart_rate_sample_period(0);
#endif
#endif

    // cancel timers if they exist
    TRACE("DEINIT, CANCEL APP TIMER");
    if (timer_cgm != NULL)
    {
        app_timer_cancel(timer_cgm);
        timer_cgm = NULL;
    }

    TRACE("DEINIT, CANCEL BLUETOOTH TIMER");
    if (BT_timer != NULL)
    {
        app_timer_cancel(BT_timer);
        BT_timer = NULL;
    }
    // make sure the stale timer is triggered
    reset_stale_timer_callback();

    TRACE("DEINIT CODE OUT");
} // end deinit_cgm


/**
 * Pebble SDK does not support varargs, so we result to simply writing a string

 */
int mgdl_to_mmoll_str(int mgdl, char *result, const int size, int unit) {
    const char *fmt = unit ? "%s%d.%d mmol/l" : "%s%d.%d";
    int val = MGDL_TO_MMOL(mgdl);
    int dec = MGDL_TO_MMOL_DEC(mgdl);
  
    // fix rounding up
    if (dec == 10) {
        val++;
        dec = 0;
    } else if (dec == -10) {
        val--;
        dec = 0;
    }
    return snprintf(result, size, fmt, (dec < 0 && val == 0) || val < 0 ? "-" : "", abs(val), abs(dec));
}

int main(void)
{
#ifdef TRACE_LOG
#pragma message "Build with trace collection enabled"
    trace_init();
#endif
    init_cgm();
    app_event_loop();
    deinit_cgm();
#ifdef TRACE_LOG
    trace_print();
#endif
} // end main
