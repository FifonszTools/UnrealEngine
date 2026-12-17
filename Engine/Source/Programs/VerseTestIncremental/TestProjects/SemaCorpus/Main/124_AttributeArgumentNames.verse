# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Arguments of an attribute that name definitions: data defined after the attribute, two definitions whose attributes name each other, a definition whose attribute names it, and an attribute class that carries attributes with arguments itself (`Attributes/122_AttributeArgumentClasses.verse`). Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same` but the digest lines of a definition whose attribute has arguments, which are not handled.

using{/UnrealEngine.com/SemaCorpusAttributes}

# Data of the module, one defined after the attribute
AaNumber:int = 0
@aa_values{AnInt := AaNumber, AString := AaText}
AaNamed:int = 0
AaText:string = "text"

# Two definitions whose attributes name each other
@aa_values{AnInt := AaSecondOfTwo}
AaFirstOfTwo:int = 1
@aa_values{AnInt := AaFirstOfTwo}
AaSecondOfTwo:int = 2

# A definition whose attribute names it
@aa_values{AnInt := AaSelf}
AaSelf:int = 3

# An attribute class that carries attributes itself
@aa_carrier{Carried := 4}
AaCarried:int = 0
