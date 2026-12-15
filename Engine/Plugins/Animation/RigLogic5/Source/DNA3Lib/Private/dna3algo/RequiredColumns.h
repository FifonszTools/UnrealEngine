// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// RequiredColumnAbsent, checked generically from the Required tags. The
// schema walk builds an index - one node per declared field, record fields
// linked under the field whose array holds them - and one field walk per
// fragment runs in lockstep with it: an owner frame per unit root, per
// record element and (beside a key) per entry set, lengths captured at each
// field's first array level, inner-list lengths per entry, checked when the
// frame closes. Leaves are skipped bar the key's ids, and so is a record
// array whose records hold no Required dependent (a vertex, a layout), so
// the pass costs fields x checked records, not bytes.

#include "dna3algo/Common.h"
#include "dna3algo/Validation.h"

#include <dna3/Fragment.h>
#include <dna3/Introspect.h>

#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dna3algo {
namespace impl {

using n2io::LengthType;

const std::uint32_t kNoNode = ~std::uint32_t{0};

struct ColumnNode {
    const char* field;
    n2io::FieldId id;
    n2io::Disposition disposition;
    bool required;
    n2io::FieldId anchorId;
    n2io::FieldId columnAnchorId;
    bool key;
    bool idsProjection;        // the key's ids: its elements are the entries' identities
    std::uint32_t wrappers;    // array levels between the field and its record children
    std::uint32_t ordinal;     // position among its siblings: the frame slot
    std::uint32_t parent;      // kNoNode under the unit root
    std::uint32_t firstChild;  // kNoNode without record children
    std::uint32_t lastChild;
    std::uint32_t nextSibling;
    std::uint32_t numChildren;
    std::uint32_t anchor;        // sibling ordinal of the group's (rows) anchor; kNoNode without a group
    std::uint32_t columnAnchor;  // sibling ordinal of a matrix's columns anchor; kNoNode otherwise
    bool checked;                // a field below it is a Required dependent: the walk opens frames under it
};

struct ColumnUnit {
    n2io::UnitType type;
    n2io::VersionType version;
    const char* label;
    bool keyed;
    bool checked;  // a field of the unit holds a Required dependent; the walk skips a unit without one
    std::uint32_t firstField;
    std::uint32_t lastField;
    std::uint32_t numFields;
};

inline bool groupMember(n2io::Disposition disposition) {
    return disposition == n2io::Disposition::Anchor || disposition == n2io::Disposition::ParallelTo ||
           disposition == n2io::Disposition::Matrix;
}

inline bool dependent(n2io::Disposition disposition) {
    return disposition == n2io::Disposition::ParallelTo || disposition == n2io::Disposition::Matrix;
}

// A column whose absence beside its populated anchor is the finding.
inline bool requiredDependent(const ColumnNode& node) {
    return node.required && dependent(node.disposition);
}

// The declared field trees of the schema walks it is handed, in the order
// walked.
class ColumnIndex : public n2io::SchemaVisitor {
public:
    explicit ColumnIndex(const pma::PolyAllocator<char>& alloc);
    ~ColumnIndex() override;

    void onUnitBegin(const n2io::UnitMetadata& metadata) override;
    void onTableBegin(const char* unitLabel, n2io::ObjectType assigns) override;
    void onFieldBegin(const n2io::FieldMetadata& metadata) override;
    void onFieldEnd() override;
    // A wrapper counts toward the enclosing field until its first child
    // field arrives.
    void onArrayBegin(LengthType declaredLength) override;
    void onUnitEnd() override;

    // The first declaration walked of (type, version).
    const ColumnUnit* find(n2io::UnitType type, n2io::VersionType version) const;

    pma::Vector<ColumnUnit> units;
    pma::Vector<ColumnNode> nodes;

private:
    void link(std::uint32_t& first, std::uint32_t& last, std::uint32_t index);
    // Anchors are siblings: the ordinal of the sibling carrying the id.
    std::uint32_t ordinalOf(n2io::FieldId id, std::uint32_t firstSibling) const;
    void resolveAnchors(std::uint32_t n, std::uint32_t firstSibling);

