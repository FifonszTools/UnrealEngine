// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The semantic value-traversal kernel: ONE structural recursion through
// described values, driven by the Reflect<> field descriptors. Policies
// select branches, receive events and steer (Continue / SkipChildren /
// Stop); the kernel owns category dispatch, child enumeration, path frames
// and control propagation - a policy never implements its own recursion.
//
// SEMANTIC tier: values as the schema declares them. Storage traversal
// (reflect::Walker) keeps its own rules - it may treat a scalar-only record
// as a leaf; this kernel never does. Hostile-input validation stays
// deliberately independent.

#include "n2io/Introspect.h"
#include "n2io/Macros.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace walk {

using n2io::Control;

// Hooks receive the descriptor STATICALLY - never a recovered offset.
template<class TField>
struct FieldTag {};

// The slot map's two projections as GENUINE field descriptors, so both walk
// through the ordinary field path (framing, Wants gating) without the slot
// map being guessed to be a record. Neither declares a Column.
template<std::uint16_t OTV>
struct SlotMapIdsField : Field<SlotMap<OTV>, decltype(SlotMap<OTV>::ids), &SlotMap<OTV>::ids> {
    static constexpr const char* name() {
        return "ids";
    }
};

template<std::uint16_t OTV>
struct SlotMapOrdinalToSlotField : Field<SlotMap<OTV>, decltype(SlotMap<OTV>::ordinalToSlot), &SlotMap<OTV>::ordinalToSlot> {
    static constexpr const char* name() {
        return "ordinalToSlot";
    }
};

// ContainsPids: can T's value graph reach a PersistentId leaf? Drives
// identity-policy pruning (remap); reference-cell relevance is the declared
// Column's role (a RefColumn), decided by policies per field. A branch's
// PID content is not its offset content (reflect::HasOwnedOffsets).

template<typename T, bool Described = reflect::HasFields<T>::value>
struct ContainsPids;

namespace impl {

template<class TList>
struct AnyFieldContainsPids;

template<>
struct AnyFieldContainsPids<TypeList<>> {
    static const bool value = false;
};

template<class THead, class... TTail>
struct AnyFieldContainsPids<TypeList<THead, TTail...>> {
    static const bool value = ContainsPids<typename THead::Value>::value || AnyFieldContainsPids<TypeList<TTail...>>::value;
};

template<typename T>
struct StripWrapper {
    using type = T;
    static const bool kStripped = false;
};

template<typename U>
struct StripWrapper<Array<U>> {
    using type = U;
    static const bool kStripped = true;
};

template<typename U>
struct StripWrapper<Pointer<U>> {
    using type = U;
    static const bool kStripped = true;
};

template<typename U, std::size_t N>
struct StripWrapper<U[N]> {
    using type = U;
    static const bool kStripped = true;
};

}  // namespace impl

namespace impl {

// Recurse only through a genuinely stripped wrapper: && does not
// short-circuit template INSTANTIATION, so the unstripped arm must never
// name ContainsPids<T> again.
template<typename T, bool Stripped = StripWrapper<T>::kStripped>
struct WrappedContainsPids;

}  // namespace impl

template<typename T>
struct ContainsPids<T, true> {
    static const bool value = impl::AnyFieldContainsPids<typename Reflect<T>::Fields::List>::value;
};

template<typename T>
struct ContainsPids<T, false> {
    // A SlotMap's ids column IS PersistentId content.
    static const bool value =
        std::is_same<T, PersistentId>::value || reflect::IsSlotMap<T>::value || impl::WrappedContainsPids<T>::value;
};

namespace impl {

template<typename T>
struct WrappedContainsPids<T, true> {
    static const bool value = ContainsPids<typename StripWrapper<T>::type>::value;
};

template<typename T>
struct WrappedContainsPids<T, false> {
    static const bool value = false;
};

}  // namespace impl

