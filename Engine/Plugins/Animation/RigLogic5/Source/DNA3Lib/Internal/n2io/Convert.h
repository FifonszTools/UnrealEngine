// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Filter.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Insert.h"
#include "n2io/Macros.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// ConvertImage<TSchema>::run: for every Index entry of the image's own
// partition whose UnitVersion differs from the highest declared version with
// intro-FileVersion <= `targetFileVersion`, take the steps the schema
// author's UnitConverters state. A direct `UnitConverter<TSrc, TDst>`
// specialization wins; otherwise the chain of UnitVersions is walked one
// adjacent pair at a time (downgrades backwards), each pair needing a
// converter. The image is its own scratch, peak ~ image_size +
// max_unit_size. Any per-Unit failure aborts the whole operation and leaves
// ImageHeader::version untouched so partial state is detectable; the caller
// wraps the call in checkpoint/restore for rollback.

namespace n2io {

enum class ConvertStatus : std::uint8_t {
    Converted,
    NotMutable,     // nothing mutated
    Uninitialized,  // the image holds no manifest: nothing mutated
    // Another partition's entry has a (type, version) this schema would
    // convert: the header's fileVersion speaks for the whole image, yet
    // convert reaches its own partition alone. Nothing mutated.
    ForeignPartition,
    Aborted,  // a step refused (no converter, a resident destination twin, a converter's false): partial state, header unstamped
};

struct ConvertResult {
    ConvertStatus status;
};

namespace impl {

template<class TSchema>
struct ConvertImage {
private:
    // Only the (TSrc, TDst) pairs with a specialized UnitConverter - avoids
    // the N^2 dead-pair instantiations a nested forUnit x forUnit would produce.
    using PairList = typename ConverterPairs<TSchema>::type;

    // `dispatched` short-circuits after the first match (HasUniqueUnits
    // guarantees at most one pair fires).
    template<class TPair>
    static void tryConvertPair(bool& dispatched,
                               UnitType type,
                               VersionType srcVer,
                               VersionType dstVer,
                               Image* srcImg,
                               AbsOffType srcOff,
                               Image* dstImg,
                               AbsOffType dstOff,
                               bool& ok) {
        using TSrc = typename TPair::SrcUnit;
        using TDst = typename TPair::DstUnit;
        if (!dispatched && TSrc::type() == type && TSrc::version() == srcVer && TDst::type() == type &&
            TDst::version() == dstVer) {
            ok = UnitConverter<TSrc, TDst>::convert(srcImg, srcOff, dstImg, dstOff);
            dispatched = true;
        }
    }

    // What TConverter states by convertsInPlace(); false where it states
    // nothing.
    template<class TConverter>
    struct ConvertsInPlace {
    private:
        template<class U>
        static auto detect(int) -> decltype(static_cast<bool>(U::convertsInPlace()), std::true_type());

        template<class>
        static std::false_type detect(...);

        template<class U, bool Stated>
        struct Statement : std::false_type {};

        template<class U>
        struct Statement<U, true> : std::integral_constant<bool, U::convertsInPlace()> {};

    public:
        static const bool value = Statement<TConverter, decltype(detect<TConverter>(0))::value>::value;
    };

    // What the converter of one step states of itself.
    struct ConverterMetadata {
        bool exists;
        bool inPlace;
    };

    template<class TPair>
    static void tryMetadataPair(bool& dispatched,
                                UnitType type,
                                VersionType srcVer,
                                VersionType dstVer,
                                ConverterMetadata& metadata) {
        using TSrc = typename TPair::SrcUnit;
        using TDst = typename TPair::DstUnit;
        if (!dispatched && TSrc::type() == type && TSrc::version() == srcVer && TDst::type() == type &&
            TDst::version() == dstVer) {
            metadata = ConverterMetadata{UnitConverter<TSrc, TDst>::exists(), ConvertsInPlace<UnitConverter<TSrc, TDst>>::value};
            dispatched = true;
        }
    }

    template<class TPairList>
    struct ConvertPairsRunner;

    template<class... TPairs>
    struct ConvertPairsRunner<TypeList<TPairs...>> {
        static void run(UnitType type,
                        VersionType srcVer,
                        VersionType dstVer,
                        Image* srcImg,
                        AbsOffType srcOff,
                        Image* dstImg,
                        AbsOffType dstOff,
                        bool& ok) {
            bool dispatched = false;
            using expander = int[];
            (void)expander{0,
                           (tryConvertPair<TPairs>(dispatched, type, srcVer, dstVer, srcImg, srcOff, dstImg, dstOff, ok), 0)...};
            // Empty pair list: everything reads as set-but-unused.
            N2IO_UNUSED(dispatched);
            N2IO_UNUSED(type);
            N2IO_UNUSED(srcVer);
            N2IO_UNUSED(dstVer);
            N2IO_UNUSED(srcImg);
            N2IO_UNUSED(srcOff);
            N2IO_UNUSED(dstImg);
            N2IO_UNUSED(dstOff);
            N2IO_UNUSED(ok);
        }