    pma::Vector<std::uint32_t> open;
};

// One field walk over a fragment against the index; admitted(type, id)
// decides per unit whether its frames open at all. At the first unit the
// index lacks, the schemas the fragment is read under are walked into it,
// once per walk - the base schema's a second time, behind its own, where
// find never reaches - and a walk an extension refuses checks by what it
// handed; a fragment of base units pays no walk.
template<class TReporter, class TAdmitted>
class RequiredColumnWalk : public n2io::FieldVisitor {
public:
    RequiredColumnWalk(const dna3::Fragment& fragment_,
                       ColumnIndex& index_,
                       TReporter& reporter_,
                       const TAdmitted& admitted_,
                       const pma::PolyAllocator<char>& alloc) :
        fragment{fragment_},
        index{index_},
        reporter{reporter_},
        admitted{admitted_},
        frames{makeVec<Frame>(alloc)},
        fields{makeVec<FieldFrame>(alloc)},
        lengths{makeVec<LengthType>(alloc)},
        inner{makeVec<LengthType>(alloc)},
        ids{makeVec<n2io::PersistentId>(alloc)} {
    }

    void onUnitBegin(n2io::UnitKey key) override {
        unit = index.find(key.type, key.version);
        if (unit == nullptr && !schemasWalked) {
            schemasWalked = true;
            N2IO_UNUSED(dna3::introspect(fragment, &index));
            unit = index.find(key.type, key.version);
        }
        if (unit != nullptr && (!unit->checked || !admitted(key.type, key.id))) {
            unit = nullptr;
        }
        unitId = key.id;
        if (unit != nullptr) {
            openFrame(unit->firstField, unit->numFields, 0u, n2io::PersistentId{}, unit->keyed);
        }
    }

    void onUnitEnd() override {
        if (unit != nullptr) {
            closeFrame();
            ids.clear();
            unit = nullptr;
        }
    }

    n2io::Control onFieldBegin(const char* name,
                               n2io::TypeTag /*leafType*/,
                               n2io::FieldSemantic /*semantic*/,
                               n2io::RefFlags /*flags*/) override {
        FieldFrame field{};
        field.node = kNoNode;
        // A field arriving under one that opened no frame is no field of the open frame's owner.
        if (unit != nullptr && (fields.empty() || fields.back().opened)) {
            field.node = frames.back().next;
            assert(field.node != kNoNode && std::strcmp(index.nodes[field.node].field, name) == 0);
        }
        N2IO_UNUSED(name);
        if (field.node != kNoNode) {
            const ColumnNode& node = index.nodes[field.node];
            frames.back().next = node.nextSibling;
            if ((node.checked || node.key) && node.firstChild != kNoNode && node.wrappers == 0u) {
                openFrame(node.firstChild, node.numChildren, 0u, n2io::PersistentId{}, false);
                field.opened = true;
            }
        }
        fields.push_back(field);
        return reporter.keepWalking() ? n2io::Control::Continue : n2io::Control::Stop;
    }

    void onFieldEnd() override {
        if (fields.back().opened) {
            closeFrame();
        }
        fields.pop_back();
    }

