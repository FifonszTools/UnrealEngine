// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Pipeline.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/Conversions.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/GUIToRawRuns.h"
#include "dna3algo/MLDependencyChains.h"
#include "dna3algo/Referrers.h"
#include "dna3algo/RigMotion.h"
#include "dna3algo/SelectionAccess.h"

#include <dna3/Compare.h>
#include <dna3/DNA.h>
#include <dna3/Filters.h>
#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/views/GUIToRawMappings.h>

#include <n2io/Flags.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>

#include <pma/ScopedPtr.h>

#include <tdm/Computations.h>
#include <tdm/Mat.h>
#include <tdm/Types.h>

#include <trio/streams/MemoryStream.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>

namespace dna3algo {

namespace {

using n2io::LengthType;
using n2io::PersistentId;

using StreamPtr = pma::ScopedPtr<trio::MemoryStream>;

StreamPtr saveToStream(dna3::Fragment& fragment, dna3::MemoryResource* memRes) {
    auto stream = pma::makeScoped<trio::MemoryStream>(memRes);
    if (fragment.save(stream.get()).status != dna3::Status::Ok) {
        return StreamPtr{};
    }
    stream->seek(0);
    return stream;
}

// `fragment`'s saved form, the fragment untouched: the Canonical save of a
// copy where it is dirty, else a Verbatim capture of it.
StreamPtr captureCanonical(const dna3::Fragment& fragment, dna3::MemoryResource* memRes) {
    if (!fragment.dirty()) {
        return impl::captureSnapshot(fragment, memRes);
    }
    auto copy = pma::makeScoped<dna3::Fragment>(fragment, memRes);
    return copy ? saveToStream(*copy, memRes) : StreamPtr{};
}

// Mismatches over the common prefix plus the size delta.
n2io::SizeType byteDiff(av::ConstArrayView<char> a, av::ConstArrayView<char> b) {
    const std::size_t common = a.size() < b.size() ? a.size() : b.size();
    const char* const bytesA = a.data();
    const char* const bytesB = b.data();
    n2io::SizeType diff = 0;
    for (std::size_t i = 0; i < common; ++i) {
        if (bytesA[i] != bytesB[i]) {
            ++diff;
        }
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    diff += static_cast<n2io::SizeType>(a.size() > b.size() ? a.size() - b.size() : b.size() - a.size());
    N2IO_IGNORE_USELESS_CAST_POP
    return diff;
}

av::ConstArrayView<char> mappedBytes(trio::MemoryStream* stream) {
    return av::ConstArrayView<char>{stream->mappedData(), stream->mappedSize()};
}

// The file a Transactional run over a DNA publishes from `scratch`:
// `scratch` cleaned, its bytes that file from then on, `saved` null; or,
// on a backing `clean` refuses with ImmutableBacking, its save in `saved`.
// `given` false where neither gives one.
struct PublishedFile {
    StreamPtr saved;
    bool given;
};

PublishedFile publishedFile(dna3::Fragment* scratch, dna3::MemoryResource* memRes) {
    const dna3::Status cleaned = scratch->clean().status;
    if (cleaned != dna3::Status::ImmutableBacking) {
        return PublishedFile{StreamPtr{}, cleaned == dna3::Status::Ok};
    }
    StreamPtr saved = saveToStream(*scratch, memRes);
    const bool given = static_cast<bool>(saved);
    return PublishedFile{std::move(saved), given};
}

// The bytes by which the file a Canonical save of `target` writes now
// differs from the publishedFile of `scratch`, into `diff`. `target` is
// read where it stands where captureCanonical would only copy its live
// bytes - a Mutable backing, which holds its fragment alone, that is not
// dirty - and captured otherwise. False where `scratch` gives no file or
// `target` no capture.
bool canonicalDiff(const dna3::Fragment& target, dna3::Fragment* scratch, n2io::SizeType* diff, dna3::MemoryResource* memRes) {
    const PublishedFile published = publishedFile(scratch, memRes);
    if (!published.given) {
        return false;
    }
    const StreamPtr& saved = published.saved;
    const av::ConstArrayView<char> after = saved ? mappedBytes(saved.get()) : scratch->bytes();
    if (impl::isMutable(target) && !target.dirty()) {
        *diff = byteDiff(target.bytes(), after);
        return true;
    }
    auto before = captureCanonical(target, memRes);
    if (!before) {
        return false;
    }
    *diff = byteDiff(mappedBytes(before.get()), after);
    return true;
}

// Whether a Transactional run publishes `scratch` into `target`. A
// persistent flag of an index entry is set with nothing marked Dirty, so
// the entries are compared beside the units' bytes. A streaming image is
// no one span, its `bytes()` empty: over one - a scratch a pass left
// streamed, a target caller code reopened as a stream - the run publishes.
bool publishes(const dna3::Fragment& target, const dna3::Fragment& scratch) {
    if (scratch.bytes().size() != target.bytes().size() || target.bytes().size() == 0u) {
        return true;
    }
    const char* targetBase = target.bytes().data();
    const char* scratchBase = scratch.bytes().data();
    const auto* targetHeader = n2io::viewAs<n2io::ImageHeader>(targetBase);
    const auto* scratchHeader = n2io::viewAs<n2io::ImageHeader>(scratchBase);
    if (scratchHeader->version != targetHeader->version || scratchHeader->flags != targetHeader->flags ||
        scratchHeader->databaseId != targetHeader->databaseId) {
        return true;
    }
    const auto& held = n2io::indexTableOf(targetBase)->indices;
    const auto& made = n2io::indexTableOf(scratchBase)->indices;
    if (made.length() != held.length()) {
        return true;
    }
    for (LengthType i = 0; i < made.length(); ++i) {
        const n2io::Index& unit = made.data()[i];
        const n2io::Index& twin = held.data()[i];
        if (unit < twin || twin < unit || ((unit.flags ^ twin.flags) & n2io::kPersistentMask) != 0u) {
            return true;
        }
        // An entry that is not Ready has no bytes to read: it differs.
        const bool resident = unit.status() == n2io::UnitStatus::Ready && twin.status() == n2io::UnitStatus::Ready;
        if (!resident || !dna3::impl::unitsEqual(unit,
                                                 scratchBase + unit.offset(scratchBase),
                                                 twin,
                                                 targetBase + twin.offset(targetBase),
                                                 dna3::impl::UnitCompare::Bytes)) {
            return true;
        }
    }
    return false;
}

// Every loaded fragment of the DNA, or the single run fragment.
template<class TVisit>
void forEachFragment(const PassContext& ctx, TVisit&& visit) {
    if (ctx.dna != nullptr) {
        const auto fragments = ctx.dna->fragments();
        for (std::size_t i = 0; i < fragments.size(); ++i) {
            visit(*fragments[i]);
        }
    } else {
        visit(ctx.fragment);
    }
}

// What a pass reads: every one of them.
template<class TVisit>
void forEachContextFragment(const PassContext& ctx, TVisit&& visit) {
    forEachFragment(ctx, [&visit](const dna3::Fragment& fragment) { visit(fragment); });
}

// What a pass writes: those whose backing is Mutable.
template<class TVisit>
void forEachMutableFragment(const PassContext& ctx, TVisit&& visit) {
    forEachFragment(ctx, [&visit](dna3::Fragment& fragment) {
        if (impl::isMutable(fragment)) {
            visit(fragment);
        }
    });
}

// A pass's refusal for its table reads: `read(fragment)` over the context's
// fragments in order, a skipped unit's CommitFailed ending no read and
// standing until a CorruptUnit's ValidationFailed, the last read.
template<class TRead>
Status passReadRefusal(const PassContext& ctx, TRead&& read) {
    Status refusal = Status::Ok;
    forEachContextFragment(ctx, [&refusal, &read](const dna3::Fragment& fragment) {
        if (refusal == Status::ValidationFailed) {
            return;
        }
        const Status one = impl::tableReadRefusal(read(fragment), Status::CommitFailed);
        if (one != Status::Ok) {
            refusal = one;
        }
    });
    return refusal;
}

}  // namespace

// Identity-to-identity reference edges, both directions. Entries without an
// owning identity confer no edge, a delta block's columns its group's
// (Remove's nulling checks the rest against the actual columns).
struct ReferenceGraphData {
    pma::PolyAllocator<char> alloc;
    impl::EdgeMap outgoing;  // referrer -> referenced
    impl::EdgeMap incoming;  // referenced -> referrers (the dependents)

    explicit ReferenceGraphData(dna3::MemoryResource* memRes) :
        alloc{memRes},
        outgoing{impl::makeHashed<impl::EdgeMap>(alloc)},
        incoming{impl::makeHashed<impl::EdgeMap>(alloc)} {
    }
};

struct AnalysisCache::Impl {
    dna3::MemoryResource* memRes;
    impl::ObjectIndex* definedObjects = nullptr;
    ReferenceGraphData* referenceGraph = nullptr;
    // The run's sink where no caller's stands behind it, null otherwise.
    const DiagnosticSink* unheard = nullptr;
    // Whether the run's fragment is a copy a refused run discards.
    bool scratch = false;

    explicit Impl(dna3::MemoryResource* memRes_) :
        memRes{memRes_} {
    }

    ~Impl() {
        dropAnalyses();
    }

