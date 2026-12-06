#include "Adapter.h"
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>

#include <libusb.h>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>

#include "session.h"
#include "radio.h"
#include "usbmode.h"

namespace {
struct AdapterPort {
  int bus;
  std::string path;
};

struct Adapter {
  AdapterPort port;
  bool superspeed;
};

// An exclusively captured USB device can vanish from libusb while still appearing in System Information.
std::string unavailable_message() {
  NSMutableDictionary *matching = CFBridgingRelease(IOServiceMatching("IOUSBHostDevice"));
  matching[@kIOPropertyMatchKey] = @{@"idVendor": @0x2357, @"idProduct": @0x0138};
  io_service_t dev = IOServiceGetMatchingService(kIOMainPortDefault, (__bridge_retained CFDictionaryRef)matching);
  if (!dev) return "Plug in the Archer T3U Plus, then click Connect.";
  NSString *owner = CFBridgingRelease(IORegistryEntryCreateCFProperty(dev, CFSTR("UsbExclusiveOwner"), nullptr, 0));
  IOObjectRelease(dev);
  if ([owner containsString:@"prl_vm_app"]) return "Parallels owns the Archer. Switch the USB device to Mac, then click Connect.";
  return "macOS sees the Archer, but USB access is unavailable. Allow the accessory or release it from the app using it.";
}

std::optional<Adapter> find_adapter(libusb_context *usb) {
  libusb_device **devices = nullptr;
  const auto count = libusb_get_device_list(usb, &devices);
  if (count < 0) throw std::runtime_error(libusb_error_name(static_cast<int>(count)));
  struct List {
    libusb_device **p;
    ~List() { libusb_free_device_list(p, 1); }
  } list{devices};
  std::optional<Adapter> found;
  for (ssize_t i = 0; i < count; ++i) {
    auto *device = devices[i];
    libusb_device_descriptor desc{};
    if (libusb_get_device_descriptor(device, &desc) || desc.idVendor != 0x2357 || desc.idProduct != 0x0138) continue;
    if (found) throw std::runtime_error("Connect one Archer T3U Plus at a time.");
    uint8_t ports[8];
    const int depth = libusb_get_port_numbers(device, ports, sizeof ports);
    if (depth <= 0) throw std::runtime_error("macOS could not identify the adapter’s USB port.");
    std::string path;
    for (int p = 0; p < depth; ++p) path += (p ? "." : "") + std::to_string(ports[p]);
    found = Adapter{{libusb_get_bus_number(device), path}, libusb_get_device_speed(device) >= LIBUSB_SPEED_SUPER};
  }
  return found;
}
AdapterPort prepare_adapter() {
  libusb_context *ctx = nullptr;
  const int rc = libusb_init(&ctx);
  if (rc < 0) throw std::runtime_error(std::string("USB discovery failed: ") + libusb_error_name(rc));
  std::unique_ptr<libusb_context, decltype(&libusb_exit)> usb(ctx, libusb_exit);
  auto adapter = find_adapter(ctx);
  if (!adapter) throw std::runtime_error(unavailable_message());
  if (adapter->superspeed) return adapter->port;
  std::string detail;
  const auto switched = wsdr::request_usb3(wsdr::kPid8812bu, adapter->port.bus, adapter->port.path, &detail);
  if (switched == wsdr::Usb3Switch::NotNeeded) return adapter->port;
  if (switched == wsdr::Usb3Switch::Failed) throw std::runtime_error("Could not switch the adapter to USB 3: " + detail);
  if (switched == wsdr::Usb3Switch::Requested) {
    // USB 2 and SuperSpeed can enumerate on different buses on a Mac.
    for (int i = 0; i < 32; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      adapter = find_adapter(ctx);
      if (adapter && adapter->superspeed) return adapter->port;
    }
  }
  throw std::runtime_error("A USB 3 link is required. Replug through a SuperSpeed port or USB-C adapter and reconnect.");
}
} // namespace

void open_adapter(kp::Radio &radio) {
  const auto port = prepare_adapter();
  try {
    radio.open(-1, port.bus, port.path);
  } catch (const wsdr::OpenError &e) {
    if (e.kind == wsdr::OpenError::Permission)
      throw std::runtime_error("macOS denied access. Allow the USB accessory, then click Connect again.");
    if (e.kind == wsdr::OpenError::Busy)
      throw std::runtime_error("Could not claim the adapter. Close other receivers using it, replug it, and click Connect.");
    throw;
  }
  if (!radio.superspeed()) throw std::runtime_error("The adapter lost its USB 3 link. Replug and reconnect.");
}
