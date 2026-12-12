# Testing VerseTestIncremental

The tests are the `.versetest` files of the mainline runner, in `Engine/Source/Programs/VerseTestScriptCmd/Tests`. The host runs them in five ways:

| Command | What runs | What it checks |
| --- | --- | --- |
| `test <path>` | The Legacy runner, through semantic analysis and IR generation | The Legacy copy still behaves as mainline does |
| `test -parse <path>` | The Legacy runner, ended before semantic analysis | The parser asserts alone |
| `testcompare <path>` | `test -parse`, then the same files through the queries | The queries agree with Legacy on every parser assert |
| `testcompare -sema <path>` | `test`, then the same files through the queries | The same, and how many `assert_semantic_error` asserts pass through the queries |
| `testcompare -idents <path>` | As `-sema`, and the identifier dump of each assert body on both sides | The same, and that every identifier the lookup resolves means what it means to Legacy |

The parser asserts are `assert_valid_syntax`, `assert_syntax_error` and `assert_roundtrip`. Nothing is executed by any of the three: the host has no VM.

## Build

From the workspace root:

```
Engine\Build\BatchFiles\Build.bat VerseTestIncremental Win64 Development -WaitMutex
```

Before a change is submitted, also build without unity files and with each header compiled alone, as the presubmit does:

```
Engine\Build\BatchFiles\Build.bat VerseTestIncremental Win64 Development -WaitMutex -DisableUnity -IncludeHeaders
```

## Run

The first argument is the project to open and `-run` takes the commands, separated by `;`. The tests compile against the packages of the `VerseTestScript` test project, so that is the project to open. Run from the workspace root:

```
Engine\Binaries\Win64\VerseTestIncremental.exe VerseTestScript -run="test Engine/Source/Programs/VerseTestScriptCmd/Tests"
Engine\Binaries\Win64\VerseTestIncremental.exe VerseTestScript -run="test -parse Engine/Source/Programs/VerseTestScriptCmd/Tests"
Engine\Binaries\Win64\VerseTestIncremental.exe VerseTestScript -run="testcompare Engine/Source/Programs/VerseTestScriptCmd/Tests"
Engine\Binaries\Win64\VerseTestIncremental.exe VerseTestScript -run="testcompare -sema Engine/Source/Programs/VerseTestScriptCmd/Tests"
Engine\Binaries\Win64\VerseTestIncremental.exe VerseTestScript -run="testcompare -idents Engine/Source/Programs/VerseTestScriptCmd/Tests"
```

- `<path>` is one `.versetest` file or a directory, searched recursively. A relative path is looked for under `TestProjects`, the workspace root and the launch directory.
- Without `-run` the host is interactive: `open VerseTestScript`, then the same commands. `help` lists them.
- The exit code is 0 if everything passed and 1 if not. Read the exit code of the host itself: a pipe hides it. A failed `check` prints `Assertion failed:` with its message and a callstack on stdout, and the exit code is 3.

## What a passing run looks like

On the 949 files, as of 2026-12-10:

- `test`: 0 errors, about 90 seconds. Asserts executed: 2110 `assert_valid`, 453 `assert_valid_syntax`, 337 `assert_syntax_error`, 4196 `assert_semantic_error`, 0 `assert_ir_error`, 383 `assert_roundtrip`. Every `assert_ir_error` is inside `bp_vm_only{}` or `verse_vm_todo{}`.
- `test -parse`: 0 errors. 453, 337 and 383 of the parser asserts; the other asserts are counted as not run.
- `testcompare`: about 36 seconds. It ends with

  ```
  Queries: 1173 asserts from 949 files, 0 failed.
  0 differences between Legacy and the queries.
  ```

`testcompare -results=<file> <path>` also writes what every assert did to `<file>`, as tab-separated lines:

- `F`, then the script's path. One per script, before its asserts.
- `A`, then the macro, row, column, the Legacy result, the query result, and whether the two agree. A result is `1` passed, `0` failed or `-` not run on that side.
- `I`, with `-idents`: the row, column and text of an identifier of an assert body, Legacy's resolution, the queries' resolution, and the outcome (`same`, `different`, `not handled`, `legacy only`, `queries only`).

`testcompare` fails if an assert fails on the query side or if the two sides differ. A difference is listed with the file, position and macro, then each side's result: passed or failed, the glitches with code, range and message, and the text a roundtrip printed. Scripts whose own glitches differ are listed too.

## The semantic asserts through the queries

`testcompare -sema <path>` runs the Legacy runner as `test` does, so through semantic analysis, and the queries run each `assert_semantic_error` as well as the parser asserts.

- The body of an assert is analyzed as the Legacy runner analyzes it: as the one snippet of a package of its own, beside the built-in package of the open project, or beside all of its packages for `<depends_on_library>`.
- An assert passes if the queries report the codes it expects, in any order. It is counted as passing only if the glitches are also those Legacy has: code, range and message, in any order.
- Not run by the queries, and so not passing: an assert whose body has a `vpackage`, `vmodule`, `snippet` or `script` macro, and one inside `toggle_compile_features`.
- The parser asserts are compared as without `-sema`. The scripts' own glitches are not: Legacy's are then those of the whole build.

