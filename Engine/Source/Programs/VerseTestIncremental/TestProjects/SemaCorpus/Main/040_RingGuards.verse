# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names whose lookup is asked while a level, an override link or a signature is being found, where no ring is closed: the specifier of data whose name the members of its class have too, the specifier of data and the module of its `scoped{..}` where data of another module has the name too, a `scoped{..}` level asked from outside its module, and members that override whose types name each other's classes. Every fact, identifier line, `expr` line and digest line `semacompare Main` lists of this file is expected to be `same`; a join or meet that is a flow type and the variance members of a parametric class are counted with their reasons.

# A specifier of data that is looked up from its class, where the class and its super class have a member of the name: the member is found, so the name says no level
RgSpecLevels<public> := module:
    rg_spec_level<public> := scoped{RgSpecLevels}

RgSpec := module:
    rg_spec_base := class:
        rg_spec_level:int = 0

    rg_spec_sub := class(rg_spec_base):
        rg_spec_level<override>:int = 1
        RgSpecData<RgSpecLevels.rg_spec_level>:int = 0

# The same where one class alone has the name
RgOneLevels<public> := module:
    rg_one_level<public> := scoped{RgOneLevels}

RgOne := module:
    rg_one_base := class:
        RgOneOther:int = 0

    rg_one_sub := class(rg_one_base):
        rg_one_level:int = 1
        RgOneData<RgOneLevels.rg_one_level>:int = 0
        RgOnePublic<public>:int = 0

# A specifier of data with two definitions of its name, one of them data that is scoped to its own module: that one is not accessible, and the level is what is meant
RgDataA<public> := module:
    rg_data_level<public> := scoped{RgDataA}

RgDataB<public> := module:
    rg_data_level<scoped{RgDataB}>:int = 0

RgDataC := module:
    using{RgDataA}
    using{RgDataB}
    RgData<rg_data_level>:int = 0

# The same where the data has a built-in level, and where it has none
RgWordA<public> := module:
    rg_word_level<public> := scoped{RgWordA}
    rg_none_level<public> := scoped{RgWordA}

RgWordB<public> := module:
    rg_word_level<internal>:int = 0
    rg_none_level:int = 0

RgWordC := module:
    using{RgWordA}
    using{RgWordB}
    RgWord<rg_word_level>:int = 0
    RgNone<rg_none_level>:int = 0

# A module of `scoped{..}` on data, by its name, where data of another module has the name too
RgEntryA<public> := module:
    rg_entry_m<public> := module{}

RgEntryB<public> := module:
    rg_entry_m<internal>:int = 0

RgEntryC := module:
    using{RgEntryA}
    using{RgEntryB}
    RgEntry<scoped{rg_entry_m}>:int = 0

# The same where that data is scoped by a path
RgPathA<public> := module:
    rg_path_m<public> := module{}

RgPathB<public> := module:
    rg_path_m<scoped{/incremental.test/SemaCorpus/Main/RgPathB}>:int = 0

RgPathC := module:
    using{RgPathA}
    using{RgPathB}
    RgPath<scoped{rg_path_m}>:int = 0

# The left of the dot of a specifier of data, where data of another module has the name too
RgDotA<public> := module:
    rg_dot_m<public> := module:
        rg_dot_level<public> := scoped{RgDotA}

RgDotB<public> := module:
    rg_dot_m:int = 0

RgDotC := module:
    using{RgDotA}
    using{RgDotB}
    using{RgDotA.rg_dot_m}
    RgDot<rg_dot_m.rg_dot_level>:int = 0

# A `scoped{..}` level grants access to the module it names and to what is in it: of two definitions of a name the one that is accessible is meant
RgGrantA<public> := module:
    rg_grant_t<public> := int

RgGrantB<public> := module:
    rg_grant_t<scoped{RgGrantUser}> := logic

RgGrantC<public> := module:
    rg_grant_t<scoped{RgGrantB}> := float

RgGrantUser<public> := module:
    using{RgGrantB}
    using{RgGrantC}
    RgGranted:?rg_grant_t = false
    RgGrantInner<public> := module:
        RgGrantedInner:?rg_grant_t = false

# Members that override, whose types name classes of the module only
rg_ctl_c := class{}
rg_ctl_d := class(rg_ctl_c){}

rg_ctl_base := class:
    A:?rg_ctl_c = false
    F(X:rg_ctl_d):?rg_ctl_c = false

rg_ctl_sub := class(rg_ctl_base):
    A<override>:?rg_ctl_d = false
    F<override>(X:rg_ctl_c):?rg_ctl_d = false

# An enumerator through its enumeration, beside an alias of the enumeration
rg_alias_e := enum{rg_alias_first, rg_alias_second}
rg_alias := rg_alias_e
RgAliasPlain:rg_alias_e = rg_alias_e.rg_alias_first
RgAliasTyped:?rg_alias = false

# The forms a ring finder over names must not take for a ring: an alias and the class that names it in its super type and in a member; a parametric type whose member names an alias of an instance of another
rg_nr_p(t:type) := class<unique>{}
rg_nr_c := class(rg_nr_p(rg_nr_a)){}
rg_nr_a := [rg_nr_c]int
RgNrUse:?rg_nr_a = false

rg_nr_d := class:
    Next:?rg_nr_alias = false
rg_nr_alias := rg_nr_d

rg_nr_box(t:type) := class{V:?t = false}
rg_nr_e := class:
    B:?rg_nr_boxed = false
rg_nr_boxed := rg_nr_box(rg_nr_e)

# A class that is concrete only through an override, joined with another and named in the type of a member that overrides
rg_cc_p := class:
    M:int
    N:?rg_cc_p = false

rg_cc_q := class(rg_cc_p):
    M<override>:int = 1
    N<override>:?rg_cc_q = false

rg_cc_r := class(rg_cc_p):
    M<override>:int = 2

RgCcQ:?rg_cc_q = false
RgCcR:?rg_cc_r = false

# The name of a variance member of a parametric class, where the class has members of that name that override each other: the name is taken, and the member has a number
rg_var_base := class:
    Main_rg_var_Variance:int = 0

rg_var(t:type) := class(rg_var_base):
    Main_rg_var_Variance<override>:int = 1
    Value:?t = false
