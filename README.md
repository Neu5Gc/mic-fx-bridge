# Mic FX Bridge

<!-- Mic FX Bridge release guide: 0.6.9 -->

A free Windows microphone VST3 host with two independent FX chains and up to
three outputs. Each chain has eight slots. Originally built for my own setup
and used personally for a long time; now shared publicly.

![Mic FX Bridge 0.6.9 interface preview](release/assets/mic-fx-bridge-0.6.9-dark.png)

Interface preview with no devices or plugins selected. Plugins are installed separately.

**[Official downloads](https://github.com/Neu5Gc/mic-fx-bridge/releases)** ·
[User guide](README.en.md) · [Report a problem](https://github.com/Neu5Gc/mic-fx-bridge/issues)

This repository's **GitHub Releases page is the only official distribution
channel**. Other download sites and reuploads are unofficial. Windows 10/11 x64,
English UI, 64-bit VST3 only. Plugins and a virtual cable such as
[VB-CABLE](https://vb-audio.com/Cable/) are installed separately.

## Quick start

1. Extract the Windows ZIP and run `Mic FX Bridge.exe`.
2. Select your microphone input. In **Output 1**, choose **CABLE Input**, select
   **Chain 1** and leave **Output On** checked.
3. Add your VST3 effects. **Run bridge** applies audio processing and routing;
   **Auto-recover** retries interrupted devices. Both are on by default at first
   launch, then restore your saved choices.
4. Select **CABLE Output** as the microphone in Discord, OBS or your other app.

The four main cards show input and up to three outputs. Each output has its own
device, channels, chain, buffer and gain. Use the same ASIO driver for microphone
input and interface monitoring for the direct path; a different output can send
the same chain or a separate chain to a virtual cable. Plugins add their own
reported delay. WASAPI shared, WASAPI low latency and ASIO are supported.

## Settings and presets

Current settings and FX chains autosave after five seconds without another edit
and restore at startup. The file remains
`%APPDATA%\MicVstBridge\MicVstBridge.settings`; close the app before manually
replacing it, and keep a backup.

**Save preset** saves the selected named preset. **Preset actions…** offers
**New preset…**, **Save As…**, **Rename…** and **Delete…**. New keeps your devices,
routes, buffers and gains while clearing FX; Save As copies the full current
configuration. A star marks unsaved preset changes. On exit, **Yes** saves the
preset, **No** leaves the named preset unchanged while preserving current
autosaved settings, and **Cancel** keeps the app open. Switching a modified preset also asks Yes / No / Cancel; clean presets switch directly. Version 0.6.8 fixes changes
arriving during a preset save being incorrectly marked as saved.

**Active / Inactive** excludes an inactive FX from processing while keeping its
settings. **Bypass** uses the effect's built-in bypass where available, otherwise
host bypass; it keeps the FX active and may retain its latency. See the
[user guide](README.en.md) for the remaining controls and buffer guidance.

## Download and source

This is an unsigned executable, so Windows may warn. One Windows ZIP is provided,
with one published SHA256 for that ZIP. If you obtained it elsewhere, compare all
64 characters with the value on the official release before running it:

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath '.\Mic-FX-Bridge-0.6.9-beta.1-windows-x64-en.zip'
```

VST plugins run inside the app and can crash it; device and plugin compatibility
varies. No account, telemetry or cloud upload. Original material uses the
[MIT License](LICENSE); the combined application is distributed under AGPLv3,
with ASIO under GPLv3. [Source and licence details](SOURCE.md) ·
[Third-party notices](THIRD_PARTY_NOTICES.md) · [Privacy](PRIVACY.en.md).

The Windows ZIP includes `source/application-source.zip`, containing this
version's application source and build/test files. Extract it separately and
follow [SOURCE.md](SOURCE.md) to build with pinned JUCE 9.0.0. This source snapshot
does not include private development history, settings, recordings or plugins.

## 한국어 안내

마이크에 VST3 효과를 적용해 디스코드·OBS 등으로 보내는 무료 Windows 프로그램입니다.
개인 세팅에 쓰려고 만들어 오래 사용해 오던 프로그램을 공개합니다.
두 개의 독립 FX 체인과 최대 세 개의 출력을 지원하며, 화면은 영어입니다.
VST3 플러그인과 가상 오디오 케이블은 별도로 설치합니다.

1. Windows ZIP을 풀고 `Mic FX Bridge.exe`를 실행합니다.
2. 입력에 마이크, **Output 1**에 **CABLE Input**과 **Chain 1**을 선택합니다.
3. 효과를 추가합니다. **Run bridge**는 오디오 처리·전송, **Auto-recover**는
   끊긴 장치의 자동 복구 기능이며 첫 실행 때 기본으로 켜져 있습니다.
4. 디스코드·OBS의 마이크는 **CABLE Output**으로 선택합니다.

현재 설정과 체인은 마지막 수정 후 5초 동안 추가 변경이 없으면 자동 저장됩니다.
별도 프리셋은 **Save preset**으로 저장하고, **Preset actions…**에서 새로 만들기,
다른 이름으로 저장, 이름 변경, 삭제를 할 수 있습니다. 종료 시 **Yes**는 프리셋
저장 후 종료, **No**는 프리셋을 덮어쓰지 않고 종료, **Cancel**은 종료 취소입니다.
No를 선택해도 현재 설정의 자동저장본은 유지됩니다.
다른 프리셋으로 전환하거나 새 프리셋을 만들 때도 변경사항 저장 여부를 묻습니다.
위 이미지는 장치·플러그인을 선택하지 않은 0.6.9 화면 예시입니다.

**[이 저장소의 Releases](https://github.com/Neu5Gc/mic-fx-bridge/releases)가 유일한 공식 배포처입니다.**
미서명 실행 파일이라 Windows 경고가 나타날 수 있습니다. 다른 곳에서 받은 ZIP은
실행 전 공식 릴리스의 SHA256과 대조하세요. 배포 ZIP 안에 해당 버전의 앱 소스도
포함되어 있습니다. [자세한 사용법](README.en.md) · [소스·라이선스 안내](SOURCE.md).