        static void runMetadata(UnitType type, VersionType srcVer, VersionType dstVer, ConverterMetadata& metadata) {
            bool dispatched = false;
            using expander = int[];
            (void)expander{0, (tryMetadataPair<TPairs>(dispatched, type, srcVer, dstVer, metadata), 0)...};
            N2IO_UNUSED(dispatched);
            N2IO_UNUSED(type);
            N2IO_UNUSED(srcVer);
            N2IO_UNUSED(dstVer);
            N2IO_UNUSED(metadata);
        }
    };

    static bool dispatchConvert(UnitType type,
                                VersionType srcVer,
                                VersionType dstVer,
                                Image* srcImg,
                                AbsOffType srcOff,
                                Image* dstImg,
                                AbsOffType dstOff) {
        bool ok = false;
        ConvertPairsRunner<PairList>::run(type, srcVer, dstVer, srcImg, srcOff, dstImg, dstOff, ok);
        return ok;
    }

    static ConverterMetadata converterMetadata(UnitType type, VersionType srcVer, VersionType dstVer) {
        ConverterMetadata metadata{false, false};
        ConvertPairsRunner<PairList>::runMetadata(type, srcVer, dstVer, metadata);
        return metadata;
    }

    // EVERY unit of (type, srcVer) takes dstVer where it lies. All of them
    // or none: the IndexTable keeps its key order only when every entry of
    // the type at srcVer changes version together (a lone entry would sit
    // out of order), and only where no other entry of the type sits at a
    // version from one to the other. False otherwise, nothing mutated, and
    // the step goes by copy.
    static bool convertInPlace(ResidentImage* image, UnitType type, VersionType srcVer, VersionType dstVer) {
        auto* indexTable = indexTableOf(image);
        const VersionType lowest = srcVer < dstVer ? srcVer : dstVer;
        const VersionType highest = srcVer < dstVer ? dstVer : srcVer;
        for (LengthType i = 0; i < indexTable->indices.length(); ++i) {
            const Index& entry = indexTable->indices[i];
            if (entry.type != type || entry.version < lowest || entry.version > highest) {
                continue;
            }
            if (entry.version != srcVer) {
                return false;
            }
            // run answers ForeignPartition where another partition holds an
            // entry short of its target.
            assert(entry.assetId == image->assetId() && entry.fragmentId == image->fragmentId() &&
                   "convertInPlace: another partition's entry at the source version");
        }
        FileVersionLookup destination{type, dstVer};
        TSchema::forEachUnit(destination);
        const char* base = image->get(0);
        for (LengthType i = 0; i < indexTable->indices.length(); ++i) {
            Index& entry = indexTable->indices[i];
            if (entry.type != type || entry.version != srcVer) {
                continue;
            }
            // A handle bound under the old key retires.
            const AbsOffType unitOffset = entry.offset(base);
            image->nextUnitGenerations(unitOffset, unitOffset + entry.size);
            entry.version = dstVer;
            // The entry stands as a destination converted by copy does: the
            // declared bits the destination's declaration states, every other
            // persistent bit and the reserved bytes the source's, its slot
            // maps unchecked.
            entry.flags = (entry.flags & ~(kDeclaredFlagsMask | flags::SlotMapsOwned)) | destination.unitFlags;
        }
        nextGeneration(image);
        return true;
    }

    // (type, UnitVersion) -> intro-FileVersion and the flags its units carry
    // by it.
    struct FileVersionLookup {
        UnitType type;
        VersionType unitVer;
        bool found;
        VersionType fileVer;
        FlagsType unitFlags;

        FileVersionLookup(UnitType t, VersionType uv) :
            type(t),
            unitVer(uv),
            found(false),
            fileVer(VersionType{}),
            unitFlags(flags::None) {
        }

        template<class TUnit>
        void operator()() {
            if (TUnit::type() == type && TUnit::version() == unitVer) {
                found = true;
                fileVer = TUnit::fileVersion();
                unitFlags = walk::unitMetadataOf<TUnit>().flags;
            }
        }
    };

    // Adjacent step along the version chain: upgrades pick the smallest
    // intro-FileVersion strictly above current and <= bound, downgrades the
    // largest strictly below current and >= bound.
    struct NextStepFinder {
        UnitType type;
        VersionType currentFileVer;
        VersionType boundFileVer;
        bool upgrade;
        bool found;
        VersionType nextUnitVer;
        VersionType nextFileVer;

