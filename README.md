# pico5644

A small analogue TV test pattern generator: a Raspberry Pi Pico 2 (RP2350) feeding an Analog Devices
ADV7391 video encoder.

It plays the original **Philips PM5644** colour circle, decoded from real EPROM dumps, and the German
**FuBK** test card, plus SMPTE bars and more service patterns, and runs a **teletext service** from a
USB drive. Composite, S-video, YPbPr and RGB with CSYNC.

The firmware source, the KiCad design files and a v1.0 firmware release will be published here soon.

- Firmware and tools: [CC0 1.0](LICENSE)
- PCB: CERN-OHL-P v2

Sister project: [esp32-fubk](https://github.com/hatanart/esp32-fubk), the FuBK test card from an ESP32.
