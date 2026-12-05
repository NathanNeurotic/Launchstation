#include "types.h"
#include "loadcore.h"
#include "stdio.h"
#include "sifrpc.h"
#include "sysclib.h"
#include "usbd.h"
#include "usbd_macro.h"
#include "thbase.h"
#include "thsemap.h"
#include "intrman.h"
#include "gipusb.h"

IRX_ID("gipusb", 1, 0);

//#define DPRINTF(x...) printf(x)
#define DPRINTF(x...)

// RPC contract shared with iop/gipusb/ee/libgipusb.c
#define GIPUSB_GET_STATUS 2
#define GIPUSB_GET_DATA   3
#define GIPUSB_SET_RUMBLE 4
#define GIPUSB_BIND_RPC_ID 0x2F6B9D41

static const u8 power_on_packet[] = {GIP_CMD_POWER, GIP_OPT_INTERNAL, GIP_SEQ0, 0x01, GIP_PWR_ON};

static u8 in_buf[GIP_BUF_SIZE] __attribute__((aligned(64)));
static u8 out_buf[GIP_BUF_SIZE] __attribute__((aligned(64)));

// One interrupt-in read stays armed at all times. Each report is parsed in the
// callback and the next read is queued at once, so the RPC never waits on USB.
static volatile int io_armed = 0;

static gipusb_device gip;
static u16 gip_vid, gip_pid;
// Rumble cache: the last level the pad actually accepted.
static u8 gip_rumble_last[2];
// 0 until a level is known delivered to this pad; 255,255 is a real level, so it cannot be the marker.
static int gip_rumble_valid = 0;
// GIP sequence number, bumped on every output packet. Some Xbox One/Series firmware ignores packets
// that repeat a sequence number, so a fixed GIP_SEQ0 would be dropped after the first send.
static u8 gip_seq = GIP_SEQ0;
// Set while an async rumble transfer is in flight, cleared in rumble_cb, so gip_set_rumble does not
// overwrite gip_rumble_buf while USBD is still reading it (DMA in flight).
static volatile int rumble_in_flight = 0;

// Next non-zero sequence byte for an output packet (0 is reserved as GIP_SEQ0 / "no sequence").
static u8 gip_next_seq(void)
{
    if (++gip_seq == 0)
        gip_seq = 1;
    return gip_seq;
}


static int usb_probe(int devId);
static int usb_connect(int devId);
static int usb_disconnect(int devId);
static void usb_config_set(int result, int count, void *arg);

UsbDriver usb_driver = {NULL, NULL, "gipusb", usb_probe, usb_connect, usb_disconnect};

static int gip_is_interface(const UsbInterfaceDescriptor *interface)
{
    return interface->bInterfaceClass == GIP_INTF_CLASS &&
           interface->bInterfaceSubClass == GIP_INTF_SUBCLASS &&
           interface->bInterfaceProtocol == GIP_INTF_PROTOCOL;
}

static int usb_probe(int devId)
{
    UsbDeviceDescriptor *device;
    UsbConfigDescriptor *config;
    UsbInterfaceDescriptor *interface;

    device = (UsbDeviceDescriptor *)UsbGetDeviceStaticDescriptor(devId, NULL, USB_DT_DEVICE);
    if (device == NULL)
        return 0;

    config = (UsbConfigDescriptor *)UsbGetDeviceStaticDescriptor(devId, device, USB_DT_CONFIG);
    if (config == NULL)
        return 0;

    // Interface 0 carries the game input protocol; interface 1 is audio. Let USBD find the first
    // interface descriptor by type instead of stepping over config->bLength by hand, so a composite
    // pad with an Interface Association Descriptor (or other class-specific descriptors first) still
    // probes and a malformed descriptor cannot be walked past.
    interface = (UsbInterfaceDescriptor *)UsbGetDeviceStaticDescriptor(devId, config, USB_DT_INTERFACE);
    if (interface == NULL)
        return 0;
    return gip_is_interface(interface);
}

static void gip_neutral(void)
{
    int i;

    gip.data[0] = 0xFF;
    gip.data[1] = 0xFF;
    for (i = 2; i < 6; i++)
        gip.data[i] = 0x80;
    for (i = 6; i < GIPUSB_PAD_SIZE; i++)
        gip.data[i] = 0x00;
}

