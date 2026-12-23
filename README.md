# Mic FX Bridge

<!-- Mic FX Bridge release guide: 0.6.21 -->

Apply VST3 effects to your microphone on Windows and send the result to Discord, OBS or your headphones.

![Mic FX Bridge 0.6.20 running the dialogue preset with MOTU ASIO input, a VB-CABLE output and six VST3 effects](release/assets/mic-fx-bridge-0.6.20-live.png)

Save your mic and FX settings as presets for conversation, streaming or singing. Select a preset to switch the whole setup at once. Up to three outputs can share an FX chain or use separate chains for monitoring, recording and streaming. For example, monitor through a low-latency chain on headphones and send a limited signal to the stream.

Choose the connection type for each output. You can monitor through your interface over ASIO and send audio to a virtual cable over WASAPI. On WASAPI, select a buffer size supported by the device. Each independent output also has an adjustable internal buffer to absorb timing differences between devices. ASIO input and output on the same driver share its buffer, set in the driver panel.

### Presets in 0.6.21

RX 11 Voice De-noise learns from the audio it processes. Its six adaptive levels can change without an edit. Those changes alone no longer trigger a save prompt on the first preset switch after startup.

### Quick start

1. Download the Windows x64 ZIP from [GitHub Releases](https://github.com/Neu5Gc/mic-fx-bridge/releases), extract it, and run `Mic FX Bridge.exe`. The executable is unsigned. Install your 64-bit VST3 effects and a virtual audio cable separately.
2. Choose your microphone and input channel. With VB-CABLE, set **Output 1** to **CABLE Input** and select **CABLE Output** as the microphone in Discord or OBS.
3. Add effects under **Browse VSTs**. **Run bridge** starts processing and routing. **Auto-recover** reconnects interrupted devices. Both default to on at first launch. For headphone monitoring, choose **+ Add output** and select your interface output.

Current settings autosave after five seconds without edits. Use **Save preset** to save a named setup and **Preset actions** to manage your presets.

**GitHub Releases is the only official download channel.** If you got the ZIP elsewhere, compare its full SHA256 with the value on the official release before running it. [User guide](README.en.md) · [Source and licences](SOURCE.md)

### 한국어

0.6.21에서는 RX 11 Voice De-noise의 자동 학습값만 달라졌을 때 앱을 다시 열고 처음 프리셋을 바꿔도 저장을 묻지 않습니다.

Windows에서 마이크에 VST3 효과를 걸어 디스코드·OBS로 보내거나 내 헤드폰으로 들을 수 있습니다. 프로그램 화면은 영어입니다.

대화·방송·노래용 마이크와 FX 설정을 프리셋으로 저장해 두면 목록에서 골라 한 번에 전환할 수 있습니다. 최대 세 출력이 같은 FX 체인을 공유하거나, 모니터링·녹음·송출에 각각 다른 체인을 쓸 수 있습니다. 예를 들어 헤드폰에는 지연이 짧은 체인을 쓰고 방송에는 리미터를 거친 소리를 보낼 수 있습니다.

연결 방식도 출력마다 고를 수 있습니다. 오인페 헤드폰은 ASIO로 모니터링하고, 디스코드에는 WASAPI로 가상 케이블에 보낼 수 있습니다. WASAPI 버퍼는 장치가 지원하는 크기 중에서 고릅니다. 독립적으로 동작하는 출력은 장치 간 타이밍 차이를 흡수하는 내부 버퍼도 각각 조절할 수 있습니다. 같은 ASIO 드라이버로 입출력할 때는 드라이버 패널에서 설정한 버퍼를 공유합니다.

1. [공식 릴리스](https://github.com/Neu5Gc/mic-fx-bridge/releases)에서 Windows x64 ZIP을 받아 압축을 풀고 `Mic FX Bridge.exe`를 실행하세요. 미서명 실행 파일이라 Windows 경고가 뜰 수 있습니다. VST3 플러그인과 가상 케이블은 별도로 설치하세요.
2. 입력에 마이크와 채널을 선택하세요. VB-CABLE을 쓴다면 **Output 1**은 **CABLE Input**, 디스코드·OBS의 마이크는 **CABLE Output**으로 설정하세요.
3. **Browse VSTs**에서 효과를 추가하세요. **Run bridge**는 처리와 전송, **Auto-recover**는 끊긴 장치의 재연결을 담당합니다. 첫 실행 시 둘 다 켜져 있습니다. 내 목소리도 들으려면 **+ Add output**에서 헤드폰 출력을 선택하세요.

현재 설정은 마지막 변경 5초 후 자동 저장됩니다. **Save preset**으로 세팅에 이름을 붙여 저장하고 **Preset actions**에서 관리할 수 있습니다.

**이 저장소의 GitHub Releases가 유일한 공식 배포처입니다.** 다른 곳에서 받은 ZIP은 실행 전에 SHA256 전체 64자리가 공식 릴리스의 값과 일치하는지 확인하세요.

### Code and credits · 코드와 크레딧

Original code and artwork © 2026 Neu5Gc (Mic FX Bridge). Keep the [MIT notices](LICENSE) when reusing all or a substantial part. You can keep changes to that material private. The [combined application](SOURCE.md) uses AGPLv3 with GPLv3 ASIO components.

자체 코드와 그림은 MIT 조건에 따라 고지를 유지하면 수정 소스를 공개하지 않고도 재사용할 수 있습니다. 통합 프로그램 재배포 시에는 [소스 제공 조건](SOURCE.md)도 적용됩니다.