    n2io::Control onArrayBegin(LengthType length) override {
        FieldFrame& field = fields.back();
        if (field.node == kNoNode) {
            return n2io::Control::SkipChildren;
        }
        ++field.depth;
        if (field.depth > kMaxDepth) {
            return n2io::Control::SkipChildren;
        }
        const ColumnNode& node = index.nodes[field.node];
        field.indexAt[field.depth] = 0u;
        Frame& frame = frames.back();
        if (field.depth == 1u) {
            lengths[frame.lengthsAt + node.ordinal] = length;
            if (node.idsProjection) {
                N2IO_IGNORE_USELESS_CAST_PUSH
                rootFrame().entries = static_cast<std::size_t>(length);
                ids.clear();
                ids.reserve(static_cast<std::size_t>(length));
                N2IO_IGNORE_USELESS_CAST_POP
                return n2io::Control::Continue;
            }
            if (frame.keyed && groupMember(node.disposition)) {
                reserveInner(frame, length);
                return n2io::Control::Continue;
            }
        } else if (field.depth == 2u && frame.keyed && groupMember(node.disposition)) {
            const auto entry = field.indexAt[1];
            if (entry < frame.entries) {
                N2IO_IGNORE_USELESS_CAST_PUSH
                inner[frame.innerAt + node.ordinal * frame.entries + static_cast<std::size_t>(entry)] = length;
                N2IO_IGNORE_USELESS_CAST_POP
            }
            return n2io::Control::SkipChildren;
        }
        if (node.checked && field.depth <= node.wrappers) {
            return n2io::Control::Continue;
        }
        return n2io::Control::SkipChildren;
    }

    void onArrayIndex(LengthType index_) override {
        FieldFrame& field = fields.back();
        if (field.node == kNoNode || field.depth > kMaxDepth) {
            return;
        }
        field.indexAt[field.depth] = index_;
        const ColumnNode& node = index.nodes[field.node];
        if (node.checked && field.depth == node.wrappers) {
            if (field.opened) {
                closeFrame();
            }
            const bool keyedRecord = frames.back().keyed && node.disposition == n2io::Disposition::KeyParallel;
            N2IO_IGNORE_USELESS_CAST_PUSH
            const std::size_t slot = static_cast<std::size_t>(index_);
            N2IO_IGNORE_USELESS_CAST_POP
            openFrame(node.firstChild,
                      node.numChildren,
                      index_,
                      keyedRecord && slot < ids.size() ? ids[slot] : n2io::PersistentId{},
                      false);
            field.opened = true;
        }
    }

    void onArrayEnd() override {
        FieldFrame& field = fields.back();
        if (field.node == kNoNode) {
            return;
        }
        if (field.depth <= kMaxDepth) {
            const ColumnNode& node = index.nodes[field.node];
            if (field.opened && field.depth == node.wrappers) {
                closeFrame();
                field.opened = false;
            }
        }
        --field.depth;
    }

    void onPersistentId(n2io::PersistentId v) override {
        if (!fields.empty() && fields.back().node != kNoNode && index.nodes[fields.back().node].idsProjection) {
            ids.push_back(v);
        }
    }

private:
    static const std::uint32_t kMaxDepth = 8u;  // array levels indexed; a deeper array is skipped whole, its depth still counted

    struct Frame {
        std::uint32_t firstField;
        std::uint32_t next;  // the owner's next field: the field walk hands them in the order the schema walk linked them
        std::uint32_t numFields;
        LengthType index;           // the record's element index; 0 at a unit root
        n2io::PersistentId object;  // a keyed table's record: its slot's id
        bool keyed;                 // a keyed unit's root: group members check per entry over their inner lists
        std::size_t lengthsAt;
        std::size_t innerAt;  // keyed: numFields x entries inner lengths, sized when the first outer array streams
        std::size_t entries;
    };

    struct FieldFrame {
        std::uint32_t node;
        std::uint32_t depth;
        LengthType indexAt[kMaxDepth + 1u];
        bool opened;  // a record frame is open under this field
    };

    Frame& rootFrame() {
        return frames.front();
    }

    void openFrame(std::uint32_t firstField, std::uint32_t numFields, LengthType index_, n2io::PersistentId object, bool keyed) {
        Frame frame{};
        frame.firstField = firstField;
        frame.next = firstField;
        frame.numFields = numFields;
        frame.index = index_;
        frame.object = object;
        frame.keyed = keyed;
        frame.lengthsAt = lengths.size();
        frame.innerAt = inner.size();
        frame.entries = 0u;
        lengths.resize(lengths.size() + numFields, 0u);
        frames.push_back(frame);
    }

