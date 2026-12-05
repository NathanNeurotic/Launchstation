#include <kernel.h>
#include <sifrpc.h>
#include <string.h>
#include "libgipusb.h"
#include "../../ds34_bind.h"

// RPC contract shared with iop/gipusb/iop/gipusb.c
#define GIPUSB_GET_STATUS 2
#define GIPUSB_GET_DATA   3
#define GIPUSB_SET_RUMBLE 4
#define GIPUSB_BIND_RPC_ID 0x2F6B9D41

static SifRpcClientData_t gipusb;

static u8 rpcbuf[64] __attribute__((aligned(64)));

static u8 gipusb_inited = 0;

int gipusb_init(u64 deadline)
{
    // Honour the same deadline budget libds34usb/libds34bt use, so a missing IRX never hangs the EE
    // and a bounded startup stays bounded. A failed bind must not leave the previous "bound" state
    // standing: ds34BindUntil clears client->server, and gipusb_inited follows its result.
    gipusb_inited = ds34BindUntil(&gipusb, GIPUSB_BIND_RPC_ID, deadline);
    return gipusb_inited;
}

// Clears the bound state when the IOP resets or the pad ports are reopened, so a later gipusb_init
// rebinds from scratch instead of calling a stale client.
int gipusb_deinit(void)
{
    gipusb_inited = 0;
    return 1;
}

int gipusb_get_status(int port)
{
    if (!gipusb_inited)
        return 0;

    rpcbuf[0] = port;

    if (SifCallRpc(&gipusb, GIPUSB_GET_STATUS, 0, rpcbuf, 1, rpcbuf, 1, NULL, NULL) == 0)
        return rpcbuf[0];

    return 0;
}

int gipusb_get_data(int port, u8 *data)
{
    int ret;

    if (!gipusb_inited)
        return 0;

    rpcbuf[0] = port;

    ret = (SifCallRpc(&gipusb, GIPUSB_GET_DATA, 0, rpcbuf, 1, rpcbuf, 18, NULL, NULL) == 0);

    // Only a successful RPC filled rpcbuf; copying on failure would overwrite data with stale bytes.
    if (ret && data != NULL) {
        int interrupts = DIntr();
        memcpy(data, rpcbuf, 18);
        if (interrupts)
            EIntr();
    }

    return ret;
}

int gipusb_set_rumble(int port, u8 strong, u8 weak)
{
    if (!gipusb_inited)
        return 0;

    rpcbuf[0] = port;
    rpcbuf[1] = strong;
    rpcbuf[2] = weak;

    return (SifCallRpc(&gipusb, GIPUSB_SET_RUMBLE, 0, rpcbuf, 3, NULL, 0, NULL, NULL) == 0);
}
