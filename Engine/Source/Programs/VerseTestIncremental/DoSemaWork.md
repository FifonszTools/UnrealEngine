# Do the next piece of semantic analysis work

For a person, or a fresh conversation working for one. Find what the queries do not analyze yet compared with the Legacy compiler, build the smallest next piece, have a person review its queries, and add what now works to the corpus.

Background: `SemanticAnalysis.md` (design, what is built), `Testing.md` (build and run).

## The two test projects

| Project | What it is for | Submitted |
|---|---|---|
| `TestProjects/Minimal` | Scratch: the one form of code being worked on now. Change `Main/Main.verse` freely. | No. Revert it before submitting. |
| `TestProjects/SemaCorpus` | Every form of code the queries are expected to analyze today with the same result as Legacy. It only grows. | Yes. Each piece adds the form it made work. |

Both have one package, `Main`, so the commands differ only in the project name.

## Rules

- One piece per change: one fact about one form of code. That is usually one new query, sometimes two or three that cannot be shown apart. A piece that needs more is split.
- A person reviews every query a change adds and every one it changes, first as a proposal and then as code. See "Reviewing the queries of a piece".
- Stop after each piece for that review. Where a step has more than one reasonable shape, recommend one and ask.
- Use `sema`, `semacompare`, `legacybuild` and `legacyast`. Do not use `build`: it runs the Legacy analyzer too, but on Vsts from the parse and filter queries, so it is not independent of them.
- Queries and handles only: no stages, no deferred tasks, no in-place Ast mutation.
- Each query version bump gets a `// N - what changed` line above the version's named constant.
- A query reads no global data. A constant or table it needs is given to its registration with `AddData` and read with `Context.GetQueryData<T>()`.
- Leave no throwaway host commands behind.

## Steps

1. **Build and run**, from the workspace root:

   ```
   Engine\Build\BatchFiles\Build.bat VerseTestIncremental Win64 Development -WaitMutex
   Engine\Binaries\Win64\VerseTestIncremental.exe SemaCorpus -run="legacybuild;semacompare Main"
   ```

   Check the host's own exit code, that `legacybuild` says `SUCCEEDED: 0 errors`, and that the last line is the one in "Baseline". If it is not, that is the first thing to fix.

2. **Choose the form of code** and put its smallest spelling in `TestProjects/Minimal/Main/Main.verse`: one definition if that shows it, with nothing the piece does not need.

   - You have Verse code you want to see working: cut it down to the first part the queries do not handle.
   - You do not: get a report of what is not analyzed. `semacompare` on a package of real code lists it as `legacy only` and `not handled` lines:

     ```
     Engine\Binaries\Win64\VerseTestIncremental.exe Minimal -run="legacybuild;semacompare Verse/Verse"
     ```

     Today (2026-12-11, on SemaCorpus) that is 1597 of 1651: 5 functions whose signature is not handled, 4 classes whose super types are not, 21 names of classes whose `has` fact is not handled or not known, and 18 members of classes whose access level is not. It compares the data definitions and functions of a module, at the top level of a snippet or in the body of a `module{..}`, the built-in definitions, the parts of each module, and the access level of a module and of a definition of every kind in one. Of a class, struct, interface and enumeration it also compares the members of its scope, the access level of each and the super types. For every other kind `sema` prints the declaration line and its access level, and nothing else under it, and of the members of a class their kinds and names; what a class has of each name it has or inherits is the fact `has <Name>`; `legacyast <package>` shows what Legacy found. "Peel order" lists what is known to be next.
   - The form has to compile: `legacybuild` on Minimal says 0 errors. Forms that are errors wait for glitches (piece 7).

3. **Compare** on Minimal (section "Comparing `sema` with `legacyast`") and report the table. Say what was run and what was only read.

   ```
   Engine\Binaries\Win64\VerseTestIncremental.exe Minimal -run="legacybuild;legacyast Main;semacompare Main"
   ```

4. **Propose the piece** before writing it, in a few lines. For each query it adds or changes: its arguments, the handles it opens, its output, the Legacy code it replaces, and what it leaves out. Then two edits: one that must change the output, and one that must not. A person reviews this.

5. **Build it** once the proposal is agreed. Add its facts to what `sema` prints, each line with its content hash, and to both sides of `semacompare`.

6. **Check it** on Minimal: the comparison again, then the two edits of step 4 with an `overlay`. The one that must not change the output leaves its hash the same, and the `Queries:` line shows how many ran. The one that must change it does. `queries` after a command lists which queries those were: one line per query, with how many of it ran, were reused after a check, and were requested again.

7. **Have the code reviewed**: every added and changed query, against "Reviewing the queries of a piece".

8. **Before submitting**: the section of that name.

## Reviewing the queries of a piece

For the reviewer. The aim is a graph where an edit reruns little, without paying for queries that isolate nothing.

How the engine decides, in four lines:

- A handle's identity is its query's arguments. The same arguments give the same handle, and every reader shares the one result.
- A query runs again when the content of a handle it opened has changed. Every `Get()` inside a query opens a handle, also through an `SAstNodeRef`, which opens the top-level member the node is in.
- Its readers run again only when the content of its output has changed.
- So a query costs a node in the graph and a check on every edit that reaches it. It earns that by stopping a change from spreading, or by sharing work.

**Ask of each query**: what are its arguments, what does it open, what is in its output? Which edit makes it run again, and which edit changes its output? An author who cannot answer each in a line is not ready for review.

**A query is worth having when one of these holds:**

