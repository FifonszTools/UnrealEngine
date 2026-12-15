---
name: 'VerseVM - Verse Virtual Machine'
purpose: 'The Verse language runtime resident in CoreUObject: a concurrently garbage-collected heap and value model, a bytecode interpreter, and the UObject-reflection surface for Verse types.'
status: 'experimental'
status_remark: 'target-opt-in: WITH_VERSE_VM is off in stock targets, which run the BPVM path this VM replaces'
---

## Purpose

The VM executes Verse bytecode over its own concurrent GC heap, integrated with the UObject world - cross-heap
references are legal in both directions. It is the execution back end only: the compiler front end, the
bytecode code generator and debugger, and the higher-level C++ value API are sibling components (see See also).

## Usage Notes

- C++ entry into Verse execution goes through the `EnterVM`/`TransactThenEnterVM` pair, which funnel into the
  single internal entry point (`Inline/VVMEnterVMInline.h`).
- Functions declare their GC contract through the context capability type they take; take the narrowest one that
  grants what you need. The capability model - and which context engine code versus external native code is in by
  default - is documented at the top of `VVMContext.h`.
- FrankenGC (the merged Verse+UE collection mode, `gc.EnableFrankenGC`) must be enabled - the VM fatally checks
  this at entry. Verse bytecode - and the AutoRTFM transaction wrapping it - belongs on the game thread; top-level
  entry ensure-checks this.
- Any write of a heap reference into the heap must run the write barrier - store through `TWriteBarrier`, never a
  raw pointer member (`VVMWriteBarrier.h` states the law and its exceptions).
- The VM runs uninstrumented (open) inside the AutoRTFM transaction started at entry: AutoRTFM will not roll back
  heap writes for you; mutation paths must provide manual rollback through the write-barrier hooks and the
  `FTransaction` write log.

## Testing

- No tests live in this subsystem or in CoreUObject's `Tests/`; the VM is exercised out-of-process by
  `Engine/Source/Programs/VerseTestScriptCmd` (`.versetest` suites) and its instrumented target variants.

## Dependencies

- Any module that includes `VerseVM/` headers must call `SetupVerse()` in its `.Build.cs`; among other things it
  forces precise floating-point semantics and links the VM's allocator when the VM is enabled.
- The compiler front end (`VerseCompiler`, uLang) is deliberately independent of the VM and must not grow a
  dependency on these headers; the sanctioned compiler-to-VM bridge is the code-generation plugin driving the
  bytecode emitter.

## Adding new code

- Changes in this subsystem require sign-off from the Verse VM owners.
- Adding a new header? It goes in `Public/VerseVM/` even when VM-internal - the Verse plugins build against these
  headers; `Private/VerseVM/` holds implementations.
- Adding a VCell subclass? `DECLARE_DERIVED_VCPPCLASSINFO` in the header, `DEFINE_DERIVED_VCPPCLASSINFO` in the
  .cpp, and implement `VisitReferencesImpl` (or use `DEFINE_TRIVIAL_VISIT_REFERENCES`). Cells must not have
  virtual methods; dispatch goes through the hand-rolled `VCppClassInfo` vtable.
- Adding a bytecode op? Ops are defined in C#, not C++: `VerseVMBytecodeGenerator.cs` in UnrealBuildTool generates
  the op headers at build time. Also update the hand-written opcode classifiers in `VVMBytecode.h`
  (`IsBranch`/`IsTerminal`/`MightFallThrough`), which the generator does not emit.
- Writing a destructor or census hook? It can run while allocator or mutator locks are held: it must not allocate
  and must not acquire any lock that can be held across an allocation or a handshake (`VVMCell.h` states the rule).
- Adding out-of-line template or inline bodies? Follow the `Inline/` pattern: `VVMFoo.h` declares and stays light;
  `Inline/VVMFooInline.h` defines the bodies and includes the heavy dependencies; include the Inline header only
  where you call.

## Deviations

- Own `.clang-format` files, the only ones in CoreUObject. Reason: the heap and object model
  derive from WebKit/JavaScriptCore lineage (see the in-tree `.tps` attributions) and the subsystem is kept
  internally consistent rather than Epic-formatted.
- GC-heap types are plain C++ with hand-rolled type info, not UObjects, and VCell subclasses must not be
  polymorphic. Reason: object layout and lifetime are owned by the Verse heap and its emergent types, not the
  C++ ABI.
- Bytecode definitions live in C# inside UnrealBuildTool and are generated into headers at build time. Reason:
  one source of truth for every interpreter, emitter, and dispatcher switch over the op list.
- Precise floating-point semantics (`FPSemantics = Precise`), applied by `SetupVerse()` to all of CoreUObject,
  not just these directories. Reason: Verse requires deterministic floating-point results across platforms and
  configurations.

## Performance Expectations

- The interpreter dispatch loop and the write-barrier fast path are the hottest code in the subsystem; the
  barrier fast path is a single marking check and must stay that way.
- Pass context objects down explicitly; the `*ContextPromise` escape hatches do TLS lookups and are documented as
  potentially expensive.

## See also

- `../../README.md` - parent CoreUObject module.
- `Engine/Source/Runtime/Solaris/VerseNative` - module hosting the higher-level C++ API for Verse values.
- `Engine/Plugins/VerseVM` - plugin hosting uLang-to-bytecode code generation and the socket debugger.
- `Engine/Source/Runtime/VerseCompiler` - the compiler front end, independent of the VM by design.
