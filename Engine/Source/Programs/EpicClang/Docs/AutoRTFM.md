# AutoRTFM Compiler Design

Last updated: 2026-11-20

AutoRTFM's compiler instrumentation is implemented across Clang and LLVM. This
document covers the compilation pipeline, where the code lives, and the
architecture of each stage.

- `Engine/Source/Runtime/AutoRTFM/Documentation/README.md` is the user-facing
  overview of AutoRTFM itself, covering open and closed code, committing,
  aborting and hazards.
- `Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md` is the
  reference for the `AUTORTFM_*` attribute macros and what each mode means to
  someone writing transactional code.
- `Engine/Source/Runtime/AutoRTFM/Documentation/ExternalMappings.md` describes
  the `.aem` external mapping file format and its UnrealBuildTool integration.
- [EpicClang.md](EpicClang.md) describes the toolchain that hosts this feature,
  including how `build.go` builds, patches, tests and deploys it.
- `Engine/Source/Runtime/AutoRTFM/Documentation/Coverage.md` describes the
  closed-function coverage runtime and the coverage file it writes.
- [EpicTSAN.md](EpicTSAN.md) describes EpicTSAN, a separate instrumentation
  feature hosted by the same toolchain.

## Table of Contents

- [AutoRTFM Compiler Design](#autortfm-compiler-design)
  - [Table of Contents](#table-of-contents)
  - [Overview](#overview)
  - [Compilation Model](#compilation-model)
  - [Code Locations](#code-locations)
  - [Clang Frontend](#clang-frontend)
    - [Flags, Macros and the Sanitizer](#flags-macros-and-the-sanitizer)
    - [Attributes and Modes](#attributes-and-modes)
    - [Module Default Modes](#module-default-modes)
    - [Mode Resolution](#mode-resolution)
    - [Skipped Function Bodies](#skipped-function-bodies)
    - [Validators](#validators)
    - [Compile-Time Intrinsics](#compile-time-intrinsics)
    - [Mode Region Markers](#mode-region-markers)
    - [TLS initialization](#tls-initialization)
    - [CodeGen Stamping](#codegen-stamping)
    - [Clangd Integration](#clangd-integration)
  - [LLVM IR Changes](#llvm-ir-changes)
  - [LLVM Passes](#llvm-passes)
    - [EarlyPass](#earlypass)
    - [InstrumentationPass](#instrumentationpass)
    - [Early Instrumentation Mode](#early-instrumentation-mode)
  - [Closed-Function Coverage](#closed-function-coverage)
    - [Coverage Images](#coverage-images)
  - [Naming Conventions](#naming-conventions)
  - [Compiler-Runtime ABI Versioning](#compiler-runtime-abi-versioning)
  - [Platform Differences](#platform-differences)
  - [Command-Line Options](#command-line-options)
  - [Testing and Debugging](#testing-and-debugging)

---

## Overview

AutoRTFM compiles a function twice. The "open" form is ordinary uninstrumented
code, and the "closed" form is the transactional one. The closed form records
every heap write so it can be rolled back, redirects calls to the closed
equivalent of the callee, and replaces operations that cannot be rolled back
(allocation, deallocation, memory intrinsics) with transactionally safe runtime
calls.

The **Clang frontend** owns all mode logic. It parses the attributes, resolves
each function's mode (including inference through the call graph), applies
external `disable` mappings, runs the validators that reject unsound
source, stamps the resolved mode onto the LLVM function as an integer
attribute, and brackets the call sites and static-local initializers whose
mode differs from their surrounding scope. Because this happens in Sema and
CodeGen, diagnostics come out through Clang's own infrastructure with source
ranges, macro stacks and template-instantiation contexts.

The **LLVM passes** own the code transformation. An early pass runs before
optimization to emit sanitizer brackets, synthesize mode trampolines for
address-taken functions, and check the module against the mapping files. A late
pass runs after optimization to clone functions, instrument the closed bodies,
convert the mode markers, and wire everything up to the runtime. In the
[early instrumentation mode](#early-instrumentation-mode) the cloning and the
instrumentation of the closed bodies move to the start of the pipeline instead,
so that the optimizer works on the closed variants too, and the late pass only
finishes them. Every pass reads modes from the attribute the frontend stamped,
so none ever observes `infer`.

Every change to upstream LLVM and Clang is a minimal hook that delegates to
out-of-tree code under `Engine/Source/Programs/EpicClang/Source/`.

---

## Compilation Model

```
Source Code
    |
    v
[Clang Frontend]
    |  Parses [[clang::autortfm(...)]] attributes
    |  ModeTracker harvests call edges from each function body and resolves modes
    |  Validators reject unsound source at end of translation unit
    |  CodeGen stamps the resolved autortfm attribute on each LLVM function
    |  CodeGen brackets mode transitions with begin_mode / end_mode markers
    |  Defines __epic_clang__=1, __AUTORTFM__=0|1
    v
[LLVM IR with resolved autortfm attributes and mode markers]
    |
    v
[EarlyPass] (pipeline-start callback, before optimization)
    |  Validate the module against the external mapping files
    |  Synthesize mode trampolines for address-taken open / internal functions
    |  Emit disable_sanitizer / enable_sanitizer brackets
    v
[Standard LLVM Optimization Pipeline]
    v
[InstrumentationPass] (optimizer-last callback, after optimization)
    |  Clone functions: open -> __RTFM.<name>
    |  Instrument closed bodies: record writes, redirect calls
    |  Fold or convert the AutoRTFM runtime queries and mode markers
    |  Emit prefix data, defeat ICF, inject the registration constructor
    |  Optionally run the open-write sanitizer
    v
[Object Code with both open and closed function variants]
```

In the early instrumentation mode the InstrumentationPass runs in two phases
around the optimization pipeline.

```
[EarlyPass] (pipeline-start callback)
    v
[InstrumentationPass, early phase] (pipeline-start callback, after the EarlyPass)
    |  Clone functions and instrument the closed bodies
    |  Fold the AutoRTFM runtime queries
    |  Under -autortfm-coverage, mark each closed variant's coverage flag
    |  Record the open<->closed pairing in the IR
    v
[Standard LLVM Optimization Pipeline] (optimizes open and closed variants alike)
    v
[InstrumentationPass, late phase] (optimizer-last callback)
    |  Recover the pairing, trim closed variants nothing can reach
    |  Instrument memory intrinsics the optimizer created in closed code
    |  Remove redundant recordings and lookups, fold newly known lookups
    |  Emit prefix data, defeat ICF, inject the registration constructor
    |  Optionally run the open-write sanitizer
    |  Convert the mode markers
    v
[Object Code with both open and closed function variants]
```

---

## Code Locations

All substantive implementation lives out-of-tree under
`Engine/Source/Programs/EpicClang/`.

| Path | Purpose |
|------|---------|
| `Source/clang/AutoRTFM/AutoRTFM.h/.cpp` | Attribute handling, declared-mode queries, `__autortfm_get_mode` evaluation, CodeGen attribute stamping, and whether mode resolution needs a function's body |
| `Source/clang/AutoRTFM/CodeGen.h/.cpp` | Mode region marker emission for call sites and static-local initializers |
| `Source/clang/AutoRTFM/ModeResolution.h/.cpp` | `ModeTracker`, the per-translation-unit call graph, infer resolution, external mapping application, and the validators |
| `Source/clang/AutoRTFM/ModuleDefaults.h/.cpp` | The `.adm` parser, the directory-to-mode table, and the per-file lookup that answers the module default |
| `Source/llvm/AutoRTFM/Passes.h/.cpp` | `EarlyPass` and `InstrumentationPass`, and most of the module-level transformation |
| `Source/llvm/AutoRTFM/ClosedInstrumentationVisitor.h/.cpp` | `InstVisitor` that instruments closed function bodies |
| `Source/llvm/AutoRTFM/OpenSanitizerVisitor.h/.cpp` | `InstVisitor` that instruments open writes under `-fsanitize=autortfm` |
| `Source/llvm/AutoRTFM/InstrumentedFunctionMap.h/.cpp` | The open/closed function map, pairing originals with their closed variant and classifying each pairing by role |
| `Source/llvm/AutoRTFM/ImportedFunctions.h/.cpp` | Lazy declarations of the runtime API functions the passes call |
| `Source/llvm/AutoRTFM/ModeStackWalker.h` | Reverse-post-order walker that tracks the active mode-marker stack per instruction |
| `Source/llvm/AutoRTFM/ParseExternalMappings.h/.cpp` | Parser for `.aem` files, shared by the frontend and the passes |
| `Source/llvm/AutoRTFM/Utils.h/.cpp` | Mode get/set, demangling, allocation analysis, open-only block computation, IR debug dumping |
| `Source/llvm/AutoRTFM/BasicTypes.h/.cpp` | Cached LLVM type references |
| `Source/llvm/AutoRTFM/CallingConv.td` | X86 callee-saved register set for the `AutoRTFM_Access` calling convention |
| `Source/llvm/AutoRTFM/ForceFixupCall.h/.cpp` | Applies the right calling convention and attributes to emitted runtime calls |
| `Source/llvm/AutoRTFM/Diagnostics.h` | RAII diagnostic emission for the passes |
| `Lit/AutoRTFM/` | The FileCheck-based lit test suite |

The in-tree hooks are delivered by `0001-AutoRTFM-core.patch` and
`0002-AutoRTFM-clangd.patch` in each `Patches/LLVM<N>/` series (see
[Out-of-Tree Sources and LLVM Patches](EpicClang.md#out-of-tree-sources-and-llvm-patches)),
and land in the files below.

| Area | Files |
|------|-------|
| Driver and language options | `Options/Options.td`, `Basic/LangOptions.def/.h`, `Basic/Sanitizers.def`, `Basic/Features.def`, `Driver/ToolChains/Clang.cpp`, `Driver/ToolChain.cpp`, `Frontend/InitPreprocessor.cpp` |
| Attributes and diagnostics | `Basic/Attr.td`, `Basic/DiagnosticSemaKinds.td`, `Basic/DiagnosticASTKinds.td`, `Basic/DiagnosticFrontendKinds.td`, `Sema/SemaDeclAttr.cpp` |
| Mode tracker ownership | `Sema/Sema.h/.cpp` (owns the tracker), `AST/ASTContext.h` (raw alias for non-Sema callers) |
| Body recording and finalization | `Sema/Sema.cpp` (`ActOnFinishFunctionBody`, `ActOnEndOfTranslationUnit`), `Analysis/CFG.cpp` |
| Skipped function bodies | `Sema/SemaDecl.cpp` (`canSkipFunctionBody`) |
| Intrinsic keywords | `Basic/TokenKinds.def`, `Parse/ParseExpr.cpp`, `AST/ComputeDependence.cpp`, `AST/ExprConstant.cpp`, `AST/ItaniumMangle.cpp` |
| Lambdas, templates, redeclarations | `Parse/ParseExprCXX.cpp`, `Sema/SemaLambda.cpp`, `Sema/SemaTemplateInstantiateDecl.cpp`, `Sema/SemaDecl.cpp`, `Sema/SemaExpr.cpp`, `Sema/SemaOverload.cpp` |
| CodeGen | `CodeGen/CodeGenModule.cpp` (attribute stamping), `CodeGen/CGException.cpp` (outlined SEH helper stamping), `CodeGen/CGCall.cpp` (call-site markers and destructor `dead_on_return` suppression), `CodeGen/CGDeclCXX.cpp` (static-local-init markers), `CodeGen/BackendUtil.cpp` (pass registration) |
| LLVM IR | `IR/Attributes.td`, `IR/Attributes.cpp`, `IR/CallingConv.h`, `Bitcode/LLVMBitCodes.h`, `Bitcode/Reader/BitcodeReader.cpp`, `Bitcode/Writer/BitcodeWriter.cpp`, `AsmParser/LLParser.cpp` |
| LLVM passes and backend | `Passes/PassRegistry.def`, `Passes/PassBuilder.cpp`, `Transforms/IPO/FunctionAttrs.cpp`, `Transforms/Utils/CodeExtractor.cpp`, `CodeGen/TargetLoweringObjectFileImpl.cpp`, `Target/X86/X86CallingConv.td`, `Target/X86/X86RegisterInfo.cpp` |
| Linker | `lld/COFF/InputFiles.cpp` |

The out-of-tree `.cpp` files are listed by absolute path in the patched
`CMakeLists.txt` of the library each belongs to, which is
`llvm/lib/Transforms/Instrumentation` for the passes and visitors,
`clang/lib/AST` for `AutoRTFM.cpp` and `ModeResolution.cpp` (along with the two
`llvm/AutoRTFM` files they share with the passes), and `clang/lib/CodeGen` for
`CodeGen.cpp`. The Instrumentation list needs a `PARTIAL_SOURCES_INTENDED`
directive because that directory enforces source-file coverage.
The `clang/tools/clang-ssaf-{analyzer,format,linker}/CMakeLists.txt` files, where
present, also link `clangSema`, which mode resolution in `clangAST` calls into.

---

## Clang Frontend

### Flags, Macros and the Sanitizer

`-fautortfm` / `-fno-autortfm` sets `LangOpts.AutoRTFM` and is forwarded to
`-cc1` by the driver. Everything AutoRTFM does is gated on it.

`-autortfm-mappings <path>` accepts one or more `.aem` files and stores them in
`LangOpts.AutoRTFMFunctionMappingFiles`. They live in `LangOpts` because the
frontend needs the `disable` entries during mode resolution.
`BackendUtil.cpp` parses the same paths again to hand the open-to-closed
rewrite entries to the LLVM passes.

`__epic_clang__=1` is defined unconditionally by this compiler, and
`__AUTORTFM__` is defined to `0` or `1` according to `-fautortfm`.

`-fsanitize=autortfm` enables the open-write sanitizer, which detects memory
written both openly and transactionally within one transaction.
`__has_feature(autortfm_sanitizer)` tests for it.

### Attributes and Modes

The user-facing attribute is `[[clang::autortfm(mode [, condition])]]`, which
applies to functions and records and takes a compile-time integer constant from
the `autortfm_mode` enum. The `AUTORTFM_*` macros in
`Engine/Source/Runtime/AutoRTFM/Public/AutoRTFM/Defines.h` spell it, and
`ModesAndAttributes.md` in the runtime documentation is the reference for what
each one means. `Attr.td` defines it along with the supporting attributes below.

| Attribute | Applies to | Purpose |
|-----------|-----------|---------|
| `autortfm` | Functions, records | Sets the mode, optionally under a template-dependent condition. |
| `autortfm_no_sanitize` | Functions, records | Suppresses the open-write sanitizer for the body. Orthogonal to the mode. |
| `autortfm_implicit_mode` | Parameters | Applies a mode to a lambda passed as this argument. |
| `autortfm_override_may_disable` | Functions, records | Permits disabled overrides of an enabled base virtual, on the contract that every call site of the base is guarded. |
| `autortfm_caller_must_be_enabled` | Functions, records | Requires every caller to be AutoRTFM-enabled, optionally under a condition. |
| `autortfm_inlined_query` | Functions | Marks a wrapper around an AutoRTFM context query so the guard recognizer sees through it. |

Three further attributes have no spelling and exist only to carry facts through
an AST file. `AutoRTFMResolvedMode` carries a mode that inference settled on,
`AutoRTFMInferredDisableReason` names the callee that a derived `disable` came
from so diagnostics can point at the explicitly disabled root, and
`AutoRTFMValidated` records that a body's outgoing edges were all decided so a
consumer need not revisit it.

| Mode | Value | Meaning |
|------|-------|---------|
| `enable` | 0 | The function gets both an open and a closed variant. The default, unless the function's module publishes another one. |
| `disable` | 1 | No closed variant. Calling it from closed code is a compile error. |
| `infer` | 2 | The frontend derives the mode from the callee closure. It resolves to `disable` or `enable` and never reaches the LLVM passes. |
| `open` | 3 | The closed variant is a trampoline that transitions to open, calls the function, and transitions back. |
| `internal` | 4 | Runtime plumbing, called directly from closed code with no lookup. |

The no-sanitize property is carried separately, by
`[[clang::autortfm_no_sanitize]]` in the AST and by
`Attribute::AutoRTFMNoSanitize` in the IR.

`GetDeclaredMode()` in `AutoRTFM.cpp` reports the mode a *declaration*
establishes, walking the union of lexical and semantic parents so a mode on an
enclosing class reaches nested lambdas and local functions. An attribute on the
declaration itself decides its mode. An attribute on an enclosing declaration,
or failing that the module default, gives the *outer mode* instead, which a
function in a template context replaces with `infer` when it is `enable`. The
order it checks the possible sources of a mode in is documented at the
function. It returns `std::nullopt` when the answer is not
yet determinable, which is distinct from `enable`. It knows nothing of `infer`
resolution or of an external `disable` mapping, so it is not the mode a function
ends up with. `ModeTracker::ResolveMode` answers that, and the LLVM-side
`GetStampedMode` reads back what CodeGen wrote from it.

The last source of an outer mode is the module default, described next.

### Module Default Modes

Most code carries no `AUTORTFM_*` attribute, so the mode it ends up with is a
default. Which default is a property of the module the code was written in, which
the build system publishes to every module that can include its headers.
`ModuleDefaults.h` owns the mechanism. `GetDeclaredMode` consults it for the
outer mode of a declaration that neither it nor an enclosing declaration
annotates. The template heuristic infers only where that outer mode is enable,
since inference can only move a function towards disable, so a template written
in a `Disabled` module is disabled whatever it is instantiated with. An explicit
specialization is not a template context for that heuristic (see
`IsInTemplateContext`), so it takes its outer mode like non-template code.

`-autortfm-module-defaults <path>` accepts one or more `.adm` files and stores
them in `LangOpts.AutoRTFMModuleDefaultsFiles`, alongside the `.aem` mapping
files. UnrealBuildTool generates one per module. Each line is
`<mode> <module> <directory>`, a line opening with `#` is a comment, and the
mode is an `autortfm_mode` name with its `autortfm_mode_` prefix dropped. The
directory is the rest of the line, so a path containing a space needs no
quoting. Quotes are accepted and stripped, which is what lets a path keep
leading or trailing whitespace.

```
# AutoRTFM module default modes. Generated by UnrealBuildTool; do not edit.
disable libpas "ThirdParty/libpas/src/libpas"
enable Core "Runtime/Core"
enable Core "../Intermediate/Build/Win64/AutoRTFMEngineTests/Inc/Core"
```

The directories are spelled exactly as UnrealBuildTool spells the include-path
arguments, because both go through the same normalizer, and under Unreal Build
Accelerator's virtual filesystem both become `Z:/UEVFS/...` paths for that same
reason. That filesystem can give one directory more than one spelling. A path
under the project directory is `Z:/UEVFS/<Project>/...` in a compile environment
that maps the project root and `Z:/UEVFS/Root/...` in one that does not, and a
path under a module's extra root is `Z:/UEVFS/<Id>/...` where its host path
would otherwise appear. Nothing in such a path says that it names the same
directory as another, so UnrealBuildTool writes each directory the way the
compile environments that reach it spell it. Every compile environment whose
include paths reach into the project directory maps the project root, so a
directory there is written once, through that root. A directory under an extra
root can be reached both ways and is written once for each, which the compiler
accepts because a directory may be listed more than once at the same mode.

The filenames the compiler reports do not all share the spelling of the include
path they were found through, though. A file the compiler opened itself keeps the relative name it was found
through, whereas a file that reached this translation unit through a precompiled
header carries the absolute name `ASTWriter` recorded for it. `NormalizePath`
therefore resolves a relative path against the compiler's working directory,
exactly as `FileManager::makeAbsolutePath` does, and puts both sides in one form
by mapping separators to `/`, collapsing `.` and `..` as far as the path's root
allows, and lowercasing where the host spells paths the way Windows does. The
lookup itself is then a plain longest-directory-prefix match with no path
resolution left to do, and a differently-cased `#include` or a relative one that
escapes its own directory both land where they should.

`FModuleDefaults` is owned per `ASTContext`, parsed on the first query, and
memoizes its answer per `FileID`. Per-context ownership is what keeps a language
server honest, since one process holds many translation units built from different
command lines. The per-file memo is what keeps the cost off `GetDeclaredMode`,
which is asked at least once per canonical function and twice per emitted one.

Being asked for the default of a declaration in a file that no listed directory
contains, and that is not a system header, is reported through
`-Wautortfm-undeclared-default-mode`, a `DefaultError` warning. That is a build-system
error rather than a source error: the compiler was handed a description of what
this translation unit can see and the file is not in it, which means a module
dependency is missing. Answering with the plain `enable` default would silently
disagree with the mode published by the module that does own the file, and it is
that check which makes describing only each module's own dependencies sound, rather
than having to describe the whole target.
`CppCompileWarningSettings.AutoRTFMUndeclaredDefaultModeWarningLevel` picks the
severity. `-Mode=GenerateClangDatabase` lowers it to a warning and has every
command name one `.adm` covering every module in its target, because a language
server routinely compiles a header under some other module's command line.

A declaration in such a file still answers with `enable`, as a stand-in. A
build reports the mode errors that follow from it, but Clangd routinely compiles
a header under a command that cannot see it, so there those errors are noise.
`LangOptions::AutoRTFMSkipUndeclaredDefaultModeErrors`, which has no
command-line spelling and which Clangd's `buildCompilerInvocation` sets, asks
for them to be skipped. `ModeRestsOnUndeclaredDefault` recognizes a mode that is
nothing more than the stand-in, meaning no attribute is written on the
declaration or an enclosing one and `IsModuleDefaultUndeclared` holds for its
file. With the option set, `ValidateDisabledCalls` skips a caller whose mode
rests on it, `ValidateVirtualOverrideModes` skips a pair where either side's
mode does, and the undeclared-mode diagnostic carries a note saying those errors
are not reported.

A system header is exempt rather than missing. The toolchain headers and the
platform SDK arrive through `-isystem` or `/imsvc` and belong to no module. The
directory match runs first, so a module whose own public headers are exposed as a
system include path still gets its own mode.

A compiler builtin belongs to no module either, and is excluded before the file
lookup rather than by it. Sema declares a builtin lazily at the first use it sees
and gives the declaration that use's location, so a builtin does sit in a real
file, but that file records which file in the translation unit reached it first
rather than which module owns it. Reading a default from it would stop a
`disable` module using a builtin from its own `AUTORTFM_ENABLE` functions, and
would leave a builtin first used from such a module disabled for every enabled
caller elsewhere in the translation unit, including one in a header the module
merely included. `GetModuleDefault` therefore declines to answer for an implicit
declaration carrying `BuiltinAttr`, which leaves every builtin on the overall
default and keeps the undeclared-mode diagnostic off something no `.Build.cs`
could ever declare. A written declaration of a library builtin still follows the
module that declared it, since Sema attaches the same attribute there and only
the implicit ones are the compiler's own.

A third-party library with no `.Build.cs` belongs to no module either, and is not
a system header, because the `Engine/Source` include path every module is given
reaches it as an ordinary include. UnrealBuildTool lists those directories
explicitly, at the same mode a module that declares nothing gets, so they are
declared rather than exempt. It does the same for a directory a module puts on the
include path that no module owns, such as a plugin's own third-party tree or an
SDK's include directory, at the mode of the module that added it. That keeps the
compiler's rule intact, which is that a file is either covered by a declared
directory or a system header or a build-system error, and it leaves both the
decision and the record of it in the build system. A library wanting a different
mode says so in a `.Build.cs` of its own, which makes it a module like any other.

### Mode Resolution

`clang::AutoRTFM::ModeTracker` (`ModeResolution.cpp`) owns the entirety of mode
resolution for one translation unit. Sema constructs it when `-fautortfm` is on
and destroys it with itself, and `ASTContext` keeps a raw alias so CodeGen and
constant-expression evaluation can reach it. Its public surface is three
methods, each documented in `ModeResolution.h`.

`RecordFunctionBody` is called from `Sema::ActOnFinishFunctionBody`. It walks
the body through `clang::CFG` to harvest direct call edges, including the
implicit constructor and destructor edges the CFG injects, and computes for
each edge whether it is guaranteed to run only in open context. An edge is
guaranteed open when it is dominated by a recognized guard, such as the
open-only arm of an `if (autortfm_is_closed())` or code after an
`UnreachableIfClosed()`. Guaranteed-open edges are exempt from the closed
context contract, so `disable` does not propagate across them and the
disabled-call validator does not flag them. Bodies are recorded for functions
of every mode, not just inferred ones, because the validators need the same
edge and guard information.

`ResolveMode` returns the final mode for a function and never returns `infer`.
For an inferred function it drives that function's transitive callee closure to
a recorded state, forcing template instantiation and recording implicit special
members where the closure needs them, resolves the disable-propagation fixpoint
over the closure, and freezes the result. Mutually recursive inferred functions
resolve together as one closure. A function's mode depends only on its
transitive callee closure, which is a property of the source rather than of
instantiation or emission order, so the answer is the same on every query and
at every optimization level. The two answers freeze differently, because
`disable` follows from a callee already known to be disabled and nothing
learned later can retract it, whereas `enable` is the *absence* of any
reachable disable and can only be frozen once everything reachable has been
seen. Members whose answer still rests on something the closure could not
reach are left unfrozen for a later query or for `Finalize`.

`Finalize` runs from `Sema::ActOnEndOfTranslationUnit`. It recovers the bodies
`RecordFunctionBody` never saw by walking outward from the recorded call graph,
which picks up implicit special members that Sema synthesizes without a parser
action and bodies deserialized from an AST file. Only reachable callees are
pulled in, so deserialization cost is proportional to what the translation unit
uses rather than to the size of the precompiled header. It then applies the
external `disable` mappings, resolves and freezes the global remainder of
inferred functions, and runs the validators.

`Finalize` also runs for a *prefix* translation unit, which is the
precompiled-header compilation. A prefix is the only point at which its own
bodies are visible, so validating there reports each violation once instead of
once per consumer, and Clangd's preamble is a prefix so header violations
surface as preamble diagnostics. A prefix has not read its main file, defined
vtables, or necessarily run pending instantiations, so only verdicts resting on
settled facts are reached there. When an AST file is about to be produced,
`StampSettledFacts` writes what this translation unit settled onto the
declarations using the three spelling-less attributes above, so consumers read
the answer instead of rederiving it. That is sound for the same reason freezing
is sound, and it assumes consumers are compiled with the same
`-autortfm-mappings` and `-autortfm-module-defaults` sets as the AST file was.
The undeclared-mode diagnostic is what keeps the second of those honest, since a
consumer that cannot see the module a declaration came from says so rather than
quietly rederiving `enable`.

### Skipped Function Bodies

`-fskip-function-bodies` tells the parser to skip function bodies rather than
parse them. Clangd uses it for the preamble it precompiles from the leading
directives of a file, and for its background index and code completion. A
skipped body never reaches the AST file, so the translation unit built on the
preamble never sees it.

Mode resolution reads bodies. Deprived of one it settles the callee closure as
`enable`, and a `__autortfm_get_mode` query or a validator then answers
differently from an ordinary compilation. `Sema::canSkipFunctionBody` therefore
keeps the bodies mode resolution reads, alongside its existing carve-outs for
`constexpr` and undeduced-return bodies.

`BodyIsNeededForModeResolution` keeps three kinds. A declaration that does not
decide its own mode needs its body, because an inferred mode comes from the
functions it calls. A template needs its body whatever its declaration says,
since `GetDeclaredMode` only infers a mode for the functions a template is
instantiated into, and skipping the template would leave those with nothing to
be instantiated from. An `autortfm_inlined_query` wrapper such as
`AutoRTFM::IsClosed()` needs its body whatever its mode, because the guard
recognizer reads that body to learn which query the wrapper makes, and without
it every guard written through the wrapper would go unrecognized and the
disabled-call validator would flag the calls it protects. Everything else is still skipped, which is most of the
saving.

### Validators

`Finalize` runs four validators over the recorded call graph, in the order
below. Three of them have an off switch, and each switch is a `cl::opt`
registered by `ModeResolution.cpp` itself, so an `-mllvm` flag reaches the
frontend consumer.

| Validator | Rejects | Off switch |
|-----------|---------|------------|
| `ValidateDisabledCalls` | An unguarded call edge from an AutoRTFM-enabled function to a disabled one. The primary diagnostic sits at the call site, and notes walk the inferred-disable chain to name the explicitly disabled root. | `-autortfm-no-validate-disabled-calls` |
| `ValidateInferBodies` | An explicitly `AUTORTFM_INFER`-annotated callee in the call graph with no visible body, which leaves the resolver nothing to derive a mode from. This is the one validator a prefix defers to its consumers, because the main file a header precedes may well define the body. | none |
| `ValidateVirtualOverrideModes` | An `enable` base virtual overridden by a `disable` override. Closed code dispatches through the base by looking up the vtable slot with no call-site bracketing, and a disabled override has neither a closed clone nor a mode trampoline there, so the lookup returns null. | `-autortfm-no-validate-override-modes` |
| `ValidateCallerMustBeEnabled` | A call to an `autortfm_caller_must_be_enabled` function from a caller whose mode is *unconditionally* declared `disable`, `open` or `internal`. | `-autortfm-no-validate-caller-must-be-enabled` |

Every other base and override mode combination is safe.
A disabled base virtual cannot be called statically from closed code at all,
because `ValidateDisabledCalls` rejects that call site, so its override is
unreachable from closed context whatever its own mode. An open or internal base
virtual has its closed-context call site bracketed, so the dispatch and the
override body both run in the base's mode. An open or internal override of an
enabled base is reachable because the EarlyPass routes a mode trampoline
through its vtable slot, so the closed-context lookup always finds something.
An unresolved `infer` base or override is skipped rather than guessed at, and
the translation unit that defines it validates it there.
`autortfm_override_may_disable` opts a base virtual out of the check, on the
contract that every call site of the base is guarded, and the opt-in is
inherited through the override chain and through enclosing class declarations.
A virtual in the `std::` namespace is treated as opted out, as though it
carried the attribute, because the standard library cannot be annotated.
`Lit/AutoRTFM/VirtualOverride/` has a test per combination.

Unlike the disabled-call validator, a call-site guard does not exempt a
caller-must-be-enabled violation, because the caller's mode is a whole-function
property and the annotated APIs still silently no-op when reached from
non-enabled code even under a runtime guard. A caller whose mode is inferred,
set only by a conditional attribute, or set by an external mapping is never
flagged, because the author did not commit it unconditionally to a non-enabled
mode.

### Compile-Time Intrinsics

Two keywords are added in `TokenKinds.def` as `UNARY_EXPR_OR_TYPE_TRAIT`, which
is why the `UnaryExprOrTypeTrait::Kind` bit-field in `Stmt.h` widens from three
bits to four.

`__autortfm_get_mode(expr)` returns the `autortfm_mode` of a type or a function
as a compile-time `int`. Its constant evaluation routes through
`ModeTracker::ResolveMode`, so a query against an inferred function returns the
resolved mode rather than `infer`, and both `static_assert` and `if constexpr`
selection on it work as expected.

`__autortfm_declcall(call-expr)` resolves a call expression to its declaration
without calling it, which lets `__autortfm_get_mode` pick out one overload. It
is valid only as the operand of `__autortfm_get_mode`.

### Mode Region Markers

`CodeGen.cpp` emits `autortfm_begin_mode(i32)` and
`autortfm_end_mode(ptr, i32)` markers around call sites and static-local
initializers whose effective mode differs from the surrounding scope. Markers are
ordinary calls, so they survive inlining. When
the optimizer inlines an open function's body into a closed clone, the markers
come along, so `ClosedInstrumentationVisitor` and `OpenSanitizerVisitor` still
recognize the inlined region as open and skip it, and `ConvertModeMarkers` in
the InstrumentationPass still inserts `autortfm_maybe_throw` at the correct
point. Because the markers carry the mode information, neither CodeGen hook has
to resort to `noinline`.

Whether a call site needs a marker follows from the (caller, callee) mode
matrix, which is written out with the reasoning for each cell at
`GetCallSiteMarkerMode` in `CodeGen.cpp`. An enabled caller
brackets its open and internal callees so the mode transition is visible in the
IR, non-enabled callers need nothing because they already call the open
variant, and the internal-mode cells for disabled and open callers exist only
to keep the sanitizer off inlined internal bodies. Only direct calls are
bracketed, since a virtual or indirect call site has no callee `FunctionDecl`
and is left to the LLVM-side lookup wrapper.

The markers are pushed as standard Clang `EHScopeStack` cleanups, so the unwind
path emits `end_mode` in LIFO order alongside the ABI's own cleanups, and the
IR shape of a wrapped call mirrors Clang's RAII call-to-invoke promotion. Three
cases need extra handling.

The `i32 MODE` argument on `end_mode` exists to stop the optimizer merging
`end_mode` calls of different modes. If two `begin_mode` handles of different
modes converge at a phi, a single mode-less `end_mode` could be hoisted to the
join point and collapse two distinct mode pops into one.

A `musttail call` and its `ret` must stay adjacent, so no `end_mode` can be
placed between them. The pending (handle, mode) pairs travel as an
`"autortfm.end_modes"` operand bundle on the call instead, which survives
inlining. `ConvertModeMarkers` strips the bundle if the call is still musttail
by then, or emits explicit `end_mode` calls after it if the call decayed to a
regular one.

When the enclosing function is `noexcept`, Clang's `pushCleanup` demotes
EHCleanups inside the terminate scope and skips the cleanup body on the EH
path. Both `EndCallSiteMarker` and `EndStaticInitMarker` detect this and splice
a manual cleanup pad onto the invoke's unwind edge so `end_mode` still runs
before terminate.

Static-local initializers are bracketed by `BeginStaticInitMarker` and
`EndStaticInitMarker` from `CGDeclCXX.cpp`, which wrap the initializer body in
`begin_mode(open)` plus a pair of runtime hooks so the body runs in open mode
outside the enclosing function's transactional flow. The post hook runs before
`end_mode` because the hook itself is disabled-mode and so has only an open
variant. The platform guard-acquire and guard-release calls stay outside the
bracket, and the closed instrumentation leaves them as direct calls.

### TLS initialization

Dynamic `thread_local` initialization follows the same open-initialization
contract. The ABI TLS dispatcher and the MSVC on-demand slow path own one
open-mode bracket around the TLS guard and dispatch; each enabled TLS variable
initializer emits the pre/post static-initializer hooks but no second mode
bracket. This keeps constructor execution and TLS destructor registration open,
while writes after the initialized object is returned to the caller are still
instrumented normally. ABI brackets are emitted only for TLS paths and are
suppressed in internal-mode runtime callers; ordinary namespace globals and
ordinary static guards retain their upstream code generation. Disabled TLS
initializers retain the status hooks because they can execute through an open
transition from closed code; only internal local initializers need no hooks.

### CodeGen Stamping

`CodeGenModule.cpp` calls out to `SetFunctionAttributes` for declarations and
`SetLLVMFunctionAttributesForDefinition` for definitions. Both stamp the
resolved mode as the `Attribute::AutoRTFM` integer attribute, along with the
no-sanitize property. The definition hook re-resolves because a template body
may not have been instantiated when the declaration hook first ran. The
declaration hook additionally stamps `patchable_function_entry` padding onto
declarations as well as definitions, because a mode trampoline can be
synthesized from an address-take of a declaration and needs the same padding.

Neither the `enable` default nor `infer` is ever stamped. An unset attribute
already reads as `enable`, and the passes must never see `infer`.

`ResolveModeForCodeGen` asks the tracker for every function rather than only
for a declared `infer` one, because the tracker owns two answers a declaration
cannot express. One is an external `disable` mapping, which outranks the
declaration. The other is the derived mode of an inferred function. Consulting
the tracker only for `infer` would leave an externally disabled function
reading back as the `enable` default in the IR, which would get it cloned and
instrumented. It falls back to `GetDeclaredMode` only where there is no tracker
or where the declaration is a record rather than a function.

An outlined SEH helper, which is the function Clang emits for an `__except`
filter expression or a `__finally` block, has no declaration for either hook to
read. `CGException.cpp` instead calls `SetOutlinedSEHHelperAttributes` with the
function that contains the `__try`. The helper keeps the `enable` default when
that function is enabled, so its closed body has a closed helper to call. For any
other mode the helper is stamped `disable`, because it is then only reached from
an uninstrumented body. An `open` or `internal` mode is not copied, since it
would give the helper a mode trampoline for its address-taken uses and the
exception tables name a filter by its address. The helper inherits the
no-sanitize property unchanged.

Upstream Clang from LLVM 23 attaches `dead_on_return` to eligible destructor
`this` arguments and eligible indirectly passed by-value parameters under strict
lifetime rules. EpicClang's in-tree AutoRTFM hooks in `CodeGen/CGCall.cpp`
suppress that attribute when AutoRTFM is enabled. `CopyFunctionSignature` also
strips `dead_on_return` from closed clones. AutoRTFM needs these stores to
survive optimization so it can record them for rollback, including when an open
constructor reuses the storage.

`BackendUtil.cpp` parses the mapping files, registers `EarlyPass` at
pipeline-start and `InstrumentationPass` at optimizer-last, and hands both a
shared mappings object and the language option flags. In the
[early instrumentation mode](#early-instrumentation-mode) it registers the
InstrumentationPass's early phase at pipeline-start too, after the EarlyPass and
the EpicTSAN pre-pass, so that the closed variants are cloned from bodies those
passes have already transformed, and its late phase at optimizer-last. The mode
is chosen by `cl::opt`s rather than language options, so `BackendUtil.cpp` asks
`IsEarlyInstrumentationEnabled()` in `Passes.h` which one is in effect.

### Clangd Integration

`0002-AutoRTFM-clangd.patch` surfaces mode information in the IDE. `Hover.cpp`
shows the mode in the hover card header for functions and records with an
explicit mode, and `InlayHints.cpp` displays it as a designator-style hint
before function declarations and lambda expressions. Both report the mode a
declaration establishes rather than the mode inference settles on.

Clangd also skips function bodies. See
[Skipped Function Bodies](#skipped-function-bodies).

---

## LLVM IR Changes

`Attributes.td` defines `AutoRTFM` as an `IntAttr` with `IntersectPreserve`
merge behavior, whose value is the `autortfm_mode` enum, and
`AutoRTFMNoSanitize` as an `EnumAttr` with `IntersectAnd`. `Attributes.cpp`
prints the integer through `autortfm_mode_to_string()`.
`LLVMBitCodes.h` assigns `ATTR_KIND_AUTORTFM = 500` and
`ATTR_KIND_AUTORTFM_NO_SANITIZE = 501`, well separated from the upstream codes
to avoid merge conflicts.

`CallingConv.h` adds `AutoRTFM_Access = 1022`, used for runtime API calls such
as `autortfm_lookup_function`. It preserves nearly every register in order to
minimize register pressure at instrumentation call sites. The
`CSR_64_AutoRTFM_Access` set in `CallingConv.td` preserves everything except
RAX, RCX, R11, RBP and XMM0 through XMM5, which carry arguments and return
values. `X86CallingConv.td` includes the out-of-tree `.td` and
`X86RegisterInfo.cpp` returns the save list and register mask for the
convention.

Three further changes keep the rest of LLVM honest about AutoRTFM.
`FunctionAttrs.cpp` excludes open-mode functions from function-attribute
inference, because inferring `readonly` on an open function would be wrong once
its closed trampoline records writes. `CodeExtractor.cpp` propagates both
AutoRTFM attributes when extracting a code region into a new function.
`TargetLoweringObjectFileImpl.cpp` places a closed function in the same ELF
`.text` section as its open counterpart, which the prefix data relocations
require.

---

## LLVM Passes

Both passes are registered in `PassRegistry.def` as module passes,
`autortfm-early` and `autortfm-instrumentation`. The two phases of the early
instrumentation mode are registered there too, as
`autortfm-instrumentation-early` and `autortfm-instrumentation-late`, so that a
test can run either on its own. Every pass reads modes from the stamped
attribute and never observes `infer`.

### EarlyPass

`AutoRTFMEarlyPassImpl` in `Passes.cpp` runs before optimization and does three
things.

`ValidateExternalMappings` checks that the module agrees with the mapping files
without modifying it. An open-to-closed mapping must name something the
optimizer cannot inline past, so a mapping applied to an inlinable definition
is diagnosed. A `disable` mapping must already be reflected in the function's
stamped mode. Any other mode means the frontend matched the mangled name
differently from this pass, which is reported as an internal error rather than
repaired, because repairing it would leave the two name lookups free to
disagree and a function reading back as `enable` would be cloned and
instrumented.

`EmitModeTrampolinesForAddressTakes` synthesizes an `alwaysinline`, enable-mode
trampoline for every open-mode or internal-mode function whose address is
taken, and redirects every non-call use to it. The trampoline brackets a direct
call to the function with `begin_mode` and `end_mode`. This closes the
devirtualization and function-pointer hazards. If the optimizer resolves an
indirect call to an open function and inlines it into a closed clone, the body
it inlines is the trampoline's, so the markers come along. It also makes an open
or internal override of an enabled base virtual safe, because the vtable slot
then holds something a closed-context lookup can resolve. See
`Lit/AutoRTFM/VirtualOverride/DevirtualizedOpenOverride.cpp` and
`OpenFunctionPointer.cpp` for the regression tests.

`EmitSanitizerCalls` brackets the body of every `AutoRTFMNoSanitize` function
with `autortfm_disable_sanitizer()` at entry and `autortfm_enable_sanitizer()`
before every exit terminator, including `resume`, `unreachable` and
`cleanupret`, and converts potentially-throwing calls to invokes with a cleanup
pad so the bracket closes on the unwind path too. Like mode markers, the bracket
survives inlining, so a no-sanitize body inlined into another function stays
excluded from sanitizer instrumentation.

### InstrumentationPass

`AutoRTFMInstrumentationPassImpl` in `Passes.cpp` runs after optimization.
`Run()` sequences its phases in this order. The
[early instrumentation mode](#early-instrumentation-mode) splits them between an
early phase and a late phase.

**`ResolveExternalMappings`** resolves every name in the mapping files to a
`Function` and records the pairings in the `InstrumentedFunctionMap`. This is
the only place the mapping files are consulted, so every later phase asks the
map rather than matching names again.

**`CloneFunctions`** creates the `__RTFM.`-prefixed variant of each eligible
function, copying attributes, personality, prefix data and section. An enabled
function gets a clone whose body is instrumented below. An open-mode function
gets a trampoline that brackets a call to the unmodified open body with
`begin_mode` and `end_mode`, which `ConvertModeMarkers` later turns into a
`maybe_throw`. Internal, `linkonce_odr`, `weak_odr` and `available_externally`
linkage all map to `internal` for the closed variant, and external linkage is
preserved. `GatherNonTransactionalFunctions` computes what to skip, and its
reasoning is documented at the function. Global constructors and destructors,
non-enabled functions, and both sides of an already-recorded pairing are
excluded outright. Internal and `linkonce_odr` functions are then excluded by a
fixpoint when every caller is itself excluded, where a call site inside an
open-only block or an `atexit` or `autortfm_open` argument position counts as
no caller at all. Declarations have no body to clone, and under
`-autortfm-closed-static-linkage` a declaration instead gets a strong
declaration of its closed variant so closed call sites can name that symbol
directly and the link fails if no translation unit defines it.

Debug metadata is remapped with a shared value map across the closed clones.
Compile units and subprograms without a closed body are shared, including their
lexical scopes and inlined local types. Types owned by a cloned subprogram,
including nested types and types in lexical blocks, follow its closed debug
scope. Scopeless type wrappers are remapped too, so pointers, qualifiers and
arrays can refer to the remapped local type. Namespace-scoped types remain
shared. Static-local debug expressions describe the same storage in both
variants and stay in the original scope; only the original subprogram retains
those expressions. Other retained nodes are remapped rather than discarded.
Lookup wrappers have newly constructed subprograms, while mode trampolines do
not copy the original body's debug metadata.

The final clone fixup always adds LLVM's `optsize` attribute to instrumented
closed definitions, except those carrying `minsize`, `optnone` or `optdebug`,
which LLVM rejects with size attributes. Original open functions, open-mode
trampolines, lookups, imported or externally mapped functions, and
declaration-only closed variants are not marked. All inherited attributes,
including `noinline` and `alwaysinline`, are retained.

**`PostProcessAutoRTFMCalls`** simplifies the runtime queries. This phase runs
even without instrumentation, because it folds the context queries in open code
too.

| Runtime call | Becomes |
|--------------|---------|
| `autortfm_is_closed()` in closed code | `true`, or `false` inside an inlined open region |
| `autortfm_is_closed()` in open code | `false` |
| `autortfm_get_context_status()` in closed code | the `autortfm_status_on_track` constant |
| `autortfm_open(lambda)` in open code | a direct call to the lambda |
| `autortfm_lookup_function(fn)` | the known closed pointer, where one is known |

A call left in open code, or one whose lambda argument is not a known function,
is left alone for the runtime to handle. The phase then reruns some LLVM
optimization passes over the functions it simplified.

**`InstrumentClosedFunctions`** runs `ClosedInstrumentationVisitor` over every
closed clone, then rewires the call sites the visitor deferred to avoid
mutating the CFG mid-walk, then removes redundant recordings and lookups.

The visitor replaces stores with a `autortfm_record_write_N` fast-path call for
the one, two, four and eight byte cases, a generic `autortfm_record_write` for
other sizes, and `autortfm_record_masked_write` for masked vector stores. It
skips stack allocas and freshly heap-allocated memory, which need no rollback
record, and writes made by the compiler's own instrumentation, since a coverage
counter must keep counting the part of an execution a transaction later aborts.
An instrumentation write is one carrying `!nosanitize`, which gcov,
SanitizerCoverage and clang's sanitizer checks put on the memory operations
they emit, or one addressing an InstrProf counter or MC/DC bitmap, which
`-fprofile-instr-generate` emits untagged; the bias-relocated address form of
`-runtime-counter-relocation` is looked through. Clang also tags the array
cookie it writes for AddressSanitizer, which is therefore skipped too; this
only matters for memory from an allocator AutoRTFM does not recognize as fresh
and is an accepted exposure. Memory intrinsics become their `autortfm_` equivalents, and atomic
compare-exchange and read-modify-write instructions are flagged as unsupported
because they are a transactional hazard, unless they are instrumentation
writes by the same test. Under
`-autortfm-enable-redirection-instrumentation` loads and stores additionally
route through the redirected-heap handlers. Calls are deferred and then
rewired, with known-safe runtime and sanitizer functions skipped, internal-mode
callees left as direct calls, mapped callees pointed at their explicit closed
variant, and anything with a closed clone in the map pointed at that.

Anything left over needs a runtime lookup. For a named non-variadic callee the
pass synthesizes a `linkonce_odr` pair that keeps register pressure off the
cache-hit path using must-tail calls, where
`__RTFM.$lookup_and_call.<name>` loads a global cache and tail-calls it, and
`__RTFM.$lookup_and_call_slow.<name>` performs the
`autortfm_lookup_function` call, stores the result and tail-calls it. Variadic
callees cannot forward their arguments through a must-tail call, so they get
the simpler pointer-returning `__RTFM.$lookup.<name>` wrapper instead. These
wrappers and their `__RTFM.$cached_var.<name>` caches have hidden visibility
and are DSO-local. Their ODR linkage and COMDAT groups coalesce copies within a
static link, but they are not dynamically exported or interposed across linked
images. Each executable or shared library owns its own cache for a named callee.
Hiding a cache does not change the visibility of its referenced closed function.
The global cache is initialized with a weak reference to the closed variant, or on
Windows with an `/alternatename` fallback. Function pointers and virtual calls
call `autortfm_lookup_function` inline. Under
`-autortfm-closed-static-linkage` every known named callee has a closed variant
in the map and is rewired directly, so only the genuinely indirect path
survives.

`RemoveRedundantStoreRecordings` then uses dominator and post-dominator trees
to drop a `record_write` dominated by another for the same pointer at equal or
greater size, and `RemoveRedundantLookupCalls` drops a repeated
`autortfm_lookup_function` for the same target within a function.

**`EmitLinkerMetadata`** emits everything the linker and runtime need to
recover a closed variant from its open function.

`ApplyMagicConstant` attaches the prefix data that makes the open-to-closed
lookup O(1) at runtime. It only runs for a translation unit compiled with
`-fautortfm`, so moving a module to EpicClang does not by itself add a prefix
word per function. A function with a closed variant gets the closed pointer on
Windows or a relative offset on Linux, with a magic constant in the upper bits,
and is recorded in the `PrefixTiedToClosed` set. A function without one gets no
prefix data, so the runtime reads the absence of the magic as "no closed
variant". `-autortfm-no-magic-prefix` instead stores a zero prefix word on
every function, which suits shared objects where relocating an absolute closed
pointer is not feasible and reserves space for the prefix to be updated at
runtime without moving function addresses. The magic constant is chosen so that
the byte immediately preceding an entry point is very unlikely to collide with
it, and the fast path only ever adds hits, so a false positive is recovered by
the exhaustive fallback in `FunctionMapLookup`. The full argument, including
which byte values the constant deliberately avoids, is at `ApplyMagicConstant`
and in `Engine/Source/Runtime/AutoRTFM/Private/FunctionMapInlines.h`.

`DefeatTheDreadedICF` stops the linker folding two open functions with
identical bodies whose closed clones differ, which would leave one address
mapping to two closed variants. The common shape is an
`if (AutoRTFM::IsClosed())` branch that constant-folds away in the open
compilation, which `Lit/AutoRTFM/Linkage/ICFFoldSafety.cpp` verifies end to end
through a real link. The defeat is unique inline assembly at the start of the
function, derived from a Fibonacci hash of its name. It is applied only where a closed
mapping exists *without* a structural tie the linker can see, which is why the
`PrefixTiedToClosed` set matters. A prefix that embeds a reference to the
closed variant is part of the section contents ICF compares, so two opens can
only fold when their closed variants are themselves equivalent, in which case
folding is harmless. Restricting the defeat this way reduced a large server
binary by 10.5%. It leaves a gap, though, because AddressSanitizer disables its
use-after-return fake stack for any function containing inline assembly, and
the AutoRTFM runtime requires address-taken locals to live on the physical
thread stack. `SuppressAsanFakeStack` fills that gap by inserting an empty
`asm sideeffect ""` into functions carrying `Attribute::SanitizeAddress` that
no longer receive the defeat asm. It emits no code bytes and is identical
everywhere, so ICF is unaffected.

`InjectConstructor` creates the `__RTFM.$ctor` global constructor, which calls
`autortfm_check_abi()` with the compiler version constants and, on Linux only,
registers the table of open-to-closed pairs. Windows needs no table, because the
magic prefix plus the patched `IMAGE_COMDAT_SELECT_ANY` handling in
`lld/COFF/InputFiles.cpp` guarantees the linker keeps the prefix-bearing COMDAT
variant.

**`RunOpenSanitizer`**, under `-fsanitize=autortfm`, runs
`OpenSanitizerVisitor` over every non-declaration function to insert
`autortfm_sanitizer_open_write(ptr, size)` before writes. Unlike the closed
visitor it only monitors writes, adds calls rather than replacing instructions,
and skips stack allocas, fresh allocations and instrumentation writes.

An instruction is instrumented when `ComputeInstructionModes` places it in an
`open` or `disable` region and it is not inside a no-sanitize bracket. The base mode the visitor is given decides
the default, so in an open variant everything outside a marker is instrumented,
whereas in a closed clone only the inlined open and disabled regions are. An
internal-mode function is visited with `BaseMode=internal`, which is in neither
target mode, so its body is skipped entirely, and inlined internal bodies are
excluded instead by the internal-mode call-site markers the frontend emits for
exactly this purpose. A nested open region inside an internal function is still
instrumented, because its effective mode is open. `PrepareBrackets` maps each
instruction to its innermost enclosing `disable_sanitizer` in one reverse
post-order walk and pre-marks a bracket as used when its interior holds
anything worth suspending for, and `EraseUnusedBrackets` afterwards drops the
pairs that were never used, so the runtime only pays for brackets doing real
work.

**`FinalizeModeMarkers`** runs last of the AutoRTFM phases, after both
visitors, because they depend on the markers to compute per-instruction modes.
`ConvertModeMarkers` strips every `begin_mode`, converts the `end_mode` at the
outermost open-to-closed transition into an `autortfm_maybe_throw()`, and strips
the rest. The `maybe_throw` propagates an abort raised while the code ran open
to the enclosing transaction, which is why it is only emitted in closed
context, where there is a transaction to propagate to. The now-dead marker slots and the CFG they left behind are then cleaned
up, and `VerifyNoRemainingSyntheticFunctions` asserts that no
`autortfm_is_closed`, `autortfm_begin_mode` or `autortfm_end_mode` call or
definition survives the pass.

### Early Instrumentation Mode

`-autortfm-early-instrumentation` clones and instruments the closed variants
before optimization rather than after it, and `-autortfm-coverage` implies it.
The InstrumentationPass then runs twice, as an early phase at pipeline-start and
a late phase at optimizer-last, and the optimization pipeline between them works
on the closed variants as it does on every other function. In particular it
inlines one closed variant into another, which is what lets coverage mark every
function whose body a closed variant absorbed.

The early phase runs `ResolveExternalMappings`, `CloneFunctions`,
`PostProcessAutoRTFMCalls` and `InstrumentClosedFunctions` as the full pass does,
with two more steps that give them the code they would see after optimization.

- `CanonicalizeBeforeCloning` runs ahead of cloning. It runs SROA, EarlyCSE and
  SimplifyCFG over every function that is not `optnone`, which is how the function
  simplification pipeline starts anyway. Clang spills every parameter to an
  alloca, and until the spills are gone `GatherNonTransactionalFunctions` cannot
  recognize the uses it excludes, and the closed instrumentation records writes
  that canonical code never makes.
- `InlineQueryWrappersIntoClones` runs after cloning. It inlines the closed
  variant of every always-inline wrapper around a context query, such as
  `AutoRTFM::IsClosed()`, into the closed variants that call it, along with the
  wrappers each one exposes in turn. Code is guarded against running in closed
  context with such a wrapper, and the guard only folds once the query sits in the
  guarded function. The always-inliner would put it there, but only after the
  closed instrumentation had seen the code the guard makes unreachable. The open
  variants are left to the always-inliner, as in the default mode, and so is a
  call in a region of a closed variant that runs open, which the closed
  instrumentation never sees.

The closed instrumentation differs in two ways. A memory intrinsic of constant,
non-zero size is kept, with its destination recorded ahead of it, rather than
replaced by the runtime's equivalent, so that the optimizer can still lower it as
it does in the open variant. In a coroutine that has not been split, a write to
an alloca is recorded, because an alloca that lives across a suspend point
becomes part of the heap-allocated coroutine frame. A coroutine's resume and
destroy calls are still intrinsics when the closed instrumentation runs, so they
call through the coroutine frame without a lookup, and resuming or destroying in
closed code a coroutine that open code started, or the reverse, is not supported
in this mode.

The late phase cannot use the early phase's `InstrumentedFunctionMap`, because
the optimizer deletes and replaces functions in between, so
`RecordInstrumentationInIR` writes the pairing into the module. Each open function
carries `!autortfm.closed` metadata naming its closed variant, and each closed
variant carries a string attribute, `"autortfm-closed"`, giving its role. Metadata
is not a use and follows a replaced function, and a string attribute travels with
its function, including into a function the optimizer outlines from it.

A closed variant has to stay alive for as long as its open function does,
because the runtime finds it from the open function's address. After optimization
the magic prefix ties the two together, but the real prefix cannot be in place
during optimization. On ELF it refers to the open function itself, which would
make every open function look address-taken to argument promotion, dead argument
elimination, IPSCCP and the inliner. The early phase therefore gives each open
definition a placeholder prefix that refers only to its closed variant.

The late phase starts with `RecoverInstrumentationFromIR`, which rebuilds the map
from that record and removes the record and the placeholder prefixes. A closed
variant whose open function the optimizer deleted is recorded as an unpaired
closed function, which still runs in closed context. `TrimUnreachableClones` then
deletes each instrumented clone that no closed code calls and whose open function
`GatherNonTransactionalFunctions` excludes on the optimized module, since nothing
can look such a clone up. For this, `GatherNonTransactionalFunctions` counts a
call that closed code makes through a lookup of an entry point, by way of its
cache variable, its lookup wrapper or `autortfm_lookup_function`, as a call to the
entry point.

The late phase then reruns `PostProcessAutoRTFMCalls` to fold the lookups whose
target optimization made known, instruments the memory intrinsics that
optimization created in closed code (`InstrumentLateMemoryIntrinsics`), and
removes the recordings and lookups that inlining made redundant
(`RemoveLateRedundantRecordings`). The redundant recordings include each one of a
write that inlining showed to be to the function's own stack or to memory it
freshly allocated, such as the object an inlined constructor initializes, which
the closed instrumentation never records. It finishes with `EmitLinkerMetadata`,
`RunOpenSanitizer` and `FinalizeModeMarkers`, as the full pass does. The mode
markers therefore stay in both variants throughout the optimization pipeline, as
they do in the default mode, which keeps open code as it is in the default mode.

The closed variants are optimized differently from the default mode. They carry
`optsize` from the start, and a recording call stops the optimizer from moving
stores across it, so a closed loop that stores to memory it does not own records
each store, and is neither vectorized nor turned into a memory intrinsic.
Profile-guided optimization looks a profile up before the closed variants are
optimized, under their own `__RTFM.` names, so an early-mode PGO-optimized build
needs a profile from an early-mode instrumented build, in which the closed
variants have counters of their own.

`Lit/AutoRTFM/EarlyInstrumentation/` holds the tests specific to this mode, and
the whole suite runs in both modes (see [Testing and Debugging](#testing-and-debugging)).

---

## Closed-Function Coverage

`-autortfm-coverage` records which AutoRTFM-enabled functions actually execute
transactionally, so that a decision about which functions still need
instrumentation can rest on what production reaches rather than on what the call
graph permits. It is off by default and a normal build is unaffected.

Coverage is not currently supported together with ASan, TSan or EpicTSAN. Each of them
instruments the coverage flag stores like any other memory access, so the race
detectors would report concurrent marks of one flag as data races.

Each enable-mode function with a closed variant gets one byte, named
`__RTFM.$covered.<name>`, initialized to `0xFF` and gathered by the linker into a
dedicated section. The closed variant stores zero to that byte on entry, so a
byte still holding `0xFF` names a function that never ran in closed context. The inverted sense is what
lets AArch64 mark a function with the zero register, which is `adrp` plus
`strb wzr` rather than the three instructions an immediate one would need.
`InstrProfiling.cpp`'s `lowerCover` picks the same polarity for the same reason.

| Object format | Section |
|---|---|
| ELF | `__autortfm_coverage`, a C identifier, so the linker synthesizes `__start___autortfm_coverage` and `__stop___autortfm_coverage` |
| COFF | `.artfmc$M`, bracketed by `__RTFM.$coverage_begin` in `.artfmc$A` and `__RTFM.$coverage_end` in `.artfmc$Z` |
| MachO | `__DATA,__autortfm_cov`, bracketed by `section$start$` and `section$end$` |

Coverage requires the [early instrumentation mode](#early-instrumentation-mode),
which `-autortfm-coverage` turns on. The early phase gives each instrumented clone
its function's flag and a mark, which is a store of zero to the flag at the top of
the clone's body. The mark is placed after the closed instrumentation has run, so
it is never recorded, and an abort never rolls it back. Entering a closed function
proves the closed variant was needed whether or not the transaction committed.

Because the clones exist before the inliner runs, inlining one closed variant into
another carries its mark along, so a closed variant marks the flag of every
function whose body it absorbed, including a function that survives only as
inlined copies. An open variant never holds a mark, because only clones are given
one, and the closed code of a clone never calls the body of an open variant. Code
that a closed variant runs open, such as a static-local initializer or the inlined
body of an open or internal function, calls the open variants of the functions it
reaches, so it marks nothing. `Lit/AutoRTFM/Coverage/OpenRegions.cpp` checks each
kind of region.

The mark goes through the image's `__RTFM.$coverage_bias`, a displacement the
runtime publishes and the mark adds to its flag's address, which is what lets the
runtime record coverage in a mapping of the coverage file without that mapping
having to land on the array's own pages. compiler-rt reaches for the same thing on
every platform but Darwin, through `__llvm_profile_counter_bias` and
`-runtime-counter-relocation`.

The mark is an ordinary store, and carries `!nosanitize` so that it counts as a
write of the compiler's own instrumentation. Every runtime call through which a
transaction can abort is declared without `willreturn` and may read any memory, so
the optimizer can neither delete a mark that precedes one nor move it past one.
What it may do instead never loses a mark. It merges repeated marks of one flag
that nothing between them could observe, and moves a mark out of a loop that makes
no calls. `Repeated.cpp` and `Loops.cpp` in the same directory check both. Every
flag is in `llvm.compiler.used`, so no flag that a mark refers to is deleted.
Coverage works together with `-fsanitize=autortfm`, which `Sanitizer.cpp` checks.

Under link time optimization the AutoRTFM passes run only in the pre-link half,
because `BackendUtil.cpp` registers none of them for a ThinLTO post-link compile.
The link-time half neither drops a mark nor deletes a flag, and inlining a closed
variant into another there carries its mark along. `Lit/AutoRTFM/Coverage/LTO.cpp`
runs both pre-link compiles and both link-time pipelines over what they produced.

Each flag's linkage mirrors its function's, and a flag that more than one
translation unit can define is placed in a comdat keyed by its own name, so the
copies fold onto one byte. A `linkonce_odr` function's clone can be inlined in
more than one translation unit, and every copy must mark one byte, so private
linkage of the kind SanitizerCoverage uses would not do.

Every flag that is not local is hidden, whatever its function's visibility, so
the copies fold within one linked image and never across images. A mark adds its
own image's bias to its flag's address, so a reference the dynamic linker bound to
another image's copy of an exported inline function's flag would store to an
address in neither image's coverage file. `Lit/AutoRTFM/Coverage/Modular.cpp`
links two shared libraries and two DLLs and checks that no flag is exported or
imported.

### Coverage Images

Coverage is recorded per linked image, which in a modular build means per
module. Every translation unit that emits a flag also emits one copy of each of
the objects below, each a hidden `linkonce_odr` definition in a comdat of its
own, so a link keeps exactly one of each per image whichever translation units
contributed.

| Object | Purpose |
|---|---|
| `__RTFM.$coverage_bias` | The image's displacement from a flag to the byte that records it. Zero until the runtime maps the image's coverage file. |
| `__RTFM.$coverage_begin`, `__RTFM.$coverage_end` | COFF only. Bracketing bytes either side of the image's flags, since COFF synthesizes no section bounds. ELF and MachO use the linker's own bounds symbols, declared hidden so that each image reaches its own section. |
| `__RTFM.$coverage_image` | The `autortfm_coverage_image` record from `Public/AutoRTFM/CAPI.h`, holding the bounds of the image's flags and the addresses of its bias and its sentinel. |
| `__RTFM.$coverage_register` | A constructor that passes the record to `autortfm_coverage_register_image` and registers `__RTFM.$coverage_unregister` with `atexit`. |
| `__RTFM.$coverage_sentinel` | A flag that belongs to no function and that nothing ever marks. |

The constructor table entry is associated with the constructor's comdat, so it
runs once per image rather than once per translation unit, and the constructor is
in `llvm.used` because nothing references it. On COFF the table entry is
associative to the constructor's section, and `/OPT:REF` would otherwise discard
both. Where no comdat keys the entry, as under MachO or once full LTO has merged
every translation unit's constructor table, the constructor runs more than once,
and the runtime treats a repeat registration as a no-op.

The sentinel is one byte in the same section as the image's flags, initialized
to `0xFF` like them, so it counts as one of the image's flags and its offset
within the section is a flag position. Its place among the flags is whatever the
linker gives it, so a reader finds it by name, just as it finds the flags. On
ELF that name is in the symbol table. On COFF the sentinel is an external
symbol, so the PDB records it as an `S_PUB32` public, as it does an
external-linkage flag. Nothing can mark the sentinel, so a coverage file in which
its flag is set cannot have come from a real run of the image, and readers reject
such a file rather than report coverage from it. The record holds the
sentinel's address, so that the runtime can write the sentinel's flag position
into the image's coverage file, and a reader can check a coverage file without
the image. No code references the sentinel, so it is in `llvm.used`, which keeps it through `--gc-sections`,
`/OPT:REF` and link time optimization.

`atexit` is what a C++ static destructor uses, so the unregistration runs when a
shared library is unloaded as well as when the process exits. Both functions are
stamped `disable`, so neither gets a closed variant or a flag of its own. A
translation unit with no flag emits none of this. `Lit/AutoRTFM/Coverage/Image.cpp`
checks the objects, `Monolithic.cpp` links several translation units into one
executable and checks that the image holds one of each, with bounds spanning
every translation unit's flags, and `Modular.cpp` checks that two images each
hold their own. `Monolithic.cpp` and `LTO.cpp` also check that the sentinel
survives dead stripping, and `LTO.cpp` that it survives link time optimization.

The flag deliberately does not join the function's own comdat, which would
otherwise prune the array as the function is pruned. On COFF that makes the flag
an external symbol inside an associative comdat, and the prefix-data preference
in `handleComdatSelection` (`lld/COFF/InputFiles.cpp`) can select a second copy
of the function's comdat after the first has already been kept, which is what
happens whenever one translation unit gave the function prefix data and another
did not. The associative children of both copies then stay live, the flag is
defined twice, and the link fails.

Each flag carries debug info that places it at its function's declaration.

On Linux, `rtfmcov` names each flag from the ELF symbol table, which lists local
symbols as well as global ones, and takes the file and line from the flag's debug
info.

On Windows, a PE image has no symbol table, and CodeView records no declaration
line for a data symbol, so `rtfmcov` reads names and locations from the PDB
instead. This also works for functions that exist only as inlined copies, which
have no code address of their own.

An external-linkage flag always reaches the PDB, as an `S_PUB32` record from the
object's symbol table. An internal-linkage flag reaches the PDB only through the
`S_LDATA32` record that CodeView emits from the compile unit's list of globals,
so it needs debug info to be named at all. Clang attaches no debug info to a
function marked `nodebug`, which includes every function in the intrinsic
headers. If such a function's flag had no debug info either, its coverage would
show that some function ran without saying which, and that function would then
look as if it never ran. So when a function has no debug info, its flag's debug
info points at the compile unit instead. The flag loses its line number but keeps
its name. `Lit/AutoRTFM/Coverage/DebugInfo.cpp` tests this.

A translation unit built with no debug info at all has no compile unit to point
at. `rtfmcov` refuses to report against an image in which any flag has no name,
rather than listing only the named ones. It checks every flag, not only the
covered ones, so the result does not depend on what a particular run reached.
`--allow-unnamed` overrides the refusal, and reports with the unnamed flags
left out of the listing but still counted.

`rtfmcov index` demangles every flag's name with the toolchain's
`llvm-cxxfilt` or `llvm-undname`. A name that cannot be demangled is not a
failure, and keeps its mangled form in the coverage index. Some of the names
that EpicClang emits cannot be demangled, because of the bugs that
[Known Mangling and Demangling Bugs](EpicClang.md#known-mangling-and-demangling-bugs)
lists.

The runtime side lives in `Engine/Source/Runtime/AutoRTFM/Private/Coverage.cpp`,
and `rtfmcov` turns a coverage file back into a list of symbols and source
locations. Working out what a coverage flag means depends only on the link, so
UnrealBuildTool has `rtfmcov` do it once for each image when a coverage-enabled
target is linked, writes the answer to a coverage index per image, and packs a
target's coverage indexes into one index archive beside its main executable.

The cost is significant and worth stating plainly. The per-function reference
makes closed bodies textually distinct, so ICF stops folding them. On
`FortniteServerVM-Linux-Shipping`, where 1,313,357 closed variants fold onto
754,276 distinct bodies, that is a measured 58.1 MB of additional `.text` on top
of the marks themselves. The feature is meant for a time-boxed coverage build
rather than for shipping indefinitely.

---

## Naming Conventions

| Pattern | Meaning |
|---------|---------|
| `__RTFM.<name>` | Closed variant of `<name>` |
| `__RTFM.ModeTrampoline.<name>` | Enable-mode trampoline for an address-taken open or internal function |
| `__RTFM.$lookup_and_call.<name>` | Fast lookup-and-call wrapper for a non-variadic callee, must-tailing the cached pointer |
| `__RTFM.$lookup_and_call_slow.<name>` | Slow path of the above, which performs the lookup, caches it, and tail-calls it |
| `__RTFM.$lookup.<name>` | Pointer-returning lookup-and-cache wrapper, used for variadic callees |
| `__RTFM.$cached_var.<name>` | Global cache for a looked-up closed pointer |
| `__RTFM.$ctor` | Per-translation-unit global constructor |
| `__RTFM.$abi` | ABI version check function |
| `__RTFM.$covered.<name>` | Coverage flag byte for `<name>`, under `-autortfm-coverage` |
| `__RTFM.$coverage_bias` | Displacement a coverage mark adds to its flag's address, one per image, published by the runtime |
| `__RTFM.$coverage_image` | Coverage registration record, one per image |
| `__RTFM.$coverage_register`, `__RTFM.$coverage_unregister` | Constructor and `atexit` handler that register and unregister an image's coverage record |
| `__RTFM.$coverage_begin`, `__RTFM.$coverage_end` | COFF bracketing bytes either side of an image's coverage flags |
| `__RTFM.$coverage_sentinel` | Coverage flag byte that nothing marks, one per image, whose being set shows a coverage file to be invalid |
| `autortfm_*` | Runtime API function, implemented in the runtime |
| `autortfm_debug_dump_ir` | Debug utility that dumps the containing function's IR at each pipeline stage |

---

## Compiler-Runtime ABI Versioning

The AutoRTFM compiler and runtime share an ABI version (`Major.Minor.Patch`)
defined in [`Constants.h`](../../../Runtime/AutoRTFM/Public/AutoRTFM/Constants.h).
At startup, the generated constructor `__RTFM.$ctor` calls `__RTFM.$abi`,
which passes the compiler's version record and its size to
`autortfm_check_abi()`. The runtime aborts if the record size or any version
component differs. The version components classify changes; even a patch
mismatch fails the startup check.

### Semantic Versioning Rules

- Bump `Major` for a breaking change when `Major` is at least `1`, and reset
  `Minor` and `Patch` to `0`.
- Bump `Minor` for a breaking change while `Major` is `0`, or for a
  backward-compatible addition when `Major` is at least `1`. Reset `Patch`
  to `0`.
- Bump `Patch` for a non-breaking fix that still requires a matching compiler
  and runtime.

### When to Bump the ABI Version

Bump the version in `Constants.h` and rebuild and deploy EpicClang in the
same changelist whenever generated code and the runtime must agree on a
change.

- Bump the version when you add, remove, or rename an entry point the compiler
  calls, or change its calling convention, parameters, or return type.
- Bump the version when you change the layout or field meaning of a shared
  record, such as an open-to-closed mapping or a coverage record.
- Bump the version when you change the magic prefix encoding, the meaning of
  a lookup sentinel, or another runtime invariant that generated code or an
  optimization relies on.

Leave the version unchanged for internal refactors and diagnostic changes
that do not affect the compiler-runtime contract.

---

## Platform Differences

| Concern | Windows | Linux / Other |
|---------|---------|---------------|
| Static local init guards | `_Init_thread_header` / `_Init_thread_footer` | `__cxa_guard_acquire` / `__cxa_guard_release` |
| Exception handling in emitted cleanups | WinEH `cleanuppad` / `cleanupret`, with `"funclet"` bundles | Itanium `landingpad` / `resume` |
| Missing function fallback | `/alternatename` linker directive | `ExternalWeakLinkage` with a null check |
| Magic prefix data | Absolute pointer to the closed function | PC-relative offset |
| Open-to-closed registration in `__RTFM.$ctor` | Skipped, see the COMDAT row | `autortfm_register_open_to_closed_functions` with a fallback table |
| COMDAT groups | Used for `linkonce_odr` lookup wrappers. `IMAGE_COMDAT_SELECT_ANY` is patched in `lld/COFF/InputFiles.cpp` to prefer the section whose magic prefix is non-zero, so an instrumented translation unit's open function wins over an uninstrumented copy of the same instantiation | Used on ELF |
| Section placement | N/A | A closed function shares its open function's `.text` section, which the prefix data relocations require |

---

## Command-Line Options

These are LLVM `cl::opt` flags, so a compiler driver invocation spells them
`-mllvm -autortfm-...` (or `-Xclang -mllvm -Xclang -autortfm-...` under
`clang-cl`). All default to off, except `-autortfm-hoist-context`.

| Option | Description |
|--------|-------------|
| `-autortfm-verify` | Runs LLVM module verification after each pass phase |
| `-autortfm-no-magic-prefix` | Stores a zero prefix word instead of the open-to-closed prefix data, for shared objects. The prefix then carries no structural tie to the closed variant, so functions with a closed mapping receive the unique-asm ICF defeat |
| `-autortfm-closed-static-linkage` | Binds closed call sites straight to the `__RTFM.` symbol, failing the link when no translation unit defines it. Implies the error behavior of `-autortfm-error-on-unsupported` |
| `-autortfm-error-on-unsupported` | Reports an unsupported instruction as a compile error, instead of emitting an `autortfm_llvm_fail` call that traps if the instruction is ever reached transactionally |
| `-autortfm-enable-redirection-instrumentation` | Enables load and store redirection for non-zero address space pointers |
| `-autortfm-no-validate-disabled-calls` | Suppresses the disabled-call validator |
| `-autortfm-no-validate-override-modes` | Suppresses the virtual-override mode validator |
| `-autortfm-no-validate-caller-must-be-enabled` | Suppresses the caller-must-be-enabled validator |
| `-autortfm-force-sanitizer-enabled` | Test-only. Forces the sanitizer paths on, and is ignored when the pass already runs with the sanitizer enabled |
| `-autortfm-coverage` | Records which AutoRTFM-enabled functions execute in closed context, one byte per function, and implies `-autortfm-early-instrumentation`. See [Closed-Function Coverage](#closed-function-coverage). UnrealBuildTool spells it `bAutoRTFMCoverage` |
| `-autortfm-early-instrumentation` | Clones and instruments the closed variants before optimization rather than after it. See [Early Instrumentation Mode](#early-instrumentation-mode). UnrealBuildTool spells it `bAutoRTFMEarlyInstrumentation` |
| `-autortfm-hoist-context=none\|function\|block\|run` | Rewrites a closed clone's write barriers to the context-taking `_ctx` variants, sharing one `autortfm_get_context()` fetch per function (the default, placed at the barriers' common dominator and moved out of loops), per basic block, or per run of barriers that no other call separates. `none` keeps every barrier fetching the context itself. A coroutine that is not split yet keeps the context-free barriers, since it may resume on another thread or in a later transaction |
| `-autortfm-hoist-context-threshold=N` | The fewest barriers worth one context fetch, default 2. A barrier in a loop counts as N |

---

## Testing and Debugging

The tests are FileCheck-based lit tests under
`Engine/Source/Programs/EpicClang/Lit/AutoRTFM/`, grouped into a subdirectory
per feature area. `build.bat test` runs the whole suite four times, with and
without `-autortfm-verify`, each in the default instrumentation mode and in the
[early instrumentation mode](#early-instrumentation-mode), for the native
Windows x64 host only. See
[Building the Compiler](EpicClang.md#building-the-compiler).

To run one test, pass its path after the action, as in `build.bat test
AutoRTFM/Linkage/ICFFoldSafety.cpp`. Omitting `--version` runs every supported
version; use `--version <N>` to restrict it to one. Each argument is a file glob
relative to the `Lit` directory, and naming a directory runs every test in it.
Always run tests this way. The build script gives lit the sysroots, the system include
paths and the virtual drive it needs, and that command line is easy to get
wrong by hand. See [Running Specific Tests](EpicClang.md#running-specific-tests).

`Lit/lit.cfg` provides the `%windows_options`, `%linux_x64_options` and
`%linux_aarch64_options` substitutions that a test's `RUN` line uses. Each
already includes `-autortfm-mappings` for the runtime's own `.aem` files and
the include path for `Engine/Source/Runtime/AutoRTFM/Public`, so a new test
normally only needs to pick a substitution and add its own flags. A test whose
output differs between the two instrumentation modes can add
`%instrumentation_mode`, which is `EARLY` or `FULL`, to its FileCheck prefixes.

[StyleGuide.md](StyleGuide.md) covers how a test file is laid out and what its
comments should say.

When a test needs to see what the IR looks like partway through, call
`autortfm_debug_dump_ir()` anywhere in a function. `DebugDumpTaggedFunctions`
dumps every function containing such a call at each pipeline stage, labelled
with the stage name, and the calls are stripped at the end of the
InstrumentationPass, or of its late phase in the early instrumentation mode. `-mllvm -autortfm-verify` runs the LLVM verifier after
each phase, which localizes malformed IR to the phase that produced it, and it
prints the whole module on failure.