static void usb_release(void)
{
    if (gip.inEndp >= 0)
        UsbCloseEndpoint(gip.inEndp);

    if (gip.outEndp >= 0)
        UsbCloseEndpoint(gip.outEndp);

    io_armed = 0;
    gip.controlEndp = -1;
    gip.inEndp = -1;
    gip.outEndp = -1;
    gip.devId = -1;
    gip.status = GIPUSB_STATE_DISCONNECTED;
    // The next pad starts from neutral, with no rumble level carried over from this one.
    gip_neutral();
    gip_rumble_valid = 0;
}

static int usb_connect(int devId)
{
    UsbDeviceDescriptor *device;
    UsbConfigDescriptor *config;
    UsbInterfaceDescriptor *interface;
    UsbEndpointDescriptor *endpoint;
    int i;

    WaitSema(gip.lock);

    // Only one pad is supported.
    if (gip.devId != -1) {
        SignalSema(gip.lock);
        return 1;
    }

    device = (UsbDeviceDescriptor *)UsbGetDeviceStaticDescriptor(devId, NULL, USB_DT_DEVICE);
    config = (UsbConfigDescriptor *)UsbGetDeviceStaticDescriptor(devId, device, USB_DT_CONFIG);
    if (device == NULL || config == NULL) {
        SignalSema(gip.lock);
        return 1;
    }

    interface = (UsbInterfaceDescriptor *)UsbGetDeviceStaticDescriptor(devId, config, USB_DT_INTERFACE);
    if (interface == NULL || !gip_is_interface(interface)) {
        SignalSema(gip.lock);
        return 1;
    }

    gip.devId = devId;
    gip_vid = device->idVendor;
    gip_pid = device->idProduct;
    gip.status = GIPUSB_STATE_CONNECTED;
    gip.controlEndp = UsbOpenEndpoint(devId, NULL);

    // Walk the endpoint descriptors by type. A bLength of 0 on a malformed descriptor would otherwise
    // loop forever; UsbGetDeviceStaticDescriptor advances safely and returns NULL at the end.
    endpoint = (UsbEndpointDescriptor *)UsbGetDeviceStaticDescriptor(devId, interface, USB_DT_ENDPOINT);
    for (i = 0; i < interface->bNumEndpoints && endpoint != NULL; i++) {
        if (endpoint->bLength == 0)
            break;
        if ((endpoint->bmAttributes & 0x03) == USB_ENDPOINT_XFER_INT) {
            if ((endpoint->bEndpointAddress & USB_ENDPOINT_DIR_MASK) == USB_DIR_IN && gip.inEndp < 0)
                gip.inEndp = UsbOpenEndpointAligned(devId, endpoint);
            else if ((endpoint->bEndpointAddress & USB_ENDPOINT_DIR_MASK) == USB_DIR_OUT && gip.outEndp < 0)
                gip.outEndp = UsbOpenEndpointAligned(devId, endpoint);
        }
        endpoint = (UsbEndpointDescriptor *)UsbGetDeviceStaticDescriptor(devId, endpoint, USB_DT_ENDPOINT);
    }

    if (gip.inEndp < 0 || gip.outEndp < 0) {
        DPRINTF("GIPUSB: missing interrupt endpoints\n");
        usb_release();
        SignalSema(gip.lock);
        return 1;
    }

    // If the configuration request fails synchronously, usb_config_set never runs and gip.devId would
    // stay occupied forever; release the device so a later reconnect can bind.
    if (UsbSetDeviceConfiguration(gip.controlEndp, config->bConfigurationValue, usb_config_set, NULL) != USB_RC_OK) {
        DPRINTF("GIPUSB: set configuration not accepted\n");
        usb_release();
        SignalSema(gip.lock);
        return 1;
    }

    SignalSema(gip.lock);
    return 0;
}

static int usb_disconnect(int devId)
{
    WaitSema(gip.lock);

    if (gip.devId == devId)
        usb_release();

    SignalSema(gip.lock);
    return 0;
}

static void out_cb(int resultCode, int bytes, void *arg)
{
    // Power-on / init packets: nothing to track. They must not touch the rumble state below.
}

static void rumble_cb(int resultCode, int bytes, void *arg)
{
    // The rumble buffer is free to reuse once this transfer completes, whatever its result.
    rumble_in_flight = 0;

    // A failed rumble transfer makes the cache unknown, so the next request is sent again.
    if (resultCode != USB_RC_OK)
        gip_rumble_valid = 0;
}

