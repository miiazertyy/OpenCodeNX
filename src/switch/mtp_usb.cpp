// mtp_usb.cpp — MTP over the console's USB-C port (usb:ds): the device and
// interface descriptors of an MTP device (class 6/1/1: a still-image device,
// which Windows, Linux and OpenMTP open as MTP), two bulk endpoints and an
// interrupt one, and a thread that answers the PC with mtp::Responder.
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "core/i18n.hpp"
#include "core/mtp.hpp"
#include "core/util.hpp"
#include "platform/platform.hpp"

namespace oc::mtp {

namespace {
constexpr size_t kBufSize = 1024 * 1024;   // a multiple of every packet size

std::mutex g_mu;
std::atomic<bool> g_running{false};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_thread{false};
std::string g_status = "off";

void set_status(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_status = s;
}

std::string hex(Result rc) {
    char b[16];
    snprintf(b, sizeof b, "0x%x", rc);
    return b;
}

class UsbTransport : public Transport {
public:
    UsbDsEndpoint* in = nullptr;    // to the PC
    UsbDsEndpoint* out = nullptr;   // from the PC
    UsbDsEndpoint* irq = nullptr;   // events (none sent)
    uint8_t* buf = nullptr;
    size_t packet = 512;

    uint8_t* buffer() override { return buf; }
    size_t buffer_size() const override { return kBufSize; }
    size_t packet_size() const override { return packet; }

    static bool configured() {
        UsbState st = UsbState_Detached;
        return R_SUCCEEDED(usbDsGetState(&st)) && st == UsbState_Configured;
    }

    // One transfer on an endpoint, giving up when the cable goes or we stop.
    long transfer(UsbDsEndpoint* ep, size_t size) {
        u32 urb = 0;
        if (R_FAILED(usbDsEndpoint_PostBufferAsync(ep, buf, size, &urb))) return -1;
        for (;;) {
            Result rc = eventWait(&ep->CompletionEvent, 100'000'000ull);
            if (R_SUCCEEDED(rc)) break;
            if (g_stop.load() || !configured()) {
                usbDsEndpoint_Cancel(ep);
                eventWait(&ep->CompletionEvent, 1'000'000'000ull);
                eventClear(&ep->CompletionEvent);
                return -1;
            }
        }
        eventClear(&ep->CompletionEvent);
        UsbDsReportData rd;
        u32 done = 0;
        if (R_FAILED(usbDsEndpoint_GetReportData(ep, &rd)) || R_FAILED(usbDsParseReportData(&rd, urb, nullptr, &done))) return -1;
        return (long)std::min<u32>(done, (u32)size);
    }

    long read() override { return transfer(out, kBufSize); }
    bool write(size_t n) override { return transfer(in, n) == (long)n; }
};

// The device as the PC sees it.
Result setup(UsbTransport& t) {
    Result rc = usbDsInitialize();
    if (R_FAILED(rc)) return rc;
    static const u16 langs[1] = {0x0409};
    u8 iManufacturer = 0, iProduct = 0, iSerial = 0;
    rc = usbDsAddUsbLanguageStringDescriptor(nullptr, langs, 1);
    if (R_SUCCEEDED(rc)) rc = usbDsAddUsbStringDescriptor(&iManufacturer, "Nintendo");
    if (R_SUCCEEDED(rc)) rc = usbDsAddUsbStringDescriptor(&iProduct, "Nintendo Switch");
    if (R_SUCCEEDED(rc)) rc = usbDsAddUsbStringDescriptor(&iSerial, "OpenCodeNX-MTP");
    struct usb_device_descriptor dev = {};
    dev.bLength = USB_DT_DEVICE_SIZE;
    dev.bDescriptorType = USB_DT_DEVICE;
    dev.bcdUSB = 0x0200;
    dev.bMaxPacketSize0 = 0x40;
    dev.idVendor = 0x057e;    // Nintendo
    dev.idProduct = 0x201d;   // not libnx's 0x3000, which PC tools may have bound a driver to
    dev.bcdDevice = 0x0100;
    dev.iManufacturer = iManufacturer;
    dev.iProduct = iProduct;
    dev.iSerialNumber = iSerial;
    dev.bNumConfigurations = 1;
    if (R_SUCCEEDED(rc)) rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &dev);
    dev.bcdUSB = 0x0300;
    dev.bMaxPacketSize0 = 0x09;
    if (R_SUCCEEDED(rc)) rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &dev);
    u8 bos[0x16] = {0x05, USB_DT_BOS, 0x16, 0x00, 0x02,
                    0x07, USB_DT_DEVICE_CAPABILITY, 0x02, 0x02, 0x00, 0x00, 0x00,
                    0x0a, USB_DT_DEVICE_CAPABILITY, 0x03, 0x00, 0x0c, 0x00, 0x03, 0x00, 0x00, 0x00};
    if (R_SUCCEEDED(rc)) rc = usbDsSetBinaryObjectStore(bos, sizeof bos);
    if (R_FAILED(rc)) return rc;

