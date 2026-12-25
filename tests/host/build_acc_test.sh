#!/bin/sh
# Host test of firmware/src/ble_acc.c (needs gcc or clang). Run from the folder that contains this script.
set -e
cd "$(dirname "$0")"
${CC:-gcc} -O1 -Wall -Wextra -I../../firmware/inc -o acc_host_test acc_host_test.c ../../firmware/src/ble_acc.c
./acc_host_test