It prints a line for each script that has semantic asserts, then the total. For a single script it also lists each assert that does not pass, with the glitches of both sides. On the 949 files, as of 2026-12-10, in about 100 seconds:

```
Queries: 1173 asserts from 949 files, 0 failed.
0 differences between Legacy and the queries.
assert_semantic_error: 22 of 4196 pass through the queries with the glitches Legacy has, 872 not run by the queries.
```

The exit code is 1 until every semantic assert passes. The parser comparison is right if the first two lines are as above.

## The identifiers of the assert bodies

`testcompare -idents <path>` runs as `-sema` does. Both sides also list each identifier in a signature, value domain, type alias, super type list, `using` operand or specifier, and in the value domains, signatures and specifiers of the members of a class, struct or interface, of the body of every `assert_semantic_error` and `assert_valid`, with the definition it means (`SemanticAnalysis.md`, "Identifier dump").

- The queries build the body of an `assert_valid` for this, and still do not count the assert as run. One with an argument clause is not built, nor is a body `-sema` does not run.
- A line is `same`, `different`, `not handled` (no query resolves the name through the lookup yet; the reason is counted), `legacy only` or `queries only`. The queries' `error (<d>)`, a definition the caller rejects, is the same as Legacy's `error`, and as Legacy's `<d>` if the body has an error for Legacy. Where the queries print `definition` as the kind of a definition (a `union`, 120 lines), the kind is not compared. For a single script every line is listed, otherwise those that are not `same` or `not handled`.
- The last line is the total. As of 2026-12-11, on the 949 files, in about 2 minutes:

  ```
  idents: 13002 same, 0 different, 2372 not handled (access 5, attribute of class 941, attribute of definition 42, attribute of enumeration 44, attribute of function 383, attribute of module 21, attribute of type alias 1, attribute of var 63, definition form 363, dotted name 3, expression 237, function scope 6, more than one 11, nothing found 23, signature 171, super type 26, super type scope 31, using operand 1), 0 legacy only, 0 queries only, 1557 bodies not built
  ```

- The run fails if a line is `different`, `legacy only` or `queries only`. All three are 0; the last two would be bugs of the dump.

`Scripts/TestMatrix.py` runs `testcompare -sema -results=<file>` and makes the test matrix page for Leela from the results. With `LEELA_API_TOKEN` set it posts the page; without it, it writes the page and its images to `--out`.

## Semantic analysis through the queries

`TestProjects/SemaCorpus` has every form of code the queries analyze today. `semacompare` lists each fact the queries find of its data definitions and functions, of the members and super types of its classes and enumerations and the access level of each member, of the built-in definitions of a module and of the parts of each module, and the access level of a module and of a definition of every kind in one, next to what the Legacy compiler finds:

```
Engine\Binaries\Win64\VerseTestIncremental.exe SemaCorpus -run="legacybuild;semacompare Main"
```

A passing run, as of 2026-12-11: exit code 0, `SUCCEEDED: 0 errors` from `legacybuild`, no fact line that is `legacy only`, `queries only` or `not handled`, and the last two lines

```
4703 of 4703 Legacy facts are the same, 0 are only from the queries
idents: 1405 same, 0 different, 15 not handled (attribute of class 13, attribute of enumeration 1, attribute of function 1), 0 legacy only, 0 queries only
```

The second is of the identifier dump: what each identifier resolves to, on both sides. Its `different`, `legacy only` and `queries only` are 0.

The project also has the package `Digest`, which is compiled from its digest and which `Main` names definitions of. `semacompare Digest` ends with `58 of 58 Legacy facts are the same, 0 are only from the queries` and an `idents:` line with 0 different. The package `Unseen`, which no package depends on, has definitions of names `Main` and `Digest` define: `Main` means the ones of the packages it sees.

`semacompare` does not fail the host on a difference, so read those lines. `DoSemaWork.md` has how the corpus grows and what to run before a change to semantic analysis is submitted.

## What is not tested

- Through the queries, only the parser asserts and `assert_semantic_error`. `assert_valid` is not run: the queries report nothing for code they do not analyze yet, so it would pass for no reason. With `-idents` its body is built and its identifiers compared.
- Asserts inside `toggle_compile_features` are not run on the query side, nor is the locus validation Legacy applies to each parsed snippet, nor its errors for a malformed test macro.
- BPVM. The host targets the Verse VM only: its target sets `bUseVerseBPVM = false`, which is what the Legacy copy compiles for, and the queries filter for the Verse VM. Code under `bp_vm_only{}` and `verse_vm_todo{}` is filtered out on both sides.
- `test` does not run the asserts under `toggle_compile_features` with `ExportMetadata`.

## After a sync

The Legacy copies go stale when mainline changes. `LegacyMaintenance.md` has the steps that bring them level, and the counts to compare with the mainline runner's.
