# Third-party notices

The firmware binary (`pm5644pico.uf2`) contains code from the libraries below. Their licences ask
that these notices travel with the binary, so this file goes into every release.

## Raspberry Pi Pico SDK 2.2.0 (BSD-3-Clause)

```
Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
   disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
   disclaimer in the documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.```

## TinyUSB 0.18.0 (MIT), bundled with the Pico SDK

```
The MIT License (MIT)

Copyright (c) 2018, hathach (tinyusb.org)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

## Data that is not ours

These are built into the firmware, used by the tools or shipped with the PCB files. They keep their own terms, and the CC0
dedication in `LICENSE` does not cover them:

| Data | Source | Terms |
|---|---|---|
| PM5644 pattern (EPROM dumps) | Philips; dumps by Matt Millman, [PTV_Preservation](https://github.com/inaxeon/PTV_Preservation) | no licence stated |
| FuBK pattern (PT8631 / PT5230) | ProTeleVision; [KarstenHervoeHansen/PTV](https://github.com/KarstenHervoeHansen/PTV) | no licence stated |
| Teletext test page TEST25 | [mdfs.net](https://mdfs.net/System/Teletext/Samples/) | no licence stated |
| PM8503 character set | "Aliased character set of the PM8503" by Inaxeon, Wikimedia Commons | CC0 |
| RCA jack 3D model `hardware/3dmodels/CONN-TH_RCJ-013.wrl` | EasyEDA / LCSC part library (C4991844), converted with [easyeda2kicad](https://github.com/uPesy/easyeda2kicad.py) | no licence stated |

The extra patterns and the picture page are ours: they come from our sister project
[esp32-fubk](https://github.com/hatanart/esp32-fubk) and are CC0 like the rest of this firmware.
