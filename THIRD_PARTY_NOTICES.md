# Third-party notices

Mic FX Bridge does not bundle VB-CABLE or any VST plugin. Users obtain and license those products separately.

The repository's original project code and artwork are licensed under the root MIT `LICENSE`. That licence does not apply to JUCE or any other third-party component identified here.

The application is built with [JUCE 9.0.0](https://github.com/juce-framework/JUCE/tree/9.0.0), which is dual-licensed under AGPLv3 and the JUCE licence. From the 0.4.11 distribution onward, the project elects JUCE's AGPLv3 option and the ASIO SDK's GPLv3 option. The combined application is distributed under AGPLv3, with the ASIO portions under GPLv3 as permitted by section 13. Original first-party material remains MIT-licensed. Earlier 0.4.5 binaries used the owner's JUCE Starter licence; their existing terms are unchanged. See [source and full licence terms](SOURCE.md) and the [JUCE framework licence file](https://github.com/juce-framework/JUCE/blob/9.0.0/LICENSE.md).

JUCE modules used by this application incorporate third-party components under their own terms, including:

- Steinberg VST3 SDK — MIT
- Steinberg ASIO SDK headers — GPLv3 is selected for this distribution. The SDK also offers a proprietary licence; this project does not claim a signed proprietary agreement. The exact bundled notice and the GPLv3 text are included.
- FLAC and Ogg Vorbis codec libraries — BSD-style licences
- pnglib and zlib — zlib licence
- Independent JPEG Group library — IJG licence
- HarfBuzz — old MIT licence
- SheenBidi — Apache License 2.0
- LunaSVG and PlutoVG — MIT licence

The release-packaging script copies the exact JUCE and relevant dependency licence files from the pinned JUCE 9.0.0 source tree into `THIRD_PARTY_LICENSES` inside each archive. This summary is not a replacement for those full texts.

VST® is a trademark of Steinberg Media Technologies GmbH, registered in Europe and other countries. Use of the VST name or VST Compatible logo is governed separately from the VST3 SDK's MIT copyright licence.

Mic FX Bridge hosts VST3 only. VST2 hosting is not supported, and no VST2 SDK files are part of this repository or its release archives.