- Its output changes less often than what it opens. `SnippetDeclarationsQuery` opens the Ast and changes only when a member is added, removed, moved or renamed.
- Many readers ask with the same arguments. `ResolveIdentifierQuery` is keyed by the name, not the identifier's node, so every use of a name in a scope shares one result. A type is one handle however often it is used.
- Its handle is an identity that other outputs hold: `DefinitionQuery`, `ModulePartsQuery`, a definition of `BuiltInTableQuery`.
- It breaks a cycle between two facts.

**Too small: a query that isolates nothing.**

- It has one reader, and its output changes whenever what it opens does. Fold it into the reader.
- One fact cut into steps. The access level was proposed as three queries (attribute, stated level, derived level) and built as one.
- It only passes on a field of another query's output. The reader can open that handle.
- It is keyed by more than the answer depends on, such as a node where the name decides. That gives one query per use where one per name would do.
- Count: a clean `sema Main` on SemaCorpus runs the number of queries in "Baseline", roughly 10 per data definition. A piece that adds many more per definition needs a reason.

**Too large: a query that runs again, or changes, for unrelated edits.**

- It opens a list or table to read one entry. Ask for a query per key in between, as below.
- Its output holds more than its readers need: a position, source order, a whole list, a count. Any of those changing runs every reader again. `TypeExpressionQuery`'s output has no node in it, so it changes only when the type does.
- An argument that moves with unrelated edits: an index into a list, a number given in creation order. The identity changes, so the query and everything keyed by its handle is made anew. Node ids exist so that a key survives edits elsewhere in the file.
- It answers several questions, and a reader of one runs again when another changes.
- It opens something broad on a path every definition takes. `DefinitionAccessLevelQuery` opens a module's parts and their packages' settings for the level of a module alone: the default of a member is that of the scope it is in, and opens neither.

**The lookups are the model.** `ModuleMembersQuery` lists every name of a module and changes with any of them. `ModuleMemberQuery(Module, Name)` opens that list, so it runs again whenever the set changes, but it is cheap and its output is the entry of one name. `ScopeDefinitionsQuery` asks it for the module of a scope and never opens a list, and `ResolveDefinitionQuery`, `ResolveIdentifierQuery` and everything above read the lookup. Adding an unrelated name runs `ModuleMemberQuery` again, its output is the same, and the lookup and all above it are reused after the check. Use this shape wherever a query has to read a set to answer about one member of it: a cheap query per key that runs often, in front of the expensive ones that then do not.

**Evidence to ask for.** Both edits of the proposal, run with an `overlay`, with the hashes and the `Queries:` line written in `SemanticAnalysis.md`:

- The edit that must not change the output: the hash is the same, and the number of queries run is what the author predicted.
- The edit that must change it: it does. Without this one the first proves nothing, as the edit may not have reached the query at all.

**Reads the engine does not see.** A query's output may depend only on its arguments, the handles it opened and its registered data.

- No globals: `AddData` and `GetQueryData`.
- No Vst read through `GetMappedVstNode()`: a Vst node is not part of the Ast's content. Copying the ref into a glitch (`ReportGlitch`) opens nothing and is fine. What a query needs of the source text, the desugarer puts in the Ast node and the serializer saves (`AstSerializer.cpp`), as it does for a number literal. Otherwise an edit of that text leaves the desugared snippet's content the same and nothing after desugaring runs.
- No pointer shared between two outputs. What is passed on is cloned.

**For a changed query**, also:

- The version is bumped, with its history line, when the output or its meaning changes.
- A newly opened handle is a new way to be run again. Repeat the overlay edits `SemanticAnalysis.md` records for that query and compare with what it says.
- A changed output struct changes the hash every reader saw. Name the readers.

**Legacy parity.** The query names the Legacy function it follows. A branch Legacy takes that the query does not gives `NotHandled`, never a guess, and has a TODO naming the Legacy code.

## Before submitting

1. **Add the form to SemaCorpus.** What the piece made work goes into `TestProjects/SemaCorpus/Main`, in the file of its kind or a new one:
   - one definition per form, with a name that says what the form is, under a comment that says what the group covers;
   - only forms where `legacybuild` has 0 errors and every fact is `same`;
   - a line is never removed or weakened to make the comparison pass. A line that stops being `same` is a regression, or an accepted difference recorded in `SemanticAnalysis.md`.

2. **Cover every new fact on the Legacy side.** Each line `sema` now prints under a definition is recorded with `AddSemaFact`, and `FLegacyBuild::ListFacts` (`Private/Compiler/LegacyBuild.cpp`) writes the same text from Legacy's objects. A fact Legacy keeps no record of, such as the candidates of a lookup, is listed under "Left out" of "Comparison with Legacy" in `SemanticAnalysis.md`.

3. **Run the corpus:**

   ```
   Engine\Binaries\Win64\VerseTestIncremental.exe SemaCorpus -run="legacybuild;semacompare Main"
   ```

   It passes when all of these hold:
   - the host's exit code is 0 and `legacybuild` says `SUCCEEDED: 0 errors`;
   - the line before the last is `N of N Legacy facts are the same, 0 are only from the queries`;
   - no fact line says `legacy only`, `queries only` or `not handled`;
   - N is the baseline's N plus the facts this piece added. It never goes down;
   - the last line, `idents: ..`, has 0 different, 0 legacy only and 0 queries only, and no reason of its `not handled` has a higher count than in "Baseline".

   `semacompare` does not fail the host on a difference: read the last two lines.

   For a piece that changes how a package's files become its members, also run `semacompare Digest`, the package of the corpus that is compiled from its digest: its two lines are in "Baseline".

