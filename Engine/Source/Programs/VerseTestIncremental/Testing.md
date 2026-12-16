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

On the 963 files, as of 2026-12-13:

- `test`: 0 errors, about 100 seconds. Asserts executed: 2159 `assert_valid`, 453 `assert_valid_syntax`, 337 `assert_syntax_error`, 4339 `assert_semantic_error`, 0 `assert_ir_error`, 383 `assert_roundtrip`. Every `assert_ir_error` is inside `bp_vm_only{}` or `verse_vm_todo{}`.
- `test -parse`: 0 errors. 453, 337 and 383 of the parser asserts; the other asserts are counted as not run.
- `testcompare`: about 36 seconds. It ends with these lines, the second and third the counters of the file system and of the queries:

  ```
  Queries: 1173 asserts from 963 files, 0 failed.
    File system: ..
    Queries: ..
  0 differences between Legacy and the queries.
  0 asserts where the queries report a glitch Legacy does not.
  0 asserts where every glitch only the queries report is 3557, Legacy reports a 3557, and the queries report each 3557 Legacy does.
  ```

`testcompare -results=<file> <path>` also writes what every assert did to `<file>`, as tab-separated lines:

- `F`, then the script's path. One per script, before its asserts.
- `A`, then the macro, row, column, the Legacy result, the query result, and whether the two agree. A result is `1` passed, `0` failed or `-` not run on that side.
- `I`, with `-idents`: the row, column and text of an identifier of an assert body, Legacy's resolution, the queries' resolution, and the outcome (`same`, `different`, `not handled`, `legacy only`, `queries only`).
- `E`, with `-idents`: the same fields for a place of an expression, whose text is `(<Vst element> <end row>:<end column>)` and whose Legacy resolution is the analyzed nodes at the place, with the steps between them.

`testcompare` fails if an assert fails on the query side or if the two sides differ. A difference is listed with the file, position and macro, then each side's result: passed or failed, the glitches with code, range and message, and the text a roundtrip printed. Scripts whose own glitches differ are listed too.

## The semantic asserts through the queries

`testcompare -sema <path>` runs the Legacy runner as `test` does, so through semantic analysis, and the queries run each `assert_semantic_error` and each `assert_valid` with no arguments as well as the parser asserts.

- The body of an assert is analyzed as the Legacy runner analyzes it: in a project of its own, as a snippet of a package of its own, beside the built-in package of the open project, or beside all of its packages for `<depends_on_library>`.
- The package macros at the top of a body make what the Legacy runner makes of them (`ProcessTopLevelModules` in `Private/TestScript/LegacyVerseTestScriptCmd.cpp`, `TestAssertBodyQuery` in `Private/TestScript/TestScriptQueries.cpp`). A `vpackage` is another package of the project, with what the macro states: its name and Verse path, `?Role`, `?Scope`, `?Dependencies`, `?VerseVersion`, `?UploadedAtFNVersion` and the others. A `vmodule` is a module, a `snippet` a snippet and a `script` a script snippet, of the package or module they are written in, or of the body's own package. What the runner reports of a macro of the wrong form, the queries report with the same code, message and range. So also what Legacy reports of packages that depend on each other, with different roles (3676) or with one that allows native definitions (3677): at the `vpackage` macro of the first package of the compilation unit (`MakeCompilationUnits` in `Private/Compiler/DesugarQueries.cpp`).
- A snippet with no name is `Snippet<N>` and a script `Script<N>`, the Nth of its body. The Legacy runner counts those of the whole run, which a query of one body cannot know, so for `testcompare` the host names the runner's snippets the same way before a body is analyzed (`CNameBodySnippets` in `Private/TestScript/LegacyTestScriptHost.inl`). A snippet whose macro states its name keeps it, one named `Snippet1` too. `test` runs the runner as it is.
- An `assert_semantic_error` passes if the queries report the codes it expects, in any order. It is counted as passing only if the glitches are also those Legacy has: code, range and message, in any order.
- An `assert_valid` passes if the queries report nothing. The queries report nothing for code they do not analyze yet, so until they analyze all a body has, one that passes shows only that they have no glitch for that valid code.
- An assert of any kind where the queries report a glitch Legacy does not is counted on a line of its own, and for a single script listed with those glitches. The run fails when the count is not 0. Not counted there, but on the line after it, and no failure: an assert where every glitch only the queries report is 3557, Legacy reports a 3557, and the queries report each 3557 Legacy does (`AreExpectedQueriesOnlyGlitches` in the host). The queries report 3557 of each class that inherits from itself, the legacy compiler of the one class of a ring it validates first. Such an assert does not pass.
- Where Legacy reports the 3552 of a type variable in the type of a `var` member more than once, with the same range and text, the lines are taken as one on both sides (`GetGlitchesWithoutRepeatedVarUse` in the host). The legacy compiler reports it once for each object it has of the member's class, the queries once ("The uses of a function's type variables in its type" in `SemanticAnalysis.md`). An assert that passes by that is counted as passing and on a line of its own, for a single script it is listed, and the results file has it as passed by the queries.
- Not run by the queries, and so not passing: an `assert_valid` with an argument clause, of which `CurrentFNVersion` changes what is available (`ProcessAssertValid`; 47 in the suite), an assert inside `toggle_compile_features`, whose features are settings of the Legacy build (`STestFeatures`) that the queries have no input for, and an assert whose body has an assert that is evaluated inside a `snippet`, which the runner makes a function of (`ProcessEvaluationAssertMacro`). The suite has none of the second kind.
- The parser asserts are compared as without `-sema`. The scripts' own glitches are not: Legacy's are then those of the whole build.