        NextStepFinder(UnitType t, VersionType curFileVer, VersionType boundFv, bool up) :
            type(t),
            currentFileVer(curFileVer),
            boundFileVer(boundFv),
            upgrade(up),
            found(false),
            nextUnitVer(VersionType{}),
            nextFileVer(VersionType{}) {
        }

        template<class TUnit>
        void operator()() {
            if (TUnit::type() != type) {
                return;
            }
            const auto fv = TUnit::fileVersion();
            if (upgrade) {
                if (fv <= currentFileVer || fv > boundFileVer) {
                    return;
                }
                if (!found || fv < nextFileVer) {
                    found = true;
                    nextUnitVer = TUnit::version();
                    nextFileVer = fv;
                }
            } else {
                if (fv >= currentFileVer || fv < boundFileVer) {
                    return;
                }
                if (!found || fv > nextFileVer) {
                    found = true;
                    nextUnitVer = TUnit::version();
                    nextFileVer = fv;
                }
            }
        }
    };

    // ONE unit of (type, srcVer) with no unit of its id resident at dstVer,
    // rebuilt at a fresh destination through the author's converter: insert
    // dst -> locate src/dst -> dispatch -> evict src. A rebuild the insert
    // or the converter refuses evicts its fresh destination before it
    // returns false.
    static bool convertUnitByCopy(ResidentImage* image,
                                  UnitType type,
                                  UnitId id,
                                  VersionType srcVer,
                                  VersionType dstVer,
                                  VersionType dstFileVersion) {
        const n2io::UnitKey destination{type, dstFileVersion, id};
        static_cast<ImageImpl*>(image)->onUnitsMissing(&destination, 1u);

        auto evictDst = [&]() {
            ExactUnitFilter dstFilter{type, dstVer, id};
            image->evict(&dstFilter);
        };

        auto* indexTable = indexTableOf(image);
        const Index* srcEntry = nullptr;
        const Index* dstEntry = nullptr;
        for (LengthType i = 0; i < indexTable->indices.length(); ++i) {
            const auto& e = indexTable->indices[i];
            if (e.type != type || e.id != id) {
                continue;
            }
            if (e.assetId != image->assetId() || e.fragmentId != image->fragmentId()) {
                continue;
            }
            if (e.version == srcVer) {
                srcEntry = &e;
            } else if (e.version == dstVer) {
                dstEntry = &e;
            }
        }
        if (srcEntry == nullptr || dstEntry == nullptr) {
            evictDst();
            return false;
        }
        // The destination's declared bits beside every other persistent bit
        // of the source.
        const_cast<Index*>(dstEntry)->flags |= srcEntry->flags & kPersistentMask & ~kDeclaredFlagsMask;
        std::memcpy(const_cast<Index*>(dstEntry)->reserved, srcEntry->reserved, sizeof(srcEntry->reserved));
        // Unknown while the converter runs (a shrink it makes reads what it
        // copied so far) and again after it wrote.
        const_cast<Index*>(dstEntry)->flags &= ~flags::SlotMapsOwned;

        if (!dispatchConvert(type,
                             srcVer,
                             dstVer,
                             image,
                             srcEntry->offset(image->get(0)),
                             image,
                             dstEntry->offset(image->get(0)))) {
            evictDst();
            return false;
        }
        if (auto* dst = indexTableOf(image)->get(UnitKey{type, dstVer, id}, image->assetId(), image->fragmentId())) {
            dst->flags &= ~flags::SlotMapsOwned;
        }

        ExactUnitFilter oneShot{type, srcVer, id};
        return image->evict(&oneShot) == 1u;
    }

    // EVERY unit of (type, srcVer), one by one, lowest id first: at a
    // refused unit the step returns false and the units before it stand
    // converted. A destination version already resident is user content the
    // step must not write into or evict: that unit refuses before it is
    // mutated (load accepts version twins; conversion has no collision
    // policy). A step that finds no unit of the source version returns
    // false too, and run answers Aborted: run read an entry at that
    // version, so only a table out of key order hides it from the lookup.
    static bool convertByCopy(ResidentImage* image, UnitType type, VersionType srcVer, VersionType dstVer) {
        FileVersionLookup destination{type, dstVer};
        TSchema::forEachUnit(destination);
        assert(destination.found && "convertByCopy: the schema declares no unit at the destination version");
        bool converted = false;
        while (true) {
            // Read again per unit: the unit before resized the store and
            // moved the entries.
            const auto* indexTable = indexTableOf(image);
            const LengthType first = indexTable->position(type, srcVer, UnitId{}, AssetId{}, FragmentId{});
            if (first >= indexTable->indices.length() || indexTable->indices[first].type != type ||
                indexTable->indices[first].version != srcVer) {
                return converted;
            }
            assert(indexTable->indices[first].assetId == image->assetId() &&
                   indexTable->indices[first].fragmentId == image->fragmentId() &&
                   "convertByCopy: another partition's entry at the source version");
            const UnitId id = indexTable->indices[first].id;
            if (indexTable->get(UnitKey{type, dstVer, id}, image->assetId(), image->fragmentId()) != nullptr) {
                return false;
            }
            if (!convertUnitByCopy(image, type, id, srcVer, dstVer, destination.fileVer)) {
                return false;
            }
            converted = true;
        }
    }

    static bool foreignPartitionConvertible(ResidentImage* image, VersionType targetFileVersion) {
        const auto* indexTable = indexTableOf(image);
        for (LengthType k = 0; k < indexTable->indices.length(); ++k) {
            const Index& entry = indexTable->indices[k];
            if (entry.assetId == image->assetId() && entry.fragmentId == image->fragmentId()) {
                continue;
            }
            const HighestSupportedVersion target = highestSupportedVersionOf<TSchema>(entry.type, targetFileVersion);
            if (target.found && entry.version != target.highestUnitVersion) {
                return true;
            }
        }
        return false;
    }

public:
    // Slot k is re-examined after a step: the sort key orders a type's
    // entries by version before id, so on an upgrade the destinations land
    // past the source version's entries and an unvisited entry takes slot
    // k; on a downgrade they sort before k and slot k afterwards holds one
    // of them or an entry already at its target. Terminates because each
    // step brings every entry of one version a declared version nearer its
    // target.
    static ConvertStatus run(ResidentImage* image, VersionType targetFileVersion) {
        if (foreignPartitionConvertible(image, targetFileVersion)) {
            return ConvertStatus::ForeignPartition;
        }
        LengthType k = 0;
        while (true) {
            auto* indexTable = indexTableOf(image);  // a previous step may have resized
            if (k >= indexTable->indices.length()) {
                break;
            }

            const Index entry = indexTable->indices[k];  // copy: later mutations relocate the table's bytes

            if (entry.assetId != image->assetId() || entry.fragmentId != image->fragmentId()) {
                ++k;
                continue;
            }

            const HighestSupportedVersion target = highestSupportedVersionOf<TSchema>(entry.type, targetFileVersion);
            if (!target.found) {
                ++k;  // nothing declared at <= target: preserved as unknown
                continue;
            }
            if (entry.version == target.highestUnitVersion) {
                ++k;
                continue;
            }

            // One step per examination: the direct converter to the target
            // where the schema has one, the adjacent pair of the chain
            // otherwise.
            VersionType stepVersion = target.highestUnitVersion;
            ConverterMetadata stated = converterMetadata(entry.type, entry.version, stepVersion);
            if (!stated.exists) {
                FileVersionLookup stored{entry.type, entry.version};
                TSchema::forEachUnit(stored);
                if (!stored.found) {
                    return ConvertStatus::Aborted;
                }
                NextStepFinder step{entry.type,
                                    stored.fileVer,
                                    target.highestFileVersion,
                                    stored.fileVer < target.highestFileVersion};
                TSchema::forEachUnit(step);
                if (!step.found) {
                    return ConvertStatus::Aborted;
                }
                stepVersion = step.nextUnitVer;
                stated = converterMetadata(entry.type, entry.version, stepVersion);
            }
            if (stated.inPlace && convertInPlace(image, entry.type, entry.version, stepVersion)) {
                continue;
            }
            if (!convertByCopy(image, entry.type, entry.version, stepVersion)) {
                return ConvertStatus::Aborted;
            }
        }

        viewAs<ImageHeader>(image->get(0))->version = targetFileVersion;  // manifestHash recomputed at save
        return ConvertStatus::Converted;
    }
};

}  // namespace impl

// A non-Mutable backing refuses, as compact / remap / clean do: the
// conversion writes through the non-const table view a read-only backing
// answers with null.
template<class TSchema>
ConvertResult convert(ResidentImage* image, VersionType targetVersion) {
    if ((image->traits() & traits::Mutable) == 0u) {
        return ConvertResult{ConvertStatus::NotMutable};
    }
    if (!validation::hasValidIndexLength(image)) {
        return ConvertResult{ConvertStatus::Uninitialized};
    }
    return ConvertResult{impl::ConvertImage<TSchema>::run(image, targetVersion)};
}

}  // namespace n2io
