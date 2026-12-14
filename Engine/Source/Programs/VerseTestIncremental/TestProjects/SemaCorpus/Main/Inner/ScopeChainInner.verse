# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names the walk from a snippet of a directory module finds in the module the directory module is in, and in the scopes around that one. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# The module one up: definitions of 011_ScopeChain.verse
InnerStepClass:?step_class = false
InnerStepAlias:step_alias = array{}
InnerStepLevel<step_level>:int = 1

# The module one up: this directory module, by name
InnerStepToInner<scoped{Inner}>:int = 1

# The modules the Verse path implies: the package's root module and `SemaCorpus`, by name
InnerStepToMain<scoped{Main}>:int = 1
InnerStepToSemaCorpus<scoped{SemaCorpus}>:int = 1

# The Verse module, which the program uses: built-in definitions
InnerStepBuiltIn<public>:?logic = false
