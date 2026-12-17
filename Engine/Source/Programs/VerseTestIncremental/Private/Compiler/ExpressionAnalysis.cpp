// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/ArchetypeAnalysis.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/CaseAnalysis.h"
#include "Compiler/ConcurrencyAnalysis.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/LocalFunctionAnalysis.h"
#include "Compiler/MacroFormAnalysis.h"
#include "Compiler/ParametricTypeAnalysis.h"
#include "Compiler/PlaceholderAnalysis.h"
#include "Compiler/PointerToReferenceAnalysis.h"
#include "Compiler/ProfileAnalysis.h"
#include "Compiler/ReactiveAnalysis.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeApplicationAnalysis.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/UsingAnalysis.h"
#include "Compiler/WhereAnalysis.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// The tag of a node is the number of its class in VERSEINC_VISIT_AST_NODE_TYPES: a change of that order changes what a
// stored tree means, and bumps this.
// 1 - initial version: a number literal, with or without `-`, and a type applied to it
// 2 - a character, a string and a path literal, `external{}`, and the glitch of an attribute on an expression that takes
//     none; a type is applied to a value whose type has no type type in it
// 3 - a code block, `block{..}` and a tuple
// 4 - an identifier, and a type applied to a value whose type is a type of types with no type in them
// 5 - an identifier whose name is a reserved operator's is an error. Not handled where a name in its qualifier is not
//     accessible, or is deprecated or experimental. The order of two data definitions is DefinitionOrdinalQuery's.
// 6 - a context has the allowed effects, and a node the effects required of it. A `var` that is named is read. `Self`.
//     A member of the class is named in the default of another.
// 7 - an identifier that names a parameter of a function with no type variables is the parameter's data definition. A
//     tree has the Vst node of a node that is mapped to one no desugared node has.
// 8 - not handled: a member of the class of a parametric type that is named outside that class
// 9 - nothing is reported of a value constrained to a type that has the unknown type in it
// 10 - a call of one function of the source with no type variables and a declared return type, or of data of a function
//      type, with arguments that are not named: the invocation, the function identifier, the brackets, the effects of the
//      callee and the divergent call in a data value. A node that requires `decides` alone has its message.
// 11 - the type an invocation calls is the normal type of its callee. A method that names itself with its own class as
//      the qualifier is analyzed. Whether a return type is an attribute class is by the super class chain.
// 12 - a definition in an expression that is data with a value domain makes a local, in the control scope it is written in:
//      a tree has its scopes, its locals and their data definitions, and an identifier that names a visible local is it
// 13 - the analysis of the root analyzes the type of a local, and what that reports is the root's. Not handled: a local
//      whose type has the unknown type in it, or of whose type the legacy compiler may report what the type expression
//      analysis does not. The access specifier of a local is the built-in class of its name, which is not looked up.
// 14 - a name that means several definitions: the call whose callee means several functions with no type variables chooses
//      one by its argument, a built-in function is called, and what the choice reports. The use checks of a callee read
//      the first definition of the chain it overrides.
// 15 - a local with no value domain has the type of its value. A `var` local, with its pointer and its reference, and
//      the read of one. `set X = Value` of a `var` local and of a `var` member of the class the root is in; `set` and
//      `var` where they are no left side are errors. A tree has its assignments. A `set` with no reference type and the
//      assignment over it have the unknown type.
// 16 - `-`, `*`, `/`, the negation of a value and `<`, `<=`, `>`, `>=` are calls of the functions of the operator's name: the
//      node of the operator with its `Op`, the function identifier, which has no mapping, and the type of a negated
//      integer or float. A node that requires `decides` alone names a comparison and a division.
// 17 - an expression that is constrained to the unknown type is analyzed, and nothing is reported of it
// 18 - whether the class a function returns is an attribute class is answered for a parametric class too, by the super
//      class of its function's class
// 19 - The locals of a root are collected from its syntax before it is analyzed, in nested lists, and a name is looked up
//      over them whatever the order of the statements: a use written before its local is an unknown identifier, a name
//      that means a local and another definition is ambiguous, and a local has the conflicts of a definition (3532, 3653)
//      and the check of a reserved name. `(local:)X` on a local, with its 3612, and on a use. A tree has the uses that
//      found a local written after them beside another definition.
// 20 - a `class`, `struct`, `interface`, `enum`, `union` or `module` macro that is not written where it may define is
//      reported and is an error. The root may be said to be the body of a function.
// 21 - a member of a value, `X.Member` and `X.Method(..)`: the name is looked up in the class, the interface or the struct
//      the type of the context is, with the unknown member, the access and the qualifier glitches; a member of an instance
//      of a parametric class has the instance's arguments in its type; a context that is a reference is read; a method that
//      is not called is a value; `(super:)F`. A use of a definition that is not accessible is reported (3593). A function
//      type is applied to a value by its parameters and its return type.
// 22 - what is required of the elements of a tuple is a flow type each, constrained by the tuple of them to what is
//      required of the tuple: of any required type, and of a tuple with named elements. A named value, `?Name := Value`.
// 23 - `return` and `defer{..}`, with what each reports: a tree has the node of each, and a statement is told that it is the
//      one statement of its code block
// 24 - an archetype, `c{..}` of a class or a struct: the macro call whose name is a type, with the arguments `Member := Value`
//      held against the data members the class has and inherits, the members with no value that are not given, the access
//      of the constructor and of each member, an abstract class, an interface, a class in its own default and the effects
//      of the constructor. A tree has the definitions that are arguments. The name of a macro call is looked up with its
//      context and its qualifier, one that is no identifier is analyzed as the expression it is, and one that is no type
//      and no function is an error. A class that is named is concrete only where its constructor can be used from there.
//      The error of a macro call has the macro call, which has its analyzed name. `return` may not leave an archetype.
// 27 - `not`, `and`, `or`, `option{..}` and `logic{..}`, each with the failure context and the scopes of its parts and with
//      what it reports: a tree has the node of each, a `return` under one is reported, and the message of a `not` or an
//      `and` that may not fail names it
// 28 - `if`, with `else` and `else if`: the condition is a code block in a failure context that must be able to fail, the
//      then clause is in the scope of the condition, and the `if` is of the join of its two clauses, `void` with one. A
//      tree has the node of each.
// 29 - a call of a function with type variables: its type is instantiated with a flow type for each, which the identifier
//      keeps; a set of functions with one among them is chosen in, `+`, `=` and `<>` with it; a type of a node that is or
//      has a flow type is read with the table of the analysis, and a message prints its child
// 32 - `loop{..}` and `break`: the body of a `loop` is a code block in which nothing may fail, a `break` is held against
//      what is around it and names the `loop` it leaves, and a `return` under a `loop` reads it by the upload version of
//      the package. A tree has the node of each.
// 33 - a module in the message of a local's conflict is described with the package of the module it is in
// 35 - each use of a name is checked by the one function of each rule (DefinitionUseChecks.h): the package's dependency
//      (3507), the access (3593), deprecated, discontinued and experimental (2009, 3695, 2304), and a function that is an
//      attribute (3670). Each identifier of a qualifier and of the left of a dot is a use, and so is the type of a local.
// 37 - in the body of a function with type variables a name of one is the type variable, a local may have one in its type,
//      and the members of a value whose type is one are those of what it is bounded by. `X?` is a call of `operator'?'`.
//      A callee that is no function is the first argument of `operator'()'`, one that is a tuple is the element of it,
//      and a callee is read or written in part. `array{..}` is a CExprMakeArray of the join of its elements, `map{..}` a
//      CExprMakeMap of its pairs.
// 38 - `for`: its filters are a code block in a failure context and in a scope the body is in too, `X : Domain` over an
//      array, a map or a generator, `Key -> Value : Domain` and `X := A..B` each make the variables of the iteration,
//      whose types what is iterated gives, and the `for` is of the array of what its body is of. A range anywhere else is
//      reported. A skip in a `for` may skip what follows it, by the upload version of the package. A tree has the node of
//      each, and a data definition what it goes over.
// 39 - an identifier that means a class of the source below `attribute` is its class, and is reported where it is used as
//      no type, attribute or macro
// 40 - the root of an attribute with arguments: the context of an attribute, and its locals; an archetype that is an
//      attribute is analyzed, with what it reports of a value an attribute cannot have. The index of a tuple element that
//      is no integer literal is described of more kinds of node (GetErrorDesc)
// 41 - a function named where the result is used as an attribute is not asked whether it returns an attribute class
// 42 - a named value can fail where its value can
// 43 - a type that is called on a value, `c[X]`, `c(X)` and `int(X)`: a CExprInvokeType with the type that is written, with
//      what is reported of an argument the type does not take, of a cast that may fail where failure is not allowed, and
//      of what a cast that may fail can be of and to
// 44 - a parametric type that is called in a value, `p(int)`: the call is of the type of types an identifier of the class
//      has; `p(int){..}`, the archetype of an instance, whose first clause is the argument of the call; the member of an
//      instance an archetype gives has the instance's arguments in its type
// 45 - `T{}` of a type parameter and of a value whose type is a `concrete_subtype`: the archetype of a class that is
//      looked up at runtime, of the type the name is the type of; of a type variable that has no value at runtime, an error
// 46 - a type former as a value: `[]t`, `[k]t`, `?t`, `t->u`, `tuple(..)`, `generator(..)` and the subtype formers
// 47 - `type{..}` in the type of a local; `Inf` and `NaN`
// 48 - the type of a local that the type expression analysis has no type of is analyzed as an expression: a function,
//      what is no type, and a name of a local
// 49 - `case`: the value is kept in data with no name, in a scope of the `case`, and the arms are a chain of `if`, each of
//      the value compared with its pattern, a literal or an enumerator; `_` is the rest, and a `case` with no arm for the
//      rest fails. A tree has the node of each.
// 50 - a value with an error in it constrains the type required of it with the rest of its type, as the flow types of a
//      function called with it
// 51 - `spawn`, `sync`, `race`, `rush` and `branch`: each has its node, with the effects it requires and its scopes; a
//      block that is spawned is async or is reported; whether a loop is around is kept for `rush` and `branch`
// 52 - `profile`, in a package of a version that has the macro: its node, with its tag and its body, or what it reports
// 53 - `first(..){..}`, in a package of a version that has the macro: as `for`, with the type of its body and `decides`
// 54 - `X?`, `array{..}`, `map{..}` and the element of a tuple under a `spawn`, a `sync`, a `race`, a `rush` or a `branch`:
//      whether each is async
// 55 - a name nothing is found for is an error, with the hint of the modules that have the name and of the version it is
//      available from; a name no member of a module or of an enumeration has
// 56 - the qualifier of an identifier is analyzed before the name: what is reported of one that is an error, of `(super:)`
//      and `(local:)` with a qualifier or a context, of a qualifier on a built-in macro, `true`, `false`, `Self` and
//      `super`, of a built-in macro that is not called, and of a function that names itself with a class
// 57 - `.Length` of an array and of a map: a call of the function of the Verse module, with the context of the name
// 58 - an identifier that means a union of no function or a variant of one, and a variant that is called: the value of
//      the union
// 59 - `case` over a union: an arm whose pattern is a call has a scope, with the bindings of the pattern; the tag of the
//      value is compared with the variant, a value among the arguments with the payload or its element, and the bindings
//      are defined before the result of the arm
// 60 - the element of a tuple has its index
// 61 - `live`: a `live` and a `var live` local, with its pointer, its reference and the read of one, whose value is in a
//      scope of its own with the effects of a live value; `set live X = Value`; a `return` or a `break` may leave neither
//      value; `live` where it is no left side is an error. The value of a `live` definition of a module or a class.
// 62 - `await{..}` and `batch{..}`: the expressions of each are in a scope of their own, with the effects the macro allows,
//      and it has the type of the last one. A tree has the node of each: an `await` is async, a `batch` never is.
// 63 - `set X += Value` and the other compound assignments: a call of the functions of the operator's name, of the tuple
//      of the left side and the right side
// 64 - `set M[K] : false`: a call of the built-in function that removes a key of a map, with what is reported of a
//      value none can be removed from
// 65 - a member of a struct in a `var`: where the struct is written in place the context stays a reference and the
//      identifier is a reference of the member's types
// 66 - a member of a `var` whose type has a flow type, as an element of an array in a `var`: the type is constrained to
//      the reference of the member's scope
// 67 - `upon(..){..}` and `when(..){..}`: the first clause is in the scope of the macro and the second in a scope in it,
//      each with the effects the macro allows; its node has both, and the type is the task of the second clause or of `void`
// 68 - a `block{..}` that is a member of a class, struct or interface
// 69 - a root that is the default of a parameter: `Inf` and `NaN` in it, a parameter it names that is not before its own,
//      and the parameter is no definition a use is in
// 70 - a call of an extension method: the value before the dot, or `Self` where there is none, goes before the
//      arguments; an overload set may hold functions and extension methods; an unknown member and a set that no
//      argument matches name the module to use where one has an extension method of the name
// 71 - a variant of an instance of a parametric union: its type and its payload are the instance's, and an arm of a `case`
//      that names a wider instance is of the value's
// 72 - type arguments in a call of a union that is no parametric type
// 73 - `let` and `dictate` of another form than `let{..}` and `dictate{..}` report the form
// 74 - the attributes of a `return` and of a `break`; one with `ignore_unreachable` suppresses the warning of what follows it;
//      `@ignore_unreachable` on an arm of a `case` over an enumeration
// 75 - the attributes of a local definition; a definition whose left side cannot be defined
// 76 - `using{..}` in a function or a control scope, and the names found through its instance
// 77 - the type of a local tracks the deprecated definitions it names
// 78 - among the filters of an iteration: an arrow with a side that is no identifier, `(local:)` on the variable, and
//      `X := Value` of a package uploaded before `first`, whose value is analyzed before the variable is made; a use of a
//      key or a value of the unknown type; `local` that is no qualifier
// 79 - `for{..}` and `first{..}` with expressions: each expression between commas, or the last, that defines no variable
//      is the value of a local with a generated name, and the body is the name or the tuple of the names
// 80 - the generated name of a range, and of a package uploaded before `first`, is made after its value; a name generated
//      in the scope of a function with a `for{..}` or `first{..}` in a parameter is not handled
// 81 - a class, and a join of two, that flows into the flow type of a type variable satisfies what the class is castable
//      and concrete by; a message prints the type of a class alone with constraints
// 82 - a type alias as a value has the constraints of its type type: of an alias of a class what the class satisfies
//      where the alias is defined, with those of an alias it names, and none of an alias of any other type
// 83 - in a function with no return type a parameter is found, and the effects are those the function declares
// 84 - a constructor function is called as any function, and may not be where `dictates` is not allowed; the archetype
//      that is the body of one is analyzed
// 85 - an archetype of a type that is no one class, bounded by two classes of two definitions with a flow type of the
//      analysis in one, reports that the class is unknown where it is not concrete
// 86 - a type alias of a type that is no class, as a value, has the constraints of the alias its aliased expression
//      names; not handled where that is the name of data, or a call whose result is not the callee's own class or union
// 87 - a function written in a body: a local whose signature is FunctionSignatureQuery's and whose body is analyzed in
//      the tree of the root, with its own scope
// 88 - a function written in a body with no body, one whose name has `<public>` or `<internal>`, and one with a
//      parameter that has no name; a function literal is reported; `type{..}` of a function is a value
// 89 - a function written in a body may be `suspends`; `converges` on one with a body is reported
// 90 - the archetype of a built-in class, whose name is a class identifier where it is an attribute or the name of a macro
// 91 - a call that is an attribute, whose callee is not called; the archetype of an attribute class in a package
//      uploaded before attributes required `computes`
// 92 - reports the read of a member with accessors in the default of a member, and the removal of a key from a `var`
//      with accessors
// 93 - an identifier that means several functions and is not called, where an accessor attribute takes it, is a node of
//      the tree
// 94 - `InitializerSelf` is called, with what is reported of a use and of its type argument
// 95 - a `where` whose left hand side is no definition is an error
// 96 - a placeholder, `stub{..}`
// 97 - an argument of an archetype that is a block or a tuple
// 98 - `let{..}`, whose definitions are locals of the archetype it is an argument of
// 99 - a member of a `let` that is no definition is an error
// 100 - a type whose positive type is a type variable has no member; `super` as a value is the super class of the class
//      the function is in, and an error where there is none; a name made as that of a property hook is an unknown member
//      of a class with no `var` an attribute names the hook of
// 101 - a default of a parameter of the function of `type{_(..):t}` in the type of a local, where it is a literal, is
//      analyzed and takes the type of its parameter
// 102 - `void` in a type type of the type of an expression that a type is applied to is `true`
// 103 - two definitions that name one instance of a parametric type are not handled; the defaults of a `type{_(..):t}`
//      report nothing of its signature a second time; a name made as that of a property hook, with no context, is not
//      handled where a hook may exist
// 104 - a definition in a function whose qualifier is not `(local:)` and is reported, where nothing else has its name:
//      the glitch of the qualifier
// 105 - a binding as an argument of a union variant that is no pattern of a `case` is not made, nor is a local under it;
//      the annotation of a binding in a pattern that is no type is analyzed as an expression; the arm of a `case` over
//      a value that is no union has no scope; two patterns of a variant whose payloads have an `if`, a block with a
//      definition, a named argument, an array or an assignment are compared; a block that ends in an error is an error
//      where a type is expected
// 106 - a function written in a body with no return type whose body is a `class`, `struct` or `interface` macro, with
//       parameters `t:type`: the macro is reported; a use of such a function is not handled
// 107 - the access level attributes on the name of a function written in a body
// 108 - a name of functions that is used before a function of the root of that name is written means the others
// 109 - as 106 of an `enum`, a `union` and a `module` macro
// 110 - a local and a generated name written directly in the scope of a function written in a body
// 111 - a parameter of a function written in a body may have the name of a local the function sees
// 112 - a function written in a body whose name has the qualifier `(local:)`
// 113 - a parameter of a function written in a body that is a function of one parameter with no name
// 114 - as 113 of a function of no parameter and of several with no name
// 115 - a name means every function of the root of that name, wherever it is written: a use before each of them is an
//       unknown identifier, and a call before one of them is resolved by the others where it does not choose one of
//       those; a name of several functions, one of the root with no return type, is not handled; `(local:)` on a
//       function written in a body is checked as on a local
// 116 - a function written in the body of a function with no return type
// 117 - in a class that is written in the value domain of data of a module, a name of data that is initialized after that
//      data is reported
// 118 - a use of a definition with an attribute that is a call of a function that returns a class no test asks for
//       is handled; an archetype of an attribute class where it is no attribute is reported, but what a constructor
//       function returns
// 119 - a function written in a body with type variables, of a `where` and of explicit type parameters, and a return type
// 120 - a function written in a body with a parameter that is `?Name` or has a default, or with parameters in a tuple
// 121 - an error node of the desugarer stays an error; `X^` that is written; an identifier and the node of an operator
//       the desugarer made with no mapping, the `ToString` and the `+` of a string interpolation
// 122 - a binding with no type of its own in a pattern that names the union of the value has the type of the payload;
//       an arm of a `case` over a union with the `ignore_unreachable` attribute is not reported as unreachable; a name
//       that means a type alias of the unknown type
// 123 - a function written in a body with no return type, with type variables, whose body is a type expression, and a
//       use of it
// 124 - an identifier with attributes: of a function, what the analysis of each as one of an identifier reports; of what
//       is no function, the error that it has attributes
// 125 - an archetype in a default of a member of the class of a parametric type is not one of the class whose defaults are
//       initialized
// 126 - a call of a method with type variables of the class of a parametric type, on an instance
// 127 - data of a body whose type is a call of a type function written in the body, and an explicit type parameter of a
//       function written in a body with another bound than `type`
// 128 - an attribute on the name of a `var` is the error that it has attributes; a definition whose left side is any
//       other `set` is the error that the left side cannot be defined
// 129 - a function written in a body with type variables: a default of a parameter, and an explicit type parameter whose
//       bound is the name of an alias
// 130 - a pattern of a `case` has the type of its variant's payload only where its union's name means the union of the value
// 131 - in the class of a parametric type, a method of the class named with no context and `Self`
// 132 - a function written in a body: its parameters see its own type variables; a signature that names its function and
//       a type function made of itself are reported; a default that names its function is not handled
// 133 - a member a class has through a super type that is an instance of a parametric class, named with no context
// 134 - a callee that is no type of types and is below `type`, as a value of `false`, is cast to: its types are flow types
// 135 - a macro call as the value of data whose type is a flow type, of a call of a parametric type
// 136 - an archetype of the class of a function with no type variable in a default of a member of that class is one of
//       the class whose defaults are initialized
// 137 - a localized message: the identifiers the desugarer makes of it with unrestricted access, the string of its path,
//       and `localizes` on data and on a function written in a body
// 138 - a macro word that is an attribute of an expression is reported
// 139 - in a class that is written in the value domain of data of a module, a divergent call, an assignment and a `profile`
//       are in the default of that data; a local with a value there is not handled
// 140 - the attributes of a local written in the value of a data definition
// 141 - a function written in a body whose signature, or whose body with no return type, calls functions of the body
//       written before it as types
// 142 - a local with a context on its name, an extension field, is an error with no mapping, and no definition is made
// 143 - the access level of a local is read with a scope that is no class; a definition of a scoped level on a local is
//       an access level; a local of a `block` clause of a class has its attributes validated with the class
// 144 - a local whose type is a function with `reads` and that is no `var` is reported and is live; a use of data that is
//       live by its value domain is a read of a live definition
// 145 - data with no value in the scope of a `type{..}` or in a scope under one is no error; data of the scope of a
//       `type{..}` whose expression is the root is analyzed as a local is
// 146 - the function of a `type{..}` in a body may have a name of its own, as in a type expression
// 147 - an attribute of a local whose class is a class of the source that is no access level
// 148 - the scopes and locals under the operand of `^` are found
// 149 - a qualifier that is a name with a context the lookup finds no one definition of is analyzed as an expression,
//       and is the error that analysis reports
// 150 - the name of an innate macro of another upload version is looked up as any name
// 151 - a built-in class that is named as a value is reported as an attribute that is no class
// 152 - a definition directly in an attribute expression, in `type{..}` and on the left of a `where` there too, is an error
// 153 - in the body of a function with no return type and no parameter, a use of the function is of its type; a member
//       of a module that is no identifier of one, as an element of a tuple of modules
// 154 - the scopes and locals under the name of a macro call that is no identifier are found
// 155 - the scopes and locals under the context of a `using` in a body are found
// 156 - a qualifier that is not `(local:)` on the variable of an iteration is analyzed as that of a local is
// 157 - no local written under the argument of a call whose callee is an error is made
// 158 - `if`, `X^`, `for`, `first` and `case` under a root that is written where the type of a declaration is are
//       reported as not implemented there, and are an error
// 159 - a code block that is the argument of a call whose callee is an error is a node with no type
// 160 - a local whose value domain is an expression below every type of types has the two flow types of that expression
// 161 - a local of a value domain whose type is below every type of types, and whose name is written once
// 162 - a default that reads a member with an attribute of a class at or below `editable` or `editable_non_concrete` is reported
// 163 - `if`, `X^`, `for`, `first` and `case` are reported as not implemented in the body of a function with no return
//       type too, but under the value of a definition, the body of a function with a return type and a clause whose
//       result is not used; a use there of a local of that body with no type stated is reported and is of the unknown
//       type
// 164 - the scopes and locals under the value domain of a local are found
// 165 - a definition in `type{..}` that is no function is analyzed in the scope of the `type{..}`, and the macro is an error
// 166 - a member of a module under a compat constraint root is not handled where what a definition of its name constrains
//       is not known
// 167 - data with no value domain whose value is an error, written where a type is expected, is of the unknown type
// 168 - under a root written where the type of a declaration is, the value of a definition and a clause whose result is
//       not used are analyzed as in any body, and a use of a local with no type stated is reported as in the body of a
//       function with no return type; a `using` of such a local adds nothing
// 169 - a type parameter of a parametric type is a value in the bodies and defaults of its class, and `t{}` of one is
//       reported as not available at runtime
// 170 - a use of a function in a value written where a type of a declaration is, that closes a ring of types, is
//       reported on the function and is an error
// 171 - a `where` whose left side is a data definition of an int or a float is of the range its comparisons leave, and
//       `type{..}` of it is that type; of any other definition it is an error
// 172 - the name of the variable of an iteration may have a context and attributes, which are not read
// 173 - a local conflicts with the definition of a scoped level as with a class
// 174 - in the body of a function with a return type, a name of a module under a compat constraint root that a function
//       linked by its type has means what is left once that function is linked
// 175 - a member of a module with a qualifier is found with it, and one that is called means the extension methods of
//       its name too
// 176 - an instance at runtime of one of two classes, one of them made by a call of a parametric class
// 177 - the names of the entries of a `scoped{..}` on a local are checked as uses
// 178 - an explicit type parameter among several definitions a name means is a type
// 179 - in the body of a function with a return type, a name with a qualifier that a function linked by its type has
// 180 - a `scoped{..}` that is the body of a function is the class of that function, a scoped level
// 181 - a binding of an arm of `case` over a union whose annotation is of the unknown type and reports nothing is of
//       its payload, as one with no annotation
// 182 - an attribute that is a call is no `available` where the definitions a name may have meant are listed
// 183 - an entry of the `where` of a function written in a body that is no definition has no node
// 184 - the signature of a function written in a body reports a map key and an operand of a type former whose check
//       reads other definitions: a key that is a type variable, an operand that is an attribute class
// 185 - arithmetic of names and numbers written where the return type of a function written in a body is, is analyzed
//       as an expression in the function
// 186 - a qualifier whose name means more than one definition and none of them is an error with the glitch of it
// 187 - an identifier in a class whose extension field name is too long for a symbol is an error
// 188 - what is reported under the `+` of a string interpolation that has no mapping, on a node that has one
// 189 - a called name with a context whose extension field name is too long for a symbol is an error
// 190 - a macro call whose name means several functions, `event(){..}`: the call of the name chooses one by the first clause
// 191 - `castable_subtype` and `concrete_subtype` of a type variable in a body: the variable is what it is bounded by
// 192 - the enumerators of an enumeration that is no identifier of one, as a type alias of it
// 193 - a call of a constructor function in an archetype: of a function with type variables, and in the archetype of an
//       instance of a parametric class
// 194 - a qualifier on a name whose context is a value that is no class and no module
// 195 - a type alias as the qualifier of a name: the nominal type it names
// 196 - a function that names itself with a type alias as the qualifier
// 197 - the function of a parametric type as the qualifier of a member of an instance of it
// 198 - a type alias of the class of a function with no type variable as the qualifier of a name is not handled
// 199 - a function type in the type of a parameter or in the return type of the function of a `type{..}` or of a function
//       written in a body: its name is no use of that function's name, a default in it is no name of the signature, and
//       the defaults of its parameters are analyzed with the state of the body
// 200 - `set X[K] : false` on a weak map, which calls `RemoveWeakMapKey`, and on a `var` with accessors; not on a `var` of
//       a module or what is stored in one; the argument of `remover(..)` may name overloaded functions
// 201 - a `return` in the signature of a function, an `import` that is no member of a module, and `type{..}` in the
//       operand of a `using` of a module are reported; a value whose type has the unknown type in it denotes the unknown
//       type; a macro whose name is a call that chooses no function is an error
static constexpr uint32 GExpressionAnalysisVersion = 201;

