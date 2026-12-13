RealtimeRecorder

Codec licensing

RealtimeRecorder does not include an H.264 or AAC encoder. It calls encoders already present on the user's machine — NVIDIA NVENC, AMD AMF, Windows Media Foundation, Apple VideoToolbox. The exceptions are VP9 video and Opus audio, which are bundled, and both are royalty-free.

H.264 and AAC are covered by patent pools. If you enable H.264 or AAC output in a product you ship, obtaining any patent license required for that use is your responsibility. The GPU and OS vendor SDKs this plugin calls do not grant those rights — NVIDIA's Video Codec SDK says so expressly — and neither does receiving this plugin from Epic.

This plugin is excluded from Shipping builds by default. If you remove that restriction, the above applies to your product.
