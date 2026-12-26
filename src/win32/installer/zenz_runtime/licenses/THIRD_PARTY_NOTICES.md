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
- Mozkey tokenizer compatibility patch SHA256: 6DB5C11B2DA8415D6B37200EC6AA4F3FDCDDE8EFB1E7A71375FE331A7B0E829A
- Patched src/llama-vocab.cpp SHA256: 2CEF3BDD758D9F2EB4CB80C1FC149C75461E9E32AF06E03D67D99E36FF69BBED
- Source assets:
  - x64/llama-server.exe
  - arm64/llama-server.exe
- Installed file name: llama-server.exe
- Runtime policy: CPU-only; ggml/llama are statically linked into llama-server.exe. Windows x64 is an isolated MSVC Release build with the tracked tokenizer, dual-liveness and spec_v1 patches (SHA256 CFACBC6B6793721DB9BB02DD8446A6E81A56766C5F53D0F5A9B4CC374D5038DF). Windows ARM64 is a ClangCL build with the tokenizer patch, GGML_NATIVE=OFF, GGML_CPU_ARM_ARCH=armv8-a (SHA256 6BDE0FAF466261C8233298ECB2BDF01A78AAEBE9729C03BA4EA95F045F772737). Source is pinned to upstream v0.7.0; MSI installed-lifecycle validation remains pending.
- Microsoft Visual C++ runtime DLLs remain external dependencies and are supplied by the architecture-specific MSI runtime payload.
- License: MIT License

## Privacy note

AI conversion is designed to run locally. The bundled runtime is started as a local process and the HTTP inference endpoint is expected to bind to 127.0.0.1 only. User input is not intentionally sent to external servers by this feature.
AI feedback learning can be disabled in the settings UI. Left context is sanitized before being included in prompts; sensitive-looking context such as URLs, email addresses, file paths, tokens, and long numeric identifiers is rejected before prompt construction.