// CRTP base supplying no-op defaults for every hook and all-branches-wanted
// selection; a policy overrides only what it acts on:
//   Wants<TField>          - compile-time branch gate, decided per field
//                            descriptor BEFORE any value is read.
//   kSlotMapIdentity       - walk the slot map's ids (logical identity).
//   kSlotMapBookkeeping    - walk ordinalToSlot (physical representation).
//   enterField/leaveField  - field framing, descriptor attached.
//   enterRecord/leaveRecord- record framing, fired IDENTICALLY for a direct
//                            member, an array element and a pointer target.
//   enterSequence/leaveSequence - container framing.
//   enterTarget/leaveTarget- pointer-target transition (enterTarget fires
//                            for absent targets too, present=false, with no
//                            child walk).
//   leaf(value, component) - typed leaves by overload.
template<class TDerived>
struct PolicyBase {
    template<class TField>
    struct Wants : std::true_type {};

    static const bool kSlotMapIdentity = true;
    static const bool kSlotMapBookkeeping = true;

    template<class TField, typename TValue, class TOwner>
    Control enterField(FieldTag<TField>, TValue&, TOwner&, const PathComponent&) {
        return Control::Continue;
    }

    template<class TField, typename TValue, class TOwner>
    void leaveField(FieldTag<TField>, TValue&, TOwner&, const PathComponent&) {
    }

    template<typename T>
    Control enterRecord(T&, const PathComponent&) {
        return Control::Continue;
    }

    template<typename T>
    void leaveRecord(T&, const PathComponent&) {
    }

    Control enterSequence(LengthType, const PathComponent&) {
        return Control::Continue;
    }

    // SkipChildren suppresses that one element.
    Control element(LengthType, const PathComponent&) {
        return Control::Continue;
    }

    // A sequence of LEAVES may be consumed as one span - hot columns must
    // not pay a component + a hook per cell. NO base default: a policy that
    // declares `Control leafSpan(T* values, LengthType length, const
    // PathComponent&)` receives the bulk span; otherwise the kernel walks per
    // element with the full event stream.

    void leaveSequence(const PathComponent&) {
    }

    Control enterTarget(bool /*present*/, const PathComponent&) {
        return Control::Continue;
    }

    void leaveTarget(const PathComponent&) {
    }

    template<typename T>
    Control leaf(T&, const PathComponent&) {
        return Control::Continue;
    }
};

namespace impl {

template<class TPolicy, typename TPtr>
class HasLeafSpan {
private:
    template<class P>
    static auto detect(int) -> decltype(static_cast<Control>(std::declval<P&>().leafSpan(std::declval<TPtr>(),
                                                                                         std::declval<LengthType>(),
                                                                                         std::declval<const PathComponent&>())),
                                        std::true_type());

    template<class>
    static std::false_type detect(...);

public:
    static const bool value = decltype(detect<TPolicy>(0))::value;
};

template<typename T>
struct SlotMapOtv;

template<std::uint16_t OTV>
struct SlotMapOtv<SlotMap<OTV>> {
    static const std::uint16_t value = OTV;
};

// cv-stripped: a const element reached through a const owner classifies
// like its bare type. Exactly one is true.
template<typename T>
struct Category {
    using Bare = typename std::remove_cv<T>::type;
    static const bool kSequence = reflect::IsArray<Bare>::value;
    static const bool kOptional = reflect::IsPointer<Bare>::value;
    static const bool kSlotMap = reflect::IsSlotMap<Bare>::value;
    static const bool kRecord = reflect::HasFields<Bare>::value && !kSlotMap;
    static const bool kNativeArray = std::is_array<Bare>::value;
    static const bool kLeaf = !kSequence && !kOptional && !kSlotMap && !kRecord && !kNativeArray;
    static_assert(!kLeaf || reflect::IsScalarLeaf<Bare>::value,
                  "undescribed composite leaf: the value walk cannot see its interior - give the type a Reflect<> "
                  "description, or register a scalar the walks keep whole (IsScalarLeaf<T> and ByteOrderSwap<T>)");
};

}  // namespace impl

template<class TPolicy>
struct ValueWalk {
    TPolicy* policy;
    bool stopped;

    explicit ValueWalk(TPolicy* policy_) :
        policy(policy_),
        stopped(false) {
    }

