# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The arguments of an attribute whose class is of the source (`Attributes/122_AttributeArgumentClasses.verse`): `@c{A := 1}` on each kind of definition, with no argument, with each kind of value, with a member that has no default value, written as a specifier, and with a qualified name. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same` but the digest lines of a definition whose attribute has arguments, which are not handled. No attribute that is a call: the functions an attribute may call are constructor functions, which are not handled, or of a package with the role `External` and a Verse path of Epic's.

using{/UnrealEngine.com/SemaCorpusAttributes}

# On each kind of definition
@aa_note{Text := "data", Count := 1}
AaData:int = 0
@aa_note{}
AaEmpty:int = 0
@aa_note{Text := "function"}
AaFunction():int = 1
@aa_note{Text := "class"}
aa_class := class:
    @aa_note{Text := "member", Count := 2}
    AaMember:int = 0
    @aa_note{Count := 3}
    AaMethod():int = AaMember
@aa_note{Text := "struct"}
aa_struct := struct{}
@aa_note{Text := "interface"}
aa_interface := interface{}
@aa_note{Text := "enum"}
aa_enum := enum:
    @aa_note{Text := "enumerator"}
    AaFirst
    AaSecond
@aa_note{Text := "module"}
aa_module := module{}
@aa_note{Text := "alias"}
aa_alias := int

# Each kind of value
@aa_values{AnInt := 1, AFloat := 1.5, ALogic := true, AChar := 'c', AString := "s"}
AaLiterals:int = 0
@aa_values{Ints := array{1, 2, 3}, Strings := array{"a", "b"}, MaybeInt := option{4}}
AaContainers:int = 0
@aa_values{Inner := aa_inner{InnerText := "inner", InnerCount := 5}}
AaInner:int = 0

# A member with no default value
@aa_required{Needed := 1}
AaRequired:int = 0

# Written as a specifier
AaSpecified<aa_specifier{Level := 1}>:int = 0

# With a qualified name
@(/UnrealEngine.com/SemaCorpusAttributes:)aa_note{Text := "qualified"}
AaQualified:int = 0