    void dropAnalyses() {
        if (definedObjects != nullptr) {
            pma::PolyAllocator<impl::ObjectIndex> alloc{memRes};
            alloc.deleteObject(definedObjects);
            definedObjects = nullptr;
        }
        if (referenceGraph != nullptr) {
            pma::PolyAllocator<ReferenceGraphData> alloc{memRes};
            alloc.deleteObject(referenceGraph);
            referenceGraph = nullptr;
        }
    }
};

AnalysisCache::AnalysisCache(dna3::MemoryResource* memRes) :
    pImpl{dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

AnalysisCache::~AnalysisCache() = default;

void AnalysisCache::invalidate() {
    pImpl->dropAnalyses();
}

dna3::MemoryResource* AnalysisCache::memoryResource() const {
    return pImpl->memRes;
}

// Library-internal reach into the cache. Duplicate ids are ValidateGate's
// subject: the collection callback is a no-op.
struct AnalysisAccess {
    // The index into `defined`: Ok, or passReadRefusal's refusal for the
    // fragments' table reads - the partial index dropped, never cached, and
    // `defined` left as it was. The graph's one failure is its callers'.
    static Status definedObjects(AnalysisCache& cache, const PassContext& ctx, const impl::ObjectIndex*& defined) {
        auto* impl_ = cache.pImpl.get();
        if (impl_->definedObjects == nullptr) {
            pma::PolyAllocator<impl::ObjectIndex> alloc{impl_->memRes};
            auto* index = alloc.newObject(impl_->memRes);
            const auto onDuplicate = [](const PersistentId&, LengthType, std::uint32_t, const char*) {};
            const Status refusal = passReadRefusal(ctx, [&](const dna3::Fragment& fragment) -> dna3::Result {
                const auto frame = static_cast<std::uint32_t>(index->frames.size());
                impl::appendFrame(index, fragment);
                return impl::collectDefinedFrame(*index, frame, onDuplicate);
            });
            if (refusal != Status::Ok) {
                alloc.deleteObject(index);
                return refusal;
            }
            // Cached for `defined` alone: the frames' LOD sets point at the
            // bytes of this call, which an edit of a later pass moves.
            index->frames.clear();
            impl_->definedObjects = index;
        }
        defined = impl_->definedObjects;
        return Status::Ok;
    }

    // Null when a fragment's walk did not complete: the partial graph is
    // dropped, never cached, and the pass refuses CommitFailed.
    static const ReferenceGraphData* referenceGraph(AnalysisCache& cache, const PassContext& ctx) {
        auto* impl_ = cache.pImpl.get();
        if (impl_->referenceGraph == nullptr) {
            pma::PolyAllocator<ReferenceGraphData> alloc{impl_->memRes};
            auto* graph = alloc.newObject(impl_->memRes);
            // AllowUnresolved (placeholder) edges COUNT for closure. An ownership
            // edge (OwnedList on the owner, or a keyed record's OwnerRef cell)
            // is not dependency: the owned record keeps its owner alive as
            // well (a live phase needs its expression, a live op its graph)
            // and is the owner's dependent, while the owner is never the owned
            // record's dependent (a phase leaves its list, an op its graph,
            // without taking the owner along). A ParentRef cell has that
            // shape too (a kept part keeps its subtree, a child is its
            // parent's dependent); a Pairing cell is no edge at all. An
            // OwnerRef cell on an ANCHOR column attributes an identity-less
            // entry (a solver's driver row to its joint), not the keyed
            // record: a plain dependency of the record on the object. A
            // keyless record's cell has no source of its own; a delta
            // block's columns take the block's group (its OwnerRef cell) as
            // theirs, so a control a block names is reachable through the
            // group.
            struct GraphVisitor : n2io::ReferenceVisitor {
                ReferenceGraphData* graph;
                const dna3::Fragment* fragment;
                n2io::UnitType unitType;

                void onUnitBegin(n2io::UnitKey key) override {
                    unitType = key.type;
                }

                PersistentId sourceOf(PersistentId from, const n2io::ReferenceMetadata& metadata) const {
                    if (!impl::isNull(from) || unitType != dna3::units::deltaBlock ||
                        std::strcmp(metadata.field, "controlIds") != 0) {
                        return from;
                    }
                    for (const n2io::PathComponent* c = metadata.path; c != nullptr; c = c->parent) {
                        const bool blockSubscript = c->type == n2io::PathComponentType::Index && c->parent != nullptr &&
                                                    c->parent->field != nullptr && std::strcmp(c->parent->field, "entries") == 0;
                        if (blockSubscript) {
                            return fragment->deltaBlocks(metadata.unitId).blocks()[c->index].deltaGroupId();
                        }
                    }
                    return from;
                }

                bool onReference(const PersistentId& cell,
                                 const PersistentId& to,
                                 n2io::ReferenceTopology topology,
                                 const n2io::ReferenceMetadata& metadata) override {
                    if (topology != n2io::ReferenceTopology::Edge) {
                        return true;
                    }
                    const PersistentId from = sourceOf(cell, metadata);
                    if (impl::isNull(from) || n2io::anyOf(metadata.flags, n2io::RefFlags::Pairing)) {
                        return true;
                    }
                    impl::link(graph->outgoing, from, to, graph->alloc);
                    if (n2io::anyOf(metadata.flags, n2io::RefFlags::OwnedList)) {
                        impl::link(graph->outgoing, to, from, graph->alloc);
                        impl::link(graph->incoming, from, to, graph->alloc);
                    } else if (n2io::anyOf(metadata.flags, n2io::RefFlags::ParentRef) || impl::ownsRecord(metadata)) {
                        impl::link(graph->outgoing, to, from, graph->alloc);
                        impl::link(graph->incoming, to, from, graph->alloc);
                    } else {
                        impl::link(graph->incoming, to, from, graph->alloc);
                    }
                    return true;
                }
            };
            bool walked = true;
            forEachContextFragment(ctx, [graph, &walked](const dna3::Fragment& frag) {
                if (!walked) {
                    return;
                }
                GraphVisitor visitor;
                visitor.graph = graph;
                visitor.fragment = &frag;
                visitor.unitType = 0u;
                walked = dna3::introspect(frag, &visitor).status == dna3::Status::Ok;
            });
            if (!walked) {
                alloc.deleteObject(graph);
                return nullptr;
            }
            impl_->referenceGraph = graph;
        }
        return impl_->referenceGraph;
    }

    // Whether what a pass reports through the context's sink reaches a
    // caller: a walk only a report reads is left where none does.
    static bool heard(const PassContext& ctx) {
        return ctx.sink != nullptr && ctx.sink != ctx.analyses.pImpl->unheard;
    }

    static void withhold(AnalysisCache* cache, const DiagnosticSink* sink) {
        cache->pImpl->unheard = sink;
    }

    // Whether an edit a pass made stands in the image its caller holds when
    // the pass refuses behind it: everywhere but in a copy a refused run
    // discards.
    static bool keepsRefusedEdits(const PassContext& ctx) {
        return !ctx.analyses.pImpl->scratch;
    }

    static void runOnScratch(AnalysisCache* cache) {
        cache->pImpl->scratch = true;
    }
};

Pass::~Pass() = default;

Result Pass::verify() const {
    return Result{};
}

DiagnosticSink::~DiagnosticSink() = default;

struct Diagnostics::Impl {
    pma::PolyAllocator<char> alloc;
    pma::Vector<Issue> issues;
    pma::Vector<ChangeRecord> changes;

    explicit Impl(dna3::MemoryResource* memRes) :
        alloc{memRes},
        issues{impl::makeVec<Issue>(alloc)},
        changes{impl::makeVec<ChangeRecord>(alloc)} {
    }
};

Diagnostics::Diagnostics(dna3::MemoryResource* memRes) :
    pImpl{dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Diagnostics::~Diagnostics() = default;

bool Diagnostics::report(const Issue& issue) {
    pImpl->issues.push_back(issue);
    return true;
}

bool Diagnostics::report(const ChangeRecord& change) {
    pImpl->changes.push_back(change);
    return true;
}

av::ConstArrayView<Issue> Diagnostics::issues() const {
    return av::ConstArrayView<Issue>{pImpl->issues.data(), pImpl->issues.size()};
}

av::ConstArrayView<ChangeRecord> Diagnostics::changes() const {
    return av::ConstArrayView<ChangeRecord>{pImpl->changes.data(), pImpl->changes.size()};
}

std::uint32_t Diagnostics::numErrors() const {
    std::uint32_t errors = 0;
    for (const auto& issue : pImpl->issues) {
        errors += issue.severity == Severity::Error ? 1u : 0u;
    }
    return errors;
}

std::uint32_t Diagnostics::numWarnings() const {
    std::uint32_t warnings = 0;
    for (const auto& issue : pImpl->issues) {
        warnings += issue.severity == Severity::Error ? 0u : 1u;
    }
    return warnings;
}

void Diagnostics::clear() {
    pImpl->issues.clear();
    pImpl->changes.clear();
}

namespace {

// The sink a run or preview hands its passes. Always answers true: the
// caller's stop is honoured here, by withholding delivery, never by cutting
// a pass's walk short.
struct RunSink : DiagnosticSink {
    DiagnosticSink* inner;
    n2io::SizeType changes = 0;
    bool stopped = false;

    explicit RunSink(DiagnosticSink* inner_) :
        inner{inner_} {
    }

    bool report(const Issue& issue) override {
        if (!stopped && inner != nullptr) {
            stopped = !inner->report(issue);
        }
        return true;
    }

    bool report(const ChangeRecord& change) override {
        ++changes;
        if (!stopped && inner != nullptr) {
            stopped = !inner->report(change);
        }
        return true;
    }
};

void report(DiagnosticSink* sink, const ChangeRecord& change) {
    if (sink != nullptr) {
        sink->report(change);
    }
}

void report(DiagnosticSink* sink, const Issue& issue) {
    if (sink != nullptr) {
        sink->report(issue);
    }
}

// A pass's answer for one fragment it may not write: Ok where its edit
// writes nothing of the fragment, ImmutableBacking where it would - `object`
// and `reference` the report's - else the edit's own refusal.
struct EditReach {
    Status status;
    PersistentId object;
    PersistentId reference;
};

// The gate ahead of a pass's first write: impl::immutableRefusal over the
// context's fragments with `reach(fragment)`, an EditReach. Its
// ImmutableBacking is reported once, as EditReachesImmutableBacking over
// the refusing fragment.
template<class TReach>
Status editReachRefusal(const PassContext& ctx, TReach&& reach) {
    EditReach found{Status::Ok, PersistentId{}, PersistentId{}};
    const auto verdict = [&found, &reach](const dna3::Fragment& fragment) -> Status {
        found = reach(fragment);
        return found.status;
    };
    const dna3::Fragment* refusing = nullptr;
    const dna3::Fragment* const single[] = {&ctx.fragment};
    const Status refusal =
        ctx.dna != nullptr ? impl::immutableRefusal(ctx.dna->fragments(), verdict, &refusing)
                           : impl::immutableRefusal(av::ConstArrayView<const dna3::Fragment*>{single, 1u}, verdict, &refusing);
    if (refusal == Status::ImmutableBacking) {
        report(ctx.sink,
               Issue{IssueCode::EditReachesImmutableBacking,
                     Severity::Error,
                     refusing->assetId(),
                     refusing->fragmentId(),
                     0u,
                     nullptr,
                     0u,
                     nullptr,
                     found.object,
                     found.reference,
                     0u,
                     0u,
                     0.0f});
    }
    return refusal;
}

// The gate with nothing to ask: its CommitFailed over a fragment holding a
// unit that is not loaded, ahead of a pass's reads of the stores it asks of.
Status unloadedRefusal(const PassContext& ctx) {
    return editReachRefusal(ctx, [](const dna3::Fragment&) -> EditReach {
        return EditReach{Status::Ok, PersistentId{}, PersistentId{}};
    });
}

// A conversion pass's call over its context: the set's under DNA scope,
// the fragment's where the pass may write it. A single fragment it may not
// write passed editReachRefusal: the conversion leaves it as it is.
template<class TOverSet, class TOverFragment>
Result convertContext(const PassContext& ctx, TOverSet overSet, TOverFragment overFragment) {
    if (ctx.dna != nullptr) {
        return overSet(ctx.dna);
    }
    return impl::isMutable(ctx.fragment) ? overFragment(&ctx.fragment) : Result{};
}

// Puts what a Transactional run left in `scratch` into `target`: Ok with
// data 1. Ok with data 0 where the run publishes nothing. PipelineRefused
// where the scratch does not serialize, the target untouched; SwapFailed
// where the target's load refuses.
Result publish(dna3::Fragment* target, dna3::Fragment* scratch, dna3::MemoryResource* memRes) {
    if (!publishes(*target, *scratch)) {
        return Result{Status::Ok, 0};
    }
    auto result = saveToStream(*scratch, memRes);
    if (!result) {
        return Result{Status::PipelineRefused, 0};
    }
    if (!target->load(result.get()).supported()) {
        return Result{Status::SwapFailed, 0};
    }
    return Result{Status::Ok, 1};
}

}  // namespace

struct Pipeline::Impl {
    dna3::MemoryResource* memRes;
    pma::PolyAllocator<char> alloc;
    pma::Vector<PassPtr> passes;

    explicit Impl(dna3::MemoryResource* memRes_) :
        memRes{memRes_},
        alloc{memRes_},
        passes{impl::makeVec<PassPtr>(alloc)} {
    }

    ~Impl() {
        // Reverse order, mirroring construction.
        while (!passes.empty()) {
            passes.pop_back();
        }
    }

    Result runPasses(dna3::Fragment& fragment, dna3::DNA* dna, RunSink* sink, RunPolicy policy) {
        AnalysisCache analyses{memRes};
        AnalysisAccess::withhold(&analyses, sink->inner == nullptr ? sink : nullptr);
        if (policy == RunPolicy::Transactional) {
            AnalysisAccess::runOnScratch(&analyses);
        }
        PassContext ctx{fragment, dna, Selection{memRes}, analyses, sink};
        n2io::SizeType total = 0;
        for (std::size_t i = 0; i < passes.size(); ++i) {
            const Result result = passes[i]->run(&ctx);
            if (result.status != Status::Ok) {
                report(sink,
                       ChangeRecord{passes[i]->name(),
                                    ChangeType::Refused,
                                    PersistentId{},
                                    0,
                                    result.status,
                                    n2io::AssetId{},
                                    n2io::FragmentId{}});
                return result;
            }
            total += result.data;
        }
        return Result{Status::Ok, total};
    }

    Result verifyAll(DiagnosticSink* sink) const {
        for (std::size_t i = 0; i < passes.size(); ++i) {
            const Result result = passes[i]->verify();
            if (result.status != Status::Ok) {
                report(sink,
                       ChangeRecord{passes[i]->name(),
                                    ChangeType::Refused,
                                    PersistentId{},
                                    0,
                                    result.status,
                                    n2io::AssetId{},
                                    n2io::FragmentId{}});
                return result;
            }
        }
        return Result{};
    }
};

Pipeline::Pipeline(dna3::MemoryResource* memRes) :
    pImpl{dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Pipeline::Pipeline(Pipeline&& other) noexcept = default;

Pipeline& Pipeline::operator=(Pipeline&& other) noexcept = default;

Pipeline::~Pipeline() = default;

Pipeline& Pipeline::add(PassPtr pass) {
    // A null pass is a caller bug (failed allocation upstream): loud in
    // debug, dropped in release so the configuration still runs its real passes.
    assert(pass && "Pipeline::add: null pass");
    if (pass) {
        pImpl->passes.push_back(std::move(pass));
    }
    return *this;
}

dna3::MemoryResource* Pipeline::memoryResource() const {
    return pImpl->memRes;
}

Result Pipeline::run(dna3::Fragment* fragment, DiagnosticSink* sink, RunPolicy policy) {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0};
    }
    RunSink runSink{sink};
    const Result verified = pImpl->verifyAll(&runSink);
    if (verified.status != Status::Ok) {
        return verified;
    }
    if (policy == RunPolicy::InPlace) {
        const Result ran = pImpl->runPasses(*fragment, nullptr, &runSink, RunPolicy::InPlace);
        return ran.status != Status::Ok ? ran : Result{Status::Ok, runSink.changes};
    }
    // Transactional: copy -> run on the copy -> swap on success.
    auto scratch = pma::makeScoped<dna3::Fragment>(*fragment, pImpl->memRes);
    if (!scratch) {
        return Result{Status::PipelineRefused, 0};
    }
    const Result ran = pImpl->runPasses(*scratch, nullptr, &runSink, RunPolicy::Transactional);
    if (ran.status != Status::Ok) {
        return ran;
    }
    const Result published = publish(fragment, scratch.get(), pImpl->memRes);
    if (published.status != Status::Ok) {
        return Result{published.status, 0};
    }
    return Result{Status::Ok, runSink.changes};
}

namespace {

using DNAPtr = pma::ScopedPtr<dna3::DNA, pma::FactoryDestroy<dna3::DNA>>;

// What stands against publishing `scratch` over `original`, Ok where
// nothing does. PipelineRefused where their memberships differ: without
// each original's (assetId, fragmentId) in the scratch, two scratch
// fragments a pass left under one pair would publish into one original
// twice and leave another as it was; without each original being the one
// its DNA finds under its pair, two originals a pass that holds the DNA
// left under one pair would leave the second never published. Else
// ImmutableBacking where the scratch fragment standing for an original the
// run does not write no longer views its bytes: a pass put others under
// its identity.
Status publishRefusal(const dna3::DNA& original, const dna3::DNA& scratch) {
    const auto originals = original.fragments();
    if (scratch.fragments().size() != originals.size()) {
        return Status::PipelineRefused;
    }
    Status refusal = Status::Ok;
    for (std::size_t i = 0; i < originals.size(); ++i) {
        const dna3::Fragment* standing = scratch.find(originals[i]->assetId(), originals[i]->fragmentId());
        if (standing == nullptr || original.find(originals[i]->assetId(), originals[i]->fragmentId()) != originals[i]) {
            return Status::PipelineRefused;
        }
        if (!impl::isMutable(*originals[i])) {
            const auto viewed = originals[i]->bytes();
            const auto read = standing->bytes();
            refusal = read.data() == viewed.data() && read.size() == viewed.size() ? refusal : Status::ImmutableBacking;
        }
    }
    return refusal;
}

// `visit(scratchFragment, target, written)` for each of `scratchFragments`
// with the fragment of `original` under its identity, in their order,
// until one answers other than Ok - the answer. `written` is whether the
// run writes `target`: it writes a fragment whose backing is Mutable and no
// other. PipelineRefused, `visit` not asked, where an identity names no
// fragment of `original`: the caller's sink remapped or detached one
// between two visits.
template<class TDNA, class TScratchFragments, class TVisit>
Status forEachScratchFragment(TDNA& original, const TScratchFragments& scratchFragments, TVisit&& visit) {
    for (std::size_t i = 0; i < scratchFragments.size(); ++i) {
        auto* target = original.find(scratchFragments[i]->assetId(), scratchFragments[i]->fragmentId());
        if (target == nullptr) {
            return Status::PipelineRefused;
        }
        const Status visited = visit(scratchFragments[i], target, impl::isMutable(*target));
        if (visited != Status::Ok) {
            return visited;
        }
    }
    return Status::Ok;
}

// PassContext::fragment of a run over `dna`, which holds a fragment.
dna3::Fragment* contextFragment(dna3::DNA* dna) {
    auto fragments = dna->fragments();
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        if (impl::isMutable(*fragments[i])) {
            return fragments[i];
        }
    }
    return fragments[0];
}

// Leaves in `scratch` as the givers of DNA::load(DNA*) the results the run
// publishes into `original`, which publishRefusal passed: for each Mutable
// original, the fragment standing for it as its publishedFile where it
// publishes - cleaned where it stands, or a Mutable load of its save in
// its place - and leaving `scratch` where it does not. A fragment standing
// for an original the run does not write views its bytes: no giver. False,
// `original` untouched, where a result gives no file, no Mutable load or
// no attach in its place.
bool prepareGivers(const dna3::DNA& original, dna3::DNA* scratch, dna3::MemoryResource* memRes) {
    const auto originals = original.fragments();
    for (std::size_t i = 0; i < originals.size(); ++i) {
        const dna3::Fragment& target = *originals[i];
        if (!impl::isMutable(target)) {
            continue;
        }
        const n2io::AssetId assetId = target.assetId();
        const n2io::FragmentId fragmentId = target.fragmentId();
        dna3::Fragment* standing = scratch->find(assetId, fragmentId);
        if (!publishes(target, *standing)) {
            scratch->detach(assetId, fragmentId);
            continue;
        }
        const PublishedFile published = publishedFile(standing, memRes);
        if (!published.given) {
            return false;
        }
        if (!published.saved) {
            continue;
        }
        auto loaded = pma::makeScoped<dna3::Fragment>(memRes);
        if (!loaded || !loaded->load(published.saved.get()).supported()) {
            return false;
        }
        scratch->detach(assetId, fragmentId);
        if (!scratch->attach(std::move(loaded))) {
            return false;
        }
    }
    return true;
}

}  // namespace

Result Pipeline::run(dna3::DNA* dna, DiagnosticSink* sink, RunPolicy policy) {
    if (dna == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    RunSink runSink{sink};
    const Result verified = pImpl->verifyAll(&runSink);
    if (verified.status != Status::Ok) {
        return verified;
    }
    if (dna->fragments().size() == 0u) {
        return Result{};
    }
    if (policy == RunPolicy::InPlace) {
        const Result ran = pImpl->runPasses(*contextFragment(dna), dna, &runSink, RunPolicy::InPlace);
        return ran.status != Status::Ok ? ran : Result{Status::Ok, runSink.changes};
    }
    DNAPtr scratch{dna3::DNA::create(*dna, pImpl->memRes)};
    if (!scratch) {
        return Result{Status::PipelineRefused, 0};
    }
    const Result ran = pImpl->runPasses(*contextFragment(scratch.get()), scratch.get(), &runSink, RunPolicy::Transactional);
    if (ran.status != Status::Ok) {
        return ran;
    }
    // Checked BEFORE the first original is touched: publishing only surviving
    // members would report Ok while silently ignoring the membership edit,
    // or the fragment a pass put in the place of one the run does not write.
    const Status refusal = publishRefusal(*dna, *scratch);
    if (refusal != Status::Ok) {
        return Result{refusal, 0};
    }
    if (!prepareGivers(*dna, scratch.get(), pImpl->memRes) || !dna->load(scratch.get()).supported()) {
        return Result{Status::PipelineRefused, 0};
    }
    return Result{Status::Ok, runSink.changes};
}

Result Pipeline::preview(const dna3::Fragment& fragment, DiagnosticSink* sink) const {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    if (!impl::isMutable(fragment)) {
        return Result{Status::ImmutableBacking, 0};
    }
    RunSink runSink{sink};
    const Result verified = pImpl->verifyAll(&runSink);
    if (verified.status != Status::Ok) {
        return verified;
    }
    auto scratch = pma::makeScoped<dna3::Fragment>(fragment, pImpl->memRes);
    if (!scratch) {
        return Result{Status::PipelineRefused, 0};
    }
    const Result ran = pImpl->runPasses(*scratch, nullptr, &runSink, RunPolicy::Transactional);
    if (ran.status != Status::Ok) {
        return ran;
    }
    n2io::SizeType diff = 0;
    if (publishes(fragment, *scratch) && !canonicalDiff(fragment, scratch.get(), &diff, pImpl->memRes)) {
        return Result{Status::PipelineRefused, 0};
    }
    report(
        &runSink,
        ChangeRecord{"preview", ChangeType::BytesChanged, PersistentId{}, diff, Status::Ok, n2io::AssetId{}, n2io::FragmentId{}});
    return Result{Status::Ok, diff};
}

Result Pipeline::preview(const dna3::DNA& dna, DiagnosticSink* sink) const {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    RunSink runSink{sink};
    const Result verified = pImpl->verifyAll(&runSink);
    if (verified.status != Status::Ok) {
        return verified;
    }
    if (dna.fragments().size() == 0u) {
        return Result{};
    }
    DNAPtr scratch{dna3::DNA::create(dna, pImpl->memRes)};
    if (!scratch) {
        return Result{Status::PipelineRefused, 0};
    }
    const Result ran = pImpl->runPasses(*contextFragment(scratch.get()), scratch.get(), &runSink, RunPolicy::Transactional);
    if (ran.status != Status::Ok) {
        return ran;
    }
    auto scratchFragments = scratch->fragments();
    // The transactional run's check: diffing only the surviving members
    // would report a zero-byte success for an edit the run refuses.
    const Status refusal = publishRefusal(dna, *scratch);
    if (refusal != Status::Ok) {
        return Result{refusal, 0};
    }
    // One BytesChanged record per fragment the run writes (identity on the
    // record); Result::data is the total.
    n2io::SizeType diff = 0;
    dna3::MemoryResource* const memRes = pImpl->memRes;
    const Status compared = forEachScratchFragment(
        dna,
        scratchFragments,
        [&diff, &runSink, memRes](dna3::Fragment* scratchFragment, const dna3::Fragment* original, bool written) -> Status {
            if (!written) {
                return Status::Ok;
            }
            n2io::SizeType fragmentDiff = 0;
            if (publishes(*original, *scratchFragment) && !canonicalDiff(*original, scratchFragment, &fragmentDiff, memRes)) {
                return Status::PipelineRefused;
            }
            diff += fragmentDiff;
            report(&runSink,
                   ChangeRecord{"preview",
                                ChangeType::BytesChanged,
                                PersistentId{},
                                fragmentDiff,
                                Status::Ok,
                                scratchFragment->assetId(),
                                scratchFragment->fragmentId()});
            return Status::Ok;
        });
    return compared != Status::Ok ? Result{compared, 0} : Result{Status::Ok, diff};
}

ObjectPredicate::~ObjectPredicate() = default;

namespace {

// Keep the members the predicate selects; a member without a name entry is
// checked with an empty name. PredicateRefused at the first Refuse verdict,
// no later member checked; else passReadRefusal's refusal for the fragments'
// table reads, no member checked behind a CorruptUnit or without the name a
// read did not reach. `set` is left as it was at either.
Status keepWhere(PassContext& ctx, const ObjectPredicate& predicate, Selection& set) {
    using Verdict = ObjectPredicate::Verdict;
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    Selection passing{set.memoryResource()};
    auto decided = impl::makeHashed<impl::PidSet>(alloc);
    bool refused = false;
    const Status readRefusal = passReadRefusal(ctx, [&](const dna3::Fragment& fragment) {
        return impl::forEachIdNamePair(fragment, [&](PersistentId id, n2io::Buffer<const char> name) {
            if (refused || !set.contains(id) || (decided.count(id) != 0u)) {
                return;
            }
            decided.insert(id);
            // An empty name never hands out a null pointer (an empty stored
            // array's data() may be one).
            N2IO_IGNORE_USELESS_CAST_PUSH
            const auto length = static_cast<std::size_t>(name.length());
            N2IO_IGNORE_USELESS_CAST_POP
            const av::ConstArrayView<char> stored{length != 0u ? name.data() : "", length};
            const Verdict verdict = predicate.isObjectSelected(id, stored);
            refused = verdict == Verdict::Refuse;
            if (verdict == Verdict::Select) {
                passing.insert(id);
            }
        });
    });
    if (!refused && readRefusal != Status::Ok) {
        return readRefusal;
    }
    const auto& members = SelectionAccess::members(set);
    for (auto it = members.begin(); it != members.end() && !refused; ++it) {
        if (decided.count(*it) != 0u) {
            continue;
        }
        const Verdict verdict = predicate.isObjectSelected(*it, av::ConstArrayView<char>{"", 0u});
        refused = verdict == Verdict::Refuse;
        if (verdict == Verdict::Select) {
            passing.insert(*it);
        }
    }
    if (refused) {
        return Status::PredicateRefused;
    }
    SelectionAccess::eraseMembersNotIn(set, passing);
    return Status::Ok;
}

// Insert every defined object not reachable from `roots` over the
// outgoing edges. InvalidTarget when no root names a defined object of the
// run's universe: nothing would be reachable and everything unreferenced.
// The object index's refusal; CommitFailed when the reference walk did not
// complete.
Status selectUnreferencedBy(PassContext& ctx, const pma::Vector<PersistentId>& roots, Selection& set) {
    const impl::ObjectIndex* index = nullptr;
    const Status indexed = AnalysisAccess::definedObjects(ctx.analyses, ctx, index);
    if (indexed != Status::Ok) {
        return indexed;
    }
    const auto* graph = AnalysisAccess::referenceGraph(ctx.analyses, ctx);
    if (graph == nullptr) {
        return Status::CommitFailed;
    }
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    auto live = impl::makeHashed<impl::PidSet>(alloc);
    auto worklist = impl::makeVec<PersistentId>(alloc);
    bool resolved = false;
    for (std::size_t i = 0; i < roots.size(); ++i) {
        resolved = resolved || index->defined.count(roots[i]) != 0u;
        if (live.insert(roots[i]).second) {
            worklist.push_back(roots[i]);
        }
    }
    if (!resolved) {
        return Status::InvalidTarget;
    }
    while (!worklist.empty()) {
        const auto id = worklist.back();
        worklist.pop_back();
        const auto it = graph->outgoing.find(id);
        if (it == graph->outgoing.end()) {
            continue;
        }
        for (std::size_t k = 0; k < it->second.size(); ++k) {
            if (live.insert(it->second[k]).second) {
                worklist.push_back(it->second[k]);
            }
        }
    }
    for (auto it = index->defined.begin(); it != index->defined.end(); ++it) {
        if (live.count(*it) == 0u) {
            set.insert(*it);
        }
    }
    return Status::Ok;
}

// Expand `set` with the objects that reference its members, one hop or to
// the fixpoint, over the cached incoming edges; an id the fragment does not
// define (a dangling list entry, a row attributed to a removed owner) is no
// object and is not added. The object index's refusal; CommitFailed when
// the reference walk did not complete.
Status expandToDependents(PassContext& ctx, Selection& set, Traversal traversal) {
    const impl::ObjectIndex* index = nullptr;
    const Status indexed = AnalysisAccess::definedObjects(ctx.analyses, ctx, index);
    if (indexed != Status::Ok) {
        return indexed;
    }
    const auto* graph = AnalysisAccess::referenceGraph(ctx.analyses, ctx);
    if (graph == nullptr) {
        return Status::CommitFailed;
    }
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    const auto& members = SelectionAccess::members(set);
    auto worklist = impl::makeVec<PersistentId>(alloc);
    worklist.assign(members.begin(), members.end());
    while (!worklist.empty()) {
        const auto id = worklist.back();
        worklist.pop_back();
        const auto it = graph->incoming.find(id);
        if (it == graph->incoming.end()) {
            continue;
        }
        for (std::size_t k = 0; k < it->second.size(); ++k) {
            const auto& dependent = it->second[k];
            if (set.contains(dependent) || index->defined.count(dependent) == 0u) {
                continue;
            }
            set.insert(dependent);
            if (traversal == Traversal::Transitive) {
                worklist.push_back(dependent);
            }
        }
    }
    return Status::Ok;
}

}  // namespace

// The chain is recorded as it was called: each step's kind in order, its
// payload (one per kind, each setter once) beside it; verify() turns a
// repeat into the refusal, so the chained construction itself never fails.
struct Select::Impl {
    enum class Step : std::uint8_t {
        Type,
        Ids,
        UnreferencedBy,
        Where,
        Dependents,
        Excluding,
        Invert,
    };

    pma::PolyAllocator<char> alloc;
    pma::Vector<Step> steps;
    bool repeated = false;
    n2io::ObjectType objectType{};
    Traversal traversal{};
    pma::Vector<PersistentId> ids;
    pma::Vector<PersistentId> roots;
    pma::Vector<PersistentId> excluded;
    const ObjectPredicate* predicate = nullptr;

    explicit Impl(dna3::MemoryResource* memRes) :
        alloc{memRes},
        steps{impl::makeVec<Step>(alloc)},
        ids{impl::makeVec<PersistentId>(alloc)},
        roots{impl::makeVec<PersistentId>(alloc)},
        excluded{impl::makeVec<PersistentId>(alloc)} {
    }

    bool has(Step step) const {
        return std::find(steps.begin(), steps.end(), step) != steps.end();
    }

    void record(Step step) {
        repeated = repeated || has(step);
        steps.push_back(step);
    }

    static bool isProducer(Step step) {
        return step == Step::Type || step == Step::Ids || step == Step::UnreferencedBy;
    }

    bool producers() const {
        return has(Step::Type) || has(Step::Ids) || has(Step::UnreferencedBy);
    }

    bool producerAfterAnotherStep() const {
        bool otherSeen = false;
        for (std::size_t i = 0; i < steps.size(); ++i) {
            if (isProducer(steps[i])) {
                if (otherSeen) {
                    return true;
                }
            } else {
                otherSeen = true;
            }
        }
        return false;
    }

    bool refiners() const {
        return has(Step::Where) || has(Step::Excluding);
    }

    static void assign(pma::Vector<PersistentId>& list, av::ConstArrayView<PersistentId> view) {
        list.clear();
        for (std::size_t i = 0; i < view.size(); ++i) {
            if (!impl::isNull(view[i])) {
                list.push_back(view[i]);
            }
        }
    }
};

Select::Select(dna3::MemoryResource* memRes) :
    pImpl{dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Select::Select(const Select& other) :
    Select{other.pImpl.get() != nullptr ? other.pImpl->alloc.getMemoryResource() : nullptr} {
    if (other.pImpl.get() == nullptr) {
        return;
    }
    const Impl& from = *other.pImpl;
    Impl& to = *pImpl;
    to.steps = from.steps;
    to.repeated = from.repeated;
    to.objectType = from.objectType;
    to.traversal = from.traversal;
    to.ids = from.ids;
    to.roots = from.roots;
    to.excluded = from.excluded;
    to.predicate = from.predicate;
}

Select::Select(Select&& other) noexcept = default;

Select::~Select() = default;

Select& Select::type(n2io::ObjectType type_) {
    pImpl->record(Impl::Step::Type);
    pImpl->objectType = type_;
    return *this;
}

Select& Select::ids(av::ConstArrayView<PersistentId> ids_) {
    pImpl->record(Impl::Step::Ids);
    Impl::assign(pImpl->ids, ids_);
    return *this;
}

Select& Select::unreferencedBy(av::ConstArrayView<PersistentId> roots) {
    pImpl->record(Impl::Step::UnreferencedBy);
    Impl::assign(pImpl->roots, roots);
    return *this;
}

Select& Select::where(const ObjectPredicate* predicate) {
    if (!pImpl->has(Impl::Step::Where)) {
        pImpl->predicate = predicate;
    }
    pImpl->record(Impl::Step::Where);
    return *this;
}

const ObjectPredicate* Select::predicate() const {
    return pImpl->predicate;
}

Select& Select::dependents(Traversal traversal_) {
    pImpl->record(Impl::Step::Dependents);
    pImpl->traversal = traversal_;
    return *this;
}

Select& Select::excluding(av::ConstArrayView<PersistentId> ids_) {
    pImpl->record(Impl::Step::Excluding);
    Impl::assign(pImpl->excluded, ids_);
    return *this;
}

Select& Select::invert() {
    pImpl->record(Impl::Step::Invert);
    return *this;
}

const char* Select::name() const {
    return "Select";
}

Result Select::verify() const {
    const Impl& config = *pImpl;
    // An invert whose only base is an ids list left empty by the null filter
    // would complement nothing; an excluding whose list the null filter
    // emptied, as the sole refiner with no producer, would leave the universe
    // selected.
    const bool invertsNothing = config.has(Impl::Step::Invert) && !config.refiners() && !config.has(Impl::Step::Type) &&
                                !config.has(Impl::Step::UnreferencedBy) && config.ids.empty();
    const bool excludesNothing =
        config.has(Impl::Step::Excluding) && config.excluded.empty() && !config.producers() && !config.has(Impl::Step::Where);
    if ((!config.producers() && !config.refiners()) || invertsNothing || excludesNothing || config.repeated ||
        config.producerAfterAnotherStep() || (config.has(Impl::Step::UnreferencedBy) && config.roots.empty())) {
        return Result{Status::InvalidConfig, 0};
    }
    if (config.has(Impl::Step::Where) && config.predicate == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    return Result{};
}

Result Select::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    const Impl& config = *pImpl;
    if (config.has(Impl::Step::Where) && config.predicate == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    dna3::MemoryResource* memRes = ctx.analyses.memoryResource();
    Selection set{memRes};
    if (!config.producers()) {
        const impl::ObjectIndex* index = nullptr;
        const Status indexed = AnalysisAccess::definedObjects(ctx.analyses, ctx, index);
        if (indexed != Status::Ok) {
            return Result{indexed, 0};
        }
        for (auto it = index->defined.begin(); it != index->defined.end(); ++it) {
            set.insert(*it);
        }
    }
    for (std::size_t s = 0; s < config.steps.size(); ++s) {
        switch (config.steps[s]) {
        case Impl::Step::Type: {
            const impl::ObjectIndex* index = nullptr;
            const Status indexed = AnalysisAccess::definedObjects(ctx.analyses, ctx, index);
            if (indexed != Status::Ok) {
                return Result{indexed, 0};
            }
            for (auto it = index->defined.begin(); it != index->defined.end(); ++it) {
                if (it->objectType() == config.objectType) {
                    set.insert(*it);
                }
            }
            break;
        }
        case Impl::Step::Ids:
            for (std::size_t i = 0; i < config.ids.size(); ++i) {
                set.insert(config.ids[i]);
            }
            break;
        case Impl::Step::UnreferencedBy: {
            const Status unreferenced = selectUnreferencedBy(ctx, config.roots, set);
            if (unreferenced != Status::Ok) {
                return Result{unreferenced, 0};
            }
            break;
        }
        case Impl::Step::Where: {
            const Status kept = set.empty() ? Status::Ok : keepWhere(ctx, *config.predicate, set);
            if (kept != Status::Ok) {
                return Result{kept, 0};
            }
            break;
        }
        case Impl::Step::Dependents: {
            const Status expanded = set.empty() ? Status::Ok : expandToDependents(ctx, set, config.traversal);
            if (expanded != Status::Ok) {
                return Result{expanded, 0};
            }
            break;
        }
        case Impl::Step::Invert: {
            const impl::ObjectIndex* index = nullptr;
            const Status indexed = AnalysisAccess::definedObjects(ctx.analyses, ctx, index);
            if (indexed != Status::Ok) {
                return Result{indexed, 0};
            }
            auto universe = impl::makeVec<PersistentId>(pma::PolyAllocator<char>{memRes});
            universe.reserve(index->defined.size());
            for (auto it = index->defined.begin(); it != index->defined.end(); ++it) {
                universe.push_back(*it);
            }
            set.invertWithin(av::ConstArrayView<PersistentId>{universe.data(), universe.size()});
            // The complement of nothing is everything: a base with no defined
            // member (a stale id is in the set, not in the universe) refuses;
            // with no universe the complement is empty and OnEmpty checks.
            N2IO_IGNORE_USELESS_CAST_PUSH
            const bool nothingDefined = !universe.empty() && static_cast<std::size_t>(set.size()) == universe.size();
            N2IO_IGNORE_USELESS_CAST_POP
            if (nothingDefined) {
                return Result{Status::EmptySelection, 0};
            }
            break;
        }
        case Impl::Step::Excluding:
            for (std::size_t i = 0; i < config.excluded.size(); ++i) {
                set.exclude(config.excluded[i]);
            }
            break;
        }
    }
    // The excluded marks first, then the members: within the run's selection a
    // later pass outranks an earlier one the way a later step does.
    for (const auto& id : SelectionAccess::excluded(set)) {
        ctx.selection.exclude(id);
    }
    for (const auto& id : SelectionAccess::members(set)) {
        ctx.selection.insert(id);
    }
    return Result{};
}

Remove::Remove(OnEmpty onEmpty_) :
    onEmpty{onEmpty_} {
}

const char* Remove::name() const {
    return "Remove";
}

namespace {

// Remove the selected rows of one column: back-to-front so earlier slots
// stay valid; whole entries cascade across the declared table / anchor
// group; a refusal (diverged group - repair via Propagation::Off) is
// COUNTED, never swallowed.
struct SelectedRowRemoval {
    n2io::SizeType removed = 0;
    n2io::SizeType refused = 0;
    PersistentId lastRemoved{};

    void run(n2io::Buffer<PersistentId> column, const Selection& selection) {
        for (LengthType i = column.length(); i > 0; --i) {
            const auto slot = i - 1;
            const auto id = column[slot];
            if (impl::isNull(id) || !selection.contains(id)) {
                continue;
            }
            if (column.remove(slot, 1u, n2io::Propagation::On)) {
                ++removed;
                lastRemoved = id;
            } else {
                ++refused;
            }
        }
    }
};

// The records of one array under a scalar erase column, back to front:
// the same removal over a RecordCells handle.
struct SelectedRecordRemoval {
    n2io::SizeType removed = 0;
    n2io::SizeType refused = 0;

    void run(n2io::RecordCells& records, const Selection& selection) {
        for (LengthType i = records.length(); i > 0; --i) {
            const auto slot = i - 1;
            const auto id = records.id(slot);
            if (impl::isNull(id) || !selection.contains(id)) {
                continue;
            }
            if (records.erase(slot)) {
                ++removed;
            } else {
                ++refused;
            }
        }
    }
};

// A removed control's columns leave every block ONCE, before the erasing
// walk: the block's kept cells and columns gathered into scratch, its
// controlIds then its deltas shrunk without propagation and written back -
// one tail move per block, where the anchor cascade would move the unit's
// tail per (block, control). `erased` counts the columns; false when a
// block losing a column is off its shape or a shrink refuses - a refused
// controlIds shrink has written nothing, a refused deltas shrink regrows
// the list and refills it from its copy - so that block ends as it was
// and the blocks before it compacted.
bool compactBlockColumns(dna3::Fragment& fragment,
                         const Selection& columns,
                         const pma::PolyAllocator<char>& alloc,
                         n2io::SizeType& erased) {
    const dna3::Fragment& frozen = fragment;
    const auto chunks = impl::chunkIds(frozen, alloc);
    const auto keeps = [&columns](PersistentId control) { return impl::isNull(control) || !columns.contains(control); };
    auto allControls = impl::makeVec<PersistentId>(alloc);
    auto keptControls = impl::makeVec<PersistentId>(alloc);
    auto keptDeltas = impl::makeVec<float>(alloc);
    for (std::size_t c = 0; c < chunks.size(); ++c) {
        const n2io::UnitId unitId = chunks[c];
        const auto numBlocks = frozen.deltaBlocks(unitId).blocks().length();
        for (LengthType b = 0; b < numBlocks; ++b) {
            LengthType width = 0;
            LengthType rows = 0;
            {
                const auto block = frozen.deltaBlocks(unitId).blocks()[b];
                const auto controls = block.controlIds();
                const auto deltas = block.deltas();
                width = controls.length();
                rows = block.jointIds().length();
                allControls.clear();
                keptControls.clear();
                for (LengthType k = 0; k < width; ++k) {
                    allControls.push_back(controls[k]);
                    if (keeps(controls[k])) {
                        keptControls.push_back(controls[k]);
                    }
                }
                if (keptControls.size() == width) {
                    continue;
                }
                if (deltas.length() != rows * width) {
                    return false;
                }
                keptDeltas.clear();
                for (LengthType r = 0; r < rows; ++r) {
                    for (LengthType k = 0; k < width; ++k) {
                        if (keeps(controls[k])) {
                            keptDeltas.push_back(deltas[r * width + k]);
                        }
                    }
                }
            }
            N2IO_IGNORE_USELESS_CAST_PUSH
            const auto keptColumns = static_cast<LengthType>(keptControls.size());
            if (!fragment.deltaBlocks(unitId).blocks()[b].controlIds().resize(keptColumns, n2io::Propagation::Off)) {
                return false;
            }
            if (!fragment.deltaBlocks(unitId).blocks()[b].deltas().resize(rows * keptColumns, n2io::Propagation::Off)) {
                if (fragment.deltaBlocks(unitId).blocks()[b].controlIds().resize(width, n2io::Propagation::Off)) {
                    auto controls = fragment.deltaBlocks(unitId).blocks()[b].controlIds();
                    for (LengthType k = 0; k < width; ++k) {
                        controls[k] = allControls[static_cast<std::size_t>(k)];
                    }
                }
                return false;
            }
            {
                auto block = fragment.deltaBlocks(unitId).blocks()[b];
                auto controls = block.controlIds();
                auto deltas = block.deltas();
                for (LengthType k = 0; k < keptColumns; ++k) {
                    controls[k] = keptControls[static_cast<std::size_t>(k)];
                }
                for (LengthType r = 0; r < rows; ++r) {
                    for (LengthType k = 0; k < keptColumns; ++k) {
                        deltas[r * keptColumns + k] = keptDeltas[static_cast<std::size_t>(r * keptColumns + k)];
                    }
                }
            }
            N2IO_IGNORE_USELESS_CAST_POP
            erased += width - keptColumns;
        }
    }
    return true;
}

// What a keep rule answers of a target by its channel, span(channel):
// every entry of it leaves, every entry stays, or each stays as the rule's
// entry(delta) answers. The first two settle a span with no read of its
// entries.
enum class TargetSpanRule {
    Leaves,
    Stays,
    ByEntry
};

// Whether `record` stands on its packed shape and `keeps` lets an entry of
// it go.
template<class TKeeps>
bool losesTargetEntry(const n2io::Proxy<const dna3::BlendShapeTarget>& record, const TKeeps& keeps) {
    const auto blendShapeChannelIds = record.blendShapeChannelIds();
    const auto offsets = record.targetOffsets();
    const auto lengths = record.targetLengths();
    const auto deltas = record.deltas();
    const auto spans = blendShapeChannelIds.length();
    const auto pool = record.vertexIndices().length();
    if (offsets.length() != spans || lengths.length() != spans || deltas.length() != pool) {
        return false;
    }
    // One pointer for the walk: the handle tests its data cache on every
    // index.
    const tdm::fvec3* const cells = deltas.data();
    bool loses = false;
    LengthType packedEnd = 0;
    for (LengthType t = 0; t < spans; ++t) {
        const LengthType length = lengths[t];
        // Packed so far and inside the pool before an entry of it is read.
        if (offsets[t] != packedEnd || packedEnd + length > pool) {
            return false;
        }
        const TargetSpanRule rule = loses ? TargetSpanRule::Stays : keeps.span(blendShapeChannelIds[t]);
        loses = loses || rule == TargetSpanRule::Leaves;
        if (rule == TargetSpanRule::ByEntry) {
            const tdm::fvec3* cell = cells + packedEnd;
            const tdm::fvec3* const end = cell + length;
            while (cell != end && keeps.entry(*cell)) {
                ++cell;
            }
            loses = cell != end;
        }
        packedEnd += length;
    }
    return loses && packedEnd == pool;
}

// The kept entries of a packed record moved down in place, in order, and
// every span rewritten over them; the kept total, the pools not yet
// shrunk.
template<class TKeeps>
LengthType compactTargetRecord(n2io::Proxy<dna3::BlendShapeTarget> record, const TKeeps& keeps) {
    const auto blendShapeChannelIds = record.blendShapeChannelIds();
    auto offsets = record.targetOffsets();
    auto lengths = record.targetLengths();
    auto vertexIndices = record.vertexIndices();
    auto deltas = record.deltas();
    // Held across the writes of the span cells, which resize nothing.
    std::uint32_t* const indices = vertexIndices.data();
    tdm::fvec3* const cells = deltas.data();
    const auto spans = blendShapeChannelIds.length();
    LengthType keptEnd = 0;
    for (LengthType t = 0; t < spans; ++t) {
        const LengthType offset = offsets[t];
        const TargetSpanRule rule = keeps.span(blendShapeChannelIds[t]);
        const std::uint32_t length = rule == TargetSpanRule::Leaves ? 0u : lengths[t];
        // Never above the span's own offset, so it fits the cell.
        offsets[t] = static_cast<std::uint32_t>(keptEnd);
        // A span staying whole where it stands is not walked.
        const std::uint32_t walked = rule == TargetSpanRule::ByEntry || offset != keptEnd ? length : 0u;
        std::uint32_t kept = length - walked;
        for (std::uint32_t k = 0; k < walked; ++k) {
            const LengthType from = offset + k;
            if (rule == TargetSpanRule::ByEntry && !keeps.entry(cells[from])) {
                continue;
            }
            const LengthType to = keptEnd + kept;
            if (to != from) {
                indices[to] = indices[from];
                cells[to] = cells[from];
            }
            ++kept;
        }
        lengths[t] = kept;
        keptEnd += kept;
    }
    return keptEnd;
}

// `visit(chunk, m)` over every target record of `chunks` an entry of which
// `keeps` lets go, until one answers other than Ok: the one walk the
// packing goes through and the edit-reach question is asked with. A record
// off the packed shape is not visited: only packed spans are known
// disjoint and ascending, which the in-place move needs.
template<class TKeeps, class TVisit>
Status forEachLosingTargetRecord(const dna3::Fragment& frozen,
                                 const pma::Vector<std::uint32_t>& chunks,
                                 const TKeeps& keeps,
                                 TVisit&& visit) {
    for (const auto chunk : chunks) {
        const auto records = frozen.blendShapeTargets(chunk).targets().length();
        for (LengthType m = 0; m < records; ++m) {
            if (!losesTargetEntry(frozen.blendShapeTargets(chunk).targets()[m], keeps)) {
                continue;
            }
            const Status visited = visit(chunk, m);
            if (visited != Status::Ok) {
                return visited;
            }
        }
    }
    return Status::Ok;
}

// Every such record packed to the entries it keeps, both pools shrunk to
// the kept total. Result.data = the entries erased; ResizeFailed when a
// pool shrink refuses, that record's kept entries then standing packed,
// uncounted, under a pool tail no target names (a refused deltas shrink
// regrows vertexIndices so the pools stay parallel).
template<class TKeeps>
Result compactBlendShapeTargetPools(dna3::Fragment& fragment, const pma::Vector<std::uint32_t>& chunks, const TKeeps& keeps) {
    const dna3::Fragment& frozen = fragment;
    n2io::SizeType erased = 0;
    const Status status = forEachLosingTargetRecord(frozen, chunks, keeps, [&](std::uint32_t chunk, LengthType m) -> Status {
        const auto pool = frozen.blendShapeTargets(chunk).targets()[m].vertexIndices().length();
        const auto kept = compactTargetRecord(fragment.blendShapeTargets(chunk).targets()[m], keeps);
        if (!fragment.blendShapeTargets(chunk).targets()[m].vertexIndices().resize(kept, n2io::Propagation::Off)) {
            return Status::ResizeFailed;
        }
        if (!fragment.blendShapeTargets(chunk).targets()[m].deltas().resize(kept, n2io::Propagation::Off)) {
            N2IO_UNUSED(fragment.blendShapeTargets(chunk).targets()[m].vertexIndices().resize(pool, n2io::Propagation::Off));
            return Status::ResizeFailed;
        }
        erased += pool - kept;
        return Status::Ok;
    });
    return Result{status, erased};
}

// Remove's keep rule: a removed channel's target leaves whole, a null
// channel's stays - so a record is packed whether or not the erasing walk
// then takes the channel's element, which takes no Pool cell.
struct KeepsUnremovedChannels {
    const Selection* channels;

    TargetSpanRule span(PersistentId channel) const {
        return impl::isNull(channel) || !channels->contains(channel) ? TargetSpanRule::Stays : TargetSpanRule::Leaves;
    }
    bool entry(const tdm::fvec3& /*delta*/) const {
        return true;
    }
};

// What the component-scoped Remove does with a covered row: erased through
// the column `acquire` hands out, its group along; a refusal is counted.
struct EraseCoveredRows {
    n2io::SizeType erased = 0;
    n2io::SizeType refused = 0;

    template<class TAcquire>
    bool operator()(PersistentId /*joint*/, LengthType slot, TAcquire acquire) {
        if (acquire().remove(slot, 1u, n2io::Propagation::On)) {
            ++erased;
        } else {
            ++refused;
        }
        return true;
    }
};

// What the same walk is asked of a fragment the pass may not write: the
// joint of its first covered row, the walk ended there.
struct FirstCoveredRow {
    PersistentId joint{};

    template<class TAcquire>
    bool operator()(PersistentId joint_, LengthType /*slot*/, TAcquire /*acquire*/) {
        joint = joint_;
        return false;
    }
};

// The rows of one (joint, attribute) store whose joint is selected and
// whose tag the components cover, back to front, each handed to
// `onRow(joint, slot, acquireJoints)`; a row past the tag column has no
// tag, so no component covers it. Handles are re-acquired per row: an erase
// stales every other handle on the group. False when `onRow` ended the
// walk.
template<class TConstJoints, class TConstTags, class TAcquireJoints, class TOnRow>
bool forEachCoveredRow(const Selection& selection,
                       AttributeComponents components,
                       TConstJoints constJoints,
                       TConstTags constTags,
                       TAcquireJoints acquireJoints,
                       TOnRow& onRow) {
    for (LengthType k = constJoints().length(); k > 0; --k) {
        const auto slot = k - 1;
        const PersistentId joint = constJoints()[slot];
        if (impl::isNull(joint) || !selection.contains(joint)) {
            continue;
        }
        const auto tags = constTags();
        if (slot >= tags.length() || !attributes::covers(components, tags[slot])) {
            continue;
        }
        if (!onRow(joint, slot, acquireJoints)) {
            return false;
        }
    }
    return true;
}

// The covered tags in the attribute lists of the constraint entries whose
// constrained joint is selected, back to front, each handed to `onRow` with
// the entry's list, and an entry its tags left listing nothing with the
// key: an entry listing nothing to begin with is handed nothing. False
// when `onRow` ended the walk.
template<class TConstView, class TAcquireView, class TOnRow>
bool forEachListedAttribute(const Selection& selection,
                            AttributeComponents components,
                            TConstView constView,
                            TAcquireView acquireView,
                            TOnRow& onRow) {
    for (LengthType i = constView().constrainedJointIds().length(); i > 0; --i) {
        const auto s = i - 1;
        const PersistentId joint = constView().constrainedJointIds()[s];
        if (impl::isNull(joint) || !selection.contains(joint)) {
            continue;
        }
        const LengthType listed = impl::rowOf(constView().attributes(), s).length();
        for (LengthType k = listed; k > 0; --k) {
            const auto position = k - 1;
            if (!attributes::covers(components, constView().attributes()[s][position])) {
                continue;
            }
            if (!onRow(joint, position, [&]() { return acquireView().attributes()[s]; })) {
                return false;
            }
        }
        if (listed == 0u || impl::rowOf(constView().attributes(), s).length() != 0u) {
            continue;
        }
        if (!onRow(joint, s, [&]() { return acquireView().ids(); })) {
            return false;
        }
    }
    return true;
}

// The selected joints' covered rows of every (joint, attribute) store of
// every resident chunk of `f`, each handed to `onRow`: the walk the
// component-scoped Remove erases through, and asks a fragment it may not
// write with. False when `onRow` ended the walk.
template<class TFragment, class TOnRow>
bool forEachComponentRow(TFragment& f,
                         const Selection& selection,
                         AttributeComponents components,
                         const pma::PolyAllocator<char>& alloc,
                         TOnRow& onRow) {
    const dna3::Fragment& frozen = f;
    const auto chunks = impl::chunkIds(frozen, alloc);
    for (std::size_t c = 0; c < chunks.size(); ++c) {
        const n2io::UnitId unitId = chunks[c];
        const auto groupLength = frozen.deltaBlocks(unitId).blocks().length();
        for (LengthType g = 0; g < groupLength; ++g) {
            if (!forEachCoveredRow(
                    selection,
                    components,
                    [&]() { return frozen.deltaBlocks(unitId).blocks()[g].jointIds(); },
                    [&]() { return frozen.deltaBlocks(unitId).blocks()[g].attributes(); },
                    [&]() { return f.deltaBlocks(unitId).blocks()[g].jointIds(); },
                    onRow)) {
                return false;
            }
        }
        const auto solverLength = frozen.rbfSolvers(unitId).jointIds().length();
        for (LengthType s = 0; s < solverLength; ++s) {
            if (!forEachCoveredRow(
                    selection,
                    components,
                    [&]() { return frozen.rbfSolvers(unitId).jointIds()[s]; },
                    [&]() { return impl::rowOf(frozen.rbfSolvers(unitId).attributes(), s); },
                    [&]() { return f.rbfSolvers(unitId).jointIds()[s]; },
                    onRow)) {
                return false;
            }
        }
        const auto scatterLength = frozen.mlTransformScatters(unitId).transformScatters().length();
        for (LengthType o = 0; o < scatterLength; ++o) {
            if (!forEachCoveredRow(
                    selection,
                    components,
                    [&]() { return frozen.mlTransformScatters(unitId).transformScatters()[o].outputJointIds(); },
                    [&]() { return frozen.mlTransformScatters(unitId).transformScatters()[o].outputAttributes(); },
                    [&]() { return f.mlTransformScatters(unitId).transformScatters()[o].outputJointIds(); },
                    onRow)) {
                return false;
            }
        }
        if (!forEachListedAttribute(
                selection,
                components,
                [&]() { return frozen.transformConstraints(unitId); },
                [&]() { return f.transformConstraints(unitId); },
                onRow) ||
            !forEachListedAttribute(
                selection,
                components,
                [&]() { return frozen.directionConstraints(unitId); },
                [&]() { return f.directionConstraints(unitId); },
                onRow)) {
            return false;
        }
    }
    return true;
}

constexpr n2io::FlagsType kUnknownDerived = n2io::flags::Unknown | n2io::flags::Derived;

// The Ready units of a fragment whose entry carries n2io::flags::Derived:
// `undeclared` where one of them is a unit nothing walked declares.
struct DerivedUnits : n2io::Enumerator {
    bool visit(n2io::Unit unit) override {
        const n2io::FlagsType flags = unit.flags();
        if (unit.status() == n2io::UnitStatus::Ready && (flags & n2io::flags::Derived) != 0u) {
            ++numUnits;
            undeclared = undeclared || (flags & kUnknownDerived) == kUnknownDerived;
        }
        return true;
    }

    n2io::SizeType numUnits = 0u;
    bool undeclared = false;
};

DerivedUnits derivedUnitsOf(dna3::Fragment& f) {
    DerivedUnits units;
    N2IO_UNUSED(f.enumerate(&units));
    return units;
}

bool holdsUndeclaredDerivedUnit(PassContext& ctx) {
    bool holds = false;
    forEachMutableFragment(ctx, [&holds](dna3::Fragment& f) { holds = holds || derivedUnitsOf(f).undeclared; });
    return holds;
}

// Behind every refusal of Remove that writes nothing and ahead of its first
// edit: every Derived unit of each Mutable fragment holding one nothing
// declares (dna3::impl::evictDerivedUnits), one DerivedUnitsEvicted record
// a fragment that lost any, counted by its Ready Derived units before and
// after.
void evictDerivedUnits(PassContext& ctx) {
    forEachMutableFragment(ctx, [&ctx](dna3::Fragment& f) {
        const DerivedUnits before = derivedUnitsOf(f);
        if (!before.undeclared) {
            return;
        }
        dna3::impl::evictDerivedUnits(&f);
        const n2io::SizeType evicted = before.numUnits - derivedUnitsOf(f).numUnits;
        if (evicted == 0u) {
            return;
        }
        const bool aggregate = ctx.dna != nullptr;
        report(ctx.sink,
               ChangeRecord{"Remove",
                            ChangeType::DerivedUnitsEvicted,
                            PersistentId{},
                            evicted,
                            Status::Ok,
                            aggregate ? f.assetId() : n2io::AssetId{},
                            aggregate ? f.fragmentId() : n2io::FragmentId{}});
    });
}

// The component-scoped consumer: the selected joints' covered rows out of
// every (joint, attribute) store of every resident chunk of every Mutable
// context fragment, nothing else touched; a covered row in any other
// fragment refuses through the gate.
Result removeComponentRows(PassContext& ctx, const Selection& selection, AttributeComponents components, OnEmpty onEmpty) {
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    const Status reach = editReachRefusal(ctx, [&](const dna3::Fragment& fragment) -> EditReach {
        FirstCoveredRow first;
        const bool none = forEachComponentRow(fragment, selection, components, alloc, first);
        return EditReach{none ? Status::Ok : Status::ImmutableBacking, PersistentId{}, first.joint};
    });
    if (reach != Status::Ok) {
        return Result{reach, 0};
    }
    // An eviction is a write: asked ahead of it, the run that would erase
    // nothing refuses with every Derived unit kept.
    if (holdsUndeclaredDerivedUnit(ctx)) {
        bool covered = false;
        forEachMutableFragment(ctx, [&](dna3::Fragment& f) {
            const dna3::Fragment& frozen = f;
            FirstCoveredRow first;
            covered = covered || !forEachComponentRow(frozen, selection, components, alloc, first);
        });
        if (!covered) {
            return onEmpty == OnEmpty::Refuse ? Result{Status::EmptySelection, 0} : Result{};
        }
        evictDerivedUnits(ctx);
    }
    EraseCoveredRows rows;
    forEachMutableFragment(ctx,
                           [&](dna3::Fragment& f) { N2IO_UNUSED(forEachComponentRow(f, selection, components, alloc, rows)); });
    const n2io::SizeType erased = rows.erased;
    const n2io::SizeType refused = rows.refused;
    if (erased == 0u && refused == 0u) {
        return onEmpty == OnEmpty::Refuse ? Result{Status::EmptySelection, 0} : Result{};
    }
    ctx.analyses.invalidate();
    const auto status = refused != 0u ? Status::ResizeFailed : Status::Ok;
    if (erased != 0u) {
        report(ctx.sink,
               ChangeRecord{"Remove",
                            ChangeType::RecordsErased,
                            PersistentId{},
                            erased,
                            status,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return Result{status, erased};
}

// Ownership closure over every schema-declared ownership column: a selected
// owner takes the records it lists (OwnedList: an expression its phases) and
// the keyed records whose OwnerRef cell names it (an ML graph its ops),
// transitively. Anchor-group entries' OwnerRef cells (keyless rows, a keyed
// entry's driver rows) carry no record identity and are swept by the
// owner-anchor walk instead. Remove closes the
// selection before detaching, so references to the owned records are nulled
// with their owner's and the sweep takes them along. An owned id the
// fragment does not define is a dangling list entry: never selected, never
// checked excluded, erased with the list. The object index's refusal;
// CommitFailed when a fragment's walk did not complete (its ownership is
// unknown); InvalidConfig when an owner in the selection lists or names a
// record the chain excluded, reported through the sink as
// OwnedRecordExcluded. Nothing has been edited at any refusal.
Status closeOverOwned(PassContext& ctx, Selection& selection) {
    const impl::ObjectIndex* index = nullptr;
    const Status indexed = AnalysisAccess::definedObjects(ctx.analyses, ctx, index);
    if (indexed != Status::Ok) {
        return indexed;
    }
    struct OwnedCollector : n2io::ReferenceVisitor {
        impl::EdgeMap* owned;
        pma::PolyAllocator<char> alloc;

        bool onReference(const PersistentId& from,
                         const PersistentId& to,
                         n2io::ReferenceTopology topology,
                         const n2io::ReferenceMetadata& metadata) override {
            if (topology != n2io::ReferenceTopology::Edge || impl::isNull(from)) {
                return true;
            }
            const bool lists = n2io::anyOf(metadata.flags, n2io::RefFlags::OwnedList);
            const bool names = impl::ownsRecord(metadata) && !impl::isNull(to);
            if (!lists && !names) {
                return true;
            }
            impl::link(*owned, lists ? from : to, lists ? to : from, alloc);
            return true;
        }
    };
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    auto owned = impl::makeHashed<impl::EdgeMap>(alloc);
    bool walked = true;
    forEachContextFragment(ctx, [&](const dna3::Fragment& f) {
        if (!walked) {
            return;
        }
        OwnedCollector collector;
        collector.owned = &owned;
        collector.alloc = alloc;
        walked = dna3::introspect(f, &collector).status == dna3::Status::Ok;
    });
    if (!walked) {
        return Status::CommitFailed;
    }
    const auto& members = SelectionAccess::members(selection);
    auto worklist = impl::makeVec<PersistentId>(alloc);
    worklist.assign(members.begin(), members.end());
    while (!worklist.empty()) {
        const auto owner = worklist.back();
        worklist.pop_back();
        const auto it = owned.find(owner);
        if (it == owned.end()) {
            continue;
        }
        for (std::size_t k = 0; k < it->second.size(); ++k) {
            const PersistentId& ownedRecord = it->second[k];
            if (impl::isNull(ownedRecord) || selection.contains(ownedRecord) || index->defined.count(ownedRecord) == 0u) {
                continue;
            }
            if (selection.excluded(ownedRecord)) {
                report(ctx.sink,
                       Issue{IssueCode::OwnedRecordExcluded,
                             Severity::Error,
                             owner.assetId(),
                             owner.fragmentId(),
                             0u,
                             nullptr,
                             0u,
                             nullptr,
                             owner,
                             ownedRecord,
                             0u,
                             0u,
                             0.0f});
                return Status::InvalidConfig;
            }
            selection.insert(ownedRecord);
            worklist.push_back(ownedRecord);
        }
    }
    return Status::Ok;
}

// visit(fragment, unit id) over every resident unit of every context
// fragment until one answers false, the walk's answer.
template<class TVisit>
bool forEachContextUnit(const PassContext& ctx, TVisit&& visit) {
    bool walking = true;
    forEachContextFragment(ctx, [&](const dna3::Fragment& frozen) {
        if (!walking) {
            return;
        }
        const auto chunks = impl::chunkIds(frozen, pma::PolyAllocator<char>{ctx.analyses.memoryResource()});
        for (std::size_t c = 0; c < chunks.size() && walking; ++c) {
            walking = visit(frozen, chunks[c]);
        }
    });
    return walking;
}

// `evaluable` false when Status::DependencyOperationRefused holds of the
// selection. `warnings` = the MLGatherAheadOfWriter finding of each gather
// the removal cuts from the writer it was behind, walked only where a
// caller hears the context's sink.
struct DependencyVerdict {
    bool evaluable;
    pma::Vector<Issue> warnings;
};

// The chains are read only where a weighted sum names a selected operation,
// or a gather does and a caller hears the context's sink.
DependencyVerdict dependentOperationsEvaluable(PassContext& ctx, const Selection& selection) {
    using Loss = impl::MLDependencyChains::Loss;
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    DependencyVerdict verdict{true, impl::makeVec<Issue>(alloc)};
    Loss worst = Loss::None;
    verdict.evaluable = forEachContextUnit(ctx, [&](const dna3::Fragment& frozen, std::uint32_t chunk) {
        const Loss loss = impl::MLDependencyChains::lossOf(frozen, chunk, selection);
        worst = std::max(worst, loss);
        return loss != Loss::Unevaluable;
    });
    const bool warned = AnalysisAccess::heard(ctx);
    if (!verdict.evaluable || worst == Loss::None || (worst == Loss::GatherNulled && !warned)) {
        return verdict;
    }
    impl::MLDependencyChains chains{selection, alloc};
    N2IO_UNUSED(forEachContextUnit(ctx, [&chains](const dna3::Fragment& frozen, std::uint32_t chunk) {
        chains.read(frozen, chunk);
        return true;
    }));
    verdict.evaluable = chains.check();
    if (!verdict.evaluable || !warned) {
        return verdict;
    }
    chains.visitCutGathers([&verdict](PersistentId gather, PersistentId scatter) {
        verdict.warnings.push_back(Issue{IssueCode::MLGatherAheadOfWriter,
                                         Severity::Warning,
                                         gather.assetId(),
                                         gather.fragmentId(),
                                         0u,
                                         nullptr,
                                         0u,
                                         nullptr,
                                         gather,
                                         scatter,
                                         0u,
                                         0u,
                                         0.0f});
    });
    return verdict;
}

// False when Status::GUIToRawRunRefused holds of the selection: its finding
// goes to the sink. A unit is read where an entry leaves it for the id a
// control cell holds, whatever that id's type; one that only a selected
// configuration's entries leave keeps its runs - they are among no other
// configuration's.
bool guiToRawRunsKept(PassContext& ctx, const Selection& selection) {
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    const auto selected = [&selection](PersistentId id) { return !impl::isNull(id) && selection.contains(id); };
    impl::GUIToRawRuns runs{impl::GUIToRawRuns::Earlier::Joined, alloc};
    return forEachContextUnit(ctx, [&](const dna3::Fragment& frozen, std::uint32_t chunk) {
        const auto entries = frozen.guiToRawMappings(chunk).mappings();
        const auto length = entries.length();
        LengthType first = 0;
        while (first < length && !selected(entries[first].guiControlId) && !selected(entries[first].rawControlId)) {
            ++first;
        }
        if (first == length) {
            return true;
        }
        runs.clear(length);
        for (LengthType e = 0; e < length; ++e) {
            const dna3::GUIToRawMapping entry = entries[e];
            if (selected(entry.guiId) || selected(entry.guiControlId) || selected(entry.rawControlId)) {
                runs.skip(entry);
            } else {
                runs.keep(e, entry);
            }
        }
        bool kept = true;
        runs.check([&](IssueCode code, LengthType e, LengthType other) {
            Issue issue = impl::guiToRawBandIssue(code, chunk, entries[e], e, other);
            issue.assetId = frozen.assetId();
            issue.fragmentId = frozen.fragmentId();
            report(ctx.sink, issue);
            kept = false;
            return false;
        });
        return kept;
    });
}

using impl::ParentMap;

// The parent of every joint (every selected joint, given a selection) of
// every context fragment; on false the caller refuses with ValidationFailed
// before any edit rather than writing a hierarchy from whichever chunk came
// last.
bool jointParents(PassContext& ctx, const Selection* selected, ParentMap& parents) {
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    bool once = true;
    forEachContextFragment(ctx, [&](const dna3::Fragment& frozen) {
        once = once && impl::collectJointParents(
                           frozen,
                           alloc,
                           [selected](PersistentId id) { return selected == nullptr || selected->contains(id); },
                           &parents);
    });
    return once;
}

// The nearest ancestor of `joint` outside the selection, walking the
// selected joints' own links; null when every ancestor up to a root is
// selected (or a link is broken).
PersistentId nearestUnselectedAncestor(PersistentId joint, const Selection& selection, const ParentMap& parents) {
    PersistentId ancestor = joint;
    for (std::size_t hops = 0; hops <= parents.size(); ++hops) {
        if (impl::isNull(ancestor) || !selection.contains(ancestor)) {
            return ancestor;
        }
        const auto it = parents.find(ancestor);
        if (it == parents.end() || it->second == ancestor) {
            return PersistentId{};  // a selected root, or a joint whose link is unknown
        }
        ancestor = it->second;
    }
    return PersistentId{};  // a cycle among selected joints
}

// Children of the selected joints re-link to the nearest unselected
// ancestor before the nulling step nulls the selected joints out; a
// child left without one becomes a root. `relinked` counts the links
// rewritten, each a reference edge the cached analyses no longer describe.
// `parents` are the selected joints' (jointParents), read ahead of every
// write.
void relinkChildrenOfSelected(PassContext& ctx, const Selection& selection, const ParentMap& parents, n2io::SizeType& relinked) {
    if (parents.empty()) {
        return;
    }
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    forEachMutableFragment(ctx, [&](dna3::Fragment& f) {
        const dna3::Fragment& frozen = f;
        const auto chunks = impl::chunkIds(frozen, alloc);
        for (std::size_t c = 0; c < chunks.size(); ++c) {
            const auto unitId = chunks[c];
            const auto length = frozen.joints(unitId).ids().length();
            for (LengthType i = 0; i < length; ++i) {
                const PersistentId id = frozen.joints(unitId).ids()[i];
                const auto links = frozen.joints(unitId).parentIds();
                if (impl::isNull(id) || selection.contains(id) || i >= links.length() || !selection.contains(links[i])) {
                    continue;
                }
                const PersistentId ancestor = nearestUnselectedAncestor(links[i], selection, parents);
                f.joints(unitId).parentIds()[i] = impl::isNull(ancestor) ? id : ancestor;
                ++relinked;
            }
        }
    });
}

// Gated before the closure reads and the relink writes: the nulling walk
// would refuse its incomplete scope only after the relink. A unit nothing
// declares that carries n2io::flags::Derived on a type no walked schema
// declares Required is known enough: evictDerivedUnits takes it from a
// Mutable fragment, and the edits write no other.
bool unitsKnown(PassContext& ctx) {
    struct KnownScan : n2io::Enumerator {
        explicit KnownScan(const dna3::Fragment& fragment_) :
            fragment{fragment_} {
        }

        bool visit(n2io::Unit unit) override {
            const n2io::FlagsType flags = unit.flags();
            if ((flags & n2io::flags::Unknown) == 0u) {
                return true;
            }
            if ((flags & kUnknownDerived) == kUnknownDerived) {
                dna3::UnitDeclarations declarations{unit.type(), unit.version(), fragment.fileVersion()};
                N2IO_UNUSED(dna3::introspect(fragment, &declarations));
                known = !declarations.required;
            } else {
                known = false;
            }
            return known;
        }

        const dna3::Fragment& fragment;
        bool known = true;
    };
    bool known = true;
    forEachContextFragment(ctx, [&known](const dna3::Fragment& frag) {
        if (!known) {
            return;
        }
        KnownScan scan{frag};
        frag.enumerate(&scan);
        known = scan.known;
    });
    return known;
}

// The detach verdict over the referrers of the selection: the columns whose
// entry goes with the object - OwnerRef on the owned side (a keyed record's
// or an anchor-group entry's), OwnedList on the owning side,
// ErasedWithTarget on a mapping row or list element - are left to the
// sweep, since nulling them would orphan records, punch holes in a sequence
// or leave a row without the object it exists for instead of detaching;
// every other referrer nulls. A nulled cell of a declared binding notes its
// entry, so the binding's other members there null once the walk's own
// tape has applied.
struct DetachUnlessSwept {
    struct NulledBoundEntry {
        n2io::UnitKey unit;
        const n2io::DeclaredBinding* binding;
        dna3::PathSubscripts at;
    };

    pma::Vector<NulledBoundEntry> boundEntries;

    explicit DetachUnlessSwept(pma::MemoryResource* memRes) :
        boundEntries{pma::PolyAllocator<NulledBoundEntry>{memRes}} {
    }

    n2io::ReferenceAction operator()(const PersistentId& /*owner*/,
                                     const PersistentId& /*ref*/,
                                     const n2io::ReferenceMetadata& metadata,
                                     n2io::UnitKey unit) {
        if (n2io::anyOf(metadata.flags,
                        n2io::RefFlags::OwnerRef | n2io::RefFlags::OwnedList | n2io::RefFlags::ErasedWithTarget)) {
            return n2io::ReferenceAction::Keep;
        }
        if (metadata.binding != nullptr) {
            boundEntries.push_back(NulledBoundEntry{unit, metadata.binding, dna3::subscriptsOf(metadata.path)});
        }
        return n2io::ReferenceAction::Null;
    }
};

// The noted entries' order: by unit, then binding, then subscripts, so a
// unit's entries are one span and a cell finds its entry by bisection.
bool nulledBefore(const DetachUnlessSwept::NulledBoundEntry& a, const DetachUnlessSwept::NulledBoundEntry& b) {
    if (!(a.unit == b.unit)) {
        return a.unit < b.unit;
    }
    if (a.binding != b.binding) {
        return std::less<const n2io::DeclaredBinding*>{}(a.binding, b.binding);
    }
    if (a.at.length != b.at.length) {
        return a.at.length < b.at.length;
    }
    for (LengthType i = 0; i < a.at.length; ++i) {
        if (a.at.at[i] != b.at.at[i]) {
            return a.at.at[i] < b.at.at[i];
        }
    }
    return false;
}

// Nulls, in the one unit it walks, every still-set member cell of a noted
// binding entry of that unit (`entries`, sorted by nulledBefore): a
// binding's members follow one spine, so a member cell at the nulled cell's
// subscripts is the same entry's.
struct BoundMemberNulling : n2io::ReferenceEditor {
    const DetachUnlessSwept::NulledBoundEntry* entries;
    std::size_t length;
    n2io::UnitKey unit;

    n2io::ReferenceAction onEdge(const PersistentId& /*owner*/,
                                 const PersistentId& /*ref*/,
                                 const n2io::ReferenceMetadata& metadata) override {
        if (metadata.binding == nullptr) {
            return n2io::ReferenceAction::Keep;
        }
        const DetachUnlessSwept::NulledBoundEntry probe{unit, metadata.binding, dna3::subscriptsOf(metadata.path)};
        return std::binary_search(entries, entries + length, probe, nulledBefore) ? n2io::ReferenceAction::Null
                                                                                  : n2io::ReferenceAction::Keep;
    }
};

// One scoped edit walk per unit holding a noted entry of `frag` (`entries`
// sorted by nulledBefore), the cells it nulls added to `nulled`; false when
// a walk refused.
bool nullBoundMembers(const pma::Vector<DetachUnlessSwept::NulledBoundEntry>& entries,
                      dna3::Fragment& frag,
                      n2io::SizeType& nulled) {
    std::size_t begin = 0;
    while (begin < entries.size()) {
        const DetachUnlessSwept::NulledBoundEntry& entry = entries[begin];
        std::size_t end = begin + 1u;
        while (end < entries.size() && entries[end].unit == entry.unit) {
            ++end;
        }
        BoundMemberNulling editor;
        editor.entries = entries.data() + begin;
        editor.length = end - begin;
        editor.unit = entry.unit;
        const n2io::ExactUnitFilter unit{entry.unit.type, entry.unit.version, entry.unit.id};
        const auto result = dna3::introspect(&frag, &editor, &unit);
        if (result.status != dna3::Status::Ok) {
            return false;
        }
        nulled += result.data;
        begin = end;
    }
    return true;
}

// Whether a removal's reach skips the unit `unit` of `fragment`: under
// `evicting`, every unit dna3::impl::evictDerivedUnits takes, asked once a
// unit of the walk.
struct EvictedUnits {
    const dna3::Fragment* fragment;
    bool evicting;
    n2io::UnitKey last;
    bool lastEvicted;
    bool asked;

    bool skips(n2io::UnitKey unit) {
        if (!evicting) {
            return false;
        }
        if (!asked || !(unit == last)) {
            last = unit;
            lastEvicted = dna3::impl::isEvictedAsDerived(*fragment, unit);
            asked = true;
        }
        return lastEvicted;
    }
};

// The detach walk's read twin, asked of a fragment the pass may not write:
// the first cell that walk is offered for a selected object - one it nulls,
// a child's parent link the re-link rewrites ahead of it, or one the sweep
// takes with its entry - in a unit `evicted` does not skip.
struct FirstOfferedReferrer {
    EvictedUnits* evicted;
    PersistentId owner;
    PersistentId target;
    bool found;

    bool operator()(const PersistentId& owner_,
                    const PersistentId& ref,
                    const n2io::ReferenceMetadata& metadata,
                    n2io::UnitKey unit) {
        if (!impl::offeredToEdit(metadata) || evicted->skips(unit)) {
            return true;
        }
        owner = owner_;
        target = ref;
        found = true;
        return false;
    }
};

// The whole-object Remove's answer for `fragment`: reached where it holds a
// cell FirstOfferedReferrer finds, else where it defines a member;
// `evicting`: over the units the eviction of its Derived units keeps, the
// units the edits behind it meet.
EditReach removalReach(const dna3::Fragment& fragment, const Selection& selection, bool evicting) {
    EvictedUnits evicted{&fragment, evicting, n2io::UnitKey{}, false, false};
    FirstOfferedReferrer first{&evicted, PersistentId{}, PersistentId{}, false};
    impl::ReferrerWalk<n2io::ReferenceVisitor, Selection, FirstOfferedReferrer> walk{&selection, &first};
    N2IO_UNUSED(dna3::introspect(fragment, &walk));
    if (first.found) {
        return EditReach{Status::ImmutableBacking, first.owner, first.target};
    }
    PersistentId defined{};
    N2IO_UNUSED(impl::forEachKeyTable(fragment,
                                      [&](const n2io::KeyTableMetadata& metadata,
                                          n2io::Buffer<const PersistentId> ids,
                                          n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                                          n2io::KeyColumns /*references*/) -> bool {
                                          if (evicted.skips(n2io::UnitKey{metadata.unit, metadata.version, metadata.unitId})) {
                                              return true;
                                          }
                                          const auto length = ids.length();
                                          for (LengthType i = 0; i < length && impl::isNull(defined); ++i) {
                                              if (!impl::isNull(ids[i]) && selection.contains(ids[i])) {
                                                  defined = ids[i];
                                              }
                                          }
                                          return impl::isNull(defined);
                                      }));
    return EditReach{impl::isNull(defined) ? Status::Ok : Status::ImmutableBacking, defined, defined};
}

// Null every stored reference to a selected object across the context's
// Mutable fragments, each one staged application over its base units and
// its attached extensions' (unitsKnown admitted every resident unit), then
// the other members of every binding entry a nulled cell belonged to; false
// when a walk refused - the fragments before it stay nulled and no later
// one is touched; the caller surfaces that rather than letting a
// Transactional run swap it in as success. Schema facts outrank the
// visitor (AllowUnresolved cells are never offered).
bool nullReferencesTo(PassContext& ctx, const Selection& selection, n2io::SizeType& nulled) {
    DetachUnlessSwept detach{ctx.analyses.memoryResource()};
    impl::ReferrerWalk<n2io::ReferenceEditor, Selection, DetachUnlessSwept> visitor{&selection, &detach};
    bool refused = false;
    forEachMutableFragment(ctx, [&visitor, &detach, &nulled, &refused](dna3::Fragment& frag) {
        if (refused) {
            return;
        }
        const auto result = dna3::introspect(&frag, &visitor);
        if (result.status == dna3::Status::Ok) {
            nulled += result.data;
            std::sort(detach.boundEntries.begin(), detach.boundEntries.end(), nulledBefore);
            refused = !nullBoundMembers(detach.boundEntries, frag, nulled);
        } else {
            refused = true;
        }
        detach.boundEntries.clear();
    });
    return !refused;
}

}  // namespace

Result Remove::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    const AttributeComponents components = ctx.selection.components();
    if ((components & ~attributes::kEveryComponent) != 0u) {
        return Result{Status::InvalidConfig, 0};
    }
    Selection selection{ctx.selection};
    ctx.selection.clear();
    if (selection.empty()) {
        return onEmpty == OnEmpty::Refuse ? Result{Status::EmptySelection, 0} : Result{};
    }
    if (!unitsKnown(ctx)) {
        return Result{Status::UnknownUnit, 0};
    }
    if (components != attributes::kWholeObject) {
        return removeComponentRows(ctx, selection, components, onEmpty);
    }
    const Status closure = closeOverOwned(ctx, selection);
    if (closure != Status::Ok) {
        return Result{closure, 0};
    }
    const DependencyVerdict dependencies = dependentOperationsEvaluable(ctx, selection);
    if (!dependencies.evaluable) {
        return Result{Status::DependencyOperationRefused, 0};
    }
    if (!guiToRawRunsKept(ctx, selection)) {
        return Result{Status::GUIToRawRunRefused, 0};
    }
    const Status reach =
        editReachRefusal(ctx, [&selection](const dna3::Fragment& fragment) { return removalReach(fragment, selection, false); });
    if (reach != Status::Ok) {
        return Result{reach, 0};
    }
    // False when a selected joint has no one parent to read.
    auto parents = impl::makeHashed<ParentMap>(pma::PolyAllocator<char>{ctx.analyses.memoryResource()});
    if (!jointParents(ctx, &selection, parents)) {
        return Result{Status::ValidationFailed, 0};
    }
    // An eviction is a write: asked ahead of it (removalReach, the edits'
    // read twin, over the units the eviction keeps), a run that would edit
    // nothing refuses or ends with every Derived unit kept.
    if (holdsUndeclaredDerivedUnit(ctx)) {
        bool reached = false;
        forEachMutableFragment(ctx, [&](dna3::Fragment& f) {
            reached = reached || removalReach(f, selection, derivedUnitsOf(f).undeclared).status != Status::Ok;
        });
        if (!reached) {
            return onEmpty == OnEmpty::Refuse ? Result{Status::EmptySelection, 0} : Result{};
        }
        evictDerivedUnits(ctx);
    }
    // No step after the closure reads the analyses, so they are invalidated
    // once, after the last edit, for the passes that follow.
    const auto ended = [&ctx, &dependencies](Result result) {
        if (result.status == Status::Ok || AnalysisAccess::keepsRefusedEdits(ctx)) {
            for (const Issue& warning : dependencies.warnings) {
                report(ctx.sink, warning);
            }
        }
        return result;
    };
    n2io::SizeType relinked = 0;
    relinkChildrenOfSelected(ctx, selection, parents, relinked);
    if (relinked != 0u) {
        report(ctx.sink,
               ChangeRecord{"Remove",
                            ChangeType::JointsRelinked,
                            PersistentId{},
                            relinked,
                            Status::Ok,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    n2io::SizeType nulled = 0;
    const bool detached = nullReferencesTo(ctx, selection, nulled);
    if (nulled != 0u) {
        report(ctx.sink,
               ChangeRecord{"Remove",
                            ChangeType::ReferencesNulled,
                            PersistentId{},
                            nulled,
                            detached ? Status::Ok : Status::CommitFailed,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    if (!detached) {
        if (relinked != 0u || nulled != 0u) {
            ctx.analyses.invalidate();
        }
        return ended(Result{Status::CommitFailed, 0});
    }
    // The mutating table walk sweeps every entry the schema erases with a
    // selected object - an owner anchor's row (a keyless unit's, a record's,
    // a keyed entry's driver rows and columns, each erased with its group),
    // an ErasedWithTarget or OwnedList cell's row or list element, a keyless
    // record whose scalar OwnerRef or ErasedWithTarget cell names it - and
    // every keyed table, with no list here. The entries go FIRST, over every
    // Mutable fragment: their edits can refuse, and refusing before any
    // primary object is destroyed keeps the failure path clean (an in-place
    // run keeps every primary of every fragment); any refusal fails the
    // pass so the transactional pipeline can discard the scratch state.
    struct RemoveSelectedSink : n2io::TableEditor {
        const Selection* selection;
        bool entries;
        SelectedRowRemoval rows;
        SelectedRecordRemoval records;

        bool onKeyTableEdit(const n2io::KeyTableMetadata& /*metadata*/,
                            n2io::Buffer<PersistentId> ids,
                            n2io::Buffer<n2io::Buffer<char>> /*names*/) override {
            if (!entries) {
                rows.run(ids, *selection);
            }
            return true;
        }

        bool onOwnerAnchor(const n2io::OwnerAnchorMetadata& /*metadata*/, n2io::Buffer<PersistentId> owners) override {
            if (entries) {
                rows.run(owners, *selection);
            }
            return true;
        }

        bool onErasedWithTarget(const n2io::OwnerAnchorMetadata& /*metadata*/, n2io::Buffer<PersistentId> cells) override {
            if (entries) {
                rows.run(cells, *selection);
            }
            return true;
        }

        bool onErasedWithTargetRecords(const n2io::OwnerAnchorMetadata& /*metadata*/, n2io::RecordCells* cells) override {
            if (entries) {
                records.run(*cells, *selection);
            }
            return true;
        }
    };
    n2io::SizeType erased = 0;
    n2io::SizeType removed = 0;
    n2io::SizeType refused = 0;
    PersistentId lastRemoved{};
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    forEachMutableFragment(ctx, [&](dna3::Fragment& f) {
        if (refused != 0u) {
            return;
        }
        if (!compactBlockColumns(f, selection, alloc, erased)) {
            ++refused;
            return;
        }
        const auto chunks = impl::chunkIds(f, alloc);
        if (compactBlendShapeTargetPools(f, chunks, KeepsUnremovedChannels{&selection}).status != Status::Ok) {
            ++refused;
            return;
        }
        RemoveSelectedSink auxiliaries;
        auxiliaries.selection = &selection;
        auxiliaries.entries = true;
        const auto auxiliaryWalk = dna3::introspect(&f, &auxiliaries);
        refused += auxiliaries.rows.refused + auxiliaries.records.refused + (auxiliaryWalk ? 0u : 1u);
        erased += auxiliaries.rows.removed + auxiliaries.records.removed;
    });
    if (refused == 0u) {
        forEachMutableFragment(ctx, [&](dna3::Fragment& f) {
            RemoveSelectedSink objects;
            objects.selection = &selection;
            objects.entries = false;
            const auto objectWalk = dna3::introspect(&f, &objects);
            refused += objects.rows.refused + (objectWalk ? 0u : 1u);
            removed += objects.rows.removed;
            if (!impl::isNull(objects.rows.lastRemoved)) {
                lastRemoved = objects.rows.lastRemoved;
            }
        });
    }
    if (relinked != 0u || nulled != 0u || erased != 0u || removed != 0u || refused != 0u) {
        ctx.analyses.invalidate();
    } else if (onEmpty == OnEmpty::Refuse) {
        // Nothing the selection names was there to act on: no entry, no
        // attributed record, no reference. Byte-neutral under either policy,
        // since nothing was written.
        return Result{Status::EmptySelection, 0};
    }
    const auto status = refused != 0 ? Status::ResizeFailed : Status::Ok;
    if (erased != 0) {
        report(ctx.sink,
               ChangeRecord{"Remove",
                            ChangeType::RecordsErased,
                            PersistentId{},
                            erased,
                            status,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    if (removed != 0) {
        report(ctx.sink,
               ChangeRecord{"Remove",
                            ChangeType::ObjectsRemoved,
                            lastRemoved,
                            removed,
                            status,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return ended(Result{status, removed});
}

namespace {

// The selected joints of one fragment whose link is not `parent`, over its
// resident chunks, each handed to `onJoint(unitId, slot, id)`: the walk
// Reparent re-links through, and asks a fragment it may not write with.
// False when `onJoint` ended the walk.
template<class TOnJoint>
bool forEachJointOffParent(const dna3::Fragment& frozen,
                           const Selection& selection,
                           PersistentId parent,
                           const pma::PolyAllocator<char>& alloc,
                           TOnJoint&& onJoint) {
    const auto chunks = impl::chunkIds(frozen, alloc);
    for (std::size_t c = 0; c < chunks.size(); ++c) {
        const auto unitId = chunks[c];
        const auto length = frozen.joints(unitId).ids().length();
        for (LengthType i = 0; i < length; ++i) {
            const PersistentId id = frozen.joints(unitId).ids()[i];
            if (impl::isNull(id) || !selection.contains(id) || i >= frozen.joints(unitId).parentIds().length() ||
                frozen.joints(unitId).parentIds()[i] == parent) {
                continue;
            }
            if (!onJoint(unitId, i, id)) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace

Reparent::Reparent(n2io::PersistentId parent_, OnEmpty onEmpty_) :
    parent{parent_},
    onEmpty{onEmpty_} {
}

const char* Reparent::name() const {
    return "Reparent";
}

Result Reparent::verify() const {
    return impl::isNull(parent) ? Result{Status::NullArgument, 0} : Result{};
}

Result Reparent::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    if (ctx.selection.components() != attributes::kWholeObject) {
        return Result{Status::InvalidConfig, 0};
    }
    if (ctx.selection.empty()) {
        return onEmpty == OnEmpty::Refuse ? Result{Status::EmptySelection, 0} : Result{};
    }
    if (parent.objectType() != dna3::objects::Joint) {
        return Result{Status::InvalidTarget, 0};
    }
    const Selection selection{ctx.selection};
    ctx.selection.clear();
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    const Status unloaded = unloadedRefusal(ctx);
    if (unloaded != Status::Ok) {
        return Result{unloaded, 0};
    }
    // Every joint's parent: the target must be defined, and an unselected
    // target must not descend from a selected joint (the re-link would
    // close a cycle).
    auto links = impl::makeHashed<ParentMap>(alloc);
    if (!jointParents(ctx, nullptr, links)) {
        return Result{Status::ValidationFailed, 0};
    }
    bool anyJoint = false;
    for (auto it = links.begin(); it != links.end() && !anyJoint; ++it) {
        anyJoint = selection.contains(it->first);
    }
    if (!anyJoint) {
        return onEmpty == OnEmpty::Refuse ? Result{Status::EmptySelection, 0} : Result{};
    }
    if (links.find(parent) == links.end()) {
        return Result{Status::InvalidTarget, 0};
    }
    if (!selection.contains(parent)) {
        PersistentId ancestor = parent;
        for (std::size_t hops = 0; hops <= links.size(); ++hops) {
            const auto it = links.find(ancestor);
            if (it == links.end() || impl::isNull(it->second) || it->second == ancestor) {
                break;
            }
            ancestor = it->second;
            if (selection.contains(ancestor)) {
                return Result{Status::InvalidTarget, 0};
            }
        }
    }
    const Status reach = editReachRefusal(ctx, [&](const dna3::Fragment& fragment) -> EditReach {
        PersistentId off{};
        N2IO_UNUSED(
            forEachJointOffParent(fragment, selection, parent, alloc, [&off](std::uint32_t, LengthType, PersistentId id) -> bool {
                off = id;
                return false;
            }));
        return EditReach{impl::isNull(off) ? Status::Ok : Status::ImmutableBacking, off, off};
    });
    if (reach != Status::Ok) {
        return Result{reach, 0};
    }
    n2io::SizeType relinked = 0;
    forEachMutableFragment(ctx, [&](dna3::Fragment& f) {
        N2IO_UNUSED(
            forEachJointOffParent(f, selection, parent, alloc, [&](std::uint32_t unitId, LengthType i, PersistentId) -> bool {
                f.joints(unitId).parentIds()[i] = parent;
                ++relinked;
                return true;
            }));
    });
    if (relinked != 0u) {
        ctx.analyses.invalidate();
        report(ctx.sink,
               ChangeRecord{"Reparent",
                            ChangeType::JointsRelinked,
                            parent,
                            relinked,
                            Status::Ok,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return Result{Status::Ok, relinked};
}

ValidateGate::ValidateGate(const ValidationConfig* config_) :
    config{config_ == nullptr ? ValidationConfig{} : *config_} {
}

const char* ValidateGate::name() const {
    return "ValidateGate";
}

Result ValidateGate::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    if (ctx.selection.components() != attributes::kWholeObject) {
        return Result{Status::InvalidConfig, 0};
    }
    dna3::MemoryResource* memRes = ctx.analyses.memoryResource();
    const auto check = [&](const ValidationScope* scope) {
        return ctx.dna != nullptr ? validate(*ctx.dna, &config, scope, ctx.sink, memRes)
                                  : validate(ctx.fragment, &config, scope, ctx.sink, memRes);
    };
    if (ctx.selection.empty()) {
        return check(nullptr);
    }
    const SelectionScope members{ctx.selection, memRes};
    return check(&members);
}

SetComponents::SetComponents(AttributeComponents mask_) :
    mask{mask_} {
}

const char* SetComponents::name() const {
    return "SetComponents";
}

Result SetComponents::verify() const {
    return (mask & ~attributes::kEveryComponent) != 0u ? Result{Status::InvalidConfig, 0} : Result{};
}

Result SetComponents::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    ctx.selection.setComponents(mask);
    return Result{};
}

Compact::Compact() = default;

const char* Compact::name() const {
    return "Compact";
}

Result Compact::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    Result result{};
    forEachMutableFragment(ctx, [&](dna3::Fragment& frag) {
        if (result.status != Status::Ok) {
            return;
        }
        const auto compacted = frag.compact();
        const Result one = compacted ? Result{Status::Ok, compacted.data} : Result{Status::ImmutableBacking, 0};
        if (one.status != Status::Ok) {
            result = one;
            return;
        }
        result.data += one.data;
    });
    if (result.status != Status::Ok) {
        return result;
    }
    if (result.data != 0) {
        ctx.analyses.invalidate();
        report(ctx.sink,
               ChangeRecord{"Compact",
                            ChangeType::Compacted,
                            PersistentId{},
                            result.data,
                            Status::Ok,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return result;
}

namespace {

// The threshold of a row's attribute family; false for a tag of no family.
// QuaternionW's is the largest float: a w cell is live only when non-finite.
bool thresholdOf(const DeltaPruningThresholds& thresholds, dna3::JointAttribute attribute, float& threshold) {
    if (attribute < dna3::JointAttribute::TranslationX || attribute > dna3::JointAttribute::ScaleZ) {
        return false;
    }
    const auto family = impl::familyOf(attribute);
    threshold = attribute == dna3::JointAttribute::QuaternionW ? std::numeric_limits<float>::max()
                : family == impl::kTranslationFamily           ? thresholds.translation
                : family == impl::kScaleFamily                 ? thresholds.scale
                                                               : thresholds.rotation;
    return true;
}

// A non-finite cell is live: pruning never masks corruption (validation
// reports it).
inline bool liveCell(float value, float threshold) {
    return !(std::fabs(value) <= threshold);
}

// Every resident block's rows carry known tags.
bool deltaRecordsCheckable(const dna3::Fragment& fragment, const pma::Vector<std::uint32_t>& units) {
    for (const auto unit : units) {
        const auto blocks = fragment.deltaBlocks(unit).blocks();
        const auto numBlocks = blocks.length();
        for (LengthType g = 0; g < numBlocks; ++g) {
            const auto attributes = blocks[g].attributes();
            const auto numRows = attributes.length();
            for (LengthType r = 0; r < numRows; ++r) {
                const auto tag = attributes[r];
                if (tag < dna3::JointAttribute::TranslationX || tag > dna3::JointAttribute::ScaleZ) {
                    return false;
                }
            }
        }
    }
    return true;
}

// PruneDeltas' keep rule for target records: an entry stays while its
// delta is live, every target keeping what of it is.
struct KeepsLiveTargetDeltas {
    // Squared in double, where no float squares to infinity or to zero;
    // under a negative threshold a bound no squared length is within, so
    // every delta is live as every cell is under liveCell.
    double squaredThreshold;

    explicit KeepsLiveTargetDeltas(float threshold) :
        squaredThreshold{threshold < 0.0f ? -1.0 : static_cast<double>(threshold) * static_cast<double>(threshold)} {
    }

    TargetSpanRule span(PersistentId /*channel*/) const {
        return TargetSpanRule::ByEntry;
    }
    bool entry(const tdm::fvec3& delta) const {
        const double x = delta.values[0];
        const double y = delta.values[1];
        const double z = delta.values[2];
        return !(x * x + y * y + z * z <= squaredThreshold);
    }
};

// The check of one fragment's records, run over EVERY fragment of the
// run before the first rewrite so a refusal leaves the set untouched.
Status checkDeltaRecords(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    const auto units = impl::chunkIds(fragment, alloc);
    if (!impl::deltaBlockShapesValid(fragment, alloc) || !deltaRecordsCheckable(fragment, units)) {
        return Status::InvalidDeltaRow;
    }
    return Status::Ok;
}

// Undo the first `shrunk` shrinks of a block (jointIds, attributes,
// controlIds in that order): each grown back and refilled from its copy.
// False when a grow refuses - the block then stays mid-rewrite, the
// partially converted target ResizeFailed's contract tells the caller to
// discard.
bool restoreShrunk(dna3::Fragment& fragment,
                   std::uint32_t unit,
                   LengthType g,
                   std::size_t shrunk,
                   const pma::Vector<PersistentId>& joints,
                   const pma::Vector<dna3::JointAttribute>& attributes,
                   const pma::Vector<PersistentId>& controls) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto rows = static_cast<LengthType>(joints.size());
    const auto width = static_cast<LengthType>(controls.size());
    if (shrunk >= 1u) {
        if (!fragment.deltaBlocks(unit).blocks()[g].jointIds().resize(rows, n2io::Propagation::Off)) {
            return false;
        }
        auto column = fragment.deltaBlocks(unit).blocks()[g].jointIds();
        for (LengthType i = 0; i < rows; ++i) {
            column[i] = joints[static_cast<std::size_t>(i)];
        }
    }
    if (shrunk >= 2u) {
        if (!fragment.deltaBlocks(unit).blocks()[g].attributes().resize(rows, n2io::Propagation::Off)) {
            return false;
        }
        auto column = fragment.deltaBlocks(unit).blocks()[g].attributes();
        for (LengthType i = 0; i < rows; ++i) {
            column[i] = attributes[static_cast<std::size_t>(i)];
        }
    }
    if (shrunk >= 3u) {
        if (!fragment.deltaBlocks(unit).blocks()[g].controlIds().resize(width, n2io::Propagation::Off)) {
            return false;
        }
        auto column = fragment.deltaBlocks(unit).blocks()[g].controlIds();
        for (LengthType i = 0; i < width; ++i) {
            column[i] = controls[static_cast<std::size_t>(i)];
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

// The rows and columns of one block the thresholds keep, in order;
// `liveRow`, `liveColumn` and `liveJoints` (the joints a live QuaternionX..Z
// row names, in idLess order) are the scratch of that check.
struct KeptCells {
    pma::Vector<LengthType> rows;
    pma::Vector<LengthType> columns;
    pma::Vector<std::uint8_t> liveRow;
    pma::Vector<std::uint8_t> liveColumn;
    pma::Vector<PersistentId> liveJoints;

    explicit KeptCells(const pma::PolyAllocator<char>& alloc) :
        rows{impl::makeVec<LengthType>(alloc)},
        columns{impl::makeVec<LengthType>(alloc)},
        liveRow{impl::makeVec<std::uint8_t>(alloc)},
        liveColumn{impl::makeVec<std::uint8_t>(alloc)},
        liveJoints{impl::makeVec<PersistentId>(alloc)} {
    }
};

// One block's row arrays and matrix, each fetched once.
struct BlockCells {
    n2io::Buffer<const PersistentId> jointIds;
    n2io::Buffer<const dna3::JointAttribute> attributes;
    n2io::Buffer<const float> deltas;
    LengthType width;

    explicit BlockCells(const n2io::Proxy<const dna3::DeltaBlock>& block) :
        jointIds{block.jointIds()},
        attributes{block.attributes()},
        deltas{block.deltas()},
        width{block.controlIds().length()} {
    }
};

// The cells of one block judged into `kept`: each row's liveness, the kept
// columns and the live quaternion joints.
void judgeCells(const BlockCells& block, const DeltaPruningThresholds& thresholds, KeptCells& kept) {
    const auto numRows = block.attributes.length();
    const auto width = block.width;
    N2IO_IGNORE_USELESS_CAST_PUSH
    kept.liveRow.assign(static_cast<std::size_t>(numRows), 0u);
    kept.liveColumn.assign(static_cast<std::size_t>(width), 0u);
    kept.liveJoints.clear();
    kept.columns.clear();
    for (LengthType r = 0; r < numRows; ++r) {
        const auto attribute = block.attributes[r];
        float threshold = 0.0f;
        N2IO_UNUSED(thresholdOf(thresholds, attribute, threshold));
        for (LengthType c = 0; c < width; ++c) {
            if (liveCell(block.deltas[r * width + c], threshold)) {
                kept.liveRow[static_cast<std::size_t>(r)] = 1u;
                kept.liveColumn[static_cast<std::size_t>(c)] = 1u;
            }
        }
        if (kept.liveRow[static_cast<std::size_t>(r)] != 0u && impl::familyOf(attribute) == impl::kQuaternionFamily) {
            kept.liveJoints.push_back(block.jointIds[r]);
        }
    }
    for (LengthType c = 0; c < width; ++c) {
        if (kept.liveColumn[static_cast<std::size_t>(c)] != 0u) {
            kept.columns.push_back(c);
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    std::sort(kept.liveJoints.begin(), kept.liveJoints.end(), impl::idLess);
}

// Whether row `r` of a judged block stays. The zero test of an x, y or z
// row reads the kept columns alone: a row kept is then live or non-zero in
// a column a second run keeps, so the prune is idempotent.
bool keepsRow(const BlockCells& block, const KeptCells& kept, LengthType r) {
    const auto attribute = block.attributes[r];
    N2IO_IGNORE_USELESS_CAST_PUSH
    const bool live = kept.liveRow[static_cast<std::size_t>(r)] != 0u;
    N2IO_IGNORE_USELESS_CAST_POP
    if (impl::familyOf(attribute) != impl::kQuaternionFamily) {
        return live;
    }
    if (!std::binary_search(kept.liveJoints.begin(), kept.liveJoints.end(), block.jointIds[r], impl::idLess)) {
        return false;
    }
    if (live || attribute == dna3::JointAttribute::QuaternionW) {
        return true;
    }
    return std::any_of(kept.columns.begin(), kept.columns.end(), [&](LengthType c) {
        return block.deltas[r * block.width + c] != 0.0f;
    });
}

// One block of a checked fragment checked into `kept`; false when the
// thresholds erase a row or a column of it.
bool keepsEveryCell(const n2io::Proxy<const dna3::DeltaBlock>& block, const DeltaPruningThresholds& thresholds, KeptCells& kept) {
    const BlockCells cells{block};
    const auto numRows = cells.attributes.length();
    judgeCells(cells, thresholds, kept);
    kept.rows.clear();
    for (LengthType r = 0; r < numRows; ++r) {
        if (keepsRow(cells, kept, r)) {
            kept.rows.push_back(r);
        }
    }
    return kept.rows.size() == numRows && kept.columns.size() == cells.width;
}

// The blocks of one checked fragment losing a row or a column, over
// every loaded unit in order, each handed to `onBlock(unit, block index,
// kept)`: the walk the prune rewrites through, and asks a fragment it may
// not write with. A verdict of `onBlock` that is not Ok ends the walk and
// is returned.
template<class TOnBlock>
Status forEachPrunedBlock(const dna3::Fragment& frozen,
                          const DeltaPruningThresholds& thresholds,
                          const pma::PolyAllocator<char>& alloc,
                          TOnBlock&& onBlock) {
    const auto units = impl::chunkIds(frozen, alloc);
    KeptCells kept{alloc};
    for (const auto unit : units) {
        const auto numBlocks = frozen.deltaBlocks(unit).blocks().length();
        for (LengthType g = 0; g < numBlocks; ++g) {
            if (keepsEveryCell(frozen.deltaBlocks(unit).blocks()[g], thresholds, kept)) {
                continue;
            }
            const Status verdict = onBlock(unit, g, kept);
            if (verdict != Status::Ok) {
                return verdict;
            }
        }
    }
    return Status::Ok;
}

// One checked fragment's prune, block by block over every loaded unit: a
// block losing a row or a column is rewritten ONCE - its kept rows and
// columns gathered into scratch, its four columns resized without
// propagation (the block transits an inconsistent shape and ends
// consistent) and written back. A per-row erase would memmove the image
// tail per row and make the pass quadratic in the rig. ResizeFailed on a
// refused shrink, the block restored and the counts holding what was
// rewritten before it.
Status pruneDeltasIn(dna3::Fragment& fragment,
                     const DeltaPruningThresholds& thresholds,
                     const pma::PolyAllocator<char>& alloc,
                     n2io::SizeType& rowsErased,
                     n2io::SizeType& columnsErased) {
    const dna3::Fragment& frozen = fragment;
    auto jointScratch = impl::makeVec<PersistentId>(alloc);
    auto attributeScratch = impl::makeVec<dna3::JointAttribute>(alloc);
    auto controlScratch = impl::makeVec<PersistentId>(alloc);
    auto deltaScratch = impl::makeVec<float>(alloc);
    auto originalJoints = impl::makeVec<PersistentId>(alloc);
    auto originalAttributes = impl::makeVec<dna3::JointAttribute>(alloc);
    auto originalControls = impl::makeVec<PersistentId>(alloc);
    N2IO_IGNORE_USELESS_CAST_PUSH
    const Status pruned =
        forEachPrunedBlock(frozen, thresholds, alloc, [&](std::uint32_t unit, LengthType g, const KeptCells& kept) -> Status {
            const auto block = frozen.deltaBlocks(unit).blocks()[g];
            const auto jointIds = block.jointIds();
            const auto attributes = block.attributes();
            const auto controls = block.controlIds();
            const auto deltas = block.deltas();
            const auto numRows = attributes.length();
            const auto width = controls.length();
            const auto& keptRows = kept.rows;
            const auto& keptColumns = kept.columns;
            jointScratch.clear();
            attributeScratch.clear();
            controlScratch.clear();
            deltaScratch.clear();
            for (const auto r : keptRows) {
                jointScratch.push_back(jointIds[r]);
                attributeScratch.push_back(attributes[r]);
                for (const auto c : keptColumns) {
                    deltaScratch.push_back(deltas[r * width + c]);
                }
            }
            for (const auto c : keptColumns) {
                controlScratch.push_back(controls[c]);
            }
            const auto rows = static_cast<LengthType>(keptRows.size());
            const auto columns = static_cast<LengthType>(keptColumns.size());
            originalJoints.assign(jointIds.begin(), jointIds.end());
            originalAttributes.assign(attributes.begin(), attributes.end());
            originalControls.assign(controls.begin(), controls.end());
            // The shrinks, re-acquired per step (each relocates the image),
            // and the first refusal undone so the block never stays
            // mid-rewrite under InPlace; the matrix shrinks last, so what
            // an undo restores is the three anchor-side columns.
            std::size_t shrunk = 0;
            if (fragment.deltaBlocks(unit).blocks()[g].jointIds().resize(rows, n2io::Propagation::Off)) {
                ++shrunk;
            }
            if (shrunk == 1u && fragment.deltaBlocks(unit).blocks()[g].attributes().resize(rows, n2io::Propagation::Off)) {
                ++shrunk;
            }
            if (shrunk == 2u && fragment.deltaBlocks(unit).blocks()[g].controlIds().resize(columns, n2io::Propagation::Off)) {
                ++shrunk;
            }
            if (shrunk == 3u && fragment.deltaBlocks(unit).blocks()[g].deltas().resize(rows * columns, n2io::Propagation::Off)) {
                ++shrunk;
            }
            if (shrunk != 4u) {
                N2IO_UNUSED(restoreShrunk(fragment, unit, g, shrunk, originalJoints, originalAttributes, originalControls));
                return Status::ResizeFailed;
            }
            rowsErased += numRows - rows;
            columnsErased += width - columns;
            auto record = fragment.deltaBlocks(unit).blocks()[g];
            auto newJoints = record.jointIds();
            auto newAttributes = record.attributes();
            auto newControls = record.controlIds();
            auto newDeltas = record.deltas();
            for (LengthType k = 0; k < rows; ++k) {
                newJoints[k] = jointScratch[static_cast<std::size_t>(k)];
                newAttributes[k] = attributeScratch[static_cast<std::size_t>(k)];
            }
            for (LengthType k = 0; k < columns; ++k) {
                newControls[k] = controlScratch[static_cast<std::size_t>(k)];
            }
            for (LengthType k = 0; k < rows * columns; ++k) {
                newDeltas[k] = deltaScratch[static_cast<std::size_t>(k)];
            }
            return Status::Ok;
        });
    N2IO_IGNORE_USELESS_CAST_POP
    return pruned;
}

// PruneDeltas' refusals ahead of its first rewrite, in order: a fragment
// holding a unit not loaded, a record of any fragment it cannot check, an
// edit reaching a fragment it may not write.
Status pruneRefusal(const PassContext& ctx, const DeltaPruningThresholds& thresholds, const pma::PolyAllocator<char>& alloc) {
    Status status = unloadedRefusal(ctx);
    forEachContextFragment(ctx, [&](const dna3::Fragment& frag) {
        if (status == Status::Ok) {
            status = checkDeltaRecords(frag, alloc);
        }
    });
    if (status != Status::Ok) {
        return status;
    }
    return editReachRefusal(ctx, [&](const dna3::Fragment& fragment) -> EditReach {
        const auto refuseBlock = [](std::uint32_t, LengthType, const KeptCells&) { return Status::ImmutableBacking; };
        Status reach = forEachPrunedBlock(fragment, thresholds, alloc, refuseBlock);
        if (reach == Status::Ok) {
            const auto refuseRecord = [](std::uint32_t, LengthType) { return Status::ImmutableBacking; };
            const KeepsLiveTargetDeltas live{thresholds.position};
            reach = forEachLosingTargetRecord(fragment, impl::chunkIds(fragment, alloc), live, refuseRecord);
        }
        return EditReach{reach, PersistentId{}, PersistentId{}};
    });
}

}  // namespace

PruneDeltas::PruneDeltas(const DeltaPruningThresholds* thresholds_) :
    thresholds{thresholds_ == nullptr ? DeltaPruningThresholds{} : *thresholds_} {
}

const char* PruneDeltas::name() const {
    return "PruneDeltas";
}

Result PruneDeltas::verify() const {
    const float values[] = {thresholds.translation, thresholds.rotation, thresholds.scale, thresholds.position};
    for (const float value : values) {
        // A NaN fails the comparison too.
        if (!(value >= 0.0f) || !std::isfinite(value)) {
            return Result{Status::InvalidConfig, 0};
        }
    }
    return Result{};
}

Result PruneDeltas::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    Status status = pruneRefusal(ctx, thresholds, alloc);
    if (status != Status::Ok) {
        return Result{status, 0u};
    }
    n2io::SizeType rows = 0;
    n2io::SizeType columns = 0;
    n2io::SizeType targetDeltas = 0;
    const KeepsLiveTargetDeltas live{thresholds.position};
    forEachMutableFragment(ctx, [&](dna3::Fragment& frag) {
        if (status == Status::Ok) {
            status = pruneDeltasIn(frag, thresholds, alloc, rows, columns);
        }
        if (status == Status::Ok) {
            const Result pruned = compactBlendShapeTargetPools(frag, impl::chunkIds(frag, alloc), live);
            targetDeltas += pruned.data;
            status = pruned.status;
        }
    });
    const n2io::SizeType erased = rows + columns + targetDeltas;
    // A refused pool shrink leaves its record repacked.
    if (erased != 0u || status != Status::Ok) {
        ctx.analyses.invalidate();
    }
    // None for a step that erased nothing.
    const auto reportErased = [&ctx, status](ChangeType type, n2io::SizeType count) {
        if (count != 0u) {
            report(ctx.sink,
                   ChangeRecord{"PruneDeltas", type, PersistentId{}, count, status, n2io::AssetId{}, n2io::FragmentId{}});
        }
    };
    reportErased(ChangeType::DeltaRowsErased, rows);
    reportErased(ChangeType::DeltaColumnsErased, columns);
    reportErased(ChangeType::TargetDeltasErased, targetDeltas);
    return Result{status, status == Status::Ok ? erased : 0u};
}

ConvertCoordinateSystem::ConvertCoordinateSystem(tdm::coord_sys target_,
                                                 tdm::rot_seq targetSequence_,
                                                 tdm::rot_sign targetSigns_,
                                                 dna3::FaceWinding targetWinding_) :
    target{target_},
    targetSequence{targetSequence_},
    targetSigns{targetSigns_},
    targetWinding{targetWinding_} {
}

const char* ConvertCoordinateSystem::name() const {
    return "ConvertCoordinateSystem";
}

Result ConvertCoordinateSystem::verify() const {
    if (!target.valid<float>() || !impl::rotationConventionKnown(targetSequence, targetSigns) ||
        !impl::faceWindingKnown(targetWinding)) {
        return Result{Status::InvalidConfig, 0};
    }
    return Result{};
}

Result ConvertCoordinateSystem::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    const pma::PolyAllocator<char> alloc{ctx.analyses.memoryResource()};
    const Status reach = editReachRefusal(ctx, [&](const dna3::Fragment& fragment) -> EditReach {
        const auto checked = impl::preflightCoordinateSystem(fragment, target, targetSequence, targetSigns, targetWinding, alloc);
        return EditReach{impl::immutableVerdict(checked.verdict), PersistentId{}, PersistentId{}};
    });
    if (reach != Status::Ok) {
        return Result{reach, 0u};
    }
    dna3::MemoryResource* memRes = ctx.analyses.memoryResource();
    const Result result = convertContext(
        ctx,
        [&](dna3::DNA* dna) { return convertCoordinateSystem(dna, target, targetSequence, targetSigns, targetWinding, memRes); },
        [&](dna3::Fragment* fragment) {
            return convertCoordinateSystem(fragment, target, targetSequence, targetSigns, targetWinding, memRes);
        });
    if (result.status == Status::Ok && result.data != 0u) {
        ctx.analyses.invalidate();
        report(ctx.sink,
               ChangeRecord{"ConvertCoordinateSystem",
                            ChangeType::ValuesConverted,
                            PersistentId{},
                            result.data,
                            Status::Ok,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return result;
}

ConvertMeasures::ConvertMeasures(dna3::TranslationMeasure translationTarget_, dna3::RotationMeasure rotationTarget_) :
    translationTarget{translationTarget_},
    rotationTarget{rotationTarget_} {
}

const char* ConvertMeasures::name() const {
    return "ConvertMeasures";
}

Result ConvertMeasures::verify() const {
    if (translationTarget == dna3::TranslationMeasure::Invalid && rotationTarget == dna3::RotationMeasure::Invalid) {
        return Result{Status::InvalidConfig, 0};
    }
    return Result{};
}

Result ConvertMeasures::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    PassContext& ctx = *context;
    dna3::MemoryResource* memRes = ctx.analyses.memoryResource();
    const pma::PolyAllocator<char> alloc{memRes};
    const bool translation = translationTarget != dna3::TranslationMeasure::Invalid;
    const bool rotation = rotationTarget != dna3::RotationMeasure::Invalid;
    const Status reach = editReachRefusal(ctx, [&](const dna3::Fragment& fragment) -> EditReach {
        Status status = Status::Ok;
        if (translation) {
            status = impl::immutableVerdict(impl::preflightTranslationMeasure(fragment, translationTarget, alloc).verdict);
        }
        if (status == Status::Ok && rotation) {
            status = impl::immutableVerdict(impl::preflightRotationMeasure(fragment, rotationTarget, alloc).verdict);
        }
        return EditReach{status, PersistentId{}, PersistentId{}};
    });
    if (reach != Status::Ok) {
        return Result{reach, 0u};
    }
    auto subjects = impl::makeVec<dna3::Fragment*>(alloc);
    auto snapshots = impl::makeVec<impl::SnapshotStream>(alloc);
    if (translation && rotation) {
        forEachMutableFragment(ctx, [&subjects](dna3::Fragment& fragment) { subjects.push_back(&fragment); });
        for (std::size_t i = 0; i < subjects.size(); ++i) {
            snapshots.push_back(impl::captureSnapshot(*subjects[i], memRes));
            if (!snapshots.back()) {
                return Result{Status::PipelineRefused, 0u};  // nothing converted yet
            }
        }
    }
    Result result{};
    if (translation) {
        result = convertContext(
            ctx,
            [&](dna3::DNA* dna) { return convertTranslationMeasure(dna, translationTarget, memRes); },
            [&](dna3::Fragment* fragment) { return convertTranslationMeasure(fragment, translationTarget, memRes); });
    }
    if (result.status == Status::Ok && rotation) {
        const Result rotated = convertContext(
            ctx,
            [&](dna3::DNA* dna) { return convertRotationMeasure(dna, rotationTarget, memRes); },
            [&](dna3::Fragment* fragment) { return convertRotationMeasure(fragment, rotationTarget, memRes); });
        if (rotated.status != Status::Ok) {
            bool restored = true;
            if (result.data != 0u) {
                for (std::size_t i = 0; i < snapshots.size(); ++i) {
                    restored = impl::restoreSnapshot(subjects[i], snapshots[i]) && restored;
                }
            }
            if (!restored) {
                ctx.analyses.invalidate();  // a half-written target: no converted value is reported
            }
            return Result{restored ? rotated.status : Status::SwapFailed, 0u};
        }
        result.data += rotated.data;
    }
    if (result.status == Status::Ok && result.data != 0u) {
        ctx.analyses.invalidate();
        report(ctx.sink,
               ChangeRecord{"ConvertMeasures",
                            ChangeType::ValuesConverted,
                            PersistentId{},
                            result.data,
                            Status::Ok,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return result;
}

namespace {

// The motion over the run's set: the DNA's fragments under DNA scope, the
// fragment alone otherwise.
impl::RigPlan planOf(const impl::RigMotion& motion, const PassContext& ctx, const pma::PolyAllocator<char>& alloc) {
    if (ctx.dna != nullptr) {
        return impl::planOf(motion, *ctx.dna, alloc);
    }
    return impl::planOf(motion, ctx.fragment, alloc);
}

}  // namespace

TransformRig::TransformRig(tdm::fvec3 translation_, tdm::fvec4 rotation_, tdm::fvec3 scale_, tdm::fvec3 pivot_) :
    translation{translation_},
    rotation{rotation_},
    scale{scale_},
    pivot{pivot_} {
}

const char* TransformRig::name() const {
    return "TransformRig";
}

Result TransformRig::verify() const {
    impl::RigMotion motion;
    return impl::motionOf(translation, rotation, scale, pivot, &motion) ? Result{} : Result{Status::InvalidConfig, 0};
}

Result TransformRig::run(PassContext* context) {
    if (context == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    impl::RigMotion motion;
    if (!impl::motionOf(translation, rotation, scale, pivot, &motion)) {
        return Result{Status::InvalidConfig, 0};
    }
    PassContext& ctx = *context;
    dna3::MemoryResource* memRes = ctx.analyses.memoryResource();
    const pma::PolyAllocator<char> alloc{memRes};
    const impl::RigPlan plan = planOf(motion, ctx, alloc);
    const Status reach = editReachRefusal(ctx, [&](const dna3::Fragment& fragment) -> EditReach {
        const auto checked = impl::checkTransform(fragment, plan, alloc);
        return EditReach{impl::immutableVerdict(checked), PersistentId{}, PersistentId{}};
    });
    if (reach != Status::Ok) {
        return Result{reach, 0u};
    }
    const Result result = convertContext(
        ctx,
        [&](dna3::DNA* dna) { return impl::transformSet(dna, plan, memRes); },
        [&](dna3::Fragment* fragment) { return impl::transformFragment(fragment, plan, alloc); });
    if (result.status == Status::Ok && result.data != 0u) {
        ctx.analyses.invalidate();
        report(ctx.sink,
               ChangeRecord{"TransformRig",
                            ChangeType::ValuesConverted,
                            PersistentId{},
                            result.data,
                            Status::Ok,
                            n2io::AssetId{},
                            n2io::FragmentId{}});
    }
    return result;
}

}  // namespace dna3algo
