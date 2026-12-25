#!/bin/sh
cd "$(dirname "$0")"
${CC:-gcc} -O1 -Wall -Wextra -DBATT_HOST -I../../firmware/inc -o batt_host_test batt_host_test.c ../../firmware/src/ble_batt.c
./batt_host_test
