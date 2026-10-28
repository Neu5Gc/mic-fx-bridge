# Source and distribution licence

The combined Mic FX Bridge 0.6.9 application is distributed under the GNU Affero
General Public License version 3, with the ASIO SDK portions under GNU GPL
version 3 as permitted by section 13 of those licences. Original first-party
source and artwork remain available under the root MIT LICENSE. Other components
retain their own notices. This software comes without warranty; you may copy,
modify and redistribute it under the applicable terms.

Full terms: [AGPLv3](licenses/AGPL-3.0.txt), [GPLv3](licenses/GPL-3.0.txt),
[MIT](LICENSE), [component notices](THIRD_PARTY_NOTICES.md).

## Corresponding source for 0.6.9

The Windows distribution ZIP includes the matching application source without
charge at `source/application-source.zip`. Extract
that inner ZIP to a separate folder to obtain the application source, icons,
compatibility patches and build/test scripts. The path above is relative to the
extracted Windows package, rather than the extracted source tree.

The dependency is pinned to JUCE 9.0.0 commit
`f8f8864172464b9adf9eba6101e1f784838d1597`:

- [Exact JUCE dependency source](https://github.com/juce-framework/JUCE/tree/f8f8864172464b9adf9eba6101e1f784838d1597)
- [JUCE dependency source archive](https://github.com/juce-framework/JUCE/archive/f8f8864172464b9adf9eba6101e1f784838d1597.zip)

That JUCE tree includes the ASIO and VST3 headers and bundled library sources.
CMake retrieves it and applies the patches included in the application source.
No private development history, personal settings, recordings or external VST
plugins are required. The dependency download is hosted upstream; the distributor
remains responsible for corresponding source availability under the licences.
This document does not assert that a public 0.6.9 tag or release has been published.

## Build

Install Git, CMake 3.22+ and Visual Studio Build Tools with Desktop development
with C++, the MSVC 14.44 toolset and a Windows SDK. Extract the application source
ZIP into a new folder, open PowerShell there and initialise a local source revision:

```powershell
git init
git add .
git -c user.name="Local source build" -c user.email="local-build@example.invalid" commit -m "Import 0.6.9 source"
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Configuration Release
```

The script records the local source revision, performs a clean build and automated
tests, then produces `dist/0.6.9/en/Mic FX Bridge.exe`. Use `-ValidationOnly` for
repeat checks without replacing a delivered executable. To use an already
downloaded dependency, extract the pinned JUCE tree to `.deps/JUCE` so that
`.deps/JUCE/CMakeLists.txt` exists. No Git history from the private development
repository is needed. A different toolchain or build path need not produce a
byte-identical executable.

## 한국어

0.6.9 통합 프로그램은 AGPLv3, ASIO 부분은 GPLv3 조건으로 배포합니다.
자체 코드와 그림의 MIT 라이선스 및 각 구성요소의 고지는 유지합니다.
해당 조건에 따라 복사·수정·재배포할 수 있으며 품질 보증은 제공하지 않습니다.
Windows 배포 ZIP 안의 `source/application-source.zip`에 해당 버전의 앱 소스와
빌드·테스트 파일이 들어 있습니다. 별도 폴더에 풀고 위 명령으로 빌드하면 됩니다.
정확한 JUCE 의존 소스는 위 링크에서 받을 수 있으며 빌드 시 자동으로 받거나
`.deps/JUCE`에 직접 둘 수 있습니다. 개인 설정·녹음·외부 플러그인은 포함하지 않습니다.
