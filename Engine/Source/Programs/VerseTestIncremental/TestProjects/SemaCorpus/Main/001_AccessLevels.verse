# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Module-level data definitions whose access level is stated in a form of its own. Every fact `semacompare Main` lists of this file is expected to be `same`.

# scoped{} access levels with module paths
ScopedToMain<scoped{/incremental.test/SemaCorpus/Main}>:int = 1
ScopedToInner<scoped{/incremental.test/SemaCorpus/Main/Inner}>:int = 1
ScopedToBoth<scoped{/incremental.test/SemaCorpus/Main, /incremental.test/SemaCorpus/Main/Inner}>:int = 1
ScopedToMainTwice<scoped{/incremental.test/SemaCorpus/Main, /incremental.test/SemaCorpus/Main}>:int = 1

# scoped{} access levels with a submodule by name
ScopedToInnerByName<scoped{Inner}>:int = 1
ScopedToMainAndInnerByName<scoped{/incremental.test/SemaCorpus/Main, Inner}>:int = 1
ScopedToInnerByNameAndPath<scoped{Inner, /incremental.test/SemaCorpus/Main/Inner}>:int = 1

# Scoped access levels defined in source
main_scope := scoped{/incremental.test/SemaCorpus/Main}
inner_scope := scoped{Inner}
ScopedByDefinition<main_scope>:int = 1
ScopedByDefinitionOfName<inner_scope>:int = 1
ScopedBeforeDefinition<later_scope>:int = 1
later_scope := scoped{/incremental.test/SemaCorpus/Main}
