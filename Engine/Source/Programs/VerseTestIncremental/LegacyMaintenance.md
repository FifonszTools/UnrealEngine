# Keeping the Legacy copies level with mainline

This host has two copies of mainline code that mainline keeps changing:

| Copy | Mainline source | How it differs |
|---|---|---|
| `Private/Compiler/Legacy/` | `Engine/Source/Runtime/VerseCompiler/{Private,Public}/uLang/`, and `VerseProgramHostServices` for `HostServices/` | Namespace `VerseLegacy`, includes of `Compiler/Legacy/...`, no export macros. A `.cpp` is named `Legacy<Name>.cpp`; headers keep their names. |
| `Private/TestScript/LegacyVerseTestScriptCmd.cpp` | `Engine/Plugins/Tests/VerseTestScript/Source/VerseTestScriptCore/Private/VerseTestScriptCore.cpp` | The same, plus everything that needs code generation, the Verse runtime or the engine is inside `#if VERSE_TEST_SCRIPT_RUNTIME`, which is 0. |

State on 2026-12-17: both copies are level with mainline at CL 61772030. The runner copy is written from `VerseTestScriptCore.cpp`, where mainline moved the runner (CL 61341466); `VerseTestScriptCmd/Private` has the program's `main` alone. `test` passes 976 files with 0 errors.

A third kind of copy is not handled by either script: the code that has been converted to `VerseInc`, in `Private/Compiler/Ast/` (`AstName`, `Attributable`, `Desugarer`, `Expression`, `UnknownType`, from the mainline files of those names). After a sync, read what mainline changed in those files and carry it over by hand:

```
p4 diff2 -du <mainline file>@<old changelist> <mainline file>@<new changelist>
```

The queries follow Legacy code they do not call, mostly `SemanticAnalyzer.cpp`. Read each change to it too (`p4 filelog` and `p4 diff2` of consecutive revisions), and where a query says it is "as" the changed code, make the same change in the query. `semacompare` on SemaCorpus and `testcompare -sema` and `-idents` on the tests show a change the queries have not followed, as a line that is no longer `same`.

Both go stale on a sync. The signs:

- The host does not compile, because mainline changed or deleted something in uLangCore that the compiler copy uses.
- `test` reports errors in `.versetest` files that are newer than the compiler copy.

- `test` reports unknown identifiers in most files: the Verse natives the tests use have moved. They are a package of `TestProjects/VerseTestScript/VerseTestScript.vproject`, which names their directory.
- `test` reports that a language feature is unknown: mainline put it behind a console variable that the mainline runner turns on. `RunTestScripts` in `LegacyTestScriptHost.inl` turns on map removal, unions and reactive programming, and `main` turns the same three on, so every command compiles with one configuration, the test runner's. The queries read `verse.EnableUnions` from `BuildSettingsQuery`; they read neither of the others and analyze as with both on.

The two scripts in `Scripts/` bring the copies back level. Both work against the revisions the workspace has, not head, and need `p4` and Python 3 on the path. Run them from anywhere in the workspace.

## The steps after a sync

1. See what is behind:

   ```
   python Scripts/LegacySync.py report
   ```

2. Integrate the compiler copy into a pending changelist:

   ```
   python Scripts/LegacySync.py integrate -c <changelist>
   ```

3. Bring the runner copy up, if `VerseTestScriptCore.cpp` changed (see "The runner copy" below).
4. Build the host: `Engine\Build\BatchFiles\Build.bat VerseTestIncremental Win64 Development -WaitMutex`.
5. Run the tests. All files should pass:

   ```
   Engine\Binaries\Win64\VerseTestIncremental.exe VerseTestScript -run="test Engine/Source/Programs/VerseTestScriptCmd/Tests"
   ```

6. Compare the counts it prints with the mainline runner's on the same folder. The host targets the Verse VM, so that is the Verse VM runner (`VerseTestScriptCmdVM.exe <absolute path to Tests> --verbose`). `assert_valid_syntax`, `assert_syntax_error`, `assert_ir_error` and `assert_roundtrip` should be equal. `assert_valid` and `assert_semantic_error` are lower by the asserts under `toggle_compile_features` with `ExportMetadata`, which the host does not run (4 and 6 on 2026-12-03, measured against the BPVM runner when the host was built for BPVM; not yet measured against the Verse VM runner).

## The compiler copy: `LegacySync.py`

### `report`

Prints each Legacy file that is behind, the mainline revision it is at, and the changes submitted since.

It finds the revision a file is at in one of two ways, and says which:

- **integration record**: Perforce knows, from an earlier `integrate`.
- **closest text**: the file was added without history, so the script compares it with the last 12 mainline revisions, ignoring includes, comments, namespaces and export macros, and takes the closest. "0 lines differ" is an exact match. A larger number means the copy has edits of its own; check that the revision is plausible before integrating.

### `integrate [-c changelist]`

For each file that is behind:

