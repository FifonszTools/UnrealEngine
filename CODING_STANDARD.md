# C++ Coding Standard

Applies to our own code

## Naming

- Use PascalCase and U.S. English. Types and variables are nouns, functions are verbs.
- Prefix function parameters with `In` or `Out` depending on usage: `InDamage`, `OutHitResult`.
- Prefix booleans with `b`. With a parameter prefix, `b` comes first: `bInForce`, `bOutResult`.
- Functions that return `bool` ask a question: `IsAlive()`, `CanFire()`.
- Macros are upper case with a `UE_` prefix: `UE_MY_MACRO`.

## Language

- Use `auto` only for structured bindings, lambdas, iterators, very long types such as `TMap<FGameplayTag, TArray<TObjectPtr<UAnimMontage>>>`, and templates where the type is hard to name. Never use it for trivial, short or easy to read types.
- Use `const` wherever a value, parameter or function does not modify anything, but not on by-value return types.
- Mark overrides with both `virtual` and `override`.
- Use `nullptr`, `enum class` and range-based `for`.
- Use assertions like `check` when code expects some state 
- Use sized integers (`int32`, `uint8`) in serialized or replicated data.
- Capture explicitly in lambdas, never `[&]` or `[=]`. Use weak pointers in deferred lambdas.
- Prefer Unreal containers and strings over `std` ones. 
- Wrap string literals in `TEXT()`.
- Prefer enums to `bool` flag parameters
- Prefer structs to more than 3 function parameters
- Put new non-reflected APIs in a `UE::` namespace. No `using` declarations at global scope, including in `.cpp` files.
- Use intermediate variables to simplify complicated expressions

## Unreal types

- Use `TObjectPtr<T>` instead of raw pointers for `UPROPERTY()` fields.
- Use `EditDefaultsOnly` for actor components in actors, instead of `VisibleAnywhere`, `VisibleDefaultsOnly` or `VisibleInstanceOnly`.
- Hide irrelevant categories with `UCLASS(HideCategories = (...))`.

## Headers

- Start with the copyright line, then `#pragma once`.
- Include as little as possible and prefer forward declarations. Keep all of them together right after the includes.
- Use each of `public`, `protected` and `private` at most once per type, in that order. Keep members private unless they need wider access.
- Within each access specifier, use this order:
  1. Static functions
  2. Static variables
  3. The type's own member functions
  4. Overridden functions, wrapped in `//~ Begin CLASSNAME Interface` and `//~ End CLASSNAME Interface`, where `CLASSNAME` is the parent that declares them
  5. Member variables
- Define getters and setters that only return or assign a member variable in the header.

## Modules

For every non-engine module:

- Use the least module dependencies possible
- Set this in `Build.cs`:

```csharp
CppCompileWarningSettings.NonInlinedGenCppWarningLevel = WarningLevel.Error;
```

- In the `.cpp` of every header that has a `.generated.h`, add this after the other includes. The name is the header's file name without the extension:

```cpp
#include UE_INLINE_GENERATED_CPP_BY_NAME(FSPawn)
```

## Formatting and comments

- Use comments sparingly, only when the intent cannot be understood from the code. Comment the intent, not what the code already says.