void FAllowedEffects::AddAllowedEffects(const FEffectSet& Effects)
{
	AllowedEffects |= Effects;
	AllowedConstructorEffects |= Effects;
	if (AllowedEffects[EVerseEffect::Decides])
	{
		// As UpdateDecidesContext: it stays valid only while `decides` remains disabled
		DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	}
}

FAllowedEffects FAllowedEffects::Without(EVerseEffect Effect) const
{
	FAllowedEffects Result = *this;
	Result.AllowedEffects &= ~FEffectSet(Effect);
	Result.AllowedConstructorEffects &= ~FEffectSet(Effect);
	return Result;
}

void FAllowedEffects::RestrictAllowedEffects(const FEffectSet& Effects)
{
	AllowedEffects &= Effects;
	AllowedConstructorEffects &= Effects;
	if (AllowedEffects[EVerseEffect::Decides])
	{
		// As UpdateDecidesContext
		DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	}
}

FAllowedEffects FAllowedEffects::With(EVerseEffect Effect, bool bEnable) const
{
	FAllowedEffects Result = *this;
	Result.AllowedEffects = bEnable ? Result.AllowedEffects | FEffectSet(Effect) : Result.AllowedEffects & ~FEffectSet(Effect);
	Result.AllowedConstructorEffects = bEnable ? Result.AllowedConstructorEffects | FEffectSet(Effect) : Result.AllowedConstructorEffects & ~FEffectSet(Effect);
	if (Result.AllowedEffects[EVerseEffect::Decides])
	{
		// As UpdateDecidesContext
		Result.DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	}
	return Result;
}
FExprCtx FExprCtx::With(const FAllowedEffects& NewAllowedEffects) const
{
	FExprCtx Result = *this;
	bool bWasAllowed = false;
	bool bIsAllowed = false;
	if (!NewAllowedEffects.Allows(EVerseEffect::Decides, bIsAllowed) || (bIsAllowed && !AllowedEffects.Allows(EVerseEffect::Decides, bWasAllowed)))
	{
		Result.bFailureContextNotHandled = true;
	}
	else if (bIsAllowed && !bWasAllowed)
	{
		Result.ReturnContext |= EReturnContext::ReturnIsDisallowedDueToFailureContext;
	}
	Result.AllowedEffects = NewAllowedEffects;
	return Result;
}

FExprCtx FExprCtx::WithDecides() const
{
	return With(AllowedEffects.With(EVerseEffect::Decides).With(EVerseEffect::NoRollback, false).With(EVerseEffect::Suspends, false));
}

FExprCtx FExprCtx::WithResultIsUsed(const TQueryHandle<FType>& NewRequiredType) const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsUsed;
	Result.RequiredType = NewRequiredType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsDotted() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsDotted;
	Result.RequiredType = TQueryHandle<FType>();
	return Result;
}

FExprCtx FExprCtx::WithResultIsCalled() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsCalled;
	Result.RequiredType = TQueryHandle<FType>();
	return Result;
}

FExprCtx FExprCtx::WithResultIsCalledAsMacro(const FEffectSets& EffectSets) const
{
	FExprCtx Result = With(FAllowedEffects(EffectSets.Computes | EffectSets.Dictates));
	Result.ResultContext = EResultContext::ResultIsCalledAsMacro;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsUsedAsAttribute(const FEffectSets& EffectSets, const TQueryHandle<FType>& NewRequiredType) const
{
	FExprCtx Result = With(FAllowedEffects(EffectSets.Computes | EffectSets.Dictates));
	Result.ResultContext = EResultContext::ResultIsUsedAsAttribute;
	Result.RequiredType = NewRequiredType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsUsedAsQualifier(const FEffectSets& EffectSets) const
{
	FExprCtx Result = With(FAllowedEffects(EffectSets.Computes | EffectSets.Dictates));
	Result.ResultContext = EResultContext::ResultIsUsedAsQualifier;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithIsMapRemoval(bool bNewIsMapRemoval) const
{
	FExprCtx Result = *this;
	Result.bIsMapRemoval = bNewIsMapRemoval;
	return Result;
}

FExprCtx FExprCtx::WithAllowNonInvokedReferenceToOverloadedFunction(bool bAllow) const
{
	FExprCtx Result = *this;
	Result.bAllowNonInvokedReferenceToOverloadedFunction = bAllow;
	return Result;
}

FExprCtx FExprCtx::WithInReferenceableContext() const
{
	FExprCtx Result = *this;
	Result.bInReferenceableContext = true;
	return Result;
}

FExprCtx FExprCtx::WithInSetContext() const
{
	FExprCtx Result = *this;
	Result.bInSetContext = true;
	return Result;
}

FExprCtx FExprCtx::WithOuterIsAssignmentLhs(bool bNewOuterIsAssignmentLhs) const
{
	FExprCtx Result = *this;
	Result.bOuterIsAssignmentLhs = bNewOuterIsAssignmentLhs;
	return Result;
}

FExprCtx FExprCtx::WithResultIsIgnored() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsIgnored;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsReturned(const TQueryHandle<FType>& ReturnType, ETypeKind ReturnKind) const
{
	// If the return type is void or true (the unit type), allow nested returns since they can't disagree with the outer
	// return on the value being returned
	FExprCtx Result = *this;
	if (ReturnKind != ETypeKind::Void && ReturnKind != ETypeKind::True)
	{
		Result.ReturnContext = EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn;
	}
	Result.ResultContext = EResultContext::ResultIsReturned;
	Result.RequiredType = ReturnType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsIterated() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsIterated;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsSpawned(const TQueryHandle<FType>& NewRequiredType) const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsSpawned;
	Result.RequiredType = NewRequiredType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::AllowReturnFromLeadingStatementsAsSubexpressionOfReturn() const
{
	// Allow returns in statements that are subexpressions of another return, but precede any evaluation steps that
	// narrow the returned value
	FExprCtx Result = *this;
	if (EnumHasAnyFlags(ReturnContext, EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn) && ResultContext == EResultContext::ResultIsReturned)
	{
		Result.ReturnContext = ReturnContext & ~EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn;
	}
	return Result;
}

FExprCtx FExprCtx::WithResultIsUsedAsType(const FEffectSets& EffectSets, uint32 UploadedAtFNVersion) const
{
	FExprCtx Result = With(FAllowedEffects(EffectSets.Computes | EffectSets.Dictates));
	Result.ResultContext = EResultContext::ResultIsUsedAsType;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::TypeExpressionsRequireConverges(UploadedAtFNVersion))
	{
		Result = Result.With(FAllowedEffects(EffectSets.Converges | EffectSets.Dictates));
		Result.ReturnContext |= EReturnContext::ReturnIsDisallowedInTypePosition;
	}
	return Result;
}

// The words of the built-in macros the analysis reads, as _InnateMacros of the legacy analyzer
struct FExpressionWords
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString ArrayMacro;
	FOffsetString BlockMacro;
	FOffsetString DeferMacro;
	FOffsetString ExternalMacro;
	FOffsetString ForMacro;
	FOffsetString LoopMacro;
	FOffsetString MapMacro;
	FOffsetString OptionMacro;
	FOffsetString ScopedMacro;
	FOffsetString TypeMacro;
	FOffsetString UsingMacro;

	// The name of the type `logic`, which is no macro: `logic{..}` is the macro call of a type (IsLogicMacroCall)
	FOffsetString LogicType;

	// As Verse::Version::MapLiteralKeysHandleIterationAndFailure
	uint32 MapLiteralKeysHandleIterationAndFailureVersion = 0;
};
NESS_REFLECT_STRUCT(, FExpressionWords, void, ArrayMacro, BlockMacro, DeferMacro, ExternalMacro, ForMacro, LoopMacro, MapMacro, OptionMacro, ScopedMacro, TypeMacro, UsingMacro, LogicType, MapLiteralKeysHandleIterationAndFailureVersion);

// From the reserved symbols of the legacy compiler
static FExpressionWords MakeExpressionWords()
{
	using namespace VerseLegacy;

	FExpressionWords Words;
	Words.ArrayMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Array));
	Words.MapMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Map));
	Words.MapLiteralKeysHandleIterationAndFailureVersion = VerseLegacy::Verse::Version::MapLiteralKeysHandleIterationAndFailure;
	Words.BlockMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Block));
	Words.DeferMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Defer));
	Words.ExternalMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::External));
	Words.ForMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::For));
	Words.LoopMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Loop));
	Words.OptionMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Option));
	Words.ScopedMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Scoped));
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	Words.UsingMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Using));
	Words.LogicType = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Logic));
	return Words;
}

void AddExpressionAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GExpressionAnalysisVersion);
	Registration.AddData(MakeExpressionWords());

	AddReactiveAnalysis(Registration);

	// For the type of a local, and with it the lookup of an identifier and the relations of types
	AddTypeExpressionAnalysis(Registration);
	AddIdentifierAnalysis(Registration);
	AddDefinitionAnalysis(Registration);
	AddCallAnalysis(Registration);
	AddAssignmentAnalysis(Registration);
	AddCaseAnalysis(Registration);
	AddConcurrencyAnalysis(Registration);
	AddProfileAnalysis(Registration);
	AddControlFlowAnalysis(Registration);
	AddMacroFormAnalysis(Registration);
	AddWhereAnalysis(Registration);
}

FExprCtx FExprCtx::WithOuterIsDefaultInitializer(uint32 UploadedAtFNVersion) const
{
	// As WithOuterIsDefaultInitializer (LSA:1088-1104). `reads` stays, as floating point math has it too.
	FExprCtx Result = *this;
	const FEffectSet ReadsAndDictates = FEffectSet(EVerseEffect::Reads) | FEffectSet(EVerseEffect::Dictates);
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::FixAllowReadsInComputesDefaultExpressions(UploadedAtFNVersion))
	{
		Result.AllowedEffects.IntersectAllowedEffects(ReadsAndDictates);
	}
	else
	{
		Result.AllowedEffects.SetAllowedEffects(ReadsAndDictates);
	}
	Result.AllowedEffects.DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	return Result;
}

FExprCtx MakeDefaultExprCtx(IQueryContext& Context)
{
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	FExprCtx ExprCtx;
	ExprCtx.AllowedEffects = FAllowedEffects(EffectSets.Computes | EffectSets.Dictates);
	return ExprCtx;
}

bool GetMemberContext(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FExprCtx& OutExprCtx, TQueryHandle<FDefinition>& OutSelf)
{
	const FScope& ScopeData = *Scope.Get();
	OutSelf = TQueryHandle<FDefinition>();
	switch (ScopeData.Kind)
	{
	case EScopeKind::Snippet:
	case EScopeKind::ModulePart:
		OutExprCtx = MakeDefaultExprCtx(Context).With(Context.Execute(BuiltInTableQuery).Get()->EffectSets.ModuleDefault);
		return true;
	case EScopeKind::Class:
	{
		const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, ScopeData.Type).Get();
		if (!Specifiers.bClass)
		{
			return false;
		}

		// The effects of the context the class is analyzed in are replaced.
		// TODO: what else that context has, of the class of a parametric type the context of the function's body, as its
		// return context: with the first node that reads one of them
		OutExprCtx = MakeDefaultExprCtx(Context).With(FAllowedEffects(Specifiers.ConstructorEffects));
		OutSelf = ScopeData.Type;
		return true;
	}
	case EScopeKind::Function:
		// TODO: a definition of a function's scope, whose context is the body's, as is the context around a class written
		// in a function (the Class case starts from the default): with the locals of a body. The body of a function
		// written there keeps the loop and the breakable of that context (bInLoop, Breakable).
		return false;
	case EScopeKind::Program:
	case EScopeKind::CompatConstraintRoot:
	case EScopeKind::Enumeration:
	case EScopeKind::Union:
		// No definition with a root is a member of one
		break;
	}
	return false;
}

bool IsExternalPackage(const FScope& Scope)
{
	return !Scope.Package.Identity.IsZero() && Scope.Package.Get()->Settings.Get()->Settings._Role == VerseLegacy::EPackageRole::External;
}

void DiscardRoot(FAnalyzedExpression& Tree, FGlitchList& Glitches)
{
	Tree = FAnalyzedExpression();
	Glitches = FGlitchList();
}

VerseInc::SAstNodeId GetSourceId(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	return MakeAstNodeRef(Analysis.Owner, Node).Id;
}

int32 GetPosition(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	// What is under a node follows it in the tree's nodes
	const VerseInc::SAstTree& Ast = Analysis.Owner.Member.Get()->Ast;
	const int32 OwnerIndex = Ast.FindNodeIndex(Analysis.Owner.Id);
	check(OwnerIndex != INDEX_NONE);
	int32 NodeIndex = OwnerIndex;
	while (NodeIndex < Ast.Nodes.Num() && Ast.Nodes[NodeIndex] != &Node)
	{
		++NodeIndex;
	}
	check(NodeIndex < Ast.Nodes.Num());
	return NodeIndex - OwnerIndex;
}

bool IsMapped(const VerseInc::CExpressionBase& Node)
{
	return !Node.GetMappedVstNode().Member.IsNullOrEmpty();
}

int32 AddError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	return Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, Node), true, TQueryHandle<FType>());
}

const FOffsetString& GetFunctionName(const FDefinition& Function)
{
	return IsBuiltIn(Function) ? Function.BuiltIn.Get()->Name : Function.Name;
}

bool IsSubscriptCall(FExpressionAnalysis& Analysis, int32 Node, int32& OutContainer)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	if (Tree.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return false;
	}
	const FAnalyzedInvocation& Invocation = Tree.GetInvocation(Node);
	if (Invocation.Callee == -1 || Tree.Nodes[Invocation.Callee].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function)
	{
		return false;
	}

	// The function's name and its own signature, of a built-in function and of one of the source
	const TQueryHandle<FDefinition>& FunctionHandle = Tree.GetIdentifier(Invocation.Callee).Definition;
	const FDefinition& Function = *FunctionHandle.Get();
	if (GetFunctionName(Function) != Analysis.Context.GetQueryData<FOperatorNames>()->Call)
	{
		return false;
	}
	TQueryHandle<FType> ParamType;
	if (IsBuiltIn(Function))
	{
		if (Function.BuiltIn.Get()->Signature.Params.Num() != 2)
		{
			return false;
		}
		ParamType = GetNormalType(Analysis, GetNormalType(Analysis, Function.BuiltIn.Get()->Signature.FunctionType.Get()->ParamsType).Get()->As<FTupleType>()->Elements[0]);
	}
	else
	{
		const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, FunctionHandle).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.Params.Num() != 2)
		{
			return false;
		}
		ParamType = GetNormalType(Analysis, Signature.Params[0].PositiveType);
	}
	const FReferenceType* ParamReferenceType = ParamType.Get()->As<FReferenceType>();
	const TQueryHandle<FType> ReferenceValueType = ParamReferenceType != nullptr ? GetNormalType(Analysis, ParamReferenceType->PositiveValueType) : ParamType;
	const ETypeKind ReferenceValueKind = ReferenceValueType.Get()->Kind;
	if (ReferenceValueKind != ETypeKind::Array && ReferenceValueKind != ETypeKind::Map)
	{
		return false;
	}

	// Non-function callees were rewritten from <expr>[<args>] to operator'()'[<expr>, (args)], so the indexed container is
	// the first element of the argument tuple
	check(Tree.Nodes[Invocation.Argument].GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple && !Tree.GetChildren(Invocation.Argument).IsEmpty());
	OutContainer = Tree.GetChildren(Invocation.Argument)[0];
	return true;
}

// As GetDecidesGlitchSubject (LSA:8558-8620), of TreeNode, a node of the tree, or -1 of none. Empty of a node with no subject.
// ConversionTarget: the code of the type a call of a type converts to, null of any other node.
static uLang::CUTF8String GetDecidesGlitchSubject(FExpressionAnalysis& Analysis, int32 TreeNode, const uLang::CUTF8String* ConversionTarget)
{
	if (ConversionTarget != nullptr)
	{
		return uLang::CUTF8String("`%s` type conversion", ConversionTarget->AsCString());
	}

	const VerseInc::EAstNodeType NodeType = TreeNode != -1 ? Analysis.Tree.Nodes[TreeNode].GetNodeType() : VerseInc::EAstNodeType::Error_;
	if (NodeType == VerseInc::EAstNodeType::Invoke_QueryValue)
	{
		return "`?` query";
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_Comparison)
	{
		return uLang::CUTF8String("`%s` comparison", VerseInc::CExprComparison::OpAsCode(static_cast<VerseInc::CExprComparison::EOp>(Analysis.Tree.GetInvocation(TreeNode).Op)));
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_LogicalNot)
	{
		return "`not` expression";
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_ShortCircuitAnd)
	{
		return "`and` expression";
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_BinaryArithmetic
		&& static_cast<VerseInc::CExprBinaryArithmetic::EOp>(Analysis.Tree.GetInvocation(TreeNode).Op) == VerseInc::CExprBinaryArithmetic::EOp::Div)
	{
		return "division";
	}
	if (NodeType != VerseInc::EAstNodeType::Invoke_BinaryArithmetic && NodeType != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return uLang::CUTF8String();
	}
	// A call with no callee is under an error alone
	const FAnalyzedInvocation& Invocation = Analysis.Tree.GetInvocation(TreeNode);
	check(Invocation.Callee != -1);
	const FDefinition* CalleeFunction =
		Analysis.Tree.Nodes[Invocation.Callee].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function ? Analysis.Tree.GetIdentifier(Invocation.Callee).Definition.Get() : nullptr;
	const bool bCallOperator = CalleeFunction != nullptr && GetFunctionName(*CalleeFunction) == Analysis.Context.GetQueryData<FOperatorNames>()->Call;

	int32 Container = -1;
	if (IsSubscriptCall(Analysis, TreeNode, Container) && !Analysis.Tree.Nodes[Container].ResultType.IsNullOrEmpty())
	{
		const TQueryHandle<FType> ContainerType = GetNormalType(Analysis, Analysis.Tree.Nodes[Container].ResultType);
		const FReferenceType* ContainerReferenceType = ContainerType.Get()->As<FReferenceType>();
		const ETypeKind DecayedContainerKind = ContainerReferenceType != nullptr ? GetNormalType(Analysis, ContainerReferenceType->PositiveValueType).Get()->Kind : ContainerType.Get()->Kind;
		if (DecayedContainerKind == ETypeKind::Array)
		{
			return "array access";
		}
		if (DecayedContainerKind == ETypeKind::Map)
		{
			return "map access";
		}
	}
	if (CalleeFunction != nullptr && !bCallOperator)
	{
		return uLang::CUTF8String("call to `%s`", GetFunctionName(*CalleeFunction).AsCString());
	}
	return "call";
}

// As TryEmitNiceDecidesErrorMessage (LSA:8622-8691): false if it reports nothing
static bool TryEmitNiceDecidesErrorMessage(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, int32 TreeNode, const uLang::CUTF8String* ConversionTarget,
	EDecidesContext DecidesContext)
{
	const uLang::CUTF8String Subject = GetDecidesGlitchSubject(Analysis, TreeNode, ConversionTarget);
	if (Subject.IsEmpty())
	{
		return false;
	}

	const auto AppendFailureNotAllowedGlitch = [&Analysis, &Node, &Subject](const char* Where)
	{
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
			uLang::CUTF8String("This %s can fail, but failure is not allowed in %s. Move this %s into a failure context, such as an `if` condition.", Subject.AsCString(), Where,
				Subject.AsCString()));
		return true;
	};

	switch (DecidesContext)
	{
	case EDecidesContext::DecidesIsNotForbidden:
		// `decides` was forbidden by a construct that doesn't record itself in DecidesContext, so no specific suggestion
		// can be made; fall back to the generic message
		return false;
	case EDecidesContext::DecidesForbiddenByLoopBody:
		return AppendFailureNotAllowedGlitch("the body of a `loop`");
	case EDecidesContext::DecidesForbiddenByDeferBody:
		return AppendFailureNotAllowedGlitch("the body of a `defer`");
	case EDecidesContext::DecidesForbiddenBySpawnBody:
		return AppendFailureNotAllowedGlitch("the body of a `spawn`");
	case EDecidesContext::DecidesForbiddenByBranchBody:
		return AppendFailureNotAllowedGlitch("the body of a `branch`");
	case EDecidesContext::DecidesForbiddenByFunction:
	{
		if (Analysis.Function.Identity.IsZero())
		{
			return false;
		}
		const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Analysis.Function).Get();
		if (!Signature.HasParams())
		{
			return false;
		}

		// Suggesting `<decides>` on a `<suspends>` function would be wrong: the two effects are mutually exclusive
		const FEffectSet EnclosingEffects = Signature.Effects;
		if (EnclosingEffects[EVerseEffect::Decides] || EnclosingEffects[EVerseEffect::Suspends])
		{
			return false;
		}
		const char* FunctionName = Analysis.Function.Get()->Name.AsCString();
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
			uLang::CUTF8String("This %s can fail, but `%s` does not have the `<decides>` effect. Add `<decides>` to `%s`, or move this %s into a failure context, such as an `if` condition.",
				Subject.AsCString(), FunctionName, FunctionName, Subject.AsCString()));
		return true;
	}
	}
	checkNoEntry();
	return false;
}

// Whether `decides` is the one effect of RequiredEffects that AllowedEffects has not
static bool IsDecidesAloneMissing(const FEffectSet& RequiredEffects, const FEffectSet& AllowedEffects)
{
	return RequiredEffects[EVerseEffect::Decides] && !AllowedEffects[EVerseEffect::Decides] && AllowedEffects.HasAll(RequiredEffects & ~FEffectSet(EVerseEffect::Decides));
}

void ReportMissingEffects(FGlitchList& Glitches, const FBuiltInTable& Table, const VerseInc::CExpressionBase& Node, FEffectSet RequiredEffects, const FEffectSet& AllowedEffects,
	const char* RequiredEffectSourceString, const char* AllowedEffectSourceString, VerseLegacy::EDiagnostic Diagnostic)
{
	if (IsDecidesAloneMissing(RequiredEffects, AllowedEffects))
	{
		ReportGlitch(Glitches, Node, Diagnostic,
			uLang::CUTF8String("This %s has the 'decides' effect, which is not allowed by %s. "
				"The 'decides' effect indicates that the %s might fail, and so must occur in a failure context that will handle the failure. "
				"Some examples of failure contexts are the condition clause of an 'if', the left operand of 'or', or the clause of the 'logic' macro.",
				RequiredEffectSourceString, AllowedEffectSourceString, RequiredEffectSourceString));
		return;
	}

	TArray<const char*> MissingEffectNames;

	// If all of the sub-effects of transacts are required, then check for it as a whole
	const FEffectSet& Transacts = Table.EffectSets.Transacts;
	if (RequiredEffects.HasAll(Transacts))
	{
		if (!AllowedEffects.HasAll(Transacts))
		{
			MissingEffectNames.Add("transacts");
		}
		RequiredEffects &= ~Transacts;
	}

	// Check that each required effect is allowed
	for (int32 Index = 0; Index < EVerseEffectNum; ++Index)
	{
		const EVerseEffect Effect = static_cast<EVerseEffect>(Index);
		if (RequiredEffects[Effect] && !AllowedEffects[Effect])
		{
			MissingEffectNames.Add(ToString(Effect));
		}
	}

	if (MissingEffectNames.Num() == 1)
	{
		ReportGlitch(Glitches, Node, Diagnostic,
			uLang::CUTF8String("This %s has the '%s' effect, which is not allowed by %s.", RequiredEffectSourceString, MissingEffectNames[0], AllowedEffectSourceString));
	}
	else if (MissingEffectNames.Num() > 0)
	{
		uLang::CUTF8StringBuilder MissingEffectListBuilder;
		for (const char* MissingEffectName : MissingEffectNames)
		{
			MissingEffectListBuilder.Append("\n    ");
			MissingEffectListBuilder.Append(MissingEffectName);
		}
		ReportGlitch(Glitches, Node, Diagnostic,
			uLang::CUTF8String("This %s has effects that are not allowed by %s:%s", RequiredEffectSourceString, AllowedEffectSourceString, MissingEffectListBuilder.AsCString()));
	}
}