// Rumble: GIP_CMD_RUMBLE 0x09 with 9 payload bytes, as xpad.c sends it:
//   payload[0] unused, [1] motors (0x0F = all), [2] left trigger, [3] right trigger,
//   [4] strong motor, [5] weak motor, [6] duration (0xFF = until changed), [7] delay, [8] repeat.
static u8 gip_rumble_buf[16] __attribute__((aligned(64)));

static void gip_set_rumble(u8 strong, u8 weak)
{
    int i;

    // Hold the lock while reading the endpoint/status and filling the shared buffer, so a concurrent
    // usb_disconnect() cannot close the endpoint or release the device under us.
    WaitSema(gip.lock);

    if (!(gip.status & GIPUSB_STATE_RUNNING) || gip.outEndp < 0) {
        SignalSema(gip.lock);
        return;
    }

    // Send only on change: the EE polls every frame and the motors do not need repeats.
    if (gip_rumble_valid && gip_rumble_last[0] == strong && gip_rumble_last[1] == weak) {
        SignalSema(gip.lock);
        return;
    }

    // A prior rumble transfer still in flight owns gip_rumble_buf; leave it alone and retry next poll.
    if (rumble_in_flight) {
        SignalSema(gip.lock);
        return;
    }

    for (i = 0; i < 16; i++)
        gip_rumble_buf[i] = 0;
    gip_rumble_buf[0] = GIP_CMD_RUMBLE;
    gip_rumble_buf[1] = 0x00;
    gip_rumble_buf[2] = gip_next_seq(); // fresh sequence so firmware does not drop the repeat
    gip_rumble_buf[3] = 0x09;
    gip_rumble_buf[5] = GIP_MOTOR_ALL;
    gip_rumble_buf[8] = strong;
    gip_rumble_buf[9] = weak;
    gip_rumble_buf[10] = 0xFF;                            // on-duration
    gip_rumble_buf[12] = (strong || weak) ? 0xEB : 0x00; // repeat so the motors sustain until changed

    // The level counts as delivered only when the transfer was accepted; otherwise the next request retries it.
    rumble_in_flight = 1;
    if (UsbInterruptTransfer(gip.outEndp, gip_rumble_buf, 13, rumble_cb, NULL) == USB_RC_OK) {
        gip_rumble_last[0] = strong;
        gip_rumble_last[1] = weak;
        gip_rumble_valid = 1;
    } else {
        rumble_in_flight = 0;
    }

    SignalSema(gip.lock);
}

// Converts an input report (cmd 0x20) into the PS2 padButtonStatus layout.
static void gip_parse(const u8 *d)
{
    u8 nd[GIPUSB_PAD_SIZE];
    int k;
    const u8 b4 = d[4];
    const u8 b5 = d[5];
    const u16 lt = (u16)(d[6] | (d[7] << 8));
    const u16 rt = (u16)(d[8] | (d[9] << 8));
    const s16 lx = (s16)(d[10] | (d[11] << 8));
    const s16 ly = (s16)(d[12] | (d[13] << 8));
    const s16 rx = (s16)(d[14] | (d[15] << 8));
    const s16 ry = (s16)(d[16] | (d[17] << 8));

    // Xbox buttons: Menu=Start, View=Select, A=Cross, B=Circle, X=Square, Y=Triangle.
    const int start = (b4 >> 2) & 1;
    const int select = (b4 >> 3) & 1;
    const int cross = (b4 >> 4) & 1;
    const int circle = (b4 >> 5) & 1;
    const int square = (b4 >> 6) & 1;
    const int triangle = (b4 >> 7) & 1;

    const int up = b5 & 1;
    const int down = (b5 >> 1) & 1;
    const int left = (b5 >> 2) & 1;
    const int right = (b5 >> 3) & 1;
    const int l1 = (b5 >> 4) & 1;
    const int r1 = (b5 >> 5) & 1;
    const int l3 = (b5 >> 6) & 1;
    const int r3 = (b5 >> 7) & 1;

    const int l2 = (lt >> 2) >= GIP_TRIGGER_DIGITAL;
    const int r2 = (rt >> 2) >= GIP_TRIGGER_DIGITAL;

    // Same bit layout as the DS4 mapping in ds34usb: inverted, active-low bytes.
    nd[0] = (u8)~(select | (l3 << 1) | (r3 << 2) | (start << 3) | (up << 4) | (right << 5) | (down << 6) | (left << 7));
    nd[1] = (u8)~(l2 | (r2 << 1) | (l1 << 2) | (r1 << 3) | (triangle << 4) | (circle << 5) | (cross << 6) | (square << 7));

    // PS2 sticks: 0x00 = left/up, 0xFF = right/down. Y is inverted, as in xpad.c.
    nd[2] = (u8)(128 + (rx >> 8));
    nd[3] = (u8)(127 - (ry >> 8));
    nd[4] = (u8)(128 + (lx >> 8));
    nd[5] = (u8)(127 - (ly >> 8));

    // Analog pressures, in the order the EE expects.
    nd[6] = right ? 0xFF : 0x00;
    nd[7] = left ? 0xFF : 0x00;
    nd[8] = up ? 0xFF : 0x00;
    nd[9] = down ? 0xFF : 0x00;
    nd[10] = triangle ? 0xFF : 0x00;
    nd[11] = circle ? 0xFF : 0x00;
    nd[12] = cross ? 0xFF : 0x00;
    nd[13] = square ? 0xFF : 0x00;
    nd[14] = l1 ? 0xFF : 0x00;
    nd[15] = r1 ? 0xFF : 0x00;
    nd[16] = (u8)(lt >> 2);
    nd[17] = (u8)(rt >> 2);

    // Publish the whole report at once: gip_get_pad may run from interrupt context.
    {
        int state = 0;
        CpuSuspendIntr(&state);
        for (k = 0; k < GIPUSB_PAD_SIZE; k++)
            gip.data[k] = nd[k];
        CpuResumeIntr(state);
    }
}

