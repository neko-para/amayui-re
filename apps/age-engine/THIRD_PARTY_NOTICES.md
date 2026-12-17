# Third-party notices — age-engine

This file records the third-party dependencies used by `apps/age-engine`.
Third-party sources are not vendored in this repository; they are fetched by
vcpkg through `apps/age-engine/vcpkg.json` and the committed `apps/vcpkg`
submodule.

## Build-time dependency only

Zydis and Zycore are used **only** by the build-time/generation library
`age_engine_gen` (module 03 instruction decoding). `Zydis::Zydis` is declared
`PRIVATE` there. Product targets (`age_engine_core`, `age-engine`) do not link
Zydis, and public headers do not expose Zydis types. No Zydis code runs in the
runtime product.

## Zydis 4.1.1

- Name: Zydis
- Version: 4.1.1 (vcpkg port `zydis`, port-version 1 in the pinned vcpkg tree)
- License: MIT
- Copyright: Copyright (c) 2014-2024 Florian Bernd; Copyright (c) 2014-2024 Joel Höner
- Upstream: <https://github.com/zyantific/zydis> (<https://zydis.re>)
- vcpkg source: `ports/zydis` in the `apps/vcpkg` submodule; fetched from
  GitHub tag `v4.1.1` as `zyantific-zydis-v4.1.1.tar.gz`.
- Usage: x86-32 instruction decode in `src/codegen/decode.cpp` (build-time only).

### MIT License (Zydis)

```
The MIT License (MIT)

Copyright (c) 2014-2024 Florian Bernd
Copyright (c) 2014-2024 Joel Höner

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Zycore 1.5.2

- Name: Zycore (zycore-c)
- Version: 1.5.2 (vcpkg port `zycore`, port-version 0 in the pinned vcpkg tree)
- License: MIT
- Copyright: Copyright (c) 2018-2024 Florian Bernd; Copyright (c) 2018-2024 Joel Höner
- Upstream: <https://github.com/zyantific/zycore-c>
- vcpkg source: `ports/zycore` in the `apps/vcpkg` submodule; dependency of
  the `zydis` port; fetched from GitHub tag `v1.5.2` as
  `zyantific-zycore-c-v1.5.2.tar.gz`.
- Usage: required by Zydis at build/link time (`Zycore::Zycore`); build-time
  only, not linked into the runtime product.

### MIT License (Zycore)

```
The MIT License (MIT)

Copyright (c) 2018-2024 Florian Bernd
Copyright (c) 2018-2024 Joel Höner

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## vcpkg source

- Package manager: vcpkg (MIT)
- Submodule: `apps/vcpkg` (`.gitmodules`: `https://github.com/microsoft/vcpkg.git`)
- Pinned commit: `0c2a9ace1964b818b15f7ae50ba1c42404918a7b`
  (`2026.10.16-139-g0c2a9ace19`)
- Manifest: `apps/age-engine/vcpkg.json` (depends on `zydis` only; baseline pins
  the submodule commit above). Resolved versions in this tree: `zydis`
  4.1.1#1 and `zycore` 1.5.2#0.
