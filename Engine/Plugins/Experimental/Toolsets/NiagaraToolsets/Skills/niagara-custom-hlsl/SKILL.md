---
name: niagara-custom-hlsl
description: "Covers writing inline HLSL expressions in Niagara dynamic inputs -- single-rvalue syntax, CPU VM and GPU intrinsic compatibility, and Particle/Emitter/System scope rules."
---

## Usage Rules
- Single rvalue of the correct type. No variable declarations, no `return`.
- Must compile on both the CPU VM and GPU. Stick to basic math/trig (`sin`, `cos`, `rcp`, `abs`, `min`, `max`); intrinsics like `smoothstep` aren't implemented on the CPU VM and will silently diverge.
- Scope rules: a Particle expression can read Emitter and System; an Emitter expression cannot read Particles.
