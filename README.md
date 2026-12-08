# Mic FX Bridge

<!-- Mic FX Bridge release guide: 0.6.20 -->

Apply VST3 effects to your microphone on Windows and send the result to Discord, OBS or your headphones. Up to three outputs can share a chain or use different chains.

![Mic FX Bridge 0.6.20 with example routing and no devices selected](release/assets/mic-fx-bridge-0.6.20-dark.png)

### Quick start

1. Download the Windows x64 ZIP from [GitHub Releases](https://github.com/Neu5Gc/mic-fx-bridge/releases), extract it, and run `Mic FX Bridge.exe`. The executable is unsigned. Install your 64-bit VST3 effects and a virtual audio cable separately.
2. Choose your microphone and input channel. With VB-CABLE, set **Output 1** to **CABLE Input** and select **CABLE Output** as the microphone in Discord or OBS.
3. Add effects under **Browse VSTs**. **Run bridge** starts processing and routing. **Auto-recover** reconnects interrupted devices. Both default to on at first launch. For headphone monitoring, choose **+ Add output** and select your interface output.

Current settings autosave after five seconds without edits. **Save preset** stores a named setup. **Preset actions** lets you create, copy, rename or delete presets. When switching, **Yes** saves the current preset and opens the selected one. Theme, DSP rate, Run bridge and Auto-recover follow your current session.

**GitHub Releases is the only official download channel.** If you got the ZIP elsewhere, compare its full SHA256 with the value on the official release before running it. [User guide](README.en.md) · [Source and licences](SOURCE.md)

### 한국어

Windows에서 마이크에 VST3 효과를 걸어 디스코드·OBS로 보내거나 내 헤드폰으로 들을 수 있습니다. 최대 세 출력에 같은 체인을 공유하거나 각각 다른 체인을 지정할 수 있습니다. 프로그램 화면은 영어입니다.

1. [공식 릴리스](https://github.com/Neu5Gc/mic-fx-bridge/releases)에서 Windows x64 ZIP을 받아 압축을 풀고 `Mic FX Bridge.exe`를 실행하세요. 미서명 실행 파일이라 Windows 경고가 뜰 수 있습니다. VST3 플러그인과 가상 케이블은 별도로 설치하세요.
2. 입력에 마이크와 채널을 선택하세요. VB-CABLE을 쓴다면 **Output 1**은 **CABLE Input**, 디스코드·OBS의 마이크는 **CABLE Output**으로 설정하세요.
3. **Browse VSTs**에서 효과를 추가하세요. **Run bridge**는 처리와 전송, **Auto-recover**는 끊긴 장치의 재연결을 담당합니다. 첫 실행 시 둘 다 켜져 있습니다. 내 목소리도 들으려면 **+ Add output**에서 헤드폰 출력을 선택하세요.

현재 설정은 마지막 변경 5초 후 자동 저장됩니다. **Save preset**으로 별도 세팅을 저장하고 **Preset actions**에서 새로 만들기·복사·이름 변경·삭제를 할 수 있습니다. 다른 프리셋을 고를 때 **Yes**를 누르면 현재 프리셋을 저장하고 선택한 프리셋을 엽니다. 테마, DSP 레이트, 실행·자동 복구 상태는 프리셋을 바꿔도 유지됩니다.

**이 저장소의 GitHub Releases가 유일한 공식 배포처입니다.** 다른 곳에서 받은 ZIP은 실행 전에 SHA256 전체 64자리가 공식 릴리스의 값과 일치하는지 확인하세요.