// The glitch of RequireEffects (LSA:8730-8796): those of RequiredEffects that AllowedEffects has not, reported on Node, which
// is null of a node of the tree with no mapping. TreeNode: the node of the tree, or -1 of none. ConversionTargetType: as
// that of RequireEffects, null of none. False if not handled.
static bool ReportEffectsNotAllowed(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase* Node, int32 TreeNode, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString, const TQueryHandle<FType>& ConversionTargetType = TQueryHandle<FType>())
{
	FEffectSet Allowed;
	if (!AllowedEffects.GetAllowedEffects(Allowed))
	{
		// No effect is required whatever is allowed. Any other set is held against effects that are not known.
		return RequiredEffects == FEffectSet();
	}
	if (Allowed.HasAll(RequiredEffects))
	{
		return true;
	}
	if (Node == nullptr)
	{
		// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
		return false;
	}

	// Produce a more helpful error if the decides effect is missing, since the generic error message is confusing for new users
	const bool bDecidesAloneMissing = IsDecidesAloneMissing(RequiredEffects, Allowed);
	uLang::CUTF8String ConversionTarget;
	if (bDecidesAloneMissing && !ConversionTargetType.IsNullOrEmpty())
	{
		const TQueryHandle<FType> PrintedTargetType = GetPrintedType(Analysis, ConversionTargetType);
		if (PrintedTargetType.IsNullOrEmpty())
		{
			// TODO: the code of a type that is not handled (IsCodeNotHandled)
			return false;
		}
		ConversionTarget = AsCode(Analysis.Context, *PrintedTargetType.Get());
	}
	if (!bDecidesAloneMissing
		|| !TryEmitNiceDecidesErrorMessage(Analysis, *Node, TreeNode, ConversionTargetType.IsNullOrEmpty() ? nullptr : &ConversionTarget, AllowedEffects.DecidesContext))
	{
		ReportMissingEffects(Analysis.Glitches, *Analysis.Context.Execute(BuiltInTableQuery).Get(), *Node, RequiredEffects, Allowed, RequiredEffectSourceString, "its context",
			VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed);
	}
	return true;
}

bool RequireEffects(FExpressionAnalysis& Analysis, int32 Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects, const char* RequiredEffectSourceString)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion))
	{
		return true;
	}

	FAnalyzedNode& Analyzed = Analysis.Tree.Nodes[Node];
	Analyzed.Effects |= RequiredEffects;
	return ReportEffectsNotAllowed(Analysis, Analyzed.bMapped ? Analysis.Tree.GetSource(Node) : nullptr, Node, RequiredEffects, AllowedEffects, RequiredEffectSourceString);
}

bool RequireEffects(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion))
	{
		return true;
	}
	return ReportEffectsNotAllowed(Analysis, &Node, -1, RequiredEffects, AllowedEffects, RequiredEffectSourceString);
}

bool RequireEffects(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString, const TQueryHandle<FType>& ConversionTargetType)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion))
	{
		return true;
	}
	return ReportEffectsNotAllowed(Analysis, &Node, -1, RequiredEffects, AllowedEffects, RequiredEffectSourceString, ConversionTargetType);
}

// As AnalyzeNumberLiteral (LSA:12569-12673). bIsNegative: a `-` is folded into the literal.
static bool AnalyzeNumberLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprNumber& Number, bool bIsNegative, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	FAnalyzedNumber Value;
	TQueryHandle<FType> Type;
	if (Number._bIsFloat)
	{
		if (Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::F64)
		{
			// The other message is of a float with no format, a rational. The parser makes none.
			check(Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::Unspecified);
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Unsupported float format, only 'f64' is supported");
			OutNode = AddError(Analysis, Number);
			return true;
		}
		if (Number._bFloatOutOfRange)
		{
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_FloatLiteralOutOfRange, "Float literal must be smaller than 1.7976931348623158e+308.");
			OutNode = AddError(Analysis, Number);
			return true;
		}

		Value.bFloat = true;
		Value.FloatValue = bIsNegative ? -Number._FloatValue : Number._FloatValue;
		Type = Context.Execute(FloatTypeQuery, GetFloatTypeBound(Value.FloatValue), GetFloatTypeBound(Value.FloatValue));
	}
	else
	{
		// Before the range check
		if (Number._bLegacyOctalUsed)
		{
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedOctalLiteral);
		}

		// The negative side has one more
		const uint64 MaxMagnitude = static_cast<uint64>(MAX_int64) + (bIsNegative ? 1 : 0);
		if (Number._bOverflowed || Number._Magnitude > MaxMagnitude)
		{
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_IntegerLiteralOutOfRange,
				uLang::CUTF8String("Integer literal must be in the range %lld to %lld.", static_cast<long long>(MIN_int64), static_cast<long long>(MAX_int64)));
			OutNode = AddError(Analysis, Number);
			return true;
		}

		Value.IntValue = static_cast<int64>(bIsNegative ? ~Number._Magnitude + 1 : Number._Magnitude);
		const FIntBound Bound{true, Value.IntValue};
		Type = Context.Execute(IntTypeQuery, Bound, Bound);
	}

	// The literal stays where it is, with its mapping
	OutNode = Analysis.Tree.AddNumber(GetSourceId(Analysis, Number), true, Type, Value);
	return true;
}

// As AnalyzeCharLiteral (LSA:12676-12691)
static bool AnalyzeCharLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprChar& CharLiteral, int32& OutNode)
{
	check(CharLiteral._Type == VerseInc::CExprChar::EType::UTF8CodeUnit || CharLiteral._Type == VerseInc::CExprChar::EType::UnicodeCodePoint);
	const ETypeKind Kind = CharLiteral._Type == VerseInc::CExprChar::EType::UTF8CodeUnit ? ETypeKind::Char8 : ETypeKind::Char32;

	// The literal stays where it is, with its mapping. Its code point is the desugared node's.
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Char, GetSourceId(Analysis, CharLiteral), true, Analysis.Context.Execute(GlobalTypeQuery, Kind));
	return true;
}

// As AnalyzeStringLiteral (LSA:12694-12698)
static bool AnalyzeStringLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprString& StringLiteral, int32& OutNode)
{
	// The literal stays where it is, with its mapping. Its text is the desugared node's.
	const TQueryHandle<FType> StringAliasType = Analysis.Context.Execute(BuiltInTableQuery).Get()->StringAliasType;
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_String, GetSourceId(Analysis, StringLiteral), true, StringAliasType);
	return true;
}

// As AnalyzePathPlusSymbol (LSA:11889-11905)
static bool AnalyzePathPlusSymbol(FExpressionAnalysis& Analysis, const VerseInc::CExprPathPlusSymbol& PathPlusSymbol, int32& OutNode)
{
	// As GetScopePath of the scope the analysis is in: the logical scopes alone, so of the scopes of the root those of the
	// functions written in it
	uLang::CUTF8String LocalPath;
	for (int32 Scope = Analysis.CurrentScope; Scope != -1; Scope = Analysis.Tree.Scopes[Scope].Parent)
	{
		if (Analysis.Tree.Scopes[Scope].bType)
		{
			// TODO: in a `type{..}`
			return false;
		}
		if (!Analysis.Tree.Scopes[Scope].Function.Identity.IsZero())
		{
			LocalPath = uLang::CUTF8String("/%s%s", Analysis.Tree.Scopes[Scope].Function.Get()->Name.AsCString(), LocalPath.AsCString());
		}
	}

	// A string takes its place, with its mapping: the path of the scope, and the symbol
	const uLang::CUTF8String ScopePath("%s%s", GetScopePath(Analysis.Scope).AsCString(), LocalPath.AsCString());
	const uLang::CUTF8String String =
		PathPlusSymbol._Symbol.IsNull() ? ScopePath : uLang::CUTF8String("%s/%s", ScopePath.AsCString(), uLang::CUTF8String(PathPlusSymbol._Symbol.GetText()).AsCString());
	OutNode = Analysis.Tree.AddString(GetSourceId(Analysis, PathPlusSymbol), IsMapped(PathPlusSymbol), Analysis.Context.Execute(BuiltInTableQuery).Get()->StringAliasType, String);
	return true;
}

// As AnalyzePathLiteral (LSA:12701-12709)
static bool AnalyzePathLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprPath& PathLiteral, const FExprCtx& ExprCtx, int32& OutNode)
{
	if (ExprCtx.ResultContext != EResultContext::ResultIsImported && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsQualifier)
	{
		ReportGlitch(Analysis.Glitches, PathLiteral, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Path literals are only implemented for use as a qualifier, or as an argument to the using macro or import function.");
	}

	// The literal stays where it is, with its mapping. Its path is the desugared node's.
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Path, GetSourceId(Analysis, PathLiteral), true, Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Path));
	return true;
}

bool ValidateMacroForm(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::ESimpleMacroForm AllowedForms)
{
	VerseLegacy::EDiagnostic Glitch{};
	if (VerseInc::ValidateMacroForm(MacroCall, AllowedForms, VerseInc::EMacroClauseTag::None, Glitch))
	{
		return true;
	}
	ReportGlitch(Analysis.Glitches, MacroCall, Glitch, Glitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
	return false;
}

// As AnalyzeMacroCall_External (LSA:17613-17628)
static bool AnalyzeMacroCall_External(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (!IsExternalPackage(*Analysis.Scope.Get()) && !ExprCtx.bAllowExternalMacroCallInNonExternalRole)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExternalNotAllowed);
	}

	// The CExprExternal takes the place of the macro call, with its mapping. Its type is `false` (CExprExternal::CExprExternal).
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::External, GetSourceId(Analysis, MacroCall), true, Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::False));
	return true;
}

bool IsControlScope(const FExpressionAnalysis& Analysis)
{
	return Analysis.CurrentScope != -1 ? !Analysis.Tree.Scopes[Analysis.CurrentScope].bType : Analysis.Scope.Get()->Kind == EScopeKind::Function;
}

bool IsInsideTypeScope(const FExpressionAnalysis& Analysis)
{
	for (int32 Scope = Analysis.CurrentScope; Scope != -1; Scope = Analysis.Tree.Scopes[Scope].Parent)
	{
		if (Analysis.Tree.Scopes[Scope].bType)
		{
			return true;
		}
	}
	return Analysis.bTypeScopeRoot;
}

bool IsDirectlyInAttribute(const FExpressionAnalysis& Analysis)
{
	return !Analysis.AttributeScope.Identity.IsZero() && (Analysis.CurrentScope == -1 || Analysis.Tree.Scopes[Analysis.CurrentScope].bType);
}

bool IsModuleUsingOperand(const FExpressionAnalysis& Analysis)
{
	if (!Analysis.AttributeScope.Identity.IsZero() || !IsModuleOrSnippet(*Analysis.Scope.Get()))
	{
		return false;
	}
	const VerseInc::CExpressionBase* Owner = Analysis.Owner.Get();
	return Owner != nullptr && Owner->GetNodeType() == VerseInc::EAstNodeType::MacroCall
		&& VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(*Owner).Name(), Analysis.Context.GetQueryData<FExpressionWords>()->UsingMacro);
}

bool EnclosingScopeIsNotControl(const TQueryHandle<FDefinition>& Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	return !IsLocal(Declaration) && Declaration.Scope.Get()->Kind != EScopeKind::Function;
}

bool IsInDataOfNoControlScope(const FExpressionAnalysis& Analysis)
{
	return Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl) || !GetDataAroundScope(Analysis.Context, Analysis.Scope).Identity.IsZero();
}

bool EnterControlScope(FExpressionAnalysis& Analysis, const VerseInc::SAstNodeId& Source, int32& OutScope)
{
	// TODO: a scope the collection made none of: one of a node the analysis comes to another way than CollectLocals walks
	OutScope = Analysis.Tree.FindScope(Analysis.CurrentScope, Source);
	return OutScope != -1;
}

// Whether MacroCall is the call of the built-in macro Word: its name is the word, with no qualifier and no context
static bool IsMacroCallOf(const VerseInc::CExprMacroCall& MacroCall, const FOffsetString& Word)
{
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
	return !Identifier.Context() && !Identifier.Qualifier() && Identifier._Symbol.GetText() == Word.ToStringView();
}

bool IsTypeWord(IQueryContext& Context, const VerseInc::CExpressionBase& Node)
{
	return VerseInc::IsPlainIdentifier(Node, Context.GetQueryData<FExpressionWords>()->TypeMacro);
}

bool IsLogicMacroCall(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	return IsMacroCallOf(MacroCall, Context.GetQueryData<FExpressionWords>()->LogicType);
}

bool HasBraceIteration(IQueryContext& Context, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Node);
		if (MacroCall.Clauses().Num() == 1 && (IsMacroCallOf(MacroCall, Context.GetQueryData<FExpressionWords>()->ForMacro) || IsMacroCallOf(MacroCall, GetFirstMacroWord(Context))))
		{
			return true;
		}
	}

	bool bFound = false;
	Node.VisitChildrenLambda([&Context, &bFound](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bFound = bFound || HasBraceIteration(Context, Child);
	});
	return bFound;
}