    UsbDsInterface* intf = nullptr;
    rc = usbDsRegisterInterface(&intf);
    if (R_FAILED(rc)) return rc;
    struct usb_interface_descriptor id = {};
    id.bLength = USB_DT_INTERFACE_SIZE;
    id.bDescriptorType = USB_DT_INTERFACE;
    id.bInterfaceNumber = intf->interface_index;
    id.bNumEndpoints = 3;
    id.bInterfaceClass = USB_CLASS_IMAGE;   // still image: PTP, which MTP extends
    id.bInterfaceSubClass = 0x01;
    id.bInterfaceProtocol = 0x01;
    struct usb_endpoint_descriptor ep_in = {}, ep_out = {}, ep_irq = {};
    ep_in.bLength = ep_out.bLength = ep_irq.bLength = USB_DT_ENDPOINT_SIZE;
    ep_in.bDescriptorType = ep_out.bDescriptorType = ep_irq.bDescriptorType = USB_DT_ENDPOINT;
    ep_in.bEndpointAddress = USB_ENDPOINT_IN + id.bInterfaceNumber + 1;
    ep_out.bEndpointAddress = USB_ENDPOINT_OUT + id.bInterfaceNumber + 1;
    ep_irq.bEndpointAddress = USB_ENDPOINT_IN + id.bInterfaceNumber + 2;
    ep_in.bmAttributes = ep_out.bmAttributes = USB_TRANSFER_TYPE_BULK;
    ep_irq.bmAttributes = USB_TRANSFER_TYPE_INTERRUPT;
    ep_in.wMaxPacketSize = ep_out.wMaxPacketSize = 0x200;
    ep_irq.wMaxPacketSize = 0x1c;
    ep_irq.bInterval = 0x06;
    struct usb_ss_endpoint_companion_descriptor comp = {};
    comp.bLength = sizeof comp;
    comp.bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION;
    comp.bMaxBurst = 0x0f;

    auto add = [&](UsbDeviceSpeed sp, const void* d, size_t n) {
        if (R_SUCCEEDED(rc)) rc = usbDsInterface_AppendConfigurationData(intf, sp, d, n);
    };
    add(UsbDeviceSpeed_High, &id, USB_DT_INTERFACE_SIZE);
    add(UsbDeviceSpeed_High, &ep_in, USB_DT_ENDPOINT_SIZE);
    add(UsbDeviceSpeed_High, &ep_out, USB_DT_ENDPOINT_SIZE);
    add(UsbDeviceSpeed_High, &ep_irq, USB_DT_ENDPOINT_SIZE);
    ep_in.wMaxPacketSize = ep_out.wMaxPacketSize = 0x400;
    add(UsbDeviceSpeed_Super, &id, USB_DT_INTERFACE_SIZE);
    add(UsbDeviceSpeed_Super, &ep_in, USB_DT_ENDPOINT_SIZE);
    add(UsbDeviceSpeed_Super, &comp, USB_DT_SS_ENDPOINT_COMPANION_SIZE);
    add(UsbDeviceSpeed_Super, &ep_out, USB_DT_ENDPOINT_SIZE);
    add(UsbDeviceSpeed_Super, &comp, USB_DT_SS_ENDPOINT_COMPANION_SIZE);
    struct usb_ss_endpoint_companion_descriptor icomp = comp;
    icomp.bMaxBurst = 0;
    icomp.wBytesPerInterval = 0x1c;
    add(UsbDeviceSpeed_Super, &ep_irq, USB_DT_ENDPOINT_SIZE);
    add(UsbDeviceSpeed_Super, &icomp, USB_DT_SS_ENDPOINT_COMPANION_SIZE);
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_RegisterEndpoint(intf, &t.in, ep_in.bEndpointAddress);
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_RegisterEndpoint(intf, &t.out, ep_out.bEndpointAddress);
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_RegisterEndpoint(intf, &t.irq, ep_irq.bEndpointAddress);
    if (R_SUCCEEDED(rc)) rc = usbDsInterface_EnableInterface(intf);
    if (R_SUCCEEDED(rc)) rc = usbDsEnable();
    return rc;
}

void service() {
    UsbTransport t;
    t.buf = (uint8_t*)aligned_alloc(0x1000, kBufSize);
    Result rc = t.buf ? setup(t) : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    if (R_FAILED(rc)) {
        set_status("the USB port didn't open (" + hex(rc) + "); another app or sysmodule may be using it");
        usbDsExit();
        free(t.buf);
        g_running = false;
        g_thread = false;
        return;
    }
    while (!g_stop.load()) {
        set_status(OC_TEXT("waiting for a PC: connect a USB cable"));
        while (!g_stop.load() && !UsbTransport::configured()) svcSleepThread(100'000'000ull);
        if (g_stop.load()) break;
        UsbDeviceSpeed sp = UsbDeviceSpeed_High;
        if (hosversionAtLeast(8, 0, 0)) usbDsGetSpeed(&sp);
        t.packet = sp == UsbDeviceSpeed_Super ? 1024 : sp == UsbDeviceSpeed_Full ? 64 : 512;
        set_status(OC_TEXT("connected to a PC"));
        Responder r(t, "/", "Nintendo Switch");
        r.run(g_stop);
        // The cable went (or we stop): wait for the next PC.
    }
    usbDsExit();
    free(t.buf);
    set_status(OC_TEXT("off"));
    g_running = false;
    g_thread = false;
}
}  // namespace

bool supported() { return true; }

bool start(std::string* err) {
    if (g_running.load()) return true;
    if (g_thread.load()) {
        if (err) *err = "still stopping, try again";
        return false;
    }
    g_stop = false;
    g_running = true;
    g_thread = true;
    set_status(OC_TEXT("starting"));
    if (!platform::try_spawn_thread([] { service(); }, 128 * 1024)) {
        g_running = false;
        g_thread = false;
        if (err) *err = "no thread for MTP";
        return false;
    }
    return true;
}

void stop() {
    if (!g_thread.load()) return;
    g_stop = true;
    for (int i = 0; i < 300 && g_thread.load(); i++) svcSleepThread(10'000'000ull);
}

bool running() { return g_running.load(); }

std::string status() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}

}  // namespace oc::mtp