static void arm_in(void);

static void io_cb(int resultCode, int bytes, void *arg)
{
    io_armed = 0;

    // Other packets (announce, virtual key, firmware) carry no pad state and are skipped.
    if (resultCode == USB_RC_OK && bytes >= 4 + GIP_INPUT_MIN_LEN && in_buf[0] == GIP_CMD_INPUT)
        gip_parse(in_buf);

    arm_in();
}

static void arm_in(void)
{
    if (io_armed || gip.inEndp < 0 || !(gip.status & GIPUSB_STATE_RUNNING))
        return;

    io_armed = 1;
    if (UsbInterruptTransfer(gip.inEndp, in_buf, GIP_BUF_SIZE, io_cb, NULL) != USB_RC_OK)
        io_armed = 0;
}

// Xbox One pads stay silent until they receive the power-on packet.
// Xbox One S pads (045e:02ea, 045e:0b00) need this packet after the power-on one, as xpad.c sends it.
static const u8 xboxone_s_init[] = {GIP_CMD_POWER, GIP_OPT_INTERNAL, GIP_SEQ0, 0x0f, 0x06};
static u8 s_init_buf[16] __attribute__((aligned(64)));

static void usb_config_set(int result, int count, void *arg)
{
    int i;

    // This completion callback mutates gip; hold the lock so a disconnect in flight cannot release
    // the device from under it.
    WaitSema(gip.lock);

    // The device may have been pulled before this callback ran: its endpoints are gone, so stop.
    if (gip.devId < 0 || gip.outEndp < 0) {
        SignalSema(gip.lock);
        return;
    }

    // A configuration that did not take is not a pad: give the device back instead of reporting it running.
    if (result != USB_RC_OK) {
        DPRINTF("GIPUSB: configuration failed\n");
        usb_release();
        SignalSema(gip.lock);
        return;
    }

    gip.status |= GIPUSB_STATE_CONFIGURED;

    for (i = 0; i < sizeof(power_on_packet); i++)
        out_buf[i] = power_on_packet[i];
    out_buf[2] = gip_next_seq(); // every output packet carries a fresh sequence byte

    if (UsbInterruptTransfer(gip.outEndp, out_buf, sizeof(power_on_packet), out_cb, NULL) != USB_RC_OK) {
        DPRINTF("GIPUSB: power-on not accepted\n");
        usb_release();
        SignalSema(gip.lock);
        return;
    }

    if ((gip_vid == 0x045e && (gip_pid == 0x02ea || gip_pid == 0x0b00))) {
        for (i = 0; i < sizeof(xboxone_s_init); i++)
            s_init_buf[i] = xboxone_s_init[i];
        s_init_buf[2] = gip_next_seq();
        if (UsbInterruptTransfer(gip.outEndp, s_init_buf, sizeof(xboxone_s_init), out_cb, NULL) != USB_RC_OK) {
            DPRINTF("GIPUSB: Xbox One S init not accepted\n");
            usb_release();
            SignalSema(gip.lock);
            return;
        }
    }

    // Neutral until the first report of this pad; nothing from a previous pad is shown.
    gip_neutral();
    gip.status |= GIPUSB_STATE_RUNNING;
    arm_in();
    SignalSema(gip.lock);
}

