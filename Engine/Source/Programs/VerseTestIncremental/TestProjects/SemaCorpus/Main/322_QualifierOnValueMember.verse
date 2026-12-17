# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

qualifier_on_value_member := module:
    # A module as the qualifier of an extension method of a value that is no class: an integer, a float, an enumeration
    cq_extension_methods_uses_first := module:
        using{cq_methods}
        TwiceOf(X:int):int = X.(cq_methods:)CqTwice()
        HalfOf(X:float):float = X.(cq_methods:)CqHalf()
        OtherOf(X:cq_side):cq_side = X.(cq_methods:)CqOther().(cq_methods:)CqOther()
        cq_methods := module:
            (X:int).CqTwice<public>():int = X * 2
            (X:float).CqHalf<public>():float = X / 2.0
            (X:cq_side).CqOther<public>():cq_side = if (X = cq_side.Left) then cq_side.Right else cq_side.Left
            cq_side<public> := enum{Left, Right}

    cq_extension_methods_uses_last := module:
        cq_methods := module:
            (X:int).CqTwice<public>():int = X * 2
            (X:float).CqHalf<public>():float = X / 2.0
            (X:cq_side).CqOther<public>():cq_side = if (X = cq_side.Left) then cq_side.Right else cq_side.Left
            cq_side<public> := enum{Left, Right}
        OtherOf(X:cq_side):cq_side = X.(cq_methods:)CqOther().(cq_methods:)CqOther()
        HalfOf(X:float):float = X.(cq_methods:)CqHalf()
        TwiceOf(X:int):int = X.(cq_methods:)CqTwice()
        using{cq_methods}

    # A module as the qualifier of an extension method of an array, an option and a tuple, and of the length of an array, a map and a string
    cq_more_values_uses_first := module:
        using{cq_more}
        FirstOf(A:[]int)<decides><transacts>:int = A.(cq_more:)CqFirst[]
        OrOne(O:?int):int = O.(cq_more:)CqOr(1)
        SumOf():int = (1, 2).(cq_more:)CqSum()
        LengthsOf(X:[]int, Y:[int]int, Z:string):int = X.(/Verse.org/Verse:)Length + Y.(/Verse.org/Verse:)Length + Z.(/Verse.org/Verse:)Length
        cq_more := module:
            (X:[]int).CqFirst<public>()<decides><transacts>:int = X[0]
            (X:?int).CqOr<public>(Y:int):int = X? or Y
            (X:tuple(int, int)).CqSum<public>():int = X(0) + X(1)

    cq_more_values_uses_last := module:
        cq_more := module:
            (X:[]int).CqFirst<public>()<decides><transacts>:int = X[0]
            (X:?int).CqOr<public>(Y:int):int = X? or Y
            (X:tuple(int, int)).CqSum<public>():int = X(0) + X(1)
        LengthsOf(X:[]int, Y:[int]int, Z:string):int = X.(/Verse.org/Verse:)Length + Y.(/Verse.org/Verse:)Length + Z.(/Verse.org/Verse:)Length
        SumOf():int = (1, 2).(cq_more:)CqSum()
        OrOne(O:?int):int = O.(cq_more:)CqOr(1)
        FirstOf(A:[]int)<decides><transacts>:int = A.(cq_more:)CqFirst[]
        using{cq_more}

    # A type alias as the qualifier of a member: of a class, of a class it inherits from, of a struct and of an interface
    cq_type_alias_uses_first := module:
        ValueOf(X:cqa_sub):int = X.(cqa_base_alias:)V + X.(cqa_sub_alias:)W
        CountOf(X:cqa_record):int = X.(cqa_record_alias:)N + X.(cqa_record_alias_two:)N
        CallOf(X:cqa_sub):int = X.(cqa_face_alias:)M()
        SetOf(X:cqa_sub):void = set X.(cqa_sub_alias:)K = 2
        cqa_record_alias_two := cqa_record_alias
        cqa_record_alias := cqa_record
        cqa_face_alias := cqa_face
        cqa_sub_alias := cqa_sub
        cqa_base_alias := cqa_base
        cqa_record := struct:
            N:int = 1
        cqa_sub := class(cqa_base, cqa_face):
            W:int = 2
            var K:int = 0
            M<override>():int = 3
        cqa_base := class:
            V:int = 1
        cqa_face := interface:
            M():int

    cq_type_alias_uses_last := module:
        cqa_face := interface:
            M():int
        cqa_base := class:
            V:int = 1
        cqa_sub := class(cqa_base, cqa_face):
            W:int = 2
            var K:int = 0
            M<override>():int = 3
        cqa_record := struct:
            N:int = 1
        cqa_base_alias := cqa_base
        cqa_sub_alias := cqa_sub
        cqa_face_alias := cqa_face
        cqa_record_alias := cqa_record
        cqa_record_alias_two := cqa_record_alias
        SetOf(X:cqa_sub):void = set X.(cqa_sub_alias:)K = 2
        CallOf(X:cqa_sub):int = X.(cqa_face_alias:)M()
        CountOf(X:cqa_record):int = X.(cqa_record_alias:)N + X.(cqa_record_alias_two:)N
        ValueOf(X:cqa_sub):int = X.(cqa_base_alias:)V + X.(cqa_sub_alias:)W

    # A type alias as the qualifier of a name with no context, in a class: of the class and of a class it inherits from
    cq_type_alias_no_context_uses_first := module:
        cqa_top_alias := cqa_top
        cqa_low_alias := cqa_low
        cqa_low := class(cqa_top):
            Sum():int = (cqa_top_alias:)V + (cqa_top_alias:)Get() + (cqa_low_alias:)Own()
            Own():int = 3
            var Count:int = 0
            Bump():void = set (cqa_low_alias:)Count = 1
        cqa_top := class:
            V:int = 1
            Get():int = 2

    cq_type_alias_no_context_uses_last := module:
        cqa_top := class:
            V:int = 1
            Get():int = 2
        cqa_low := class(cqa_top):
            Sum():int = (cqa_top_alias:)V + (cqa_top_alias:)Get() + (cqa_low_alias:)Own()
            Own():int = 3
            var Count:int = 0
            Bump():void = set (cqa_low_alias:)Count = 1
        cqa_low_alias := cqa_low
        cqa_top_alias := cqa_top

    # A type alias in a module as the qualifier, named with the module
    cq_type_alias_in_module_uses_first := module:
        QualifiedValueOf(X:cqa_home.cqa_item):int = X.(cqa_home.cqa_item_alias:)V + X.(cqa_home.cqa_inner.cqa_inner_alias:)V
        cqa_kept := class(cqa_home.cqa_item):
            Twice():int = (cqa_home.cqa_item_alias:)V * 2
        cqa_home := module:
            cqa_item<public> := class:
                V<public>:int = 1
            cqa_item_alias<public> := cqa_item
            cqa_inner<public> := module:
                cqa_inner_alias<public> := cqa_item

    cq_type_alias_in_module_uses_last := module:
        cqa_home := module:
            cqa_item<public> := class:
                V<public>:int = 1
            cqa_item_alias<public> := cqa_item
            cqa_inner<public> := module:
                cqa_inner_alias<public> := cqa_item
        cqa_kept := class(cqa_home.cqa_item):
            Twice():int = (cqa_home.cqa_item_alias:)V * 2
        QualifiedValueOf(X:cqa_home.cqa_item):int = X.(cqa_home.cqa_item_alias:)V + X.(cqa_home.cqa_inner.cqa_inner_alias:)V

    # A function that names itself with a type alias of its class as the qualifier
    cq_type_alias_own_name_uses_first := module:
        cqa_counter := class:
            Down(N:int):int = if (N > 0) then (cqa_counter_alias:)Down(N - 1) else 0
        cqa_counter_alias := cqa_counter

    cq_type_alias_own_name_uses_last := module:
        cqa_counter_alias := cqa_counter
        cqa_counter := class:
            Down(N:int):int = if (N > 0) then (cqa_counter_alias:)Down(N - 1) else 0

    # The function of a parametric type as the qualifier of a member of an instance of it and of a class that inherits from one
    cq_parametric_type_uses_first := module:
        BoxValueOf(X:cqa_box(int)):int = X.(cqa_box:)V + X.(cqa_box:)Get()
        SubValueOf(X:cqa_box_sub):int = X.(cqa_box:)V + X.(cqa_box_sub:)W
        PickOf(X:cqa_box_sub):int = X.(cqa_pick:)Pick()
        AnyValueOf(X:cqa_box(u) where u:type):u = X.(cqa_box:)V
        cqa_box_sub := class(cqa_box(int), cqa_pick(int)):
            W:int = 1
            Pick<override>():int = 2
        cqa_pick(t:type) := interface:
            Pick():t
        cqa_box(t:type) := class:
            V:t
            Get():t = Self.(cqa_box:)V

    cq_parametric_type_uses_last := module:
        cqa_box(t:type) := class:
            V:t
            Get():t = Self.(cqa_box:)V
        cqa_pick(t:type) := interface:
            Pick():t
        cqa_box_sub := class(cqa_box(int), cqa_pick(int)):
            W:int = 1
            Pick<override>():int = 2
        AnyValueOf(X:cqa_box(u) where u:type):u = X.(cqa_box:)V
        PickOf(X:cqa_box_sub):int = X.(cqa_pick:)Pick()
        SubValueOf(X:cqa_box_sub):int = X.(cqa_box:)V + X.(cqa_box_sub:)W
        BoxValueOf(X:cqa_box(int)):int = X.(cqa_box:)V + X.(cqa_box:)Get()

    # A type alias as the qualifier of the name a data member or an enumerator defines
    cq_definition_alias_uses_first := module:
        DefinedValueOf(X:cqa_def_leaf):int = X.V + X.(cqa_def_base_alias:)V + X.W + X.U
        cqa_def_leaf := class(cqa_def_mid):
            (cqa_def_mid_alias:)V<override>:int = 3
        cqa_def_mid := class(cqa_def_base, cqa_def_face):
            (cqa_def_base_chain:)V<override>:int = 2
            (cqa_def_face_alias:)W<override>:int = 2
            (cqa_def_mid_alias:)U:int = 1
        cqa_def_face := interface:
            W:int
        cqa_def_base := class:
            V:int = 1
        cqa_def_pair := struct:
            (cqa_def_pair_alias:)A:int = 0
        cqa_def_kind := enum{(cqa_def_kind_alias:)cqa_def_one, cqa_def_two}
        cqa_def_base_chain := cqa_def_base_alias
        cqa_def_base_alias := cqa_def_base
        cqa_def_mid_alias := cqa_def_mid
        cqa_def_face_alias := cqa_def_face
        cqa_def_pair_alias := cqa_def_pair
        cqa_def_kind_alias := cqa_def_kind

    cq_definition_alias_uses_last := module:
        cqa_def_kind_alias := cqa_def_kind
        cqa_def_pair_alias := cqa_def_pair
        cqa_def_face_alias := cqa_def_face
        cqa_def_mid_alias := cqa_def_mid
        cqa_def_base_alias := cqa_def_base
        cqa_def_base_chain := cqa_def_base_alias
        cqa_def_kind := enum{(cqa_def_kind_alias:)cqa_def_one, cqa_def_two}
        cqa_def_pair := struct:
            (cqa_def_pair_alias:)A:int = 0
        cqa_def_base := class:
            V:int = 1
        cqa_def_face := interface:
            W:int
        cqa_def_mid := class(cqa_def_base, cqa_def_face):
            (cqa_def_base_chain:)V<override>:int = 2
            (cqa_def_face_alias:)W<override>:int = 2
            (cqa_def_mid_alias:)U:int = 1
        cqa_def_leaf := class(cqa_def_mid):
            (cqa_def_mid_alias:)V<override>:int = 3
        DefinedValueOf(X:cqa_def_leaf):int = X.V + X.(cqa_def_base_alias:)V + X.W + X.U

    # A type alias as the qualifier of the name a method defines
    cq_method_alias_uses_first := module:
        MethodValueOf(X:cqa_meth_leaf):int = X.Get() + X.(cqa_meth_base_alias:)Get() + X.(cqa_meth_base:)Get() + X.Own() + X.Pick(1) + X.Pick(1.0) + X.Pick("a") + X.Face()
        cqa_meth_leaf := class(cqa_meth_mid):
            (cqa_meth_base_alias:)Get<override>():int = (super:)Get() + 1
        cqa_meth_mid := class(cqa_meth_base, cqa_meth_face):
            (cqa_meth_base_chain:)Get<override>():int = 1
            (cqa_meth_mid_alias:)Own():int = (cqa_meth_mid_alias:)Own2() + Get() + (cqa_meth_mid:)Own2()
            (cqa_meth_mid_alias:)Own2():int = 2
            (cqa_meth_base_alias:)Pick<override>(X:int):int = 1
            (cqa_meth_base_alias:)Pick<override>(X:float):int = 1
            (cqa_meth_mid_alias:)Pick(X:string):int = 2
            (cqa_meth_face_alias:)Face<override>():int = 3
        cqa_meth_face := interface:
            Face():int
        cqa_meth_base := class:
            Get():int = 0
            Pick(X:int):int = 0
            Pick(X:float):int = 0
        cqa_meth_base_chain := cqa_meth_base_alias
        cqa_meth_base_alias := cqa_meth_base
        cqa_meth_mid_alias := cqa_meth_mid
        cqa_meth_face_alias := cqa_meth_face

    cq_method_alias_uses_last := module:
        cqa_meth_face_alias := cqa_meth_face
        cqa_meth_mid_alias := cqa_meth_mid
        cqa_meth_base_alias := cqa_meth_base
        cqa_meth_base_chain := cqa_meth_base_alias
        cqa_meth_base := class:
            Get():int = 0
            Pick(X:int):int = 0
            Pick(X:float):int = 0
        cqa_meth_face := interface:
            Face():int
        cqa_meth_mid := class(cqa_meth_base, cqa_meth_face):
            (cqa_meth_base_chain:)Get<override>():int = 1
            (cqa_meth_mid_alias:)Own():int = (cqa_meth_mid_alias:)Own2() + Get() + (cqa_meth_mid:)Own2()
            (cqa_meth_mid_alias:)Own2():int = 2
            (cqa_meth_base_alias:)Pick<override>(X:int):int = 1
            (cqa_meth_base_alias:)Pick<override>(X:float):int = 1
            (cqa_meth_mid_alias:)Pick(X:string):int = 2
            (cqa_meth_face_alias:)Face<override>():int = 3
        cqa_meth_leaf := class(cqa_meth_mid):
            (cqa_meth_base_alias:)Get<override>():int = (super:)Get() + 1
        MethodValueOf(X:cqa_meth_leaf):int = X.Get() + X.(cqa_meth_base_alias:)Get() + X.(cqa_meth_base:)Get() + X.Own() + X.Pick(1) + X.Pick(1.0) + X.Pick("a") + X.Face()