4. **Run the parser comparison** if the change touched anything before semantic analysis (parse, filter, desugar, the Ast or Vst serializers): `testcompare` in `Testing.md`.

   For a piece that reports glitches, also run `testcompare -sema` on the whole suite: the count of passing `assert_semantic_error` asserts in its last line never goes down, and the host must not stop on an assert.

   For a piece that changes what a name resolves to, or who looks a name up, run `testcompare -idents` on the whole suite: its `idents:` line has 0 different, 0 legacy only and 0 queries only.

5. **Build without unity files**, as `Testing.md` says.

6. **Revert `TestProjects/Minimal`.**

7. **Write it down**: "What is built" in `SemanticAnalysis.md` with the overlay checks, and "Peel order" and "Baseline" here. In the changelist description a bullet per query says what the query does now.

## Comparing `sema` with `legacyast`

- **`semacompare <package>` does the comparison for the data definitions and functions of a module.** It runs `sema`, then lists each fact as `same`, `legacy only` or `queries only`, joined on snippet path, position and text. The Legacy side is `FLegacyBuild::ListFacts` (`Private/Compiler/LegacyBuild.cpp`), a walk over the analyzed program of the last `legacybuild`; the query side is what `sema` records as it prints (`AddSemaFact`). The facts that print a type's structure are specified in `DESIGN.md`, appendix.
- A new fact goes in both: the line `sema` prints, and the same text from Legacy's objects in `ListFacts`. Until it is in both, compare it by eye as below.
- It does not fail the host: a form the queries do not handle is `queries only ... not handled` next to Legacy's `legacy only` line.
- **It compares the access level of every kind of definition** of a module (2026-12-10): `access public`, `access internal  default` under a data definition, function, class, struct, interface, enumeration, scoped level, type alias and import, and `module access ..` under the parts of a module. Legacy's side is `DerivedAccessLevel` of the definition at the end of the compile (`GetAccessFactText`). `access: not handled` next to a `legacy only` line is a level the queries do not give; two levels at one place are a difference ("Access level of every kind of definition" in `SemanticAnalysis.md`).
- **It also compares the built-in definitions** of each module the package has a part of: `semacompare Verse/Verse` for `/Verse.org/Verse`, `semacompare Solaris/VerseNative` for `/Verse.org/Native`. These facts start with `built-in`, have the module's Verse path as their path and `0:0` as their position. Legacy's side (`ListBuiltInFacts`) is everything `PopulateCoreAPI` made:
  - per name: its kind, and `xN` if the name has several definitions;
  - a type alias, a class or a data definition: `access`, `attributes`, and `type`, or `super` and a `member` line per data member;
  - a function: one `signature` line with its type as Legacy prints it, then what that leaves out (`params` with their names and both types of a reference, `returns` for a reference, `where` with the type of each type variable, `implicitly specialized`), then `access`, `attributes` with the `available` version, and whether it is an extension method or data member.

  The query side records all of these (2026-12-08). A `legacy only` line here is a field the built-in table (`BuiltInQueries.cpp`) does not have.
- With an overlay set it says so: Legacy reads the disk, so the two sides are of different sources.
- **It compares what each identifier resolves to**, after the facts: a line per identifier in a signature, value domain, type alias, super type list, `using` operand or specifier, and in the value domains and signatures of the members of a class, as `same`, `different`, `not handled`, `legacy only` or `queries only`, then the `idents:` line. The query side is `IdentifierDumpQuery`, which asks the lookup what the analyzing query asks it; `not handled: <reason>` is where no query asks. `legacy only` and `queries only` mean the two sides did not list the same identifiers: a bug of the dump ("Identifier dump" in `SemanticAnalysis.md`).

- **Join on source position.** A `sema` line has `row:column`; a Legacy node has `MappedVstNode := Kind(row,column,endRow,endColumn)`. Both are 1-based and come from the same Vst. The qualified name is a second key.
- **List Legacy's facts** for each definition: the node class, and each field analysis filled in (`ResultType`, `DataMember`, `TypeAlias`, `NegativeType`, `bIsFallible`, and the same for the nodes under `ValueDomain` and `Value`).
- **Mark each fact**: `sema` prints the same value, a different value, or nothing. A different value is a bug, or an accepted difference recorded in `SemanticAnalysis.md`.
- **Progress** is how many of Legacy's facts `sema` prints with the same value.
- **Glitches** are compared by `semacompare`: a `glitch` line per glitch of the package's snippets, with code, range and text. So far the queries report those of a number literal and of a data definition with no value. A query's glitches are the metadata of its output (`FinalizeWithGlitches`).
- **Not in the Ast**: access level, lookup candidates. Read the Legacy source for these (a data definition starts at `AnalyzeDataDefinition` in `Private/Compiler/Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp`) and report them as read, not run.
- **New `sema` output uses Legacy's form**: a type as `int` or `type{10}`, a definition as `(/Verse.org/Verse:)int`.

`legacybuild` reads the project from disk (`Private/Compiler/LegacyBuild.cpp`): no query runs and the `overlay` is not seen.

## Peel order

For `Base<public>:int = 10`.