    // The root carries no component of its own; consumers frame units.
    template<class TRoot>
    bool walkFields(TRoot& root) {
        fields(root,
               static_cast<const PathComponent*>(nullptr),
               typename reflect::PlacedFields<typename Reflect<typename std::remove_const<TRoot>::type>::Fields::List>::type{});
        return !stopped;
    }

    // Pack expansion, not suffix recursion (one instantiation per field
    // list; suffix recursion blows the MSVC per-object section limit). The
    // `stopped` short-circuit lives in the wanted visitField branch.
    template<class TOwner, class... TFields>
    void fields(TOwner& owner, const PathComponent* parent, TypeList<TFields...>) {
        N2IO_UNUSED(owner);
        N2IO_UNUSED(parent);
        using expander = int[];
        (void)expander{
            0,
            (visitField<TFields>(owner, parent, std::integral_constant<bool, TPolicy::template Wants<TFields>::value>{}), 0)...};
    }

    template<class TField, class TOwner>
    void visitField(TOwner& owner, const PathComponent* parent, std::true_type /*wanted*/) {
        if (stopped) {
            return;
        }
        auto& value = TField::of(owner);
        const PathComponent component{parent, TField::name(), 0u, PathComponentType::Member};
        const Control control = policy->enterField(FieldTag<TField>{}, value, owner, component);
        if (control == Control::Stop) {
            stopped = true;
        } else if (control == Control::Continue) {
            walkValue(value, &component);
        }
        // Balanced framing: leaveField closes the component, Stop included.
        policy->leaveField(FieldTag<TField>{}, value, owner, component);
    }

    template<class TField, class TOwner>
    void visitField(TOwner&, const PathComponent*, std::false_type /*unwanted: pruned before any read*/) {
    }

    // A forwarder, never a call level of its own: the policy's leaf is
    // inlined (or not) at the site that knows the component statically.
    template<typename T>
    N2IO_FORCE_INLINE typename std::enable_if<impl::Category<T>::kLeaf, void>::type walkValue(T& value,
                                                                                              const PathComponent* component) {
        if (policy->leaf(value, *component) == Control::Stop) {
            stopped = true;
        }
    }

    template<typename T>
    typename std::enable_if<impl::Category<T>::kRecord, void>::type walkValue(T& record, const PathComponent* component) {
        const Control control = policy->enterRecord(record, *component);
        if (control == Control::Stop) {
            stopped = true;
        } else if (control == Control::Continue) {
            fields(record,
                   component,
                   typename reflect::PlacedFields<typename Reflect<typename std::remove_const<T>::type>::Fields::List>::type{});
        }
        policy->leaveRecord(record, *component);
    }

    template<typename T>
    typename std::enable_if<impl::Category<T>::kSequence, void>::type walkValue(T& array, const PathComponent* component) {
        const auto length = array.length();
        const Control control = policy->enterSequence(length, *component);
        if (control == Control::Stop) {
            stopped = true;
        } else if (control == Control::Continue) {
            using Element = typename std::remove_cv<T>::type::ValueType;
            walkElements(array, length, component, std::integral_constant<bool, impl::Category<Element>::kLeaf>{});
        }
        policy->leaveSequence(*component);
    }

    template<typename T>
    void walkElements(T& array, LengthType length, const PathComponent* component, std::true_type /*leaf elements*/) {
        if (length == 0u) {
            return;
        }
        spanOrLoop(array,
                   length,
                   component,
                   std::integral_constant<bool, impl::HasLeafSpan<TPolicy, decltype(array.data())>::value>{});
    }

    template<typename T>
    void spanOrLoop(T& array, LengthType length, const PathComponent* component, std::true_type /*bulk policy*/) {
        if (policy->leafSpan(array.data(), length, *component) == Control::Stop) {
            stopped = true;
        }
    }

    template<typename T>
    void spanOrLoop(T& array, LengthType length, const PathComponent* component, std::false_type /*per-element events*/) {
        walkElements(array, length, component, std::false_type{});
    }

    template<typename T>
    void walkElements(T& array, LengthType length, const PathComponent* component, std::false_type /*structural elements*/) {
        for (LengthType i = 0; i < length && !stopped; ++i) {
            const PathComponent element{component, nullptr, i, PathComponentType::Index};
            const Control at = policy->element(i, element);
            if (at == Control::Stop) {
                stopped = true;
                break;
            }
            if (at == Control::Continue) {
                walkValue(array[i], &element);
            }
        }
    }