// The scopes, the locals and the `using`s of Node and of what is under it, into the tree. Scope: the scope Node is written
// in, a scope of the tree or -1. bDefaultInitializer: the value of a definition under it is in a scope of its own.
// It goes where the analysis goes, by the syntax alone: a scope is made where AnalyzeCodeBlock and
// AnalyzeDataDefinitionValue enter one, a local where AnalyzeDefinition makes one. Under a node that is not analyzed
// nothing is collected.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void CollectLocals(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, int32 Scope, bool bDefaultInitializer)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FExpressionWords& Words = *Analysis.Context.GetQueryData<FExpressionWords>();
	// The scope of a `type{..}` whose expression the root is has its definitions as a control scope has
	const bool bControlScope = Scope != -1 || Analysis.Scope.Get()->Kind == EScopeKind::Function || Analysis.bTypeScopeRoot;

	// A root that is a member of a class and the value of no definition
	const bool bClassBlockClause = Scope == -1 && Analysis.Scope.Get()->Kind == EScopeKind::Class && Analysis.DataMembers.IsEmpty();

	const auto CollectChildren = [&Analysis, bDefaultInitializer](const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Children, int32 ChildScope)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Child : Children)
		{
			CollectLocals(Analysis, *Child, ChildScope, bDefaultInitializer);
		}
	};

	// As AnalyzeMacroCall_Option and AnalyzeMacroCall_Logic: the scope of the macro, and in it the clause as
	// AnalyzeMacroClauseAsExpression analyzes it, a code block in a scope of its own
	const auto CollectClauseAsExpression = [&Analysis, &Tree, &Node, &CollectChildren, Scope](const VerseInc::CExprMacroCall::CClause& Clause)
	{
		const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Node);
		const int32 MacroScope = Tree.AddScope(Scope, Source);
		CollectChildren(Clause.Exprs(), IsMacroClauseCodeBlock(Clause) ? Tree.AddScope(MacroScope, Source) : MacroScope);
	};

	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Flow_CodeBlock:
		CollectChildren(static_cast<const VerseInc::CExprCodeBlock&>(Node).GetSubExprs(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)));
		break;
	case VerseInc::EAstNodeType::MacroCall:
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Node);
		if (MacroCall.Name()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// A name that is no identifier is analyzed first, in the scope the macro is in (AnalyzeMacroCall, LSA:20399)
			CollectLocals(Analysis, *MacroCall.Name(), Scope, bDefaultInitializer);
		}
		VerseLegacy::EDiagnostic Glitch{};
		if (IsMacroCallOf(MacroCall, Words.ArrayMacro))
		{
			// As AnalyzeMacroCall_Array: the elements are analyzed in the scope the macro is in, where the form is `array{..}`
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Scope);
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.MapMacro))
		{
			// As AnalyzeMacroCall_Map: the key and the value of each pair are analyzed in the scope the macro is in, where the
			// form is `map{..}`. What is no pair is not analyzed.
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Pair : MacroCall.Clauses()[0].Exprs())
				{
					if (Pair->GetNodeType() == VerseInc::EAstNodeType::Literal_Function)
					{
						const VerseInc::CExprFunctionLiteral& PairLiteral = static_cast<const VerseInc::CExprFunctionLiteral&>(*Pair);
						CollectLocals(Analysis, *PairLiteral.Domain(), Scope, bDefaultInitializer);
						CollectLocals(Analysis, *PairLiteral.Range(), Scope, bDefaultInitializer);
					}
				}
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.BlockMacro))
		{
			// As AnalyzeMacroCall_Block: the clause is a code block where the form is `block{..}` and the scope a control scope
			// or a class
			if ((bControlScope || bClassBlockClause) && VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)));
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.DeferMacro) || IsMacroCallOf(MacroCall, Words.LoopMacro))
		{
			// As AnalyzeMacroCall_Defer and AnalyzeMacroCall_Loop: the clause is a code block where the form is `defer{..}`
			// or `loop{..}`
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)));
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.OptionMacro) || IsLogicMacroCall(Analysis.Context, MacroCall))
		{
			// The clause of `option{..}` and of `logic{..}` is analyzed where the form is one clause that is not empty.
			// Before the archetype below, which a `logic{..}` is not.
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch) && !MacroCall.Clauses()[0].Exprs().IsEmpty())
			{
				CollectClauseAsExpression(MacroCall.Clauses()[0]);
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.ForMacro))
		{
			CollectIterationLocals(Analysis, MacroCall, Scope, bDefaultInitializer, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (const EReactiveMacro ReactiveMacro = GetReactiveMacro(Analysis.Context, MacroCall, Analysis.UploadedAtFNVersion); ReactiveMacro != EReactiveMacro::None)
		{
			CollectReactiveLocals(Analysis, MacroCall, ReactiveMacro, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (IsMacroCallOf(MacroCall, Words.TypeMacro))
		{
			// As AnalyzeMacroCall_Type: the one expression of the clause is analyzed in a scope of its own, where the form is
			// `type{..}` and the macro is no error
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch) && MacroCall.Clauses()[0].Exprs().Num() == 1
				&& !IsModuleUsingOperand(Analysis))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Tree.AddTypeScope(Scope, GetSourceId(Analysis, Node)));
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.UsingMacro))
		{
			// A `using` in a body, which a name is looked up through from where it is written on (AnalyzeMacroCall_Using):
			// collected with its scope and its position as a local is
			Tree.Usings.Add(FCollectedUsing{Scope, GetPosition(Analysis, Node)});

			// The context is analyzed in the scope the macro is in, where the form is `using{..}` of one expression in a
			// control scope
			if (bControlScope && VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch) && MacroCall.Clauses()[0].Exprs().Num() == 1)
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Scope);
			}
		}
		else if (IsQualifiedMacroName(Analysis, *MacroCall.Name()))
		{
			// The name is an error, and no clause is analyzed
		}
		else if (IsMacroCallOf(MacroCall, GetCaseMacroWord(Analysis.Context)))
		{
			CollectCaseLocals(Analysis, MacroCall, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (const EConcurrencyMacro ConcurrencyMacro = GetConcurrencyMacro(Analysis.Context, MacroCall); ConcurrencyMacro != EConcurrencyMacro::None)
		{
			CollectConcurrencyLocals(Analysis, MacroCall, ConcurrencyMacro, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnableProfileMacro(Analysis.UploadedAtFNVersion) && IsMacroCallOf(MacroCall, GetProfileMacroWord(Analysis.Context)))
		{
			CollectProfileLocals(Analysis, MacroCall, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFirstMacro(Analysis.UploadedAtFNVersion) && IsMacroCallOf(MacroCall, GetFirstMacroWord(Analysis.Context)))
		{
			CollectIterationLocals(Analysis, MacroCall, Scope, bDefaultInitializer, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (IsMacroCallOf(MacroCall, GetLetMacroWord(Analysis.Context)))
		{
			CollectLetLocals(MacroCall, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (!IsMacroCallOf(MacroCall, Words.ExternalMacro) && GetDefinitionMacro(Analysis.Context, MacroCall) == EDefinitionMacro::None
			&& VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
		{
			// As AnalyzeArchetypeInstantiation, of a macro call whose name is looked up: the scope of the archetype, in which
			// the value of an argument that is a definition, which makes no local, and every other argument are analyzed.
			// TODO: a name that is an identifier with a context: nothing is collected under it, and a context that enters a
			// scope is not handled
			const int32 ArchetypeScope = Tree.AddScope(Scope, GetSourceId(Analysis, Node));
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Argument : MacroCall.Clauses()[0].Exprs())
			{
				if (Argument->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
				{
					// A call is analyzed in a capture scope of its own (LSA:19468-19474)
					CollectLocals(Analysis, *Argument, Tree.AddScope(ArchetypeScope, GetSourceId(Analysis, *Argument)), bDefaultInitializer);
				}
				else if (Argument->GetNodeType() != VerseInc::EAstNodeType::Definition)
				{
					CollectLocals(Analysis, *Argument, ArchetypeScope, bDefaultInitializer);
				}
				else if (static_cast<const VerseInc::CExprDefinition&>(*Argument).Value())
				{
					CollectLocals(Analysis, *static_cast<const VerseInc::CExprDefinition&>(*Argument).Value(), ArchetypeScope, bDefaultInitializer);
				}
			}
		}
		else if (!IsMacroCallOf(MacroCall, Words.ExternalMacro) && GetDefinitionMacro(Analysis.Context, MacroCall) == EDefinitionMacro::None
			&& VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m2, VerseInc::EMacroClauseTag::None, Glitch) && !IsMacroClauseCodeBlock(MacroCall.Clauses()[0]))
		{
			// As AnalyzeFunctionMacroCall, of `p(int){..}`: the first clause is the argument of a call, analyzed in the
			// scope the macro is in, and the second the archetype, as above
			CollectChildren(MacroCall.Clauses()[0].Exprs(), Scope);
			const int32 ArchetypeScope = Tree.AddScope(Scope, GetSourceId(Analysis, Node));
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Argument : MacroCall.Clauses()[1].Exprs())
			{
				if (Argument->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
				{
					// A call is analyzed in a capture scope of its own (LSA:19468-19474)
					CollectLocals(Analysis, *Argument, Tree.AddScope(ArchetypeScope, GetSourceId(Analysis, *Argument)), bDefaultInitializer);
				}
				else if (Argument->GetNodeType() != VerseInc::EAstNodeType::Definition)
				{
					CollectLocals(Analysis, *Argument, ArchetypeScope, bDefaultInitializer);
				}
				else if (static_cast<const VerseInc::CExprDefinition&>(*Argument).Value())
				{
					CollectLocals(Analysis, *static_cast<const VerseInc::CExprDefinition&>(*Argument).Value(), ArchetypeScope, bDefaultInitializer);
				}
			}
		}
		break;
	}
	case VerseInc::EAstNodeType::Definition:
	{
		// As AnalyzeDefinition: data in a control scope is a local, whose value is analyzed next
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		if (bControlScope && IsMapRemoval(Analysis.Context, Definition))
		{
			// As AnalyzeDefinition of `set M[K] : false`: the `set` is analyzed in the scope it is in
			CollectLocals(Analysis, *Element, Scope, bDefaultInitializer);
			break;
		}
		if (!bControlScope || Element == nullptr || Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Set)
		{
			break;
		}
		const TQueryHandle<FDefinition> Local = Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, Definition), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
		if (Local.Get()->Kind == EDeclarationKind::Function)
		{
			CollectLocalFunction(Analysis, Definition, Local, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
			break;
		}
		if (Local.Get()->Kind != EDeclarationKind::Data)
		{
			break;
		}
		Tree.AddLocal(Local, Scope, GetPosition(Analysis, Node));
		if (Definition.ValueDomain())
		{
			// As AnalyzeDataDefinition: the type expression is analyzed in the scope the local is in (LSA:21776-21783)
			CollectLocals(Analysis, *Definition.ValueDomain(), Scope, bDefaultInitializer);
		}
		if (Definition.Value())
		{
			// The value of a live definition is in a scope of its own, inside that of a default initializer
			int32 ValueScope = bDefaultInitializer ? Tree.AddScope(Scope, GetSourceId(Analysis, Node)) : Scope;
			ValueScope = Local.Get()->bLive ? Tree.AddScope(ValueScope, GetSourceId(Analysis, Node)) : ValueScope;
			CollectLocals(Analysis, *Definition.Value(), ValueScope, bDefaultInitializer);
		}
		break;
	}
	case VerseInc::EAstNodeType::Definition_Where:
	{
		// As AnalyzeWhere: the left side and the comparisons are analyzed in the scope the `where` is in
		const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(Node);
		if (Where.Lhs())
		{
			CollectLocals(Analysis, *Where.Lhs(), Scope, bDefaultInitializer);
		}
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
		{
			CollectLocals(Analysis, *Clause, Scope, bDefaultInitializer);
		}
		break;
	}
	case VerseInc::EAstNodeType::Invoke_LogicalNot:
		// As AnalyzeLogicalNot: the operand is in a scope of its own
		CollectLocals(Analysis, *static_cast<const VerseInc::CExprLogicalNot&>(Node).Operand(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)), bDefaultInitializer);
		break;
	case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
	{
		// As AnalyzeBinaryOpLogicalAnd: both sides are in one scope
		const VerseInc::CExprShortCircuitAnd& And = static_cast<const VerseInc::CExprShortCircuitAnd&>(Node);
		const int32 AndScope = Tree.AddScope(Scope, GetSourceId(Analysis, Node));
		CollectLocals(Analysis, *And.Lhs(), AndScope, bDefaultInitializer);
		CollectLocals(Analysis, *And.Rhs(), AndScope, bDefaultInitializer);
		break;
	}
	case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
	{
		// As AnalyzeBinaryOpLogicalOr: each side is in a scope of its own, which is found by the side it is of
		const VerseInc::CExprShortCircuitOr& Or = static_cast<const VerseInc::CExprShortCircuitOr&>(Node);
		CollectLocals(Analysis, *Or.Lhs(), Tree.AddScope(Scope, GetSourceId(Analysis, *Or.Lhs())), bDefaultInitializer);
		CollectLocals(Analysis, *Or.Rhs(), Tree.AddScope(Scope, GetSourceId(Analysis, *Or.Rhs())), bDefaultInitializer);
		break;
	}
	case VerseInc::EAstNodeType::Flow_If:
	{
		// As AnalyzeIf: the condition is a code block, the then clause is in the scope of that block, and the else clause in
		// the scope of the `if`
		const VerseInc::CExprIf& If = static_cast<const VerseInc::CExprIf&>(Node);
		const int32 ConditionScope = Tree.AddScope(Scope, GetSourceId(Analysis, *If.GetCondition()));
		CollectChildren(If.GetCondition()->GetSubExprs(), ConditionScope);
		if (If.GetThenClause())
		{
			CollectLocals(Analysis, *If.GetThenClause(), ConditionScope, bDefaultInitializer);
		}
		if (If.GetElseClause())
		{
			CollectLocals(Analysis, *If.GetElseClause(), Scope, bDefaultInitializer);
		}
		break;
	}
	case VerseInc::EAstNodeType::Assignment:
	{
		// As AnalyzeAssignment_Internal: the right side of `set live` is in a scope of its own
		const VerseInc::CExprAssignment& Assignment = static_cast<const VerseInc::CExprAssignment&>(Node);
		const bool bLive = Assignment.Lhs()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Set && static_cast<const VerseInc::CExprSet&>(*Assignment.Lhs())._bIsLive;
		CollectLocals(Analysis, *Assignment.Lhs(), Scope, bDefaultInitializer);
		CollectLocals(Analysis, *Assignment.Rhs(), bLive ? Tree.AddScope(Scope, GetSourceId(Analysis, Node)) : Scope, bDefaultInitializer);
		break;
	}
	case VerseInc::EAstNodeType::Flow_Return:
		if (Analysis.Function.IsNullOrEmpty() || IsScriptBody(Analysis.Function) || IsInSignature(Analysis.Function, static_cast<const VerseInc::CExprReturn&>(Node)))
		{
			// As AnalyzeReturn: an error where the root is no body of a function or the body of a script, or where it is
			// written in the signature of the function, and its value is not analyzed
			break;
		}
		[[fallthrough]];
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
	case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	case VerseInc::EAstNodeType::Invoke_Invocation:
	case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
	case VerseInc::EAstNodeType::Invoke_Comparison:
	case VerseInc::EAstNodeType::Invoke_QueryValue:
	case VerseInc::EAstNodeType::Invoke_Set:
	case VerseInc::EAstNodeType::Invoke_MakeRange:
	case VerseInc::EAstNodeType::Invoke_ArrayFormer:
	case VerseInc::EAstNodeType::Invoke_MapFormer:
	case VerseInc::EAstNodeType::Invoke_OptionFormer:
	case VerseInc::EAstNodeType::Invoke_Arrow:
	case VerseInc::EAstNodeType::Invoke_PointerToReference:
		// What is under it is analyzed in the scope it is in
		Node.VisitChildrenLambda([&Analysis, Scope, bDefaultInitializer](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			if (const VerseInc::CExpressionBase* ChildExpression = Child.AsExpression())
			{
				CollectLocals(Analysis, *ChildExpression, Scope, bDefaultInitializer);
			}
		});
		break;
	default:
		// A literal, which has nothing under it, and a node that is not analyzed
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

void CollectLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Owner)
{
	// As AnyOf(_Context._DataMembers, EnclosingScopeIsNotControl) where the root starts, which no local changes
	// (AnalyzeDataDefinitionValue): the root is the default of a definition of a scope that is no control scope
	const bool bDefaultInitializer = Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl)
		&& VerseLegacy::VerseFN::UploadedAtFNVersion::ScopeDefinitionsToDefaultInitializers(Analysis.UploadedAtFNVersion);
	int32 Scope = bDefaultInitializer ? Analysis.Tree.AddScope(-1, GetSourceId(Analysis, Owner)) : -1;

	// The value of a live definition is in a scope of its own, inside that of a default initializer
	if (!Analysis.DataMembers.IsEmpty() && Analysis.DataMembers.Last().Get()->bLive)
	{
		Scope = Analysis.Tree.AddScope(Scope, GetSourceId(Analysis, Owner));
	}
	CollectLocals(Analysis, *Owner.Value(), Scope, bDefaultInitializer);
}

void CollectRootLocals(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Root)
{
	check(Analysis.DataMembers.IsEmpty());
	CollectLocals(Analysis, Root, -1, false);
}

FExprCtx WithControlFlowResultReferenceableContext(const FExprCtx& ExprCtx)
{
	FExprCtx Result = ExprCtx;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

static bool AnalyzeTupleValue(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32 FirstElementNode, int32& OutNode);

// As AnalyzeCodeBlock (LSA:11747-11793), of the code block of Statements. Source and bMapped: of the node of the tree.
// bTuple: the block's one statement is the tuple of Statements, which the legacy analyzer makes of a clause with commas and
// maps as the block (AnalyzeMacroClauseAsCodeBlock).
static bool AnalyzeCodeBlock(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Statements, bool bTuple, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	// The nested control scope the block makes (LSA:11749-11753).
	// TODO: _AssociatedScope, the scope on the node: with its first reader (AnalyzedExpression.h)
	int32 BlockScope = -1;
	if (!EnterControlScope(Analysis, Source, BlockScope))
	{
		return false;
	}
	TGuardValue<int32> ScopeGuard(Analysis.CurrentScope, BlockScope);

	const bool bSpawned = ExprCtx.ResultContext == EResultContext::ResultIsSpawned;
	const FExprCtx LeadingStatementExprCtx = ExprCtx.AllowReturnFromLeadingStatementsAsSubexpressionOfReturn().WithResultIsIgnored();
	const FExprCtx LastStatementExprCtx = bSpawned ? ExprCtx.WithResultIsUsed(ExprCtx.RequiredType) : ExprCtx;

	// Analyze the statements in the code block. The tuple of a clause with commas is its one statement, and reads no argument.
	FExprArgs StatementExprArgs;
	StatementExprArgs.bIsSoleCodeBlockExpression = Statements.Num() == 1;
	TArray<int32> StatementNodes;
	if (bTuple)
	{
		int32 TupleNode = -1;
		if (!AnalyzeTupleValue(Analysis, Statements, Source, bMapped, LastStatementExprCtx, -1, TupleNode))
		{
			return false;
		}
		StatementNodes.Add(TupleNode);
	}
	for (int32 StatementIndex = 0; !bTuple && StatementIndex < Statements.Num(); ++StatementIndex)
	{
		const bool bIsLastExpression = StatementIndex == Statements.Num() - 1;
		int32 StatementNode = -1;
		if (!AnalyzeExpression(Analysis, *Statements[StatementIndex], bIsLastExpression ? LastStatementExprCtx : LeadingStatementExprCtx, StatementNode, StatementExprArgs))
		{
			return false;
		}
		StatementNodes.Add(StatementNode);
	}

	// As CExprCodeBlock::GetResultType (LegacyExpression.cpp:734-737): the type of the last statement, `true` of none.
	// Null where the last statement is an error, as the unknown type.
	const TQueryHandle<FType> ResultType = StatementNodes.IsEmpty() ? TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::True)) : Analysis.Tree.Nodes[StatementNodes.Last()].ResultType;
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, Source, bMapped, ResultType, StatementNodes);

	// The converse (an async expression used in an immediate context) is handled at the locus where it occurs
	if (bSpawned)
	{
		bool bAsync = false;
		if (!Analysis.Tree.IsAsync(OutNode, bAsync))
		{
			return false;
		}
		if (!bAsync && !IsUnknownType(Analysis, ResultType))
		{
			const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, OutNode);
			if (GlitchNode == nullptr)
			{
				// TODO: the glitch of a block with no mapping of its own
				return false;
			}
			ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedAsyncExprs,
				"Expected async expression(s) (such as a coroutine or concurrency primitive) and only found immediate expression(s) (such as an immediate function call).");
		}
	}
	return true;
}

bool AnalyzeCodeBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprCodeBlock& CodeBlock, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The code block stays where it is, with its mapping
	return AnalyzeCodeBlock(Analysis, CodeBlock.GetSubExprs(), false, GetSourceId(Analysis, CodeBlock), IsMapped(CodeBlock), ExprCtx, OutNode);
}

// As GetFirstNamedIndex (LSA:17286-17332)
static int32 GetFirstNamedIndex(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements)
{
	int32 I = 0;
	for (; I != Elements.Num(); ++I)
	{
		if (Elements[I]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed)
		{
			break;
		}
	}
	int32 FirstNamedIndex = I;
	for (; I != Elements.Num(); ++I)
	{
		if (Elements[I]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed)
		{
			const VerseInc::SAstName Name = static_cast<const VerseInc::CExprMakeNamed&>(*Elements[I]).GetName();
			int32 J = I + 1;
			for (; J != Elements.Num(); ++J)
			{
				if (Elements[J]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed && static_cast<const VerseInc::CExprMakeNamed&>(*Elements[J]).GetName() == Name)
				{
					break;
				}
			}
			if (J != Elements.Num())
			{
				ReportGlitch(Analysis.Glitches, *Elements[J], VerseLegacy::EDiagnostic::ErrSemantic_DuplicateNamedValueName,
					uLang::CUTF8String("Duplicate named value name %s.", uLang::CUTF8String(Name.GetText()).AsCString()));
			}
		}
		else
		{
			FirstNamedIndex = I + 1;
			ReportGlitch(Analysis.Glitches, *Elements[I], VerseLegacy::EDiagnostic::ErrSemantic_NamedMustFollowNamed,
				uLang::CUTF8String("Tuple element #%d must be named. Once an earlier element is named (prefixed with `?`) any elements that follow must also be named.", FirstNamedIndex));
		}
	}
	return FirstNamedIndex;
}