It prints a line for each script that has an `assert_semantic_error`, one for a script whose `assert_valid` do not all pass and one for a script with a glitch only the queries report, then the totals. For a single script it also lists each assert that does not pass, with the glitches of both sides. On the 963 files, as of 2026-12-13, in about 4 minutes:

```
Queries: 1173 asserts from 963 files, 0 failed.
  File system: 1066 file reads (6963072 bytes), 5 directory scans, 0 existence checks
  Queries: 2010322 run, 0 reused after checking what they opened, 2560066 requests reused a finished result, 12926 reused one in progress
0 differences between Legacy and the queries.
0 asserts where the queries report a glitch Legacy does not.
7 asserts where every glitch only the queries report is 3557, Legacy reports a 3557, and the queries report each 3557 Legacy does.
0 asserts that pass where Legacy reports the 3552 of a type variable in a `var` member more than once, with the same range and text, taken as one line.
assert_semantic_error: 2459 of 4339 pass through the queries with the glitches Legacy has, 0 not run by the queries.
assert_valid: 2062 of 2109 pass through the queries with the glitches Legacy has, 47 not run by the queries.
```

The exit code is 1 until every `assert_semantic_error` and `assert_valid` passes. The parser comparison is right if the first line and the `0 differences` line are as above, and the line after them has to be 0: a glitch only the queries report is a fault of a query.

## The identifiers of the assert bodies

`testcompare -idents <path>` runs as `-sema` does. Both sides also list each identifier in a signature, value domain, type alias, super type list, `using` operand or specifier, and in the value domains, signatures and specifiers of the members of a class, struct or interface, of the body of every `assert_semantic_error` and `assert_valid`, with the definition it means (`SemanticAnalysis.md`, "Identifier dump"). Both sides also list each place of the expression that is the value of a data definition, the body of a function or an attribute that is a macro call or a call, and the identifiers under it (`SemanticAnalysis.md`, "Expression places in the dump" and "Attribute arguments: the archetype of a class of the source").

- A body `-sema` does not run is not built: that of an `assert_valid` with an argument clause (47 in the suite).
- The lines are of every snippet of every package of the body that the compiler analyzes. Legacy's side lists each package by the Vst it is made of, as two packages of a body can have one name.
- A line is `same`, `different`, `not handled` (no query resolves the name through the lookup yet; the reason is counted), `legacy only` or `queries only`. The queries' `error (<d>)`, a definition the caller rejects, is the same as Legacy's `error`, and as Legacy's `<d>` if the body has an error for Legacy. Where the queries print `definition` as the kind of a definition (a `union`, 139 lines, and the key and the value of `Key -> Value : Domain` in a `for`, 7), the kind is not compared. For a single script every line is listed, otherwise those that are not `same` or `not handled`.
- A line is `expected` where the queries make an error of a use that found, beside another definition of its name, a local written after it, and Legacy, which has not made the local where it analyzes the use, means the other definition ("The lookup of a local over lists collected up front, and the ambiguity rules of locals" in `SemanticAnalysis.md`). The code is invalid on both sides. The `idents:` line ends with their count and the reason, `use before a local`, before the bodies not built.
- The last line is the total. As of 2026-12-13, on the 963 files, in about 4 and a half minutes:

  ```
  idents: 26561 same, 0 different, 13155 not handled (attribute arguments 1135, attribute of class 149, attribute of definition 106, attribute of enumeration 1, attribute of function 51, attribute of module 45, body 7852, compat constraint 1043, data use 8, definition form 437, dotted name 9, expression 433, function scope 1, invalid expression 418, more than one 31, nothing found 38, signature 604, super type 28, super type scope 40, used in its own body 15, using operand 3, using scope 8, value 700), 0 legacy only, 0 queries only, 0 expected, 47 bodies not built
  ```