    template<typename T>
    typename std::enable_if<impl::Category<T>::kNativeArray, void>::type walkValue(T& array, const PathComponent* component) {
        const auto length = static_cast<LengthType>(std::extent<T>::value);
        const Control control = policy->enterSequence(length, *component);
        if (control == Control::Stop) {
            stopped = true;
        } else if (control == Control::Continue) {
            for (LengthType i = 0; i < length && !stopped; ++i) {
                const PathComponent element{component, nullptr, i, PathComponentType::Index};
                const Control at = policy->element(i, element);
                if (at == Control::Stop) {
                    stopped = true;
                    break;
                }
                if (at == Control::Continue) {
                    walkValue(array[i], &element);
                }
            }
        }
        policy->leaveSequence(*component);
    }

    template<typename T>
    typename std::enable_if<impl::Category<T>::kOptional, void>::type walkValue(T& pointer, const PathComponent* component) {
        const bool present = static_cast<bool>(pointer);
        const Control control = policy->enterTarget(present, *component);
        if (control == Control::Stop) {
            stopped = true;
        } else if (present && control == Control::Continue) {
            const PathComponent target{component, nullptr, 0u, PathComponentType::Indirection};
            walkValue(*pointer, &target);
        }
        policy->leaveTarget(*component);
    }

    // Identity (ids) and bookkeeping (ordinalToSlot) are DISTINCT
    // projections a policy selects by trait.
    template<typename T>
    typename std::enable_if<impl::Category<T>::kSlotMap, void>::type walkValue(T& slotMap, const PathComponent* component) {
        using Bare = typename std::remove_cv<T>::type;
        slotMapIdentity<Bare>(slotMap, component, std::integral_constant<bool, TPolicy::kSlotMapIdentity>{});
        slotMapBookkeeping<Bare>(slotMap, component, std::integral_constant<bool, TPolicy::kSlotMapBookkeeping>{});
    }

    template<class TBare, typename T>
    void slotMapIdentity(T& slotMap, const PathComponent* component, std::true_type) {
        if (stopped) {
            return;
        }
        using Ids = SlotMapIdsField<impl::SlotMapOtv<TBare>::value>;
        visitField<Ids>(slotMap, component, std::integral_constant<bool, TPolicy::template Wants<Ids>::value>{});
    }

    template<class TBare, typename T>
    void slotMapIdentity(T&, const PathComponent*, std::false_type) {
    }

    template<class TBare, typename T>
    void slotMapBookkeeping(T& slotMap, const PathComponent* component, std::true_type) {
        if (stopped) {
            return;
        }
        using Map = SlotMapOrdinalToSlotField<impl::SlotMapOtv<TBare>::value>;
        visitField<Map>(slotMap, component, std::integral_constant<bool, TPolicy::template Wants<Map>::value>{});
    }

    template<class TBare, typename T>
    void slotMapBookkeeping(T&, const PathComponent*, std::false_type) {
    }
};

// Returns false when the policy stopped the walk.
template<class TPolicy, class TRoot>
inline bool walkFields(TRoot& root, TPolicy& policy) {
    ValueWalk<TPolicy> kernel{&policy};
    return kernel.walkFields(root);
}

// forUnit callback binding a unit's bytes to a kernel walk. `stopped`
// carries the policy's Stop out of the dispatch so a multi-unit caller can
// end its walk instead of entering the next unit.
template<class TPolicy>
struct UnitWalkDispatcher {
    char* unitBytes;
    TPolicy* policy;
    bool stopped;

    UnitWalkDispatcher(char* unitBytes_, TPolicy* policy_) :
        unitBytes(unitBytes_),
        policy(policy_),
        stopped(false) {
    }

    template<class TUnit>
    void operator()() {
        ValueWalk<TPolicy> kernel{policy};
        stopped = !kernel.walkFields(*reinterpret_cast<TUnit*>(unitBytes));
    }
};

}  // namespace walk
}  // namespace n2io