FTypeRelationContext MakeTypeRelationContext(FExpressionAnalysis& Analysis)
{
	FTypeRelationContext Relation{Analysis.Context, Analysis.Project, Analysis.UploadedAtFNVersion};
	Relation.FlowSlots = &Analysis.FlowSlots;
	return Relation;
}

bool ReplaceFlowTypes(FExpressionAnalysis& Analysis)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const auto Replace = [&Relation](TQueryHandle<FType>& Type)
	{
		if (Type.IsNullOrEmpty())
		{
			return true;
		}
		Type = ReplaceFlowTypes(Relation, Type);
		if (Type.Identity.IsZero())
		{
			return false;
		}
		checkf(!MentionsSlotType(Type), TEXT("A flow type of the analysis is in a type of its output"));
		return true;
	};
	FAnalyzedExpression& Tree = Analysis.Tree;
	for (FAnalyzedNode& Node : Tree.Nodes)
	{
		if (!Replace(Node.ResultType))
		{
			return false;
		}
	}
	for (FAnalyzedInvokeType& InvokeType : Tree.InvokeTypes)
	{
		if (!Replace(InvokeType.NegativeType))
		{
			return false;
		}
	}
	for (FAnalyzedInvocation& Invocation : Tree.Invocations)
	{
		if (!Replace(Invocation.ResolvedCalleeType))
		{
			return false;
		}
	}
	for (FAnalyzedLocal& Local : Tree.AnalyzedLocals)
	{
		if (!Replace(Local.Type) || !Replace(Local.NegativeType))
		{
			return false;
		}
	}
	for (FInstantiatedTypeVariable& TypeVariable : Tree.InstantiatedTypeVariables)
	{
		if (!Replace(TypeVariable.NegativeType) || !Replace(TypeVariable.PositiveType))
		{
			return false;
		}
	}
	return ValidateInstantiatedFunctionTypes(Analysis);
}

TQueryHandle<FType> GetNormalType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	return GetNormalTypeOrVariable(Relation, Type);
}

bool IsUnknownType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	return IsUnknownType(Relation, Type);
}

TQueryHandle<FType> GetPrintedType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	// TODO: "..." of a flow type that is in its own child (CFlowType::AsCodeRecursive, LST:698-714)
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const TQueryHandle<FType> Printed = ReplaceFlowTypes(Relation, Type);
	return Printed.IsNullOrEmpty() || IsCodeNotHandled(Analysis.Context, Printed) ? TQueryHandle<FType>() : Printed;
}

// As GetRequiredTupleType (LSA:17246-17284): what is required of each element of the tuple of Elements, the first
// FirstNamedIndex not named, that RequiredType is required of. A flow type each, of a named element the named type of one,
// which the tuple of their positive ones being below RequiredType constrains. Empty if it cannot be: no type is then
// required of them. False if not handled.
static bool GetRequiredTupleType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& RequiredType, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>* Elements, int32 NumElements,
	int32 FirstNamedIndex, TArray<TQueryHandle<FType>>& OutElementTypes)
{
	IQueryContext& Context = Analysis.Context;
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);

	TArray<TQueryHandle<FType>> NegativeElementTypes;
	FTypeList PositiveElementTypes;
	for (int32 I = 0; I != NumElements; ++I)
	{
		const TQueryHandle<FType> NegativeType = CreateFlowType(Relation, ETypePolarity::Negative);
		const TQueryHandle<FType> PositiveType = CreateFlowType(Relation, ETypePolarity::Positive);
		AddFlowEdges(Relation, NegativeType, PositiveType);
		if (I < FirstNamedIndex)
		{
			NegativeElementTypes.Add(NegativeType);
			PositiveElementTypes.Types.Add(PositiveType);
		}
		else
		{
			checkf(Elements != nullptr && (*Elements)[I]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed, TEXT("Unexpected unnamed element"));
			const uLang::CUTF8String Name(static_cast<const VerseInc::CExprMakeNamed&>(*(*Elements)[I]).GetName().GetText());
			NegativeElementTypes.Add(Context.Execute(NamedTypeQuery, Name, NegativeType, false));
			PositiveElementTypes.Types.Add(Context.Execute(NamedTypeQuery, Name, PositiveType, false));
		}
	}
	const TQueryHandle<FType> PositiveType = Context.Execute(TupleTypeQuery, MoveTemp(PositiveElementTypes), FirstNamedIndex);
	switch (Constrain(Relation, PositiveType, RequiredType))
	{
	case ESubtype::Yes:
		OutElementTypes = MoveTemp(NegativeElementTypes);
		return true;
	case ESubtype::No:
		return true;
	case ESubtype::NotHandled:
		break;
	}
	return false;
}

// As AnalyzeTupleValue (LSA:17335-17387), of the tuple of Elements, or of NumElements elements with no name where Elements
// is null. Source and bMapped: of the node of the tree. FirstElementNode: the node of the first element where it is
// analyzed already (FirstTupleElementAlreadyAnalyzed), -1 where it is not. AnalyzeElement: analyzes the element of an index.
static bool AnalyzeTupleElements(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>* Elements, int32 NumElements, const VerseInc::SAstNodeId& Source,
	bool bMapped, const FExprCtx& ExprCtx, int32 FirstElementNode, TFunctionRef<bool(int32, const FExprCtx&, int32&)> AnalyzeElement, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	const int32 FirstNamedIndex = Elements != nullptr ? GetFirstNamedIndex(Analysis, *Elements) : NumElements;

	// Specific tuple type already desired?
	TArray<TQueryHandle<FType>> RequiredTypes;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		// A relation that is not handled may have changed the flow types: nothing of the root is known then
		if (!GetRequiredTupleType(Analysis, ExprCtx.RequiredType, Elements, NumElements, FirstNamedIndex, RequiredTypes))
		{
			return false;
		}
	}

	// The tuple of a value that is called and the argument, whose first element is analyzed already too (LSA:16624-16630),
	// is made by the call where no type is required of it (CallAnalysis.cpp)
	FTypeList ElementTypes;
	TArray<int32> ElementNodes;
	for (int32 Idx = 0; Idx < NumElements; ++Idx)
	{
		const TQueryHandle<FType> RequiredType = RequiredTypes.IsValidIndex(Idx) ? RequiredTypes[Idx] : TQueryHandle<FType>();
		int32 ElementNode = FirstElementNode;
		if ((FirstElementNode == -1 || Idx != 0) && !AnalyzeElement(Idx, ExprCtx.WithResultIsUsed(RequiredType), ElementNode))
		{
			return false;
		}
		ElementNodes.Add(ElementNode);

		// An error has the unknown type
		const TQueryHandle<FType> ElementType = Analysis.Tree.Nodes[ElementNode].ResultType;
		ElementTypes.Types.Add(ElementType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ElementType);
	}

	// Set actual type
	const TQueryHandle<FType> TupleType = Context.Execute(TupleTypeQuery, MoveTemp(ElementTypes), FirstNamedIndex);
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, Source, bMapped, TupleType, ElementNodes);
	return true;
}

static bool AnalyzeTupleValue(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32 FirstElementNode, int32& OutNode)
{
	return AnalyzeTupleElements(Analysis, &Elements, Elements.Num(), Source, bMapped, ExprCtx, FirstElementNode,
		[&Analysis, &Elements](int32 Index, const FExprCtx& ElementExprCtx, int32& OutElementNode) { return AnalyzeExpression(Analysis, *Elements[Index], ElementExprCtx, OutElementNode); }, OutNode);
}

bool AnalyzeMadeTuple(FExpressionAnalysis& Analysis, int32 NumElements, const VerseInc::SAstNodeId& Source, bool bMapped, const FExprCtx& ExprCtx,
	TFunctionRef<bool(int32, const FExprCtx&, int32&)> AnalyzeElement, int32& OutNode)
{
	return AnalyzeTupleElements(Analysis, nullptr, NumElements, Source, bMapped, ExprCtx, -1, AnalyzeElement, OutNode);
}

bool AnalyzeTupleValueAfterFirst(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32 FirstElementNode, int32& OutNode)
{
	return AnalyzeTupleValue(Analysis, Elements, Source, bMapped, ExprCtx, FirstElementNode, OutNode);
}

// As AnalyzeMakeNamed (LSA:12155-12173)
static bool AnalyzeMakeNamed(FExpressionAnalysis& Analysis, const VerseInc::CExprMakeNamed& Expression, const FExprCtx& ExprCtx, int32& OutNode)
{
	const uLang::CUTF8String Name(Expression.GetName().GetText());
	if (!Analysis.bIsAnalyzingArgumentsInInvocation)
	{
		ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_NamedMustBeInApplicationContext,
			uLang::CUTF8String("Named parameter '%s' only supported in a function application context", Name.AsCString()));
	}

	int32 ValueNode = -1;
	if (!AnalyzeExpression(Analysis, *Expression.GetValue(), ExprCtx, ValueNode))
	{
		return false;
	}

	// An error has the unknown type
	TQueryHandle<FType> ValueType = Analysis.Tree.Nodes[ValueNode].ResultType;
	if (ValueType.IsNullOrEmpty())
	{
		ValueType = Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeNamed, GetSourceId(Analysis, Expression), IsMapped(Expression),
		Analysis.Context.Execute(NamedTypeQuery, Name, ValueType, false), {ValueNode});
	return true;
}

bool AnalyzeMacroClauseAsCodeBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode, int32 ClauseIndex, bool bResultTypeRequired)
{
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[ClauseIndex];

	// A clause whose result is not used is analyzed as that of any body is, and so is one in no control scope
	// (LSA:11838-11850)
	TGuardValue<bool> FormsNotImplementedGuard(Analysis.bFormsNotImplemented,
		Analysis.bFormsNotImplemented && IsControlScope(Analysis) && (bResultTypeRequired || ExprCtx.ResultContext != EResultContext::ResultIsIgnored));

	// If there are multiple comma separated subexpressions, wrap them in a CExprMakeTuple that is the sole subexpression of
	// the resulting code block
	const bool bTuple = Clause.Exprs().Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;

	// The block is analyzed at once: the value of a definition is analyzed in the phase its task is for (EnqueueDeferredTask,
	// LSA:24262-24267)
	return AnalyzeCodeBlock(Analysis, Clause.Exprs(), bTuple, GetSourceId(Analysis, MacroCall), true, ExprCtx, OutNode);
}

bool IsMacroClauseCodeBlock(const VerseInc::CExprMacroCall::CClause& Clause)
{
	return Clause.Exprs().Num() != 1 && Clause.Form() != VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;
}

bool AnalyzeMacroClauseAsExpression(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() == 1)
	{
		// If this is a single expression, use it directly
		return AnalyzeExpression(Analysis, *Clause.Exprs()[0], ExprCtx, OutNode);
	}

	// If this is an empty or comma separated list, a tuple of the subexpressions; otherwise a code block of them. Either
	// is mapped as the macro call is, and is analyzed as AnalyzeExpressionAst analyzes it.
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	if (!(IsMacroClauseCodeBlock(Clause) ? AnalyzeCodeBlock(Analysis, Clause.Exprs(), false, Source, true, ExprCtx, OutNode) : AnalyzeTupleValue(Analysis, Clause.Exprs(), Source, true, ExprCtx, -1, OutNode)))
	{
		return false;
	}
	if (!ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

// As AnalyzeMacroCall_Block (LSA:20609-20646)
static bool AnalyzeMacroCall_Block(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (!IsControlScope(Analysis))
	{
		if (Analysis.Scope.Get()->Kind != EScopeKind::Class)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForBlock);
			OutNode = AddError(Analysis, MacroCall);
			return true;
		}

		if (!Analysis.DataMembers.IsEmpty())
		{
			// TODO: a `block{..}` in the default of a member, which is in the scope of the class before the upload version
			// that scopes definitions to default initializers: the legacy analyzer applies the type of the member to the
			// code block before it analyzes the block (the queued task of AnalyzeMacroClauseAsCodeBlock, LSA:11838-11850)
			return false;
		}

		// The block clause of a class (bIsClassBlockClause, LSA:20622-20642). Its statements are in the control scope of the
		// code block, where `(local:)` is allowed with no _ClassBlockClause (LSA:14899-14901).
		if (!AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, WithControlFlowResultReferenceableContext(ExprCtx), OutNode))
		{
			return false;
		}

		// 'block' clauses are only allowed on classes
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Analysis.Context, *Analysis.Scope.Get()->Type.Get(), ClassKind) == nullptr)
		{
			return false;
		}
		if (ClassKind != EClassDefinitionKind::Class)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForBlock);
			OutNode = AddError(Analysis, MacroCall);
		}
		return true;
	}

	// Analyze the macro clause as a code block, which takes the place of the macro call, with its mapping
	return AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, WithControlFlowResultReferenceableContext(ExprCtx), OutNode);
}

void AppendAttributesNotAllowedError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const uLang::CUTF8String& ErrorDesc)
{
	ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed, uLang::CUTF8String("Attributes are not allowed on %s expressions.", ErrorDesc.AsCString()));
}

// Whether the analysis is in a module or a snippet, as _Context._Scope->IsModuleOrSnippet()
static bool IsInModuleOrSnippet(const FExpressionAnalysis& Analysis)
{
	return Analysis.CurrentScope == -1 && IsModuleOrSnippet(*Analysis.Scope.Get());
}

// As AnalyzeMacroCall_Class (LSA:5430-5465), up to where it makes the class
static bool AnalyzeMacroCall_Class(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, bool bIsInterface, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1m2))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node. As a function body that
	// means a parametric type, which elides its return type.
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (ExprArgs.MacroCallDefinitionContext->bIsExplicitlyTypedFunctionBody)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext,
			"A nominal type cannot be defined as the body of a function with an explicit return type. Omit the return type to define a parametric type, or define the type separately and reference it here.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// For now, only allow class definitions at module scope
	if (!Analysis.Self.IsNullOrEmpty() || (!Analysis.Function.IsNullOrEmpty() && !IsModuleOrSnippet(*Analysis.Function.Get()->Scope.Get())))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			bIsInterface ? "Interface definitions are not yet implemented outside of a module scope." : "Class definitions are not yet implemented outside of a module scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// TODO: the class of a parametric type, which the body of its function is (LSA:5467-5560): the tree of such a body
	return false;
}

// As AnalyzeMacroCall_Enum (LSA:6884-6904), up to where it makes the enumeration
static bool AnalyzeMacroCall_Enum(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Only allow enums at snippet scope
	if (!IsInModuleOrSnippet(Analysis))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Enums must be defined at module or snippet scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// No root that is the value of a definition of a module or snippet: its enumeration is DeclaredTypeQuery's
	return false;
}

// As AnalyzeMacroCall_Union (LSA:7082-7110), up to where it makes the union
static bool AnalyzeMacroCall_Union(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// The scope is a function where the root is its body: the union of a parametric type is the body of a function of a
	// module or snippet with no return type
	bool bParametricTypeFunction = false;
	if (Analysis.CurrentScope == -1 && Analysis.Scope.Get()->Kind == EScopeKind::Function)
	{
		if (Analysis.Function.IsNullOrEmpty())
		{
			return false;
		}
		const FDefinition& Function = *Analysis.Function.Get();
		bParametricTypeFunction = !static_cast<const VerseInc::CExprDefinition&>(*Function.Node.Get()).ValueDomain() && IsModuleOrSnippet(*Function.Scope.Get());
	}
	if (!IsInModuleOrSnippet(Analysis) && !bParametricTypeFunction)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Unions must be defined at module or snippet scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// TODO: the union of a parametric type (LSA:7113-7350): the tree of such a body
	return false;
}

// As AnalyzeMacroCall_Module (LSA:5132-5151), up to where it makes the module
static bool AnalyzeMacroCall_Module(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Only allow module at snippet or parent module scope
	if (!IsInModuleOrSnippet(Analysis))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Modules must be defined at snippet or module scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// No root that is the value of a definition of a module or snippet: its module is ModulePartsQuery's
	return false;
}

