// SES V300, BLE stage 2: L2CAP/ATT server with a tiny GATT database (device name + one private service).
//
//   Service  53455300-0300-4f45-5000-534c49444500   (handles 0x0004..0x0009)
//     RX char 53455301-...  write / write without response   (handle 0x0006)  - the phone sends data here
//     TX char 53455302-...  notify                            (handle 0x0008, CCCD 0x0009) - the tag answers here
//
#ifndef BLE_ATT_H
#define BLE_ATT_H

#include <stdint.h>
#include <stdbool.h>

void att_reset(void);                              // new connection
void att_rx(const uint8_t *att, uint8_t len);      // one ATT PDU received on L2CAP channel 4
bool att_notify(const uint8_t *data, uint8_t len); // notification on the TX characteristic (len <= 20); false if not enabled/queue full

#endif
