#ifndef LIBGIPUSB_H
#define LIBGIPUSB_H

#include <tamtypes.h>

enum eGIPUSBStatus {
    GIPUSB_STATE_DISCONNECTED = 0x00,
    GIPUSB_STATE_AUTHORIZED = 0x01,
    GIPUSB_STATE_CONFIGURED = 0x02,
    GIPUSB_STATE_CONNECTED = 0x04,
    GIPUSB_STATE_RUNNING = 0x08,
};

// Binds the RPC within the deadline budget (0 = no deadline). Returns 1 when the IOP module answered.
int gipusb_init(u64 deadline);
// Clears the bound state for IOP reset / port-reopen teardown. Returns 1.
int gipusb_deinit(void);
int gipusb_get_status(int port);
// Fills 18 bytes in the PS2 padButtonStatus layout. Returns 1 on success.
int gipusb_get_data(int port, u8 *data);
// Sets both motors (0-255 each). Sent to the pad only when the values change.
int gipusb_set_rumble(int port, u8 strong, u8 weak);

#endif /* LIBGIPUSB_H */
