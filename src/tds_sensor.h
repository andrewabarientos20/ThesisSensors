#ifndef TDS_SENSOR_H
#define TDS_SENSOR_H

void tds_init();
float read_tds();
float read_tds_avg(int samples = 10);

#endif