- After it is the total of the places of expressions. As of 2026-12-13, on the 963 files, where the `idents:` line is `26561 same, 0 different, 13155 not handled` (700 of them `value`, the identifiers under data values no query analyzes; 7852 `body`, those under the bodies of functions no query analyzes; 1135 `attribute arguments`, those under the attributes with arguments no query analyzes), `47 bodies not built`:

  ```
  exprs: 11879 same, 0 different, 29015 not handled (attribute arguments 3034, body 18073, invalid expression 6508, value 1400), 0 legacy only, 0 queries only, 19 same but for an instantiated type of Legacy
  ```

  The 11879 `same` are the places of the values and the bodies the queries analyze, a number, a character, a string, an identifier, `external{}`, a code block and a tuple under any required type, a value with a name in the argument of a call, a local with a declared type or with the type of its value and a use of it, a call of a built-in function, an operator that is a call of an operator function (`-`, `*`, `/`, a negation, `<`, `<=`, `>`, `>=`), a `var` local, its read and `set` of it and of a `var` member of the function's class, in the default of a member a `final` member of its class and the read of a `var`, in a body a parameter, a call of one function and of the one its argument chooses among several, in a method `Self`, a member of the class and the read of a `var`, and a member of a value of a class, an interface, a struct or an instance of a parametric class, read, set, called or not called, with `(super:)Name`, in a body a `return` and a `defer{..}`, an archetype of a class or a struct with its arguments, `not`, `and`, `or`, `option{..}` and `logic{..}`, `if`, `loop{..}` and `break`, a call of a function with type variables and the body of one, `X?`, `X[..]`, `X(0)` of a tuple, `array{..}` and `map{..}`, and `for`, and of the attributes that are the archetype of a class of the source, where both sides have the same analyzed nodes; the identifiers under them are read from the analyzed tree and are `same` on the `idents:` line. A place is `not handled: value` under a value and `not handled: body` under a body no query analyzes, `not handled: attribute arguments` under an attribute with arguments no query analyzes, and `not handled: invalid expression` under one the queries reported an error of. The value domain of a definition under a value or a body is no place: it is in type position, and has a line per identifier. That no place is `legacy only` or `queries only` shows the rest: the two desugarers map the nodes of every value and body to the same Vst nodes, and every analyzed node of Legacy is at one of them. The last count of the line is of the `same` places with a type Legacy holds as an instantiated type, of which its side of the dump prints the type it stands for ("Members of a value" in `SemanticAnalysis.md`).
- The run fails if a line of either kind is `different`, `legacy only` or `queries only`. All are 0; the last two would be bugs of the dump.

`Scripts/TestMatrix.py` runs `testcompare -sema -results=<file>` and makes the test matrix page for Leela from the results. With `LEELA_API_TOKEN` set it posts the page; without it, it writes the page and its images to `--out`.

## Semantic analysis through the queries

`TestProjects/SemaCorpus` has every form of code the queries analyze today. `semacompare` lists each fact the queries find of its data definitions and functions, of the members and super types of its classes and enumerations, the access level of each member and the type of each data member and signature of each method, whether each has a value or a body, who can write each `var`, of the specifiers of each definition and what they say of a class and an enumeration, of the built-in definitions of a module, of the parts and the definitions of each module, the access level of a module and of a definition of every kind in one, and what the digest reads of a class, a type alias, an import and a scoped level, next to what the Legacy compiler finds, then the relations between the types of adjacent definitions, with their join and meet, what each identifier resolves to, and the text of the package's digest:

```
Engine\Binaries\Win64\VerseTestIncremental.exe SemaCorpus -run="legacybuild;semacompare Main"
```

A passing run, as of 2026-12-14: exit code 0, `SUCCEEDED: 0 errors` from `legacybuild`, no fact line that is `legacy only`, `queries only` or `not handled`, and the last five lines

```
57989 of 57989 Legacy facts are the same, 0 are only from the queries
relations: 30965 same, 0 different, 329 not handled (instances of one parametric class 69, return type that is a flow type 260), 0 legacy only, 0 queries only, 59 expected (flags of an instance's argument 59), 465 same but for a flow type of Legacy
idents: 19789 same, 0 different, 12 not handled (body 12), 0 legacy only, 0 queries only, 0 expected
exprs: 17186 same, 0 different, 24 not handled (body 24), 0 legacy only, 0 queries only, 14 same but for an instantiated type of Legacy
digest: 8772 same, 0 different, 88 not handled (a `using` of a module with a definition that is not handled 1, the variance members of a parametric class 87), 0 legacy only, 0 queries only
```