// As AnalyzeMacroCall_Scoped, AnalyzeScopedAccessLevelDefinition and ResolveScopedModulePaths (LSA:8246-8434): `scoped{..}`
static bool AnalyzeMacroCall_Scoped(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (MacroCall.Clauses()[0].Exprs().IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`scoped` clause must contain 1 or more module references.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (ExprArgs.MacroCallDefinitionContext == nullptr || ExprArgs.MacroCallDefinitionContext->Name.IsEmpty())
	{
		// TODO: a level with no name (CreateNewScopedAttributeClass of no name, LSA:8378), which is anywhere in a body but
		// where the body itself is: a class of its own that is no definition, of which a class type has no key. And the
		// level that is the body of a function in a body.
		return false;
	}

	// The level is a class of the function, of the name the class of a parametric type has (LSA:10319). The body of a
	// function has no attributes on that name, so the level of the class is the default one and nothing is reported of it.
	FTypeDefinition ClassDefinition;
	ClassDefinition.Declaration = Analysis.Function;
	ClassDefinition.ClassName = ExprArgs.MacroCallDefinitionContext->Name;

	// The entries are analyzed in the scope the level is in, the function
	TArray<int32> EntryNodes;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Entry : MacroCall.Clauses()[0].Exprs())
	{
		int32 EntryNode = -1;
		if (Entry->GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
		{
			// A path that names no module of the program is kept as written, and is no error
			FExprCtx PathExprCtx = ExprCtx;
			PathExprCtx.ResultContext = EResultContext::ResultIsImported;
			PathExprCtx.RequiredType = Context.Execute(GlobalTypeQuery, ETypeKind::Path);
			if (!AnalyzePathLiteral(Analysis, static_cast<const VerseInc::CExprPath&>(*Entry), PathExprCtx, EntryNode))
			{
				return false;
			}
		}
		else if (Entry->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// Probably just a module reference, so do a generic semantic analysis and see if what comes back is a module
			FExprCtx ContextExprCtx = ExprCtx.WithResultIsDotted();
			ContextExprCtx.bInUsingContext = true;
			if (!AnalyzeExpression(Analysis, *Entry, ContextExprCtx, EntryNode))
			{
				return false;
			}

			// An error is of the unknown type
			const TQueryHandle<FType> ResultType = Analysis.Tree.Nodes[EntryNode].ResultType;
			if (!ResultType.IsNullOrEmpty() && GetNormalType(Analysis, ResultType).Get()->Kind != ETypeKind::Module && !IsUnknownType(Analysis, ResultType))
			{
				// As CExprIdentifierClass::GetErrorDesc: the code of its type
				uLang::CUTF8String Description;
				if (Analysis.Tree.Nodes[EntryNode].GetNodeType() == VerseInc::EAstNodeType::Identifier_Class)
				{
					const TQueryHandle<FType> PrintedType = GetPrintedType(Analysis, ResultType);
					if (PrintedType.IsNullOrEmpty())
					{
						return false;
					}
					Description = AsCode(Context, *PrintedType.Get());
				}
				else if (!GetErrorDesc(Analysis.Tree, EntryNode, Description))
				{
					return false;
				}
				ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule,
					uLang::CUTF8String("Found %s in scoped-macro and expected a module reference", Description.AsCString()));
			}
		}
		else
		{
			// TODO: ErrSemantic_ExpectedModule of an entry that is no path and no name (LSA:8291-8297), which stays as it is
			// written under the level: a node that is not analyzed
			return false;
		}
		EntryNodes.Add(EntryNode);
	}

	// As CClass::GetTypeType with no scope: never concrete, and a subclass of `scoped`, an attribute, is not castable
	const TQueryHandle<FType> NegativeClass = Context.Execute(ClassTypeQuery, ClassDefinition, true, FTypeVariableSubstitutionList());
	const TQueryHandle<FType> PositiveClass = Context.Execute(ClassTypeQuery, ClassDefinition, false, FTypeVariableSubstitutionList());
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Definition_ScopedAccessLevel, GetSourceId(Analysis, MacroCall), true,
		TQueryHandle<FType>(Context.Execute(TypeTypeQuery, NegativeClass, PositiveClass, Verse::ETypeConstraintFlags::None)), EntryNodes);
	return true;
}

bool AnalyzeDefinitionMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	// As the branches of AnalyzeMacroCall for them (LSA:20450-20454, 20475)
	switch (GetDefinitionMacro(Analysis.Context, MacroCall))
	{
	// The class/struct/interface macros can have attributes on the macro name, and so can `enum` and `union`
	case EDefinitionMacro::Class:
	case EDefinitionMacro::Struct:
		return AnalyzeMacroCall_Class(Analysis, MacroCall, ExprArgs, false, OutNode);
	case EDefinitionMacro::Interface:
		return AnalyzeMacroCall_Class(Analysis, MacroCall, ExprArgs, true, OutNode);
	case EDefinitionMacro::Enum:
		return AnalyzeMacroCall_Enum(Analysis, MacroCall, ExprArgs, OutNode);
	case EDefinitionMacro::Union:
		return AnalyzeMacroCall_Union(Analysis, MacroCall, ExprArgs, OutNode);
	case EDefinitionMacro::Module:
	{
		// The rest of these macros cannot have attributes on the macro name
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*MacroCall.Name());
		if (Identifier.HasAttributes())
		{
			AppendAttributesNotAllowedError(Analysis, Identifier, uLang::CUTF8String(Identifier._Symbol.GetText()));
		}
		return AnalyzeMacroCall_Module(Analysis, MacroCall, ExprArgs, OutNode);
	}
	case EDefinitionMacro::None:
		break;
	}
	checkNoEntry();
	return false;
}

// As AnalyzeMacroCall_Array (LSA:20007-20053): `array{..}`
static bool AnalyzeMacroCall_Array(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	TQueryHandle<FType> RequiredElementType;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		if (const FArrayType* RequiredArrayType = GetNormalType(Analysis, ExprCtx.RequiredType).Get()->As<FArrayType>())
		{
			RequiredElementType = RequiredArrayType->InnerType;
		}
	}

	// Analyze the arguments. An error has the unknown type.
	TQueryHandle<FType> ElementType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	TArray<int32> ElementNodes;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Arg : MacroCall.Clauses()[0].Exprs())
	{
		int32 ElementNode = -1;
		if (!AnalyzeExpression(Analysis, *Arg, ExprCtx.WithResultIsUsed(RequiredElementType), ElementNode))
		{
			return false;
		}
		ElementNodes.Add(ElementNode);

		const TQueryHandle<FType> ExprType = Analysis.Tree.Nodes[ElementNode].ResultType;
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		ElementType = Join(Relation, ElementType, ExprType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ExprType);
		if (ElementType.IsNullOrEmpty())
		{
			// TODO: a join that is not handled (TypeRelations.h)
			return false;
		}
	}

	// The CExprMakeArray takes the place of the macro call, with its mapping
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeArray, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(Context.Execute(ArrayTypeQuery, ElementType)),
		ElementNodes);
	return true;
}

bool ValidateMapKeyType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& KeyType, const VerseInc::CExpressionBase& ErrorNode, bool bIsInferred)
{
	// Don't bother validating a type that was the result of an erroneous type expression.
	if (IsUnknownType(Analysis, KeyType))
	{
		return true;
	}

	// A flow type is read as it is at the literal: the task runs at once in a data value and in a body with a declared return type (LSA:24262-24268)
	const TQueryHandle<FType> KeyNormalType = GetNormalType(Analysis, KeyType);
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::OptionTypeDoesntIgnoreValueHashability(Analysis.UploadedAtFNVersion) && KeyNormalType.Get()->Kind == ETypeKind::Option)
	{
		// TODO: before 31.00 an option was hashable where its value was comparable (LSA:15249-15257)
		return false;
	}
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	EComparability Comparability = EComparability::Incomparable;
	if (!GetComparability(Relation, KeyNormalType, Comparability))
	{
		return false;
	}
	if (Comparability == EComparability::ComparableAndHashable)
	{
		return true;
	}

	const TQueryHandle<FType> PrintedKeyType = GetPrintedType(Analysis, KeyType);
	if (PrintedKeyType.IsNullOrEmpty())
	{
		return false;
	}
	const uLang::CUTF8String KeyTypeCode = AsCode(Analysis.Context, *PrintedKeyType.Get());
	if (Comparability == EComparability::Incomparable)
	{
		ReportGlitch(Analysis.Glitches, ErrorNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("%s'%s' cannot be used as the type of map keys because it is not comparable for equality.", bIsInferred ? "Inferred key type " : "", KeyTypeCode.AsCString()));
	}
	else
	{
		// Temporarily, some types are comparable but not hashable and can't be used as a key.
		ReportGlitch(Analysis.Glitches, ErrorNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			uLang::CUTF8String("Use of %s'%s' as a map key is not yet implemented.", bIsInferred ? "inferred key type " : "", KeyTypeCode.AsCString()));
	}
	return true;
}

// As AnalyzeMacroCall_Map (LSA:20231-20310): `map{..}`
static bool AnalyzeMacroCall_Map(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	TQueryHandle<FType> RequiredKeyType;
	TQueryHandle<FType> RequiredValueType;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		if (const FMapType* RequiredMapType = GetNormalType(Analysis, ExprCtx.RequiredType).Get()->As<FMapType>())
		{
			RequiredKeyType = RequiredMapType->KeyType;
			RequiredValueType = RequiredMapType->ValueType;
		}
	}

	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	TQueryHandle<FType> KeyType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	TQueryHandle<FType> ValueType = KeyType;
	TArray<int32> PairNodes;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Pair : MacroCall.Clauses()[0].Exprs())
	{
		if (Pair->GetNodeType() != VerseInc::EAstNodeType::Literal_Function)
		{
			if (!IsMapped(*Pair))
			{
				// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
				return false;
			}
			// It is not analyzed, and no sub-expression of the CExprMakeMap; a number is an integer until it is analyzed
			ReportGlitch(Analysis.Glitches, *Pair, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				uLang::CUTF8String("Expected map pair literal (key=>value), but found %s",
					Pair->GetNodeType() == VerseInc::EAstNodeType::Literal_Number ? "integer literal" : Pair->GetErrorDesc().AsCString()));
			continue;
		}

		const VerseInc::CExprFunctionLiteral& PairLiteral = static_cast<const VerseInc::CExprFunctionLiteral&>(*Pair);
		int32 KeyNode = -1;
		int32 ValueNode = -1;
		if (!AnalyzeExpression(Analysis, *PairLiteral.Domain(), ExprCtx.WithResultIsUsed(RequiredKeyType), KeyNode)
			|| !AnalyzeExpression(Analysis, *PairLiteral.Range(), ExprCtx.WithResultIsUsed(RequiredValueType), ValueNode))
		{
			return false;
		}

		if (Analysis.Tree.CanFail(KeyNode, Analysis.UploadedAtFNVersion))
		{
			if (!Analysis.Tree.Nodes[KeyNode].bMapped)
			{
				// TODO: the legacy analyzer reports a key with no mapping at no location (AppendGlitch, LSA:24165-24182)
				return false;
			}
			const VerseInc::CExpressionBase& KeySource = *Analysis.Tree.GetSource(KeyNode);
			if (Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion < Context.GetQueryData<FExpressionWords>()->MapLiteralKeysHandleIterationAndFailureVersion)
			{
				ReportGlitch(Analysis.Glitches, KeySource, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedFailureInMapLiteralKey);
			}
			else
			{
				ReportGlitch(Analysis.Glitches, KeySource, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Failure in map literal keys is not yet implemented.");
			}
		}

		const TQueryHandle<FType> PairKeyType = Analysis.Tree.Nodes[KeyNode].ResultType.IsNullOrEmpty() ? UnknownType : Analysis.Tree.Nodes[KeyNode].ResultType;
		const TQueryHandle<FType> PairValueType = Analysis.Tree.Nodes[ValueNode].ResultType.IsNullOrEmpty() ? UnknownType : Analysis.Tree.Nodes[ValueNode].ResultType;

		// As GetOrCreatePairType: a partial function from the type of the key to the type of the value
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		const TQueryHandle<FType> PairType = Context.Execute(FunctionTypeQuery, PairKeyType, PairValueType, EffectSets.Computes | EffectSets.Decides, FTypeVariableList(), false, false);

		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		KeyType = Join(Relation, KeyType, PairKeyType);
		ValueType = KeyType.IsNullOrEmpty() ? TQueryHandle<FType>() : Join(Relation, ValueType, PairValueType);
		if (ValueType.IsNullOrEmpty())
		{
			// TODO: a join that is not handled (TypeRelations.h)
			return false;
		}

		PairNodes.Add(Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Function, GetSourceId(Analysis, *Pair), IsMapped(*Pair), PairType, {KeyNode, ValueNode}));
	}

	if (!ValidateMapKeyType(Analysis, KeyType, MacroCall, true))
	{
		return false;
	}

	// The CExprMakeMap takes the place of the macro call, with its mapping
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeMap, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(Context.Execute(MapTypeQuery, KeyType, ValueType, false)),
		PairNodes);
	return true;
}

int32 AddMacroCallError(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode)
{
	const int32 MacroCallNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::MacroCall, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(), MakeArrayView(&NameNode, 1));
	return Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), MacroCallNode);
}

// As AnalyzeMacroCall (LSA:20396-20504)
static bool AnalyzeMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	const FExpressionWords& Words = *Analysis.Context.GetQueryData<FExpressionWords>();

	// The name is analyzed as what is called as a macro. AnalyzeIdentifier takes the word of a built-in macro, with no qualifier
	// and no context, before it looks any name up (LSA:14698-14741): the name is then a CExprIdentifierBuiltInMacro with the
	// identifier's attributes, which the analysis of the macro replaces with the macro call. The tree has no node of it.
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	const VerseInc::CExprIdentifierUnresolved* MaybeIdentifier = Name.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved ? &static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name) : nullptr;
	if (MaybeIdentifier != nullptr && !MaybeIdentifier->Context() && !MaybeIdentifier->Qualifier())
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = *MaybeIdentifier;

		// As the lines of the built-in macros (LSA:20457-20486), one per macro. The rest of these macros cannot have attributes
		// on the macro name, which is said of the one the name is.
		const auto IsMacro = [&Analysis, &Identifier](const FOffsetString& Word)
		{
			if (Identifier._Symbol.GetText() != Word.ToStringView())
			{
				return false;
			}
			if (Identifier.HasAttributes())
			{
				AppendAttributesNotAllowedError(Analysis, Identifier, uLang::CUTF8String(Identifier._Symbol.GetText()));
			}
			return true;
		};
		if (IsMacro(Words.ArrayMacro))
		{
			return AnalyzeMacroCall_Array(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.MapMacro))
		{
			return AnalyzeMacroCall_Map(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.BlockMacro))
		{
			return AnalyzeMacroCall_Block(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.DeferMacro))
		{
			return AnalyzeMacroCall_Defer(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.ExternalMacro))
		{
			return AnalyzeMacroCall_External(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.ForMacro))
		{
			return AnalyzeMacroCall_For(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.LoopMacro))
		{
			return AnalyzeMacroCall_Loop(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.OptionMacro))
		{
			return AnalyzeMacroCall_Option(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(GetCaseMacroWord(Analysis.Context)))
		{
			return AnalyzeMacroCall_Case(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (const EConcurrencyMacro ConcurrencyMacro = GetConcurrencyMacro(Analysis.Context, MacroCall);
			ConcurrencyMacro != EConcurrencyMacro::None && IsMacro(GetConcurrencyMacroWord(Analysis.Context, ConcurrencyMacro)))
		{
			return AnalyzeConcurrencyMacroCall(Analysis, MacroCall, ConcurrencyMacro, ExprCtx, OutNode);
		}
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnableProfileMacro(Analysis.UploadedAtFNVersion) && IsMacro(GetProfileMacroWord(Analysis.Context)))
		{
			return AnalyzeMacroCall_Profile(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFirstMacro(Analysis.UploadedAtFNVersion) && IsMacro(GetFirstMacroWord(Analysis.Context)))
		{
			return AnalyzeMacroCall_First(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (const EReactiveMacro ReactiveMacro = GetReactiveMacro(Analysis.Context, MacroCall, Analysis.UploadedAtFNVersion);
			ReactiveMacro != EReactiveMacro::None && IsMacro(GetReactiveMacroWord(Analysis.Context, ReactiveMacro)))
		{
			return AnalyzeReactiveMacroCall(Analysis, MacroCall, ReactiveMacro, ExprCtx, OutNode);
		}
		if (IsMacro(GetLetMacroWord(Analysis.Context)))
		{
			return AnalyzeMacroCall_Let(Analysis, MacroCall, ExprCtx, ExprArgs, OutNode);
		}
		if (IsMacro(GetDictateMacroWord(Analysis.Context)))
		{
			return AnalyzeMacroCall_Dictate(Analysis, MacroCall, OutNode);
		}
		if (IsMacro(Words.UsingMacro))
		{
			return AnalyzeMacroCall_Using(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.ScopedMacro))
		{
			return AnalyzeMacroCall_Scoped(Analysis, MacroCall, ExprCtx, ExprArgs, OutNode);
		}
		if (IsMacro(Words.TypeMacro))
		{
			return AnalyzeMacroCall_Type(Analysis, MacroCall, OutNode);
		}
		if (GetDefinitionMacro(Analysis.Context, MacroCall) != EDefinitionMacro::None)
		{
			return AnalyzeDefinitionMacroCall(Analysis, MacroCall, ExprArgs, OutNode);
		}
	}

	// TODO: every other built-in macro, one branch each as AnalyzeMacroCall has them (LSA:20446-20491): AnalyzeIdentifier is
	// not handled of the word of one
	// TODO: ErrSemantic_AmbiguousDefinition, "The pattern binding .. conflicts with an existing definition.", of an arm of
	// `case` (DeclareVariantArmBindings, LSA:17649): with `case` over a union

	// A name that is looked up, or that is no identifier: analyze the macro name. One that means several functions,
	// Identifier_OverloadedFunction, has no node, and is taken as a function is (LSA:20410).
	int32 NameNode = -1;
	FOverloadedCallee OverloadedName;
	if (!AnalyzeCallee(Analysis, Name, ExprCtx.WithResultIsCalledAsMacro(Analysis.Context.Execute(BuiltInTableQuery).Get()->EffectSets), FExprArgs(), NameNode, OverloadedName))
	{
		return false;
	}
	if (NameNode == -1)
	{
		// TODO: the error of a macro call of another form, which has the identifier of the several functions
		return ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m2) && AnalyzeFunctionMacroCall(Analysis, MacroCall, NameNode, &OverloadedName, ExprCtx, OutNode);
	}

	// As MaybeFunctionTypes of the name (LSA:23539-23615): a type of types is a type, an error and the unknown type an error
	const TQueryHandle<FType> NameType = Analysis.Tree.Nodes[NameNode].ResultType;
	const VerseInc::EAstNodeType NameNodeType = Analysis.Tree.Nodes[NameNode].GetNodeType();
	const bool bError = NameNodeType == VerseInc::EAstNodeType::Error_ || IsUnknownType(Analysis, NameType);
	const ETypeKind NameKind = bError ? ETypeKind::Unknown : GetNormalType(Analysis, NameType).Get()->Kind;
	if (NameKind == ETypeKind::TypeType)
	{
		// As AssertConstrain(Type, _Program->_typeType) (LSA:23544), which changes nothing but a flow type of the analysis
		if (MentionsSlotType(NameType))
		{
			IQueryContext& Context = Analysis.Context;
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			const TQueryHandle<FType> TypeType =
				Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::None);
			if (Constrain(Relation, NameType, TypeType) != ESubtype::Yes)
			{
				// TODO: a relation that is not handled (TypeRelations.h)
				return false;
			}
		}
		if (!MaybeAppendAttributesNotAllowedError(Analysis, Name))
		{
			return false;
		}
		return AnalyzeTypeMacroCall(Analysis, MacroCall, NameNode, ExprCtx, OutNode);
	}
	if (NameNodeType == VerseInc::EAstNodeType::Identifier_Function)
	{
		// Interpret a macro in the form parametric_type(...){...} as (parametric_type(...)){...}
		if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m2))
		{
			OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
			return true;
		}

		return AnalyzeFunctionMacroCall(Analysis, MacroCall, NameNode, nullptr, ExprCtx, OutNode);
	}
	if (!bError)
	{
		// A function is no type here, closed or not (LSA:23552-23574)
		if (NameKind != ETypeKind::Function && !IsNoSubtypeOfTypeKind(NameKind))
		{
			// TODO: a type that is a subtype of `type` by the relation, whose types are flow types (LSA:23575-23594): `false`,
			// a type variable
			return false;
		}
		ReportGlitch(Analysis.Glitches, Name, VerseLegacy::EDiagnostic::ErrSemantic_UnrecognizedMacro, "Macro name must be an identifier");
	}
	OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
	return true;
}

