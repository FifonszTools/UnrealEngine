// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/RequiredColumns.h"

#include <cstring>

namespace dna3algo {
namespace impl {

ColumnIndex::ColumnIndex(const pma::PolyAllocator<char>& alloc) :
    units{makeVec<ColumnUnit>(alloc)},
    nodes{makeVec<ColumnNode>(alloc)},
    open{makeVec<std::uint32_t>(alloc)} {
}

ColumnIndex::~ColumnIndex() = default;

void ColumnIndex::onUnitBegin(const n2io::UnitMetadata& metadata) {
    ColumnUnit unit{};
    unit.type = metadata.type;
    unit.version = metadata.version;
    unit.label = metadata.unitLabel;
    unit.firstField = kNoNode;
    unit.lastField = kNoNode;
    units.push_back(unit);
    open.clear();
}

void ColumnIndex::onTableBegin(const char* /*unitLabel*/, n2io::ObjectType /*assigns*/) {
    units.back().keyed = true;
}

void ColumnIndex::onFieldBegin(const n2io::FieldMetadata& metadata) {
    ColumnNode node{};
    node.field = metadata.field;
    node.id = metadata.fieldId;
    node.disposition = metadata.disposition;
    node.required = metadata.required;
    node.anchorId = metadata.anchorFieldId;
    node.columnAnchorId = metadata.columnAnchorFieldId;
    node.key = metadata.semantic == n2io::FieldSemantic::Key;
    node.parent = open.empty() ? kNoNode : open.back();
    node.idsProjection = node.parent != kNoNode && nodes[node.parent].key && std::strcmp(metadata.field, "ids") == 0;
    node.firstChild = kNoNode;
    node.lastChild = kNoNode;
    node.nextSibling = kNoNode;
    node.anchor = kNoNode;
    node.columnAnchor = kNoNode;
    const auto index = static_cast<std::uint32_t>(nodes.size());
    if (node.parent == kNoNode) {
        ColumnUnit& unit = units.back();
        node.ordinal = unit.numFields++;
        link(unit.firstField, unit.lastField, index);
    } else {
        ColumnNode& parent = nodes[node.parent];
        node.ordinal = parent.numChildren++;
        link(parent.firstChild, parent.lastChild, index);
    }
    nodes.push_back(node);
    open.push_back(index);
}

void ColumnIndex::onFieldEnd() {
    open.pop_back();
}

void ColumnIndex::onArrayBegin(LengthType /*declaredLength*/) {
    if (!open.empty() && nodes[open.back()].firstChild == kNoNode) {
        ++nodes[open.back()].wrappers;
    }
}

void ColumnIndex::onUnitEnd() {
    ColumnUnit& unit = units.back();
    for (std::uint32_t n = unit.firstField; n != kNoNode; n = nodes[n].nextSibling) {
        resolveAnchors(n, unit.firstField);
        unit.checked = unit.checked || nodes[n].checked || requiredDependent(nodes[n]);
    }
}

const ColumnUnit* ColumnIndex::find(n2io::UnitType type, n2io::VersionType version) const {
    for (std::size_t i = 0; i < units.size(); ++i) {
        if (units[i].type == type && units[i].version == version) {
            return &units[i];
        }
    }
    return nullptr;
}

void ColumnIndex::link(std::uint32_t& first, std::uint32_t& last, std::uint32_t index) {
    if (first == kNoNode) {
        first = index;
    } else {
        nodes[last].nextSibling = index;
    }
    last = index;
}

std::uint32_t ColumnIndex::ordinalOf(n2io::FieldId id, std::uint32_t firstSibling) const {
    for (std::uint32_t s = firstSibling; s != kNoNode; s = nodes[s].nextSibling) {
        if (nodes[s].id == id) {
            return nodes[s].ordinal;
        }
    }
    return kNoNode;
}

void ColumnIndex::resolveAnchors(std::uint32_t n, std::uint32_t firstSibling) {
    ColumnNode& node = nodes[n];
    if (dependent(node.disposition)) {
        node.anchor = ordinalOf(node.anchorId, firstSibling);
        node.columnAnchor = node.columnAnchorId != nullptr ? ordinalOf(node.columnAnchorId, firstSibling) : kNoNode;
    }
    for (std::uint32_t c = node.firstChild; c != kNoNode; c = nodes[c].nextSibling) {
        resolveAnchors(c, node.firstChild);
        node.checked = node.checked || nodes[c].checked || requiredDependent(nodes[c]);
    }
}

}  // namespace impl
}  // namespace dna3algo