The second is of the relations between the types of adjacent definitions, with whether the two are distinct and their join and meet, which are tallied apart from the facts: each `not handled` is a relation, a join or a meet the queries do not answer yet, by what it waits for, and its `different`, `legacy only` and `queries only` are 0. Its `expected` are the lines where the queries have another answer than the legacy compiler by a rule the two do not share, by reason: the legacy compiler relates the `castable` and `concrete` flags of the arguments of two instances of a parametric class, and the queries do not. A line is `expected` only where the two types have such a pair and the legacy compiler says no where the queries say yes, or their join or meet differs at such an instance alone; any other line with two answers is `different`, and whether two such instances are distinct is not handled where one is a subtype of the other. The last count is of the `same` lines that are so once each flow type of the legacy compiler's text is its child ("The flags of an instance's argument" in `SemanticAnalysis.md`). The third and fourth are of the identifier dump: what each identifier resolves to, and the analyzed nodes at each place of the value of a data definition and of the body of a function, on both sides. Their `different`, `legacy only` and `queries only` are 0. A value or a body is `not handled` until a query analyzes it, and so is an attribute that is a macro call or a call, with the reason `attribute arguments`. The last count of the fourth is of its `same` lines with a type the legacy compiler holds as an instantiated type, its lazy form of a type with arguments substituted: its side prints the type it stands for ("Members of a value" in `SemanticAnalysis.md`). The fifth is of the text of the package's digest: each line of the unfiltered digest the queries make (`PackageDigestQuery`, which `sema` prints) next to the one Legacy's generator makes (which `legacyast` prints), joined by the definition the line is of and not by where it is. Its `different`, `legacy only` and `queries only` are 0, and each `not handled` is a line of a definition the queries do not print yet, by what it waits for: a `# not handled: <reason>` line in the queries' text says so of one definition.

The project also has the package `Digest`, which is compiled from its digest and which `Main` names definitions of. `semacompare Digest` ends with `306 of 306 Legacy facts are the same, 0 are only from the queries`, an `idents:` and an `exprs:` line with 0 different, and `digest: 45 same` with nothing else. The package `Unseen`, which no package depends on, has definitions of names `Main` and `Digest` define: `Main` means the ones of the packages it sees. The package `Attributes`, at a Verse path of Epic's, defines the attribute classes `Main` uses: `semacompare Attributes` ends with `574 of 574 Legacy facts are the same, 0 are only from the queries`, and the four lines after it with 0 different.

`semacompare` fails the host, exit code 1, where the `relations:`, `idents:`, `exprs:` or `digest:` line has a `different`, `legacy only` or `queries only` count above 0. A fact line that is `legacy only`, `queries only` or `not handled` does not fail it, so read the first line. `DoSemaWork.md` has how the corpus grows and what to run before a change to semantic analysis is submitted.

## Tracing the queries

`-trace=VerseQuery` writes a `.utrace` file with an event for each start, resume, suspend, wake and end of a query's execution (`Private/QueryEngine/QueryTrace.h`). Nothing is traced without `-trace`. Each run writes a file of its own, `<project>_<start time>.utrace` in `Engine/Programs/VerseTestIncremental/Saved/Traces`. `-tracefile=<path>` names another file, and the start time is added to that name too. `-trace` takes any channels of Unreal Trace, so `-trace=VerseQuery,cpu,log` gives a file Unreal Insights shows as well.

```
Engine\Binaries\Win64\VerseTestIncremental.exe Incremental.C -run="build" -trace=VerseQuery
```

`VerseQueryTraceView` (`Engine/Source/Programs/VerseQueryTraceView`) lists the files of that directory, the newest first, and opens each in a tab. `-File=<path>` opens a file from elsewhere, and its directory is listed from then on. In a tab, each execution is a bar from its start to its end, on the first row that is free at its first turn, solid while the query runs and faded while it is suspended. A graph above the rows has two lines: the executions the session holds, and those of them that are ready to run or running.

```
Engine\Build\BatchFiles\Build.bat VerseQueryTraceView Win64 Development -WaitMutex
Engine\Binaries\Win64\VerseQueryTraceView.exe
```

## What is not tested

- Through the queries, only the parser asserts, `assert_semantic_error` and `assert_valid` with no arguments. An `assert_valid` is analyzed as far as the queries go, not through IR generation as the runner does, and the queries report nothing for code they do not analyze yet: what it tests today is that they report no glitch for valid code.
- Asserts inside `toggle_compile_features` are not run on the query side, nor is the locus validation Legacy applies to each parsed snippet, nor its errors for a malformed assert macro. Those for a malformed `vpackage`, `vmodule`, `snippet` or `script` macro of a body are reported.
- BPVM. The host targets the Verse VM only: its target sets `bUseVerseBPVM = false`, which is what the Legacy copy compiles for, and the queries filter for the Verse VM. Code under `bp_vm_only{}` and `verse_vm_todo{}` is filtered out on both sides.
- `test` does not run the asserts under `toggle_compile_features` with `ExportMetadata`.

## After a sync

The Legacy copies go stale when mainline changes. `LegacyMaintenance.md` has the steps that bring them level, and the counts to compare with the mainline runner's.