// As AnalyzeUnaryArithmetic (LSA:17134-17200)
static bool AnalyzeUnaryArithmetic(FExpressionAnalysis& Analysis, const VerseInc::CExprUnaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode)
{
	check(Arithmetic.Op() == VerseInc::CExprUnaryArithmetic::EOp::Negate);

	const VerseInc::CExpressionBase& Operand = *Arithmetic.Operand();
	if (Operand.GetNodeType() == VerseInc::EAstNodeType::Literal_Number)
	{
		// The negation folds into the literal: no node is of it, and its mapping is removed
		return AnalyzeNumberLiteral(Analysis, static_cast<const VerseInc::CExprNumber&>(Operand), true, OutNode);
	}
	if (Operand.GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		// Two negations fold away: no node is of either, and their mappings are removed
		return AnalyzeExpression(Analysis, *static_cast<const VerseInc::CExprUnaryArithmetic&>(Operand).Operand(), ExprCtx, OutNode);
	}

	return AnalyzeNegation(Analysis, Arithmetic, ExprCtx, OutNode);
}

// As IsUsingMacroCall (LSA:24234-24248): `using` is the one macro that takes an attribute
static bool IsUsingMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	if (Node.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		return false;
	}
	const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(Node).Name();
	return MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName)._Symbol.GetText() == Analysis.Context.GetQueryData<FExpressionWords>()->UsingMacro.ToStringView();
}

bool MaybeAppendAttributesNotAllowedError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	if (!Node.MayHaveAttributes() && !IsUsingMacroCall(Analysis, Node) && Node.HasAttributes())
	{
		// As MaybeAppendAttributesNotAllowedError (LSA:24251-24258)
		if (!IsMapped(Node))
		{
			// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
			return false;
		}
		AppendAttributesNotAllowedError(Analysis, Node, Node.GetErrorDesc());
	}
	return true;
}

// As AnalyzeExpressionAstImpl (LSA:11561-11745). The switch has a case per node that is analyzed, as its switch has.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
// OutOverloaded: of the callee of a call, what has the functions an identifier means where it means several. Null of any other node.
static bool AnalyzeExpressionImpl(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FExprCtx& ExprCtx, int32& OutNode, const FExprArgs& ExprArgs,
	FOverloadedCallee* OutOverloaded = nullptr)
{
	if (!MaybeAppendAttributesNotAllowedError(Analysis, Node))
	{
		return false;
	}

	// As the guard of _Context._VstNode (LSA:11573)
	TGuardValue<const VerseInc::CExpressionBase*> VstNodeGuard(Analysis.VstNode, IsMapped(Node) ? &Node : Analysis.VstNode);

	// Stays set under a tuple or a named value
	const bool bCouldBeAnalyzingArgument = Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed || Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple;
	TGuardValue<bool> MightBeAnalyzingArgument(Analysis.bIsAnalyzingArgumentsInInvocation, bCouldBeAnalyzingArgument ? Analysis.bIsAnalyzingArgumentsInInvocation : false);

	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_Logic:
		// The legacy analyzer leaves one as it is (LSA:11594): it makes them itself, of `true` and `false`. The desugarer
		// makes none, so no root has one.
		checkNoEntry();
		return false;
	case VerseInc::EAstNodeType::Literal_Number:
		return AnalyzeNumberLiteral(Analysis, static_cast<const VerseInc::CExprNumber&>(Node), false, OutNode);
	case VerseInc::EAstNodeType::Literal_Char:
		return AnalyzeCharLiteral(Analysis, static_cast<const VerseInc::CExprChar&>(Node), OutNode);
	case VerseInc::EAstNodeType::Literal_String:
		return AnalyzeStringLiteral(Analysis, static_cast<const VerseInc::CExprString&>(Node), OutNode);
	case VerseInc::EAstNodeType::Literal_Path:
		return AnalyzePathLiteral(Analysis, static_cast<const VerseInc::CExprPath&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::PathPlusSymbol:
		return AnalyzePathPlusSymbol(Analysis, static_cast<const VerseInc::CExprPathPlusSymbol&>(Node), OutNode);
	case VerseInc::EAstNodeType::MacroCall:
		return AnalyzeMacroCall(Analysis, static_cast<const VerseInc::CExprMacroCall&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
		// The tuple stays where it is, with its mapping
		return AnalyzeTupleValue(Analysis, static_cast<const VerseInc::CExprMakeTuple&>(Node).GetSubExprs(), GetSourceId(Analysis, Node), IsMapped(Node), ExprCtx, -1, OutNode);
	case VerseInc::EAstNodeType::Flow_CodeBlock:
		return AnalyzeCodeBlock(Analysis, static_cast<const VerseInc::CExprCodeBlock&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
		return AnalyzeUnaryArithmetic(Analysis, static_cast<const VerseInc::CExprUnaryArithmetic&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Identifier_Unresolved:
		return OutOverloaded != nullptr
			? AnalyzeCalleeIdentifier(Analysis, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), ExprCtx, ExprArgs, OutNode, *OutOverloaded)
			: AnalyzeIdentifier(Analysis, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_Invocation:
		return AnalyzeInvocation(Analysis, static_cast<const VerseInc::CExprInvocation&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
		return AnalyzeBinaryArithmetic(Analysis, static_cast<const VerseInc::CExprBinaryArithmetic&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_Comparison:
		return AnalyzeComparison(Analysis, static_cast<const VerseInc::CExprComparison&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_QueryValue:
		return AnalyzeQueryValue(Analysis, static_cast<const VerseInc::CExprQueryValue&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_MakeNamed:
		return AnalyzeMakeNamed(Analysis, static_cast<const VerseInc::CExprMakeNamed&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Definition:
		return AnalyzeDefinition(Analysis, static_cast<const VerseInc::CExprDefinition&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Definition_Var:
		// As AnalyzeVar (LSA:12548-12556): one that is the left side of a definition is analyzed with the definition
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`var` is only supported on the left-hand side of a definition.");
		OutNode = AddError(Analysis, Node);
		return true;
	case VerseInc::EAstNodeType::Definition_Live:
		AnalyzeLive(Analysis, static_cast<const VerseInc::CExprLive&>(Node), OutNode);
		return true;
	case VerseInc::EAstNodeType::Invoke_Set:
		return AnalyzeSet(Analysis, static_cast<const VerseInc::CExprSet&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Assignment:
		return AnalyzeAssignment(Analysis, static_cast<const VerseInc::CExprAssignment&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_Return:
		return AnalyzeReturn(Analysis, static_cast<const VerseInc::CExprReturn&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
		return AnalyzeBinaryOpLogicalAnd(Analysis, static_cast<const VerseInc::CExprShortCircuitAnd&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
		return AnalyzeBinaryOpLogicalOr(Analysis, static_cast<const VerseInc::CExprShortCircuitOr&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_LogicalNot:
		return AnalyzeLogicalNot(Analysis, static_cast<const VerseInc::CExprLogicalNot&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_If:
		return AnalyzeIf(Analysis, static_cast<const VerseInc::CExprIf&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_Break:
		return AnalyzeBreak(Analysis, static_cast<const VerseInc::CExprBreak&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_MakeRange:
		return AnalyzeMakeRange(Analysis, static_cast<const VerseInc::CExprMakeRange&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		return AnalyzeArrayTypeFormer(Analysis, static_cast<const VerseInc::CExprArrayTypeFormer&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_MapFormer:
		return AnalyzeMapTypeFormer(Analysis, static_cast<const VerseInc::CExprMapTypeFormer&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_OptionFormer:
		return AnalyzeOptionTypeFormer(Analysis, static_cast<const VerseInc::CExprOptionTypeFormer&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_Arrow:
		return AnalyzeArrow(Analysis, static_cast<const VerseInc::CExprArrow&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Definition_Where:
		return AnalyzeWhere(Analysis, static_cast<const VerseInc::CExprWhere&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Placeholder_:
		return AnalyzePlaceholder(Analysis, Node, OutNode);
	case VerseInc::EAstNodeType::Literal_Function:
		// As AnalyzeFunctionLiteral (LSA:12712-12716)
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Function literals are not yet implemented.");
		OutNode = AddError(Analysis, Node);
		return true;
	case VerseInc::EAstNodeType::Invoke_PointerToReference:
		return AnalyzePointerToReference(Analysis, static_cast<const VerseInc::CExprPointerToReference&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Error_:
		// Ignore errors, as they correspond to a glitch produced during desugaring: the node stays as it is (LSA:11579-11581)
		if (!IsMapped(Node) || Node.CanFail(nullptr))
		{
			// TODO: an error of the desugarer that can fail, which the tree has no flag for, and one with no mapping
			return false;
		}
		OutNode = AddError(Analysis, Node);
		return true;
	default:
		// TODO: every other node, one case each as the switch of AnalyzeExpressionAstImpl has them
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

int32 DecayReference(FExpressionAnalysis& Analysis, int32 Node)
{
	const TQueryHandle<FType> Type = Analysis.Tree.Nodes[Node].ResultType;
	if (IsUnknownType(Analysis, Type))
	{
		return Node;
	}
	const FReferenceType* ReferenceType = GetNormalType(Analysis, Type).Get()->As<FReferenceType>();
	if (ReferenceType == nullptr)
	{
		return Node;
	}
	return Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Invoke_ReferenceToValue, ReferenceType->PositiveValueType, Node);
}

bool AnalyzeExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FExprCtx& ExprCtx, int32& OutNode, const FExprArgs& ExprArgs)
{
	// As AnalyzeExpressionAst (LSA:11542-11559)
	if (!AnalyzeExpressionImpl(Analysis, Node, ExprCtx, OutNode, ExprArgs))
	{
		return false;
	}
	if (!ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

bool AnalyzeCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Callee, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode,
	FOverloadedCallee& OutOverloaded)
{
	// As AnalyzeExpressionAst (LSA:11542-11559). A callee that means several functions has no node to read.
	OutNode = -1;
	if (!AnalyzeExpressionImpl(Analysis, Callee, ExprCtx, OutNode, ExprArgs, &OutOverloaded))
	{
		return false;
	}
	if (OutNode != -1 && !ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

const VerseInc::CExpressionBase* FindMappedNode(const FExpressionAnalysis& Analysis, int32 Node)
{
	if (!Analysis.Tree.Nodes[Node].bMapped)
	{
		return Analysis.VstNode;
	}
	return Analysis.Tree.FindVstNode(Node) == nullptr ? Analysis.Tree.GetSource(Node) : nullptr;
}

// As ConstrainExpressionToType and ConstrainTypeToType (LSA:24002-24059). False if not handled.
bool ConstrainExpressionToType(FExpressionAnalysis& Analysis, int32 Expression, const TQueryHandle<FType>& NegativeType, VerseLegacy::EDiagnostic TypeError, const char* TypeDescription,
	const char* ExpressionDescription)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedNode& Node = Analysis.Tree.Nodes[Expression];

	if (GetNormalType(Analysis, NegativeType).Get()->Kind == ETypeKind::Unknown)
	{
		// The unknown type takes the type as a suggestion, which nothing reads (LSA:24036-24040): nothing is constrained
		return true;
	}

	// An error has the unknown type. One, or a tuple of one, constrains the type as any other, and nothing is reported of it
	// (IsUnknownType, LSA:24044).
	const bool bLeftUnknown = IsUnknownType(Analysis, Node.ResultType);
	TQueryHandle<FType> LeftType;
	if (Node.ResultType.IsNullOrEmpty())
	{
		LeftType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}
	else if (!ApplyTypeToType(Analysis, Node.ResultType, LeftType))
	{
		return false;
	}

	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	switch (Constrain(Relation, LeftType, NegativeType))
	{
	case ESubtype::Yes:
		return true;
	case ESubtype::No:
	{
		if (bLeftUnknown)
		{
			return true;
		}

		// The code of a flow type is its child's, as the failed relation left it
		const TQueryHandle<FType> PrintedNegativeType = GetPrintedType(Analysis, NegativeType);
		const TQueryHandle<FType> PrintedLeftType = GetPrintedType(Analysis, LeftType);
		if (PrintedNegativeType.IsNullOrEmpty() || PrintedLeftType.IsNullOrEmpty())
		{
			// TODO: the code of a type with the type of a class identifier in it: with what a class satisfies in AsCode
			return false;
		}

		if (IsUnknownType(Analysis, NegativeType))
		{
			// Nothing is reported where the right type has the unknown type in it (IsUnknownType, LSA:24044-24045)
			return true;
		}
		const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, Expression);
		if (GlitchNode == nullptr)
		{
			// TODO: the glitch of an expression mapped to a Vst node no desugared node has, and of one with no mapping where nothing around has one (LSA:24017)
			return false;
		}

		// As QualifyIfUnqualifiedAreEqual (LSA:23907-23916)
		uLang::CUTF8String Expected = AsCode(Context, *PrintedNegativeType.Get());
		uLang::CUTF8String Given = AsCode(Context, *PrintedLeftType.Get());
		if (Expected == Given)
		{
			Expected = AsCode(Context, *PrintedNegativeType.Get(), ETypeStringFlag::Qualified);
			Given = AsCode(Context, *PrintedLeftType.Get(), ETypeStringFlag::Qualified);
		}
		ReportGlitch(Analysis.Glitches, *GlitchNode, TypeError,
			uLang::CUTF8String("%s a value of type %s, but %s is an incompatible value of type %s.%s", TypeDescription, Expected.AsCString(), ExpressionDescription, Given.AsCString(),
				GetNormalType(Analysis, NegativeType).Get()->Kind == ETypeKind::Option ? " Did you mean `option`?" : ""));
		return true;
	}
	case ESubtype::NotHandled:
	default:
		return false;
	}
}

bool ApplyTypeToExpression(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, int32 Expression, VerseLegacy::EDiagnostic TypeError,
	const char* TypeDescription, const char* ExpressionDescription, int32& OutNode)
{
	// As ApplyTypeToExpression (LSA:24084-24106)
	if (!ConstrainExpressionToType(Analysis, Expression, NegativeType, TypeError, TypeDescription, ExpressionDescription))
	{
		return false;
	}

	// The node has no mapping, and no type is written for it
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = Tree.Nodes[Expression].Source;
	OutNode = Tree.AddInvokeType(Source, false, PositiveType, FAnalyzedInvokeType{NegativeType, false, -1, Expression});
	return true;
}

int32 AddNewPointer(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& PointerType, int32 Value)
{
	// The node has no mapping. _LiveScope, the capture scope of a `live` value (LSA:21955-21961), is a scope of the tree
	// that no node names (AnalyzeDataDefinitionValue).
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = Tree.Nodes[Value].Source;
	return Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_NewPointer, Source, false, PointerType, MakeArrayView(&Value, 1));
}