static void gipusb_read(u8 *dst)
{
    int i;

    WaitSema(gip.lock);

    // Re-arms the read if a previous transfer failed.
    arm_in();

    for (i = 0; i < GIPUSB_PAD_SIZE; i++)
        dst[i] = gip.data[i];

    SignalSema(gip.lock);
}

// Copies the current pad state (18 bytes, padButtonStatus order) for freepad.
// Returns 1 when a pad is connected and running. Called from interrupt context,
// so it does not take gip.lock.
int gip_get_pad(u8 *dst)
{
    int i;

    if (!(gip.status & GIPUSB_STATE_RUNNING))
        return 0;

    for (i = 0; i < GIPUSB_PAD_SIZE; i++)
        dst[i] = gip.data[i];

    return 1;
}

int gip_status(void)
{
    return gip.status;
}

static void rpc_thread(void *data);
static void *rpc_sf(int cmd, void *data, int size);

static SifRpcDataQueue_t rpc_que __attribute__((aligned(16)));
static SifRpcServerData_t rpc_svr __attribute__((aligned(16)));

static int rpc_buf[64] __attribute((aligned(16)));

void rpc_thread(void *data)
{
    SifInitRpc(0);
    SifSetRpcQueue(&rpc_que, GetThreadId());
    SifRegisterRpc(&rpc_svr, GIPUSB_BIND_RPC_ID, rpc_sf, rpc_buf, NULL, NULL, &rpc_que);
    SifRpcLoop(&rpc_que);
}

void *rpc_sf(int cmd, void *data, int size)
{
    switch (cmd) {
        case GIPUSB_GET_STATUS:
            *(u8 *)data = gip.status;
            break;
        case GIPUSB_GET_DATA:
            gipusb_read((u8 *)data);
            break;
        case GIPUSB_SET_RUMBLE:
            gip_set_rumble(*((u8 *)data + 1), *((u8 *)data + 2));
            break;
        default:
            break;
    }

    return data;
}

int _start(int argc, char *argv[])
{
    int i;

    gip.devId = -1;
    gip.controlEndp = -1;
    gip.inEndp = -1;
    gip.outEndp = -1;
    gip.status = GIPUSB_STATE_DISCONNECTED;

    // Neutral state until the first report arrives.
    gip.data[0] = 0xFF;
    gip.data[1] = 0xFF;
    for (i = 2; i < 6; i++)
        gip.data[i] = 0x80;
    for (i = 6; i < GIPUSB_PAD_SIZE; i++)
        gip.data[i] = 0x00;

    gip.lock = CreateMutex(IOP_MUTEX_UNLOCKED);
    if (gip.lock < 0)
        return MODULE_NO_RESIDENT_END;

    // Create the RPC thread before registering the USB driver. If registration fails we delete the
    // thread and the mutex and unload; if CreateThread fails first, no driver is ever registered, so
    // USBD holds no dangling callbacks into memory this module is about to free.
    iop_thread_t rpc_th;

    rpc_th.attr = TH_C;
    rpc_th.thread = rpc_thread;
    rpc_th.priority = 40;
    rpc_th.stacksize = 0x800;
    rpc_th.option = 0;

    int thid = CreateThread(&rpc_th);
    if (thid <= 0) {
        DeleteSema(gip.lock);
        return MODULE_NO_RESIDENT_END;
    }

    if (UsbRegisterDriver(&usb_driver) != USB_RC_OK) {
        DPRINTF("GIPUSB: error registering USB driver\n");
        DeleteThread(thid);
        DeleteSema(gip.lock);
        return MODULE_NO_RESIDENT_END;
    }

    // Start the RPC loop only once the driver is registered.
    StartThread(thid, NULL);
    return MODULE_RESIDENT_END;
}
