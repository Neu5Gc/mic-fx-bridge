# Source and distribution licence

The combined Mic FX Bridge 0.6.21 application is distributed under the GNU Affero
General Public License version 3, with the ASIO SDK portions under GNU GPL
version 3 as permitted by section 13 of those licences. Original first-party
source and artwork remain available under the root MIT LICENSE. Other components
retain their own notices. This software comes without warranty; you may copy,
modify and redistribute it under the applicable terms.

Full terms: [AGPLv3](licenses/AGPL-3.0.txt), [GPLv3](licenses/GPL-3.0.txt),
[MIT](LICENSE), [component notices](THIRD_PARTY_NOTICES.md).

## Reusing Mic FX Bridge code and artwork

You can use, modify and sell the original MIT-licensed material without
publishing your changes. Include the copyright and permission notices in
all copies or substantial portions, including modified copies. The simplest
way is to include the full [MIT License](LICENSE) with your distribution.
Its copyright notice identifies the original project.

> Copyright (c) 2026 Neu5Gc (Mic FX Bridge)

An extra credit in your app or documentation is welcome and entirely optional.
For example, you could write “This product includes software from
[Mic FX Bridge](https://github.com/Neu5Gc/mic-fx-bridge) by Neu5Gc.”
This extra credit does not replace the MIT notices.

If you distribute a modified build of the full application under the JUCE
and ASIO terms selected here, you must also make the corresponding source
available to recipients under those terms. A public GitHub repository is
not required. Closed-source distribution requires separate rights for the
affected dependencies or replacing them with compatible alternatives.

## Corresponding source for 0.6.21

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

## Build

Install Git, CMake 3.22+ and Visual Studio Build Tools with Desktop development
with C++, the MSVC 14.44 toolset and a Windows SDK. Extract the application source
ZIP into a new folder, open PowerShell there and initialise a local source revision:

```powershell
git init
git add .
git -c user.name="Local source build" -c user.email="local-build@example.invalid" commit -m "Import 0.6.21 source"
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Configuration Release
```

The script records the local source revision, performs a clean build and automated
tests, then produces `dist/0.6.21/en/Mic FX Bridge.exe`. Use `-ValidationOnly` for
repeat checks without replacing a delivered executable. To use an already
downloaded dependency, extract the pinned JUCE tree to `.deps/JUCE` so that
`.deps/JUCE/CMakeLists.txt` exists. No Git history from the private development
repository is needed. A different toolchain or build path need not produce a
byte-identical executable.

## 한국어

0.6.21 통합 프로그램은 AGPLv3, ASIO 부분은 GPLv3 조건으로 배포합니다.
자체 코드와 그림은 [MIT 라이선스](LICENSE)에 따라 수정한 소스를 공개하지 않고도
사용·수정·판매할 수 있습니다. 수정 여부와 관계없이 원본 전체나 상당 부분을 복사할 때는
프로젝트명과 저작자가 적힌 저작권 고지와 이용 허락 고지를 함께 남겨 주세요.
배포물에 LICENSE 전문을 포함하면 됩니다. 앱 화면이나 문서에서 따로 소개하는 것은 선택입니다.

현재 JUCE와 ASIO 라이선스 조건으로 통합 앱의 수정본을 배포할 때는 받은 사람이
해당 버전의 소스도 받을 수 있게 해야 합니다. 공개 GitHub 저장소를 만들 의무는 없습니다.
소스 제공 없이 배포하려면 해당 의존성에 대해 별도 허락을 받거나 대체해야 합니다.
각 구성요소의 고지는 유지하며 품질 보증은 제공하지 않습니다.

Windows 배포 ZIP 안의 `source/application-source.zip`에 해당 버전의 앱 소스와
빌드·테스트 파일이 들어 있습니다. 별도 폴더에 풀고 위 명령으로 빌드하면 됩니다.
정확한 JUCE 의존 소스는 위 링크에서 받을 수 있으며 빌드 시 자동으로 받거나
`.deps/JUCE`에 직접 둘 수 있습니다. 개인 설정·녹음·외부 플러그인은 포함하지 않습니다.
