# usb_cdc_log

Optional debug helper: expose a USB CDC-ACM device on the chip's native USB
port and mirror all `ESP_LOG` output to it. The primary console (UART) keeps
working.

Handy on boards like ESP-Mosaico where the only USB port is the OTG connector
and it also does not expose a UART for logs.

## Enable

Only available on targets with USB OTG (`SOC_USB_OTG_SUPPORTED`).

1. `idf.py menuconfig` → `Component config` → `usb_cdc_log` → *Mirror logs to a USB CDC interface*
2. `Component config` → `TinyUSB` → *Enable TinyUSB CDC feature* (`CONFIG_TINYUSB_CDC_ENABLED`)
3. Build and flash. After boot, the host sees one more `usbmodem` port;
   open it (any baud rate) to read the logs.

Both options can also be appended to `sdkconfig.defaults`:

```
CONFIG_USB_CDC_LOG=y
CONFIG_TINYUSB_CDC_ENABLED=y
```

## Notes

- TinyUSB starts from a dedicated task after a short delay
  (`CONFIG_USB_CDC_LOG_DELAY_MS`, default 2 s), so a broken USB stack cannot
  block the application startup.
- Log formatting uses a static buffer and a non-blocking mutex, so logging
  from small-stack tasks cannot overflow the stack or block.
- Panic output still goes to the primary console only; panic text is not
  mirrored.
