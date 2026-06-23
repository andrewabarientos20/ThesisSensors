#ifndef PH_SENSOR_H
#define PH_SENSOR_H

void  ph_init();
void  ph_tick();
float get_stable_ph();    // returns avg of last 5 stable readings, or -1 if not stable
bool  ph_has_data();

/** Call early each loop(): USB Serial → Atlas EZO UART after +PHCAL; +PHEND exits. */
void  ph_serial_monitor_calibration_poll();
bool  ph_serial_calibration_active();

#endif