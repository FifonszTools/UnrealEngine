# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names found at each step of the walk from a snippet to the program: the snippet's module, the modules the package's Verse path implies around it, and the Verse module the program uses. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Defined here, and used from the directory module Inner too (Inner/ScopeChainInner.verse)
step_class := class{}
step_alias := []int
step_level := scoped{Main}

# The snippet's module: a definition of this snippet, and one of another snippet of the module
StepOwnClass:?step_class = false
StepOtherSnippet:?nominal_plain_class = false

# The snippet's module: a directory module in it, by name
StepToInner<scoped{Inner}>:int = 1

# The module the Verse path implies around the package's root module: the root module, by name
StepToMain<scoped{Main}>:int = 1
StepToMainByLevel<step_level>:int = 1

# The module the Verse path implies around that one: the module `SemaCorpus`, by name
StepToSemaCorpus<scoped{SemaCorpus}>:int = 1
StepToSemaCorpusAndMain<scoped{SemaCorpus, Main}>:int = 1

# The Verse module, which the program uses: built-in definitions
StepBuiltIn<public>:[]float = array{}