1. `p4 integ <mainline file>#<first new revision>,#have <Legacy file>`. Given a revision range, Perforce uses the revision before the range as the base, so the merge is three-way and the copy's own edits survive. This is what makes it work for files that were added without history.
2. `p4 resolve -am`. Most files merge with no conflict.
3. Where there is a conflict, it is a place where mainline changed lines the copy had edited: an include block, a declaration that had an export macro, a `Verse::Vst` name. The script takes mainline's lines, applies the copy's edits to them (drops the export macro, points the include at `Compiler/Legacy/`, qualifies `Verse::`), and prints the old and new lines. Read them.
4. At the end it lists any line in the copy that still has an export macro or includes a copied file through `uLang/`, which a merge can bring in unchanged. Fix those by hand.

What the script does not do:

- **New mainline files.** A file added to VerseCompiler has no Legacy copy, so nothing reports it. It shows up as a missing include when building. Copy it in the same way as the others: `p4 integ` it to `Legacy<Name>.cpp` (or the same name for a header), then change the namespace and includes.
- **Deleted mainline files.** The Legacy file stays and is reported as having no mainline file.
- **Code that has moved to `VerseInc`.** Once part of a Legacy file has been converted, mainline changes to that part have to be carried over by hand.

`fix-conflicts` runs step 3 alone, on Legacy files that have the conflict blocks `p4 resolve -af` writes. A file opened as `integrate` is read-only until `p4 edit`.

## The runner copy: `GenerateLegacyTestScript.py`

`LegacyVerseTestScriptCmd.cpp` is written by the script. Do not edit it. What is hand-written is in two files next to it:

- `LegacyTestScriptStandIns.inl`: stand-ins for the engine names the remaining code uses, among them `UE::VerseTestScript::FOptions`, what the program that hosts the mainline runner passes to it, and what the host adds to the runner: `GParseOnly`, `RecordAssert`, `RecordExpectedUse`, and the globals of the identifier dump of an assert's body, `GBodyIdentifierPlaces`, `GBodyIdentifiers`, `bGHasBodyIdentifiers` and `bGBodyHasErrors`.
- `LegacyTestScriptHost.inl`: `RunTestScripts`, which the host's `test` and `testcompare` commands call and which points the runner's `GOptions` at a default `FOptions`, and the two injections of `testcompare -idents`: `CListBodyIdentifierPlaces` (an `IPreSemAnalysisInjection`, before the body is desugared) and `CListBodyIdentifiers` (an `IIntraSemAnalysisInjection`, after the last pass). They fill the globals, which the first clears at the start of each body, and `RecordAssert` moves the lines to the assert's record.

The injections depend on two things in mainline's runner that the script does not check:

- `AnalyzeAssertValidOrInvalid` names the package of a body `"%sPackage"` with `Valid` or `Invalid`. The injections find it as `ValidPackage` or `InvalidPackage`.
- `RecordAssert` is called directly after the body's build, with no other build between (`ProcessValidBuildError` and `ProcessAssertBuildError`, after `AnalyzeAssertValidOrInvalid`).

If mainline renames the packages or moves the build, Legacy lists no body, and `testcompare -idents` prints the lines of every body as `queries only`.

The script also puts five host lines into the runner (the step "What the host adds"): one that skips the asserts needing more than the parser when `GParseOnly` is set, three `RecordAssert` calls where an assert's outcome is known, and a `RecordExpectedUse` call in `ProcessAssertValid`, where the runner checks each kind of use the build of an `assert_valid` tracked. It adds the kind to the assert's record and, where the runner reports that the arguments expect otherwise, the error, with which the record fails.

To bring it up to the mainline revision the workspace has:

```
p4 integ <path>/Plugins/Tests/VerseTestScript/Source/VerseTestScriptCore/Private/VerseTestScriptCore.cpp#<first new revision>,#have <path>/VerseTestIncremental/Private/TestScript/LegacyVerseTestScriptCmd.cpp
p4 resolve -ay
p4 edit <path>/VerseTestIncremental/Private/TestScript/LegacyVerseTestScriptCmd.cpp
python Scripts/GenerateLegacyTestScript.py
```

The integrate and `resolve -ay` only record which mainline revision the copy is from; the script then writes the whole file from the mainline one.

The script puts the include of `LegacyTestScriptStandIns.inl` before the `namespace VerseLegacy` it wraps the mainline code in, as the stand-ins have includes and names of other namespaces.

Each step of the script finds its place by the text of a mainline line. A step that looks for an include finds the first line with that text, so where mainline has the same include twice (`Assets.h`, once on a line of its own and once with a comment after it), each step names the one it means. When mainline changes such a line, the script stops and prints the line it could not find; update that step. When mainline adds code that needs the engine, the build fails in the new code: add a `switch_off` step for it, or a stand-in if the code is wanted.

To turn a part back on once the host can run it, remove its `switch_off` step from the script and regenerate.
