# Narval technical documentation

This tree is the technical handbook for the Narval runtime — how it works
internally, why the mechanisms are what they are, and what every subsystem
guarantees. It is written for people (and agents) hacking on the runtime,
not for end users.

## Reading order

New to the codebase: read in this order — each document assumes the earlier
ones.

1. **[architecture.md](architecture.md)** — the HLE model, layers, ports,
   dependency rules, source tree map, what is deliberately not built.
   Start here.
2. **[execution-model.md](execution-model.md)** — the heart: CPU engine and
   hook architecture (with the measured performance decisions), slice loop,
   blocking continuations, green threads, work queue, invoke_sync, virtual
   time, input synthesis, Android pump driving.
3. **[memory.md](memory.md)** — guest memory contract, the measured heap
   zero-fill policy, free tolerance, handles and tombstones.
4. **[abi.md](abi.md)** — the ABI boundary: marshalling, width discipline
   under `-fshort-enums`, exact C layouts, materialized firmware
   structures, record materialization, truthful negatives.
5. **[loader.md](loader.md)** — ELF/FAP facts, relocations and veneers,
   `.fapassets`, `.fal` plugin loading.

Then per area:

6. **[gui.md](gui.md)** — framebuffer format, u8g2 text engine, compositor,
   canvas materialization and the diff-merge mirror, view pipeline,
   host-rendered widgets, input pipelines.
7. **[storage.md](storage.md)** — virtual filesystem, path aliasing, the
   jail, streams, flipper_format, saved_struct.
8. **[hardware-services.md](hardware-services.md)** — NFC (the deep one),
   Bluetooth serial + GATT capture layer, infrared, sub-GHz/lfrfid, MMIO,
   hardware policy and frozen-cluster verdicts.
9. **[android.md](android.md)** — JNI bridge, pump loop, lifecycle rules
   verified on device, catalog client, permissions, design system.

Working references:

10. **[compatibility.md](compatibility.md)** — measurement discipline,
    scanner methodology, regression verification, current corpus state,
    documented crashes.
11. **[development.md](development.md)** — builds, tests, CLI, every
    diagnostic environment variable, crash signatures, corpus tooling.

## Rules of this documentation

- **Mechanism-level or nothing.** Every non-obvious behavior documented
  here carries the mechanism and usually the incident that taught it. If
  you cannot explain *why*, the fact is not done.
- **Verified against the code.** Claims in these documents were verified
  against the implementation when written. When the code changes behavior,
  the same commit updates the document — stale documentation is worse than
  none because it gets believed.
- **Measurements over assertions.** Performance and policy decisions carry
  their numbers. Do not re-litigate measured decisions without new
  measurements.
- **`AGENTS.md` is not documentation.** It holds working rules for agents
  and the documentation map. Technical content lives here, not there.