    void reserveInner(Frame& frame, LengthType entries) {
        if (inner.size() != frame.innerAt) {
            return;  // sized by the first group column; the gate holds every outer length to the key
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        frame.entries = static_cast<std::size_t>(entries);
        N2IO_IGNORE_USELESS_CAST_POP
        inner.resize(frame.innerAt + frame.numFields * frame.entries, 0u);
    }

    void closeFrame() {
        const Frame frame = frames.back();
        for (std::uint32_t n = frame.firstField; n != kNoNode && reporter.keepWalking(); n = index.nodes[n].nextSibling) {
            const ColumnNode& node = index.nodes[n];
            if (!requiredDependent(node) || node.anchor == kNoNode ||
                (node.disposition == n2io::Disposition::Matrix && node.columnAnchor == kNoNode)) {
                continue;
            }
            if (frame.keyed) {
                for (std::size_t e = 0; e < frame.entries && reporter.keepWalking(); ++e) {
                    const auto at = frame.innerAt + e;
                    check(node,
                          inner[at + node.ordinal * frame.entries],
                          inner[at + node.anchor * frame.entries],
                          node.columnAnchor == kNoNode ? 1u : inner[at + node.columnAnchor * frame.entries],
                          e,
                          e < ids.size() ? ids[e] : n2io::PersistentId{});
                }
            } else {
                check(node,
                      lengths[frame.lengthsAt + node.ordinal],
                      lengths[frame.lengthsAt + node.anchor],
                      node.columnAnchor == kNoNode ? 1u : lengths[frame.lengthsAt + node.columnAnchor],
                      frame.index,
                      frame.object);
            }
        }
        lengths.resize(frame.lengthsAt);
        inner.resize(frame.innerAt);
        frames.pop_back();
    }

    void check(const ColumnNode& node,
               LengthType length,
               LengthType anchorLength,
               LengthType columnAnchorLength,
               LengthType index_,
               n2io::PersistentId object) {
        if (length != 0u || anchorLength == 0u || columnAnchorLength == 0u) {
            return;
        }
        Issue issue{};
        issue.code = IssueCode::RequiredColumnAbsent;
        issue.severity = Severity::Error;
        issue.unitId = unitId;
        issue.unit = unit->label;
        issue.field = node.field;
        issue.object = object;
        issue.index = index_;
        issue.subIndex = anchorLength;
        reporter.report(issue);
    }

    const dna3::Fragment& fragment;
    ColumnIndex& index;
    bool schemasWalked = false;
    TReporter& reporter;
    const TAdmitted& admitted;
    const ColumnUnit* unit = nullptr;
    n2io::UnitId unitId = 0u;
    pma::Vector<Frame> frames;
    pma::Vector<FieldFrame> fields;
    pma::Vector<LengthType> lengths;
    pma::Vector<LengthType> inner;
    pma::Vector<n2io::PersistentId> ids;
};

// The declarations the walk took in leave the index with it: an extension
// checks the fragment it is attached to alone.
template<class TReporter, class TAdmitted>
void checkRequiredColumns(const dna3::Fragment& fragment,
                          ColumnIndex& index,
                          TReporter& reporter,
                          const TAdmitted& admitted,
                          const pma::PolyAllocator<char>& alloc) {
    const std::size_t unitsHeld = index.units.size();
    const std::size_t nodesHeld = index.nodes.size();
    RequiredColumnWalk<TReporter, TAdmitted> walk{fragment, index, reporter, admitted, alloc};
    N2IO_UNUSED(dna3::introspect(fragment, &walk));
    index.units.resize(unitsHeld);
    index.nodes.resize(nodesHeld);
}

}  // namespace impl
}  // namespace dna3algo
