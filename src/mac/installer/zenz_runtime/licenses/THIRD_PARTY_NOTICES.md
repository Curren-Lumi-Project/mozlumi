# Third-party notices

This product includes third-party software and model files.

## Curren v2 small

- [Curren v2 small](https://huggingface.co/Curren-Lumi-Project/curren-v2-small-gguf/tree/62e0800b3dedc1ae994aadb732485cf2139a3005), models/curren-v2-small-Q5_K_M.gguf
- Curren Lumi Project fine-tuned [zenz-v3.2-small](https://huggingface.co/Miwa-Keita/zenz-v3.2-small) by Miwa-Keita and modified the model weights.
- Both models are licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/). See curren-v2.txt.

## llama.cpp / ggml runtime

- Project: ggml-org/llama.cpp
- Source repository URL: https://github.com/ggml-org/llama.cpp
- Source tag: v0.7.0
- Source commit: 620d2225cc436ab0b001e3200e590e3b286ef9ab
- Included executable: llama-server (macOS Universal, arm64 and x86_64)
- License: MIT License
- Notes: Distributed as local inference runtime components used by the bundled Curren v2 small GGUF model.

## Privacy note

AI conversion is designed to run locally. The bundled runtime is started as a local process and the HTTP inference endpoint is expected to bind to 127.0.0.1 only. User input is not intentionally sent to external servers by this feature.

AI feedback learning can be disabled in the settings UI. Left context is sanitized before being included in prompts; sensitive-looking context such as URLs, email addresses, file paths, tokens, and long numeric identifiers is rejected before prompt construction.