| # | Piece | State |
|---|---|---|
| 0 | Declaration of `Base`, and the member list of its module | done |
| 1 | Built-in definitions no source file declares (`int`, `public`), behind a query | done: names and kinds; the type of each type alias but `string` and `type` |
| 2 | Name entry per (scope, name) | done: `ModuleMemberQuery` of a module, and `ScopeDefinitionsQuery` of a scope (2026-12-10). A module's entry has the members of `module{..}` bodies too, and those of the digest of a package that is compiled from one |
| 3 | Name lookup from a scope: the module, then what it sees implicitly | done 2026-12-10 for the program, a package's part of a module (also of the modules its Verse path implies), a snippet, and the part a `module{..}` definition gives its module ("Modules"): `ScopeQuery`, `ResolveDefinitionQuery` ("Scopes" and "Name lookup" in `SemanticAnalysis.md`). The definition is chosen when there is only one, or only one the scope's package can see (`FilterByPackageVisibility`, "What the package can see") and the scope can access (2026-12-10: `IsAccessibleFrom`, "The access filter of a lookup, and `@available`"). A lookup made for a package finds no definition that `@available` gates out for it (`DefinitionAvailableVersionQuery`). A definition is one handle, `TQueryHandle<FDefinition>`, whether a member of the source, the built-in table or a module defines it ("The definition handle"). The digest of a package that is compiled from one is a snippet of its root module ("A package compiled from its digest"). A function is a scope with the parameters and type variables of its signature (`FunctionMembersQuery`, "Function scope"), also the function of a `type{..}`. A snippet and the body of a `module{..}` use the modules of their `using`s, by path, name, dotted name and module alias (`UsingQuery`, `UsingScopesQuery`, "Module-scope `using`"). A named `scoped{..}` definition sees the `using`s written before it. A name with a qualifier, `(Q:)Name`, and a name on the right of a dot whose left side is a module or an enumeration, in every position a query looks a name up from (`FQualifier`, `LookupIdentifier`, "Qualifiers and dotted names"). A lookup from the scope of a class is row 22. Not: a parameter named in its own type or before it, a `using` in a function, the access checks of a `using` and the checks of its attributes, a qualifier that is a type alias (a class finds its members and a function is one since row 22), the checks of a qualifier on a definition's name, the access check of the one definition a lookup leaves (`DeferredRequireAccessible`), whether a `scoped{..}` grants access. `private`, `protected` and the members of classes: row 23 |
| 4 | Type of a data definition: resolve `int` | done for a module's data definition whose value domain is a built-in type alias, not `var` or `live`: types are handles (`TypeQueries.h`), the value domain denotes a type (`TypeExpressionQueries.h`), the definition takes it (`DataDefinitionQueries.h`) |
| 5 | Access level of a definition: resolve `<public>` | done 2026-12-10 for every definition a lookup gives that is no member of a class (those: row 23): data, a function, a class, struct, interface, enumeration, scoped level, type alias, module alias and module, a parameter and type variable, a built-in definition. The stated level is what `GetAccessLevelFromAttributes` returns of the access attributes, built-in, `scoped{..}` or a scoped level of the source, also for the forms it rejects; with none it is the default of the scope (`AccessLevelQueries.h`, "Access level of every kind of definition" in `SemanticAnalysis.md`). Not: a scoped level by name on a definition that is not data (Legacy's answer depends on its order of work), data with an attribute that has arguments (`@doc(..)`), a macro specifier that is not `scoped{..}`, a specifier of a definition that is not data with a name as its qualifier or with a context, data whose specifier has two or more definitions with data among them, who may construct a class or write a `var`, the glitches. Who can access a definition is `IsAccessibleFrom` (row 3) |
| 6 | Initializer: type `10` against the definition's type | done for the value itself: a number literal, with or without `-`, has its value and its own type `type{10}` (`DataDefinitionValueQuery`). Not started: the definition's type applied to it, the constraint of `type{10}` against `int` and Legacy's `CExprInvokeType` (`ApplyTypeToExpression`) |
| 7 | Glitches of the declaration, then the identifier, ambiguity, attribute and initializer checks | started: where glitches go is decided and built (`GlitchQueries.h`, "Glitches" in `SemanticAnalysis.md`), as the metadata of a query's output. `DataDefinitionValueQuery` reports its five. Every other glitch is not started |
| 8 | A walker over the Legacy program, so the comparison is run and not done by eye | done for the facts of a top-level data definition: kind and name, qualified name, type, value domain, access level, and a number literal as its value (`semacompare`). Since 2026-12-08 also the structure of each type and the facts of a top-level function, since 2026-12-10 those of the members of a `module{..}` body. Not the module member lists, and no other kind of definition |
| 9 | The built-in table complete: every name `PopulateCoreAPI` defines, then attribute classes, then signatures | started. Legacy's side is listed by `semacompare`. The table has every name, 133, each a handle of its own, with Legacy's kind and count, its access, its attribute classes as handles, of a class its superclass and data members, and of data its type (2026-12-08): on SemaCorpus `semacompare Verse/Verse` has 378 built-in facts `same` and 69 `legacy only`, all function signatures, and `semacompare Solaris/VerseNative` is 5 of 5. Since then (2026-12-08) the 69 function signatures are in the table and every built-in fact is `same` |
| 10 | Types that hold everything Legacy knows (`DESIGN.md`) | done 2026-12-08: all kinds, alias types, the structure dump on both sides |
| 11 | Source type declarations in type position | done for a module's class, struct, interface, enum and type alias (`DeclaredTypeQuery`). Not: constraints of a class (castable, concrete), `union`, the alias cycle error |
| 12 | The other type expressions | done: function types, `type{_(..):t}`, the `subtype` family, `generator`, number ranges, type variables of a function. Not: `weak_map`, `Inf` |
| 13 | Signature of a module-scope function | done for one with a return type: every parameter shape, effects, extension methods, explicit type parameters, `where` type variables (`FunctionSignatureQuery`). Not: a return type that comes from the body, constructors, attributes, glitches. The overlay checks are not run yet |
| 14 | Parametric types and their instances | done for `c(t:type) := class{}` and `c(int)`. Not: a type parameter with a bound other than `type`, named arguments, overloaded callees |
| 15 | Relations between types: subtype, join, meet, constrain, substitute | not started. Plan and questions for the owner: `D:/lore/types-run/inventory/relations-plan.md`. Unblocks: piece 6 (the type applied to a value), instances with bounded parameters, `weak_map` |
| 16 | Class members: data, methods, and whether a class is castable or concrete | started: which members a class has (row 21), what a class has of a name with what it inherits, and the identifiers of the value domains of data members and of the signatures of methods in the dump (row 22). The type of a data member and the signature of a method are no query's answer: `DataDefinitionTypeQuery`, `FunctionSignatureQuery` and `TypeExpressionQuery` say not handled for a member of a class, each with a TODO, until a `semacompare` fact compares them with Legacy. Unblocks the constraints of piece 11 and `DESIGN.md` open question 2 |
| 17 | Expressions in bodies | not started. Unblocks return types with no declaration, constructors, and the second entry of an instance. How inference is expressed is `relations-plan.md` question 1 |
| 18 | Attribute expressions (`@doc(..)`, `@available{..}`) | not started. Data with `@doc(..)` has a level: an attribute of data that is no access attribute is not read for it. `@available{..}` counts as no level, and a level as an `@attribute` as the specifier (row 5). The version of `@available{MinUploadedAtFNVersion := N}` is read from its syntax for the lookup (row 3) |
| 19 | Choosing among several definitions: overloads, qualified names | qualified names done 2026-12-10: the qualifier filters the walk, and the walk of `ProjectTypeDependenciesQuery` follows qualified and dotted names (`DESIGN.md` 10). Overloads not started: `ResolveIdentifierQuery` says `MoreThanOne` of the two or more the package can see and the scope can access |
| 20 | What each identifier resolves to, on both sides, so the lookup is measured | done 2026-12-10: `IdentifierDumpQuery`, `ListLegacyIdentifiers`, in `semacompare` and `testcompare -idents`. The counts of `not handled` by reason in "Baseline" are what the lookup pieces lower |
| 21 | The scopes of classes and enumerations, their own members, super types | done 2026-12-10 for the scopes, the member lists from syntax, the super types of a class and interface, and enumerators by a dot ("Type scopes and super types" in `SemanticAnalysis.md`). Not: override links, the glitches |
| 22 | A name looked up from inside a class: what a class has of a name with what it inherits | done 2026-12-11: `ClassDefinitionsQuery`, the walk of `CClass::FindInstanceMember` per class, name and context version; the class branch of `ScopeDefinitionsQuery`; `GetNameLookupKind`; the identifiers of the value domains of data members and of the signatures of methods in the dump; the fact `has <Name>` of `semacompare`, what a lookup from the class finds of each name it has or inherits, against Legacy's `FindDefinitions`; `super` in a method as its super class ("Names looked up from inside a class" in `SemanticAnalysis.md`). A super type with `@available` is not walked for a package below its version. Not handled, never guessed: a name in two classes of which one inherits from the other (`override`), a class whose super types or members are not handled, a name an extension method has too, a method as the callee of a call in a type position, `super` that is an instance of a parametric type, and in the class of a parametric type with no signature a type alias and a called function. Not: the type and the signature of a member as a query's answer (row 16), override links, `Self`, `(super:)`, member access, a method with no return type, bodies |
| 23 | Access of the members of a class: their levels, `private` and `protected`, `@available` on them | done 2026-12-11: the level of a member of a class, struct or interface and of an enumerator in `DefinitionAccessLevelQuery`, `IsAccessibleFrom` of one with `IsSubtypeOf` for `protected`, the scope a member's attributes are looked up from, the class rule of `DefinitionAvailableVersionQuery`, the specifiers of members in the dump and a `member <Name>  access ..` fact per member ("Access of the members of a class" in `SemanticAnalysis.md`). Not handled, never guessed: a member whose name a class it inherits from has too (override links), a scoped level by name on a method, a data member with an attribute no query analyzes, `protected` in a ring of classes. Not reproduced, Legacy's stage: a data member's level read as `internal` in a type position. Not: override links, `getter` and `setter`, the attributes of an enumerator, `DeferredRequireAccessible`, `Self`, `super`, member access, bodies |

## Baseline

### SemaCorpus

2026-12-11, exit code 0, `legacybuild` 0 errors. 396 data definitions and 166 functions in `Main`. The project also has the package `Digest`, which is compiled from its digest (`Digest/Digest.digest.verse`) and which `Main` depends on, and the package `Unseen` (`Unseen/Unseen.verse`, `Unseen/UnseenUsing.verse`), which no package depends on and which has definitions of names `Main` and `Digest` define. Both are at `/incremental.test/SemaCorpus`, the module around `Main`'s root module.

```
4703 of 4703 Legacy facts are the same, 0 are only from the queries
```

and after it the line of the identifier dump (2026-12-11):

```
idents: 1405 same, 0 different, 15 not handled (attribute of class 13, attribute of enumeration 1, attribute of function 1), 0 legacy only, 0 queries only
```

A clean `semacompare Main` runs 22488 queries.

152 of the facts are `has <Name>`, what a class has of a name, 4 of them with two definitions, and 134 are `member <Name>  access ..`, the access level of a member.

`semacompare Verse/Verse` on the same project, real code that is not expected to be all `same`:

```
1597 of 1651 Legacy facts are the same, 45 are only from the queries
```

```
idents: 687 same, 0 different, 201 not handled (attribute of class 33, attribute of enumeration 2, attribute of function 121, attribute of var 2, expression 11, more than one 16, super type scope 16), 0 legacy only, 0 queries only
```

The 16 `super type scope` are names in the members of classes whose super types are not handled, the 4 `super` lines below.

The 45 are `not handled` lines: 5 `signature` (four `c() := c(tuple())` and one with an overloaded callee), 4 `super` (a super type that is an instance of a parametric type with an overload), 18 `has` (`override` 10, `super type scope` 8) and 18 `member <Name>  access` (10 members that override one, 8 in classes whose super types are not handled). Data with an `@` attribute that is no level (`@doc(..)`, `@validator_ignore_access_specifiers`) has its level. Of Legacy's 70 `has` facts 49 are `same`; 3 are names inherited through a super type list that is not handled, which the queries have no line for. No line may be a different value.

`semacompare Digest`, the package that is compiled from its digest:

```
58 of 58 Legacy facts are the same, 0 are only from the queries
idents: 30 same, 0 different, 8 not handled (attribute of class 7, attribute of enumeration 1), 0 legacy only, 0 queries only
```

The 8 are the `<public>` of `class<public>` and `enum<public>`, which a digest writes on the macro: who may construct the class, which no query reads.

`semacompare Unseen` is `16 of 16` (it has no data and no function: the facts are the parts of its modules, the access levels of them and of its definitions, and the `super` and `members` facts of its classes, which have no member) and `idents: 10 same, 0 different, 0 not handled, 0 legacy only, 0 queries only`.

The inputs for what a package can see that the corpus cannot have (two packages that each see another definition of one name, a `PublicUser` package against an `InternalAPI` one, a built-in package no package lists, the invalid cases) are in `D:/lore/lookup-core/scripts/piece3a`, with the lines each prints ("What the package can see" in `SemanticAnalysis.md`).

The inputs that have what the corpus cannot (a source package with a part of a module the digest defines, the forms Legacy allows only under `/Verse.org`, invalid digests) are in `D:/lore/lookup-core/scripts/piece2c`, with the lines each prints ("A package compiled from its digest" in `SemanticAnalysis.md`).

`testcompare -idents` on the 963 test scripts (2026-12-11, the Legacy copy level with mainline at 61609687):

```
idents: 13495 same, 0 different, 2550 not handled (access 5, attribute of class 951, attribute of definition 53, attribute of enumeration 44, attribute of function 409, attribute of module 21, attribute of type alias 1, attribute of var 63, definition form 381, dotted name 9, expression 339, function scope 6, more than one 11, nothing found 25, signature 174, super type 26, super type scope 31, using operand 1), 0 legacy only, 0 queries only, 1581 bodies not built
```

The counts in the paragraphs below are of the 949 scripts before that level (`13002 same`, `2372 not handled`). The 14 scripts mainline added and the ones it changed moved these: attribute of class 941 to 951, of definition 42 to 53, of function 383 to 409, definition form 363 to 381, dotted name 3 to 9 (each in `Union.versetest`), expression 237 to 339, nothing found 23 to 25, signature 171 to 174, bodies not built 1557 to 1581. No line is `different`.

The `attribute of ..` that are left are specifiers `DefinitionAccessLevelQuery` does not read: one that is no access attribute (`<native>`, `<abstract>`), a scoped level by name on a definition that is not data (18), one on the macro (`class<internal>`, `enum<open>`), one of a `module{..}` definition after the module's first (14 of the 21 of a module; Legacy's side is `unresolved` there), of a `union` and of `var`. Since the members of classes have their specifiers in the dump, 192 of the `attribute of function` are of methods (`<override>` 164, `<native>`, `<final>`, `<abstract>`, and 2 scoped levels by name) and 59 of the `attribute of var` of the `var` of data members.

The inputs for access levels that the corpus cannot have (the forms `GetAccessLevelFromAttributes` rejects, `epic_internal`, a scoped level by name on each kind, a level as an `@attribute`, two definitions of one module, directory modules with and without a `.vmodule` file) are in `D:/lore/lookup-core/scripts/piece6a`, with the lines each prints ("Access level of every kind of definition" in `SemanticAnalysis.md`).

The inputs for the access filter and `@available` that the corpus cannot have (names with no accessible definition, the level and filter cycle, the positions where no filter runs, `epic_internal` from a user's package, a scoped level from outside its module, the cases where Legacy's answer depends on its stage, definitions `@available` gates out) are in `D:/lore/lookup-core/scripts/piece6b`, with the lines each prints ("The access filter of a lookup, and `@available`" in `SemanticAnalysis.md`). The 5 `access` are super types of two used modules where one has a scoped level, asked from outside its module (`Bugs/SOL-7898-DisambiguateSuperTypesByAccess.versetest`). Of the 11 `more than one`, 3 are two public types of one name, which is 3588 in Legacy, 4 are a class and a function of one name (3) and two functions (1), in asserts of 3588 and 3502, and 4 are a class and methods of its name, named from inside the class, in asserts of 3588 (`Overloading.versetest`, `Super.versetest`).

The inputs for the access of members that the corpus cannot have (a `private` or `protected` member that is accessible, which is no type; `protected` through an instance of a parametric class and in a ring of classes; a scoped level by name on a method; specifiers on enumerators; members with `@available` for a user package; the cases where Legacy's answer depends on its stage) are in `D:/lore/lookup-core/scripts/piece7c`, with the lines each prints ("Access of the members of a class" in `SemanticAnalysis.md`).

The 3 `dotted name` are names with a `union` on the left of their dot. The inputs for qualifiers and dotted names that the corpus cannot have (a qualifier that is an error or not handled, names that are not found, `(local:)` outside a function, invalid qualifiers on definitions) are in `D:/lore/lookup-core/scripts/piece5`, with the lines each prints ("Qualifiers and dotted names" in `SemanticAnalysis.md`).

The 26 `super type` are the super types of a parametric class whose signature is not handled. The inputs for type scopes that the corpus cannot have (rings of classes, a super type that is no class, each form of a class member the legacy compiler makes an error of, an enumerator in a type position, a type alias written before the class that names it) are in `D:/lore/lookup-core/scripts/piece7a`, with the lines each prints ("Type scopes and super types" in `SemanticAnalysis.md`).

The 31 `super type scope` are names in the members of classes whose super types are not handled, and 30 of the 171 `signature` are in the members of parametric classes whose function has no signature (58 of 199 before the fix round of piece 7b, which gave 28 of them their lines). The inputs for names looked up from inside a class that the corpus cannot have (a name in two classes of the walk, the order of the walk, a qualifier that names a class, a name an extension method has too, a super type with `@available`, the cases where Legacy's answer depends on its stage) are in `D:/lore/lookup-core/scripts/piece7b` and `scripts/classes-inherit`, with the lines each prints ("Names looked up from inside a class" in `SemanticAnalysis.md`).

The inputs for `using` that the corpus cannot have (invalid operands, the order of the walk, a module of two packages, each stage-dependent case) are in `D:/lore/lookup-core/scripts/piece4`, with the lines each prints ("Module-scope `using`" in `SemanticAnalysis.md`).

37 of the `same` lines are `error (<d>)` on the query side: the lookup chose `<d>` and the caller rejects it, in a ring of types or as data or an enumerator where a type is expected ("Identifier dump" in `SemanticAnalysis.md`). 120 of the `same` lines have `definition` as the kind, which is not compared: no query states the kind of a `union` yet.

The 6 `function scope` are in asserts of 3502: 4 are a parameter named in its own type or before it, and 2 (25:65 of `FORT-582129-VariableTypeReferencesVariableName.versetest`, 29:20 of `SOL-4357-TypeType.versetest`) are uses after the signature's analysis stopped at such a one ("Identifier dump" in `SemanticAnalysis.md`). The inputs for the invalid uses of a function's names are in `D:/lore/lookup-core/scripts/piece3b`.

The files of the corpus, all in `TestProjects/SemaCorpus/Main`:

| File | Data | Functions | What it has |
|---|---|---|---|
| `DataDefinitions.verse` | 58 | | `<public>`, `<internal>` or no access level; each built-in type alias that can have a value at module scope; arrays, maps, options, tuples, `string` and `type`, nested |
| `AccessLevels.verse` | 10 | | `scoped{..}` with module paths and submodule names, and scoped access levels defined in source |
| `NumberLiterals.verse` | 14 | | decimal and hex ints up to the int64 limits, floats, one, two and three `-`. No octal literal: one needs a package at Verse version 1. The queries report its warning (checked on Minimal) |
| `NominalTypes.verse` | 51 | | classes, structs, interfaces, enums and type aliases of the source as a value domain, also declared after their use, and type formers of them |
| `TypeForms.verse` | 104 | 5 | function types (`t->u`, `type{_(..)<effects>:t}`), types of types, generators, ranges of ints and floats |
| `Functions.verse` | 12 | 77 | signatures: parameter shapes, named and default parameters, effects, extension methods, explicit type parameters, types that name them, `where` type variables, parametric types and their instances |
| `TypeDependencies.verse` | 7 | 7 | type aliases, classes and functions whose types name each other with no ring (`DESIGN.md` 10) |
| `Inner/Inner.verse` | 2 | | data definitions in a directory submodule |
| `Inner/NominalTypesInner.verse` | 7 | | classes, enums and type aliases in a directory submodule |
| `ScopeChain.verse` | 8 | | a name found at each step of the walk from a snippet: its module, a directory module by name, the package's root module and `SemaCorpus` by name (the modules the Verse path implies), built-in definitions |
| `Inner/ScopeChainInner.verse` | 7 | | the same from a directory submodule, and definitions of the module one up |
| `ModuleParts.verse` | 22 | 6 | `module{..}` definitions: a body whose data, functions, classes and aliases name each other and the module around it, the module by name from inside and outside, a nested `module{..}`, and one that adds to the directory module `PartsDir` |
| `PartsDir/PartsDir.verse` | 4 | 1 | a snippet of that directory module: names of the `module{..}` body, of its own, and of the module around both |
| `DigestMembers.verse` | 7 | 2 | members of the package `Digest`, which is compiled from its digest and is at the module around `Main`'s root module: its class, struct, interface, enum, function type, type alias and `module` definition by plain name; its data and a function in a body |
| `FunctionScope.verse` | | 24 | the names of a function's scope: explicit type parameters (`t:type`, with an alias or a `subtype` as the bound), `where` variables used before and after their definition, in tuples and with bounds, names of the module from a function, parameters that are functions, and `type{..}` functions with the type variables of the function around them and of their own |
| `PackageVisibility.verse` | 6 | 2 | names with two definitions, one of them in the package `Unseen`, which `Main` does not depend on: `Main`'s own class and alias, its own class where `Unseen` has a module, and a class, an alias and a `module` definition of `Digest`. Each means the one `Main` sees |
| `Using.verse` | 15 | 1 | `using` at the top level of a snippet and in the body of a `module{..}`: by path, by name and by a dotted name, above and below its uses, a module twice, a body inside a body, and a name two used modules give, one of them from the package `Unseen`. The modules used are of `Digest` |
| `Qualifiers.verse` | 35 | 6 | names with a qualifier and names on the right of a dot, in type positions, `using` operands and `scoped{..}`: a qualifier that is a name, a dotted name, a path, a module alias and a qualified name; `(local:)`; definitions whose name has the qualifier of their module; the same from the body of a `module{..}` and of one inside it. The modules named are of `Digest` and of the file |
| `WithEachAccessLevel.verse` | 6 | 9 | the access level of a definition of each kind: a function, class, struct, interface, parametric type, enumeration, type alias, import, `module{..}` (also nested), scoped level and data, each with `<public>`, `<internal>` and none, a scoped level by name on data, and `scoped{..}` on a function and a class. Its name sorts after the other files of `Main`: `type identity` names the first definition of a type in file order, and a file before the others would reword their lines |
| `ZAccessFilter.verse` | 14 | 2 | names that two used modules define, `internal` or with no level in one and `public` in the other: a class, struct, interface, enumeration, type alias, data, a function and a module, named in a value domain, a signature, a type alias and `scoped{..}`. Each means the accessible one. And an interface and a module of `Verse/Verse` with `@available`. Its name sorts after those of the files before it, as that of `WithEachAccessLevel.verse` |
| `ZTypeScopes.verse` | 2 | 7 | the scopes of classes and enumerations: super types in any order, defined later, by a type alias, of an interface and of a class with members; instances of a parametric class and interface as super types, with a type variable, a bound and a function type as the argument; a type alias that names an instance of the class it is a super type of; super types with a qualifier and on the right of a dot; two enumerations with an enumerator of one name, as types |
| `ZZInherited.verse` | | 5 | names in the value domains of data members and the signatures of methods: a class with a chain of super classes and interfaces at each level, an interface inherited twice, two instances of a parametric interface, the class of a parametric type with type variables and `(local:)` in its members, a subclass of an instance, methods with type variables of their own, a struct, a member named as a type of its module, which the module's qualifier does not find, one name in two classes of a walk of which neither inherits from the other (two interfaces, a diamond, the interface of a class and that of its super class, a parametric interface inherited twice and another), and `super` in a method's signature |
| `ZZZMemberAccess.verse` | | 2 | the access levels of members: each level on a data member and a method of a class, a scoped level by name on a data member, the levels in an interface and a struct, enumerators, the class of a parametric type; and names that are a class of a module and an inherited member that is not accessible from it (`internal` to another module, `private`, public in a class that is `internal`, `protected` in the class of a parametric type), which mean the class |


### Example: `Base<public>:int = 10`

What the two sides print for the line Minimal has when reverted. 2026-12-04.

Legacy, cut to the facts:

```
CExprDataDefinition:   Definition(5,1,5,22)   ResultType := int   DataMember := (/incremental.test/Minimal/Main:)Base
    Element := CExprIdentifierUnresolved:   Identifier(5,1,5,5)   ResultType := int   Symbol := "Base"
    ValueDomain := CExprIdentifierTypeAlias:   Identifier(5,14,5,17)   TypeAlias := (/Verse.org/Verse:)int
    Value := CExprInvokeType:   ResultType := int   NegativeType := int   bIsFallible := false
        Argument := CExprNumber:   IntLiteral(5,20,5,22)   ResultType := type{10}   IntValue := 10
```

Queries:

```
ff5ed1f7  module /incremental.test/Minimal/Main, 1 parts
9f4c2255  .../TestProjects/Minimal/Main/Main.verse
  46d31089  5:1  data  Base
    630f710f  type int  negative int
      417fe5a7  5:14  value domain: int  negative int  alias (/Verse.org/Verse:)int
    3beb46f3  access public
    0e1ee928  5:20  number 10  type type{10}
    1dd17110  lookup public: (/Verse.org/Verse:)public  built-in class
    d0024b00  resolve public: (/Verse.org/Verse:)public  built-in class
    6d1141ef  lookup int: (/Verse.org/Verse:)int  built-in type alias
    f1c41adb  resolve int: (/Verse.org/Verse:)int  built-in type alias
  6eb671a9  name Base
    member (/incremental.test/Minimal/Main:)Base  data
```

And from `sema Verse/Verse`, two of the 132 built-in members of `/Verse.org/Verse` (2026-12-08):

```
1f635b1d  name int
  a7dad18a  member (/Verse.org/Verse:)int  built-in type alias
    e709fa44  type int
    access public
f7f76887  name public
  ddc7c2d3  member (/Verse.org/Verse:)public  built-in class
    access public
    attributes attribscope_module, attribscope_class, ... (19)
    super attribute
```

`semacompare Main`:

```
same          5:1  access public
same          5:1  data  Base
same          5:1  qualified (/incremental.test/Minimal/Main:)Base
same          5:1  type int  negative int
same          5:14  value domain: int  negative int  alias (/Verse.org/Verse:)int
same          5:20  number 10  type type{10}
6 of 6 Legacy facts are the same, 0 are only from the queries
```

`int` and `public` resolve to the definitions they mean, the value domain denotes the type `int`, `Base` has that type, `Base` is public, and its value is the int 10 of type `type{10}`. That `type{10}` fits `int` is not checked.

| Legacy fact | `sema` |
|---|---|
| Data definition at 5:1 | same |
| `(/incremental.test/Minimal/Main:)Base` | same |
| Value domain at 5:14 is the alias `(/Verse.org/Verse:)int` | same |
| Type `int` of the definition | same |
| Type `int` of its element `Base` at 5:1 | same: the one `type` line, there is no separate fact for the element |
| Initializer `10`, an int of type `type{10}`, at 5:20 | same |
| The initializer invoked to `int` (`CExprInvokeType`) | nothing |
| Access level `public`, from the data member (`semacompare`) | same |
