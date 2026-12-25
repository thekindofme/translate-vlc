# Credits and licences

## In this repository

| Part | From | Licence |
|---|---|---|
| `third_party/vlc/include` | VLC 3.0 plugin headers, VideoLAN | LGPL 2.1 or later, see `third_party/vlc/COPYING.LIB` |
| `third_party/transcribe/include` | [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp) | MIT, see `third_party/transcribe/LICENSE` |
| `third_party/include/json.hpp` | [JSON for Modern C++](https://github.com/nlohmann/json), Niels Lohmann | MIT, see `third_party/include/LICENSE-json` |
| `third_party/include/httplib.h` | [cpp-httplib](https://github.com/yhirose/cpp-httplib), Yuji Hirose | MIT, see `third_party/include/LICENSE-httplib` |
| `site/fonts` | [Noto Sans](https://github.com/notofonts), The Noto Project Authors and Adobe, trimmed to the letters used | SIL Open Font License 1.1, see `site/fonts/OFL.txt` |
| `site/clips` | [FLEURS](https://huggingface.co/datasets/google/fleurs), Google | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Sentences joined together, trimmed and made louder |

## Downloaded by `install.sh`

| Part | From | Licence |
|---|---|---|
| Speech engine | [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp) | MIT |
| Translation engine | [llama.cpp](https://github.com/ggml-org/llama.cpp) | MIT |
| Speech in Indian languages | [SraVaani 1.5](https://huggingface.co/ARTPARK-IISc/SraVaani-1.5), ARTPARK and IISc, [converted by V3SPER](https://huggingface.co/V3SPER/sravaani-1.5-gguf) | MIT |
| Japanese, Chinese, Korean, European languages | [Cohere Transcribe 2.0](https://huggingface.co/CohereLabs/cohere-transcribe-2.0) and its Nano version | Apache 2.0 |
| Other languages | [Whisper large-v3-turbo](https://huggingface.co/openai/whisper-large-v3-turbo), OpenAI | MIT |
| Translation | [Hy-MT3](https://huggingface.co/tencent/Hy-MT3-7B), Tencent | Apache 2.0 |
| Finding speech | [Silero VAD](https://github.com/snakers4/silero-vad) | MIT |
| Recognising the language | [VoxLingua107 ECAPA](https://huggingface.co/speechbrain/lang-id-voxlingua107-ecapa), SpeechBrain | Apache 2.0 |

VLC and FFmpeg are used as installed on your computer. Nothing here is made or endorsed by VideoLAN. VLC is a trademark of VideoLAN.
