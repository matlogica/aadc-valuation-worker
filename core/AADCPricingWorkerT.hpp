/*
 * AADCPricingWorkerT - Template class for AADC Live Risk pricing
 *
 * This template enables testing with mock implementations and
 * decouples the pricing logic from ORE-specific types.
 */

#pragma once

#include "CommonTypes.hpp"
#include "ResultStorage.hpp"
#include "KernelThreadPool.hpp"
#include "TradeRegistry.hpp"
#include "ScopeRegistry.hpp"
#include "MarketInputRegistry.hpp"
#include "SensitivityRegistry.hpp"
#include "CashflowRegistry.hpp"
#include "CashflowBackend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aadc_liverisk {

//! Template class for AADC pricing worker
/*!
 * AADCPricingWorkerT is a template class that manages the lifecycle of
 * pricing kernels. It can be instantiated with different implementations
 * for testing (mock) or production (ORE).
 *
 * Template Parameters:
 * - ConfigT: Configuration type (must have isBuilt() method)
 * - PortfolioParserT: Portfolio parser type
 * - KernelRecorderT: Kernel recorder type
 * - KernelT: Kernel type returned by recorder
 */
template<
    typename ConfigT,
    typename PortfolioParserT,
    typename KernelRecorderT,
    typename KernelT
>
class AADCPricingWorkerT {
public:
    //! Default scope ID (always available, auto-created in constructor)
    static inline const ScopeId DEFAULT_SCOPE_ID = ScopeRegistry::DEFAULT_SCOPE_ID;

    // ═══════════════════════════════════════════════════════════════════
    // Type Aliases
    // ═══════════════════════════════════════════════════════════════════
    using Config = ConfigT;
    using PortfolioParser = PortfolioParserT;
    using KernelRecorder = KernelRecorderT;
    using Kernel = KernelT;
    using KernelPtr = std::shared_ptr<KernelT>;

    // ═══════════════════════════════════════════════════════════════════
    // Constructor / Destructor
    // ═══════════════════════════════════════════════════════════════════

    //! Constructor from config
    explicit AADCPricingWorkerT(const std::shared_ptr<ConfigT>& config)
        : config_(config), kernelRecorder_(config) {
        if (!config_) {
            throw std::runtime_error("AADCPricingWorkerT: config cannot be null");
        }
        if (!config_->isBuilt()) {
            throw std::runtime_error("AADCPricingWorkerT: config must be built before creating worker");
        }
        // ScopeRegistry constructor creates the DEFAULT scope automatically
    }

    //! Destructor
    ~AADCPricingWorkerT() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Scope Management
    // ═══════════════════════════════════════════════════════════════════

    //! Register an aggregation scope (auto-allocated ID)
    ScopeId registerAggregationScope(const std::string& scopeStringId) {
        return scopeRegistry_.registerScope(scopeStringId);
    }

    //! Register an aggregation scope with user-provided ID
    void registerAggregationScopeWithId(ScopeId scopeId, const std::string& scopeStringId) {
        scopeRegistry_.registerScopeWithId(scopeId, scopeStringId);
    }

    //! Register multiple aggregation scopes (auto-allocated IDs)
    std::vector<ScopeId> registerAggregationScopes(const std::vector<std::string>& scopeStringIds) {
        return scopeRegistry_.registerScopes(scopeStringIds);
    }

    //! Register multiple aggregation scopes with user-provided IDs
    void registerAggregationScopesWithIds(const std::map<std::string, ScopeId>& scopeIds) {
        scopeRegistry_.registerScopesWithIds(scopeIds);
    }

    //! Get scope ID by string ID
    ScopeId getScopeId(const std::string& scopeStringId) const {
        return scopeRegistry_.getScopeId(scopeStringId);
    }

    //! Get scope string ID by numeric ID
    const std::string& getScopeStringId(ScopeId scopeId) const {
        return scopeRegistry_.getScopeStringId(scopeId);
    }

    //! Get all registered scope IDs
    std::vector<ScopeId> getAllScopeIds() const {
        return scopeRegistry_.getAllScopeIds();
    }

    //! Get the default scope ID
    ScopeId getDefaultScopeId() const { return DEFAULT_SCOPE_ID; }

    // ═══════════════════════════════════════════════════════════════════
    // Trade Management
    // ═══════════════════════════════════════════════════════════════════

    //! Add trades from data string and record kernel
    //! Trades per recorded kernel on the incremental path. 1 = record every
    //! add_trades call on its own, which is the default and today's behaviour.
    /*! WHY BATCH. A kernel is not free per TRADE, it is free per KERNEL: each
        one carries its own tape, its own workspace, and its own copy of the
        marked market universe. A live feed that adds one trade at a time
        therefore pays that fixed cost once per trade. Batching ten trades into
        one kernel amortises it tenfold.

        WHAT IT COSTS YOU. Trades are not registered until their batch records,
        so addTrades() returns the ids of whatever it actually recorded -- which
        is an EMPTY vector while a batch is still filling, and the whole batch's
        ids on the call that closes it. calculate() flushes first, so a caller
        can never observe a half-batched book; but a caller that wants an id
        back from every call must either leave this at 1 or call
        flushPendingTrades() itself.

        Only trades sharing a scope set can share a kernel:
        registerTradesFromKernel applies ONE scope list to every trade in the
        kernel. A call whose scopes differ from the pending batch flushes it
        first, so alternating scopes degrade to no batching rather than to
        mis-assigned scopes. */
    void setTradeBatchSize(size_t n) { tradeBatchSize_ = n ? n : 1; }
    size_t tradeBatchSize() const { return tradeBatchSize_; }

    //! Compile a kernel as soon as its batch is FULL ("sealed").
    /*! A kernel is immutable once recorded, so a full batch is the natural
        point to install compiled code: it will never grow. A PARTIAL batch --
        the tail of a live feed, flushed by calculate() or by hand -- is left
        interpreted, because that tail is re-recorded far more often than it is
        replayed and compilation is not free.

        Requires the kernel type to provide compileKernel(); backends that
        cannot compile report compiled=false and simply keep interpreting. */
    void setCompileSealedKernels(bool on) { compileSealed_ = on; }

    //! Which compile backend to install; negative means "ask the host".
    /*! The core stays backend-agnostic, so the sentinel is resolved by the
        KERNEL, which knows the SDK. Do NOT set a literal backend id here
        unless you have a specific reason: the scalar JIT ids are arch-paired
        and hardcoding one is wrong on the other arch (aadc-ng issue #659 --
        16 on aarch64 installs zero segments, silently). */
    void setCompileBackend(int backend) { compileBackend_ = backend; }
    int compileBackend() const { return compileBackend_; }
    bool compileSealedKernels() const { return compileSealed_; }

    // ─────────────────────────────────────────────────────────────────
    // P&L baseline store
    // ─────────────────────────────────────────────────────────────────

    //! Supply reference marks to difference against. Base ccy, never recomputed.
    /*! Baselines come from the caller's end-of-cycle feed (or a prior tick this
        worker produced). They are NOT re-priced here: re-pricing a stale market
        is how a P&L report starts disagreeing with the marks the desk signed
        off. This keeps the store a pure ledger.

        Idempotent per (kind, trade): a later call overwrites. Unknown trade ids
        are accepted and simply never match a live trade -- rejecting them would
        make a book transfer fail on stale rows in a feed. */
    void setPnlBaselines(PnlBaselineKind kind,
                         const std::vector<TradeId>& tradeIds,
                         const std::vector<double>& pvBase) {
        if (tradeIds.size() != pvBase.size()) {
            throw std::runtime_error(
                "AADCPricingWorkerT::setPnlBaselines: tradeIds size (" +
                std::to_string(tradeIds.size()) + ") != pvBase size (" +
                std::to_string(pvBase.size()) + ")");
        }
        auto& store = pnlBaselines_[static_cast<size_t>(kind)];
        for (size_t i = 0; i < tradeIds.size(); ++i) store[tradeIds[i]] = pvBase[i];
    }

    //! Drop baselines of one kind (a new day/month/year starts).
    //! Turn off the one-forward-per-kernel inception capture at add time.
    /*! With it off a trade booked intraday has no reference mark and lands in
        tradesMissingBaseline instead of contributing to P&L. Only worth it if
        add-time latency is being shaved and intraday P&L is not wanted. */
    void setCapturePnlInception(bool on) { capturePnlInception_ = on; }
    bool capturePnlInception() const { return capturePnlInception_; }

    //! The mark a trade's P&L is measured from (SOD baseline, else inception).
    double getPnlReferenceMark(TradeId tradeId) const { return pnlReferenceMark(tradeId); }


    void clearPnlBaselines(PnlBaselineKind kind) {
        pnlBaselines_[static_cast<size_t>(kind)].clear();
    }

    size_t pnlBaselineCount(PnlBaselineKind kind) const {
        return pnlBaselines_[static_cast<size_t>(kind)].size();
    }

    //! Roll-up for one scope. calculate() must have run with computePnl.
    const PnlAggregate& getPnlAggregate(ScopeId scopeId) const {
        auto it = pnlAggregates_.find(scopeId);
        if (it == pnlAggregates_.end()) {
            throw std::runtime_error(
                "AADCPricingWorkerT::getPnlAggregate: no P&L for scope " +
                std::to_string(scopeId.value) +
                " (calculate() must run with computePnl=true, and the scope must "
                "be in scopeIds)");
        }
        return it->second;
    }

    //! Scopes that have a roll-up, in the order calculate() produced them.
    const std::vector<ScopeId>& getPnlScopeIds() const { return pnlScopeOrder_; }

    std::vector<PnlAggregate> getPnlAggregates() const {
        std::vector<PnlAggregate> out;
        out.reserve(pnlScopeOrder_.size());
        for (ScopeId s : pnlScopeOrder_) out.push_back(pnlAggregates_.at(s));
        return out;
    }

    //! Kernels sealed with compiled code so far, and the segment counts.
    size_t compiledKernelCount() const { return compiledKernels_; }
    uint64_t compiledForwardSegments() const { return compiledFwdSegs_; }
    uint64_t compiledReverseSegments() const { return compiledRevSegs_; }

    //! Per-add_trades progress chatter. OFF by default.
    /*! These were unconditional std::cout, three lines per addTrades() call.
        That is fine for a handful of calls and a real cost on the incremental
        path: loading 1.5M trades in batches of ten emitted 450,000 lines from
        inside the recording loop. Diagnostics belong behind a switch, not in
        the hot path. */
    void setVerbose(bool on) { verbose_ = on; }
    bool verbose() const { return verbose_; }

    //! Trades parsed but not yet recorded into a kernel.
    size_t pendingTradeCount() const { return pendingParser_ ? pendingParser_->size() : 0; }

    //! Record whatever is pending right now and return its trade ids.
    //! Drop the pending batch without recording it; returns how many were lost.
    /*! THE ESCAPE HATCH for commit-on-success. Because a failed record now
        LEAVES the batch pending rather than destroying it, a trade that can
        never record would otherwise be retried by every flush -- and
        calculate() flushes first, so one unbuildable trade would throw on
        every subsequent tick and wedge the feed.

        That is the deliberate trade: loud and recoverable beats silent and
        wrong. This is the recovery. A caller that catches a flush failure can
        discard the batch and carry on, having been told exactly how many
        trades it gave up. */
    size_t discardPendingTrades() {
        const size_t n = pendingTradeCount();
        pendingParser_.reset();
        pendingScopeIds_.clear();
        return n;
    }

    std::vector<TradeId> flushPendingTrades() {
        if (!pendingParser_ || pendingParser_->empty()) {
            pendingParser_.reset();
            pendingScopeIds_.clear();
            return {};
        }
        // Same discipline as the drain: record BEFORE clearing the member, so a
        // throw leaves the batch recoverable rather than destroyed on the way
        // out. calculate() calls this, so a failure here surfaces on the tick.
        auto ids = recordAndRegister(*pendingParser_, pendingScopeIds_);
        pendingParser_.reset();
        pendingScopeIds_.clear();
        return ids;
    }

    std::vector<TradeId> addTrades(const std::string& tradesData,
                                   const std::vector<ScopeId>& scopeIds = {}) {
        std::vector<ScopeId> effectiveScopeIds = scopeIds;
        if (effectiveScopeIds.empty()) {
            effectiveScopeIds.push_back(DEFAULT_SCOPE_ID);
        }

        // Validate scope IDs
        for (ScopeId scopeId : effectiveScopeIds) {
            if (!scopeRegistry_.hasScope(scopeId)) {
                throw std::runtime_error("AADCPricingWorkerT::addTrades: unknown scope ID " + std::to_string(scopeId.value));
            }
        }

        // ── Immediate path (default) ────────────────────────────────────
        if (tradeBatchSize_ <= 1) {
            // Flush first, exactly as addTradesWithIds does and for the same
            // reason: a trade sitting in the pending batch is not in
            // tradeRegistry_ yet, so recording the same string id immediately
            // would register it here, and the LATER flush would then hit
            // "already registered, skipping" -- dropping that trade's original
            // scope filing and pushing an empty kernel that every subsequent
            // tick replays. Reachable by changing the batch size between calls.
            flushPendingTrades();

            PortfolioParserT parser(config_);
            parser.parse(tradesData);

            if (parser.empty()) {
                if (verbose_) std::cout << "AADCPricingWorkerT::addTrades: No trades in data" << std::endl;
                return {};
            }

            if (verbose_) std::cout << "AADCPricingWorkerT::addTrades: Parsed " << parser.size() << " trades" << std::endl;
            return recordAndRegister(parser, effectiveScopeIds);
        }

        // ── Batched path ────────────────────────────────────────────────
        // A scope change closes the current batch: one kernel carries one scope
        // list, so mixing them here would silently file trades under the wrong
        // scope. Flushing is the safe direction -- it costs a kernel, not a
        // wrong answer.
        std::vector<TradeId> flushed;
        if (pendingParser_ && pendingScopeIds_ != effectiveScopeIds)
            flushed = flushPendingTrades();

        if (!pendingParser_) {
            pendingParser_ = std::make_unique<PortfolioParserT>(config_);
            pendingScopeIds_ = effectiveScopeIds;
        }
        pendingParser_->appendParse(tradesData);

        // Cap kernel size at the batch, however the trades arrived. A burst of
        // 10k in ONE call must still become 10k/batch kernels, not one fat one:
        // per-trade risk drives one reverse per trade over the WHOLE kernel
        // tape, so kernel size enters that cost quadratically. Measured on the
        // mock at 4000 trades, per-trade risk: 15.3 ms at 1 trade/kernel
        // against 135.5 ms at 100 -- same trades, same maths.
        while (pendingParser_->size() >= tradeBatchSize_) {
            // COMMIT ON SUCCESS. Copy the chunk, record it, and only then drop
            // it from the pending batch. recordAndRegister() is the one thing
            // here that can throw (a null kernel, or the backend's own build
            // failing), and it throws before mutating kernels_ or the registry
            // -- so leaving the batch intact until it returns means a failure
            // costs nothing. Removing first would destroy those trades on the
            // way out, silently, along with the ids of chunks already recorded
            // in this same call.
            auto chunk = pendingParser_->copyFirst(tradeBatchSize_);
            // The immediate path guards on empty(); this one must too, or a
            // zero-trade kernel gets pushed and then forwarded over by every
            // later calculate(), forever.
            if (!chunk || chunk->empty()) break;
            auto justRecorded = recordAndRegister(*chunk, pendingScopeIds_, /*sealed=*/true);
            pendingParser_->dropFirst(tradeBatchSize_);        // commit
            flushed.insert(flushed.end(), justRecorded.begin(), justRecorded.end());
        }
        if (pendingParser_->empty()) {
            pendingParser_.reset();
            pendingScopeIds_.clear();
        }
        return flushed;
    }

    //! Add trades from file
    std::vector<TradeId> addTradesFromFile(const std::string& filePath,
                                            const std::vector<ScopeId>& scopeIds = {}) {
        std::ifstream file(filePath);
        if (!file.is_open()) {
            throw std::runtime_error("AADCPricingWorkerT::addTradesFromFile: Cannot open file " + filePath);
        }
        std::stringstream buffer;
        buffer << file.rdbuf();
        return addTrades(buffer.str(), scopeIds);
    }

    //! Add trades with user-provided IDs
    std::vector<TradeId> addTradesWithIds(const std::string& tradesData,
                                          const std::vector<TradeId>& tradeIds,
                                          const std::vector<ScopeId>& scopeIds = {}) {
        // Close any pending batch FIRST. A trade sitting in the batch is not in
        // tradeRegistry_ yet, so the id-collision check below cannot see it: a
        // pending "T1" followed by addTradesWithIds("T1") would register the
        // second copy, and the later flush would then silently drop the first
        // (registerTradesFromKernel skips ids it already has) leaving an orphan
        // kernel output behind. Flushing also keeps kernel indices in arrival
        // order.
        flushPendingTrades();

        std::vector<ScopeId> effectiveScopeIds = scopeIds;
        if (effectiveScopeIds.empty()) {
            effectiveScopeIds.push_back(DEFAULT_SCOPE_ID);
        }

        // Validate scope IDs
        for (ScopeId scopeId : effectiveScopeIds) {
            if (!scopeRegistry_.hasScope(scopeId)) {
                throw std::runtime_error("AADCPricingWorkerT::addTradesWithIds: unknown scope ID " + std::to_string(scopeId.value));
            }
        }

        // Parse portfolio
        PortfolioParserT parser(config_);
        parser.parse(tradesData);

        if (parser.empty()) {
            if (verbose_) std::cout << "AADCPricingWorkerT::addTradesWithIds: No trades in data" << std::endl;
            return {};
        }

        // Validate tradeIds size
        if (tradeIds.size() != parser.size()) {
            throw std::runtime_error("AADCPricingWorkerT::addTradesWithIds: tradeIds size (" +
                std::to_string(tradeIds.size()) + ") must match portfolio size (" +
                std::to_string(parser.size()) + ")");
        }

        // Validate IDs are not in use
        for (TradeId id : tradeIds) {
            if (tradeRegistry_.hasTrade(id)) {
                throw std::runtime_error("AADCPricingWorkerT::addTradesWithIds: trade ID " +
                    std::to_string(id.value) + " is already in use");
            }
        }

        if (verbose_) std::cout << "AADCPricingWorkerT::addTradesWithIds: Parsed " << parser.size() << " trades" << std::endl;

        // Record kernel (also builds the portfolio inside the recording session)
        auto kernel = kernelRecorder_.record(parser);
        if (!kernel) {
            throw std::runtime_error("AADCPricingWorkerT::addTradesWithIds: Failed to record kernel");
        }

        // Register against the index the kernel WILL have, and publish the
        // kernel only if that returned -- same ordering as recordAndRegister,
        // for the same reason. This path had been left on the old ordering,
        // where a strict-mode throw leaves an orphan kernel that calculate()
        // forwards over every tick with a half-filled input mapping.
        const size_t kernelIndex = kernels_.size();
        auto ids = registerTradesFromKernel(kernel, kernelIndex, tradeIds, effectiveScopeIds);
        kernels_.push_back(kernel);
        runDeferredStorage();
        capturePnlInceptionMarks(kernel, ids);
        return ids;
    }

    //! Add trades from file with user-provided IDs
    std::vector<TradeId> addTradesFromFileWithIds(const std::string& filePath,
                                                   const std::vector<TradeId>& tradeIds,
                                                   const std::vector<ScopeId>& scopeIds = {}) {
        std::ifstream file(filePath);
        if (!file.is_open()) {
            throw std::runtime_error("AADCPricingWorkerT::addTradesFromFileWithIds: Cannot open file " + filePath);
        }
        std::stringstream buffer;
        buffer << file.rdbuf();
        return addTradesWithIds(buffer.str(), tradeIds, scopeIds);
    }

    //! Cancel trades (set weight to 0)
    //! Cancel a trade: it is an ERRONEOUS BOOKING and leaves the book entirely.
    /*! Weight 0 removes it from pricing, and the P&L roll-up drops it with no
        trace -- see PnlAggregate. Closing a position OUT is a different thing:
        book an offsetting trade, and both legs keep contributing normally. */
    void cancelTrades(const std::vector<TradeId>& tradeIds) {
        for (TradeId tradeId : tradeIds) {
            setTradeWeight(tradeId, 0.0);
        }
    }

    //! Restore cancelled trades
    void restoreTrades(const std::vector<TradeId>& tradeIds) {
        for (TradeId tradeId : tradeIds) {
            setTradeWeight(tradeId, 1.0);
        }
    }

    //! Set trade weight
    void setTradeWeight(TradeId tradeId, double weight) {
        tradeRegistry_.setTradeWeight(tradeId, weight);

        // Update kernel's trade_weights
        const auto& info = tradeRegistry_.getTradeInfo(tradeId);
        auto& kernel = kernels_[info.kernelIndex];
        kernel->trade_weights[info.outputIndex] = weight;

        // Weights change; the cashflow grouping does not.
        flowWeightsDirty_ = true;
    }

    //! Get all active (non-cancelled) trade IDs
    std::vector<TradeId> getActiveTradeIds() const {
        return tradeRegistry_.getActiveTradeIds();
    }

    //! Get all trade IDs (including cancelled)
    std::vector<TradeId> getAllTradeIds() const {
        return tradeRegistry_.getAllTradeIds();
    }

    //! Get trade string ID by numeric ID
    const std::string& getTradeStringId(TradeId tradeId) const {
        return tradeRegistry_.getTradeStringId(tradeId);
    }

    //! Get trade ID by string ID
    TradeId getTradeId(const std::string& stringId) const {
        return tradeRegistry_.getTradeId(stringId);
    }

    //! Get trade info
    const TradeInfo& getTradeInfo(TradeId tradeId) const {
        return tradeRegistry_.getTradeInfo(tradeId);
    }

    //! Check if trade is cancelled
    bool isTradeCancelled(TradeId tradeId) const {
        return tradeRegistry_.isTradeCancelled(tradeId);
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade-Scope Query
    // ═══════════════════════════════════════════════════════════════════

    //! Get trades in a scope
    std::vector<TradeId> getTradesInScope(ScopeId scopeId) const {
        if (!scopeRegistry_.hasScope(scopeId)) {
            return {};
        }
        return scopeRegistry_.getTradesInScope(scopeId);
    }

    //! Get scopes containing a trade
    std::vector<ScopeId> getScopesForTrade(TradeId tradeId) const {
        if (!tradeRegistry_.hasTrade(tradeId)) {
            return {};
        }
        return tradeRegistry_.getScopesForTrade(tradeId);
    }

    // ═══════════════════════════════════════════════════════════════════
    // Market Data Management
    // ═══════════════════════════════════════════════════════════════════

    //! Get all market input IDs
    std::vector<MarketInputId> getMarketInputIds() const {
        return std::vector<MarketInputId>(marketInputRegistry_.getInputIds().begin(),
                                           marketInputRegistry_.getInputIds().end());
    }

    //! Get number of market inputs
    size_t getMarketInputCount() const { return marketInputRegistry_.getCount(); }

    //! Get market input string ID by numeric ID
    const std::string& getMarketInputName(MarketInputId inputId) const {
        return marketInputRegistry_.getInputName(inputId);
    }

    //! Get market input numeric ID by string ID
    MarketInputId getMarketInputId(const std::string& name) const {
        return marketInputRegistry_.getInputId(name);
    }

    //! Get all market input types
    const std::vector<MarketInputType>& getMarketInputTypes() const {
        return marketInputRegistry_.getTypes();
    }

    // ───────────────────────────────────────────────────────────────────
    // Market Input Registration (call before addTrades)
    // ───────────────────────────────────────────────────────────────────

    //! Register a market input with auto-allocated ID
    MarketInputId registerMarketInput(const std::string& name) {
        return marketInputRegistry_.registerInput(name);
    }

    //! Register a market input with user-provided ID
    void registerMarketInputWithId(const std::string& name, MarketInputId inputId) {
        marketInputRegistry_.registerInputWithId(name, inputId);
    }

    //! Bulk register market inputs with auto-allocated IDs
    std::vector<MarketInputId> registerMarketInputs(const std::vector<std::string>& names) {
        return marketInputRegistry_.registerInputs(names);
    }

    //! Bulk register market inputs with user-provided IDs
    void registerMarketInputsWithIds(const std::vector<std::string>& names,
                                      const std::vector<MarketInputId>& inputIds) {
        marketInputRegistry_.registerInputsWithIds(names, inputIds);
    }

    //! Allow unregistered market inputs during kernel recording
    void setAllowUnregisteredMarketInputs(bool allow) {
        marketInputRegistry_.setAllowUnregistered(allow);
    }

    //! Check if unregistered market inputs are allowed
    bool getAllowUnregisteredMarketInputs() const {
        return marketInputRegistry_.getAllowUnregistered();
    }

    // ───────────────────────────────────────────────────────────────────

    //! Set all market data values
    void setMarketData(const std::vector<double>& values) {
        marketInputRegistry_.setValues(values);
        hasCalculated_ = false;
    }

    //! Update specific market data points
    void updateMarketData(const std::vector<MarketInputId>& inputIds,
                          const std::vector<double>& values) {
        marketInputRegistry_.updateValues(inputIds, values);
        hasCalculated_ = false;
    }

    //! Get all current market data values
    std::vector<double> getMarketData() const {
        return std::vector<double>(marketInputRegistry_.getValues().begin(),
                                   marketInputRegistry_.getValues().end());
    }

    //! Get specific market data points
    std::vector<double> getMarketData(const std::vector<MarketInputId>& inputIds) const {
        return marketInputRegistry_.getValues(inputIds);
    }

    //! Get market input times (year fractions for DF inputs)
    const std::vector<double>& getMarketInputTimes() const {
        return marketInputRegistry_.getTimes();
    }

    //! Check if market data has been modified since last calculate()
    bool isMarketDataDirty() const { return marketInputRegistry_.isDirty(); }

    // ═══════════════════════════════════════════════════════════════════
    // Sensitivity Management
    // ═══════════════════════════════════════════════════════════════════

    // ───────────────────────────────────────────────────────────────────
    // Sensitivity Registration (call before addTrades)
    // ───────────────────────────────────────────────────────────────────

    //! Register a sensitivity with auto-allocated ID
    SensitivityId registerSensitivity(const std::string& name) {
        return sensitivityRegistry_.registerSensitivity(name);
    }

    //! Register a sensitivity with user-provided ID
    void registerSensitivityWithId(const std::string& name, SensitivityId sensiId) {
        sensitivityRegistry_.registerSensitivityWithId(name, sensiId);
    }

    //! Bulk register sensitivities with auto-allocated IDs
    std::vector<SensitivityId> registerSensitivities(const std::vector<std::string>& names) {
        return sensitivityRegistry_.registerSensitivities(names);
    }

    //! Bulk register sensitivities with user-provided IDs
    void registerSensitivitiesWithIds(const std::vector<std::string>& names,
                                       const std::vector<SensitivityId>& sensiIds) {
        sensitivityRegistry_.registerSensitivitiesWithIds(names, sensiIds);
    }

    // ───────────────────────────────────────────────────────────────────
    // Bucket Registration
    // ───────────────────────────────────────────────────────────────────

    //! Register a bucket with auto-allocated ID
    BucketId registerBucket(const std::string& name) {
        return sensitivityRegistry_.registerBucket(name);
    }

    //! Register a bucket with user-provided ID
    void registerBucketWithId(const std::string& name, BucketId bucketId) {
        sensitivityRegistry_.registerBucketWithId(name, bucketId);
    }

    //! Map a fine-grained sensitivity to a bucket by IDs
    void mapSensitivityToBucket(SensitivityId sensiId, BucketId bucketId) {
        sensitivityRegistry_.mapSensitivityToBucket(sensiId, bucketId);
    }

    //! Map a fine-grained sensitivity to a bucket by names
    void mapSensitivityToBucket(const std::string& sensiName, const std::string& bucketName) {
        sensitivityRegistry_.mapSensitivityToBucket(sensiName, bucketName);
    }

    // ───────────────────────────────────────────────────────────────────
    // Sensitivity Queries
    // ───────────────────────────────────────────────────────────────────

    //! Get sensitivity ID by name
    SensitivityId getSensitivityId(const std::string& name) const {
        return sensitivityRegistry_.getSensitivityId(name);
    }

    //! Get sensitivity name by ID
    const std::string& getSensitivityName(SensitivityId sensiId) const {
        return sensitivityRegistry_.getSensitivityName(sensiId);
    }

    //! Get number of fine-grained sensitivities
    size_t sensitivityCount() const { return sensitivityRegistry_.sensitivityCount(); }

    //! Get number of buckets
    size_t bucketCount() const { return sensitivityRegistry_.bucketCount(); }

    //! Get all sensitivity IDs
    std::vector<SensitivityId> getAllSensitivityIds() const {
        return sensitivityRegistry_.getAllSensitivityIds();
    }

    //! Get all bucket IDs
    std::vector<BucketId> getAllBucketIds() const {
        return sensitivityRegistry_.getAllBucketIds();
    }

    //! Get all bucket IDs for a sensitivity (many-to-many)
    std::vector<BucketId> getBucketsForSensitivity(SensitivityId sensiId) const {
        return sensitivityRegistry_.getBucketsForSensitivity(sensiId);
    }

    //! Get sensitivities in a bucket
    std::vector<SensitivityId> getSensitivitiesInBucket(BucketId bucketId) const {
        return sensitivityRegistry_.getSensitivitiesInBucket(bucketId);
    }

    //! Get bucket name by ID
    const std::string& getBucketName(BucketId bucketId) const {
        return sensitivityRegistry_.getBucketName(bucketId);
    }

    //! Get market input ID linked to a sensitivity
    MarketInputId getSensitivityMarketInputId(SensitivityId sensiId) const {
        return sensitivityRegistry_.getMarketInputId(sensiId);
    }

    //! Allow unregistered sensitivities during kernel recording
    void setAllowUnregisteredSensitivities(bool allow) {
        sensitivityRegistry_.setAllowUnregistered(allow);
    }

    //! Check if unregistered sensitivities are allowed
    bool getAllowUnregisteredSensitivities() const {
        return sensitivityRegistry_.getAllowUnregistered();
    }

    // ═══════════════════════════════════════════════════════════════════
    // Kernel Recorder Access
    // ═══════════════════════════════════════════════════════════════════

    //! Get mutable reference to kernel recorder (for setting options before addTrades)
    KernelRecorderT& kernelRecorder() { return kernelRecorder_; }

    //! Get const reference to kernel recorder
    const KernelRecorderT& kernelRecorder() const { return kernelRecorder_; }

    // ═══════════════════════════════════════════════════════════════════
    // Calculation
    // ═══════════════════════════════════════════════════════════════════

    //! How many threads the reverse passes inside calculate() may use.
    /*! DEFAULT IS 1 AND MUST STAY 1. A worker embedded in a larger process has
        no way of knowing how many cores it is entitled to -- ORE itself is
        often already running a thread pool around it -- so silently grabbing
        hardware_concurrency() would oversubscribe a machine that was fine
        before an upgrade. The caller opts in.

        Threads partition KERNELS, never trades. Each kernel owns exactly one
        aadc-ng workspace and every replay writes into it, so two threads
        seeding two trades that share a kernel would race on the same value and
        adjoint planes. Partitioning by kernel also keeps AADCT0LiveRiskKernel's
        `values_current` forward-hoist flag correct: it is per kernel, so the
        one thread that owns the kernel is the only one that reads or clears it.

        n == 0 means std::thread::hardware_concurrency() -- still an explicit
        request, not a default. */
    void setRiskThreadCount(size_t n) { riskThreadCount_ = n; }

    //! Configured thread count (0 = "as many as the hardware reports").
    size_t riskThreadCount() const { return riskThreadCount_; }

    //! Run forward pricing calculation with options
    void calculate(const CalculateOptions& options = {}) {
        int64_t calcStartMs = epochMs();

        // A batch still filling holds real trades that are not on any tape yet.
        // Pricing around them would quietly report a book missing its most
        // recent adds, so close the batch first. This is why the batched path
        // is safe to leave on: the only thing a caller loses is the ids coming
        // back from every individual call, never a trade.
        flushPendingTrades();

        if (kernels_.empty()) {
            throw std::runtime_error("AADCPricingWorkerT::calculate: no kernels recorded");
        }

        // Per-trade tables are sized/zeroed below once we know what was asked
        // for; sizing them here would allocate for reports nobody requested.
        cachedScopePrices_.clear();
        cachedScopeSensitivities_.clear();
        scopesWithPrices_.clear();
        scopesWithRisk_.clear();
        buildSensitivitySlots();
        resetTradeTables(options.tradeLevel, options.tradeLevelRisk);

        // Determine which scopes to calculate
        const std::vector<ScopeId> targetScopes = resolveTargetScopes(options);

        // Determine which kernels to run
        std::set<size_t> kernelsToRun;
        if (options.scopeIds.empty()) {
            for (size_t k = 0; k < kernels_.size(); ++k) {
                kernelsToRun.insert(k);
            }
        } else {
            for (ScopeId scopeId : options.scopeIds) {
                auto it = scopeToKernels_.find(scopeId);
                if (it != scopeToKernels_.end()) {
                    kernelsToRun.insert(it->second.begin(), it->second.end());
                }
            }
        }

        // ── Cashflow accumulators, zeroed for this calculate() ───────────
        lastCashflowDetail_ = options.cashflowDetail;
        if (options.cashflowDetail != CashflowDetail::None) {
            if (flowWeightsDirty_) refreshFlowWeights();
            cashflowAcc_.assign(cashflowGroupDef_.size() * kCashflowAccSlots, 0.0);
            cashflowCount_.assign(cashflowGroupDef_.size() * kCashflowCountSlots, 0);
            cachedFlowValues_.clear();
        }

        // Run forward pass for each relevant kernel; cache results per kernel.
        //
        // THREADED over the same unit as the risk reverses: one KERNEL per work
        // item. Each kernel owns its workspace, and setInputValue()/runForward()
        // write nothing but that workspace and the kernel's own
        // `values_current` flag, so kernel-exclusive ownership is the whole
        // safety argument -- the same one setRiskThreadCount() documents.
        // marketInputRegistry_.computeKernelValue() is a const read.
        //
        // kernelsToRun is a std::set, so this vector is in ASCENDING kernel
        // order -- the order the old serial loop used. Everything that
        // accumulates into a shared running sum below walks it in that order,
        // single-threaded, so no float addition is reassociated.
        const std::vector<size_t> runOrder(kernelsToRun.begin(), kernelsToRun.end());
        std::vector<std::vector<double>> resultsByItem(runOrder.size());

        parallelOverKernels(runOrder.size(), [&](size_t w) {
            const size_t k = runOrder[w];
            auto& kernel = kernels_[k];
            auto& mapping = kernelInputToConsolidated_[k];

            // Set input values in the kernel workspace (convert per-kernel, not globally)
            for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                size_t consolidatedIdx = mapping[i];
                double value = marketInputRegistry_.computeKernelValue(consolidatedIdx);
                kernel->setInputValue(i, value);
            }

            // Run kernel forward pass
            resultsByItem[w] = kernel->runForward();
        });

        std::unordered_map<size_t, std::vector<double>> kernelResults;
        kernelResults.reserve(runOrder.size());
        for (size_t w = 0; w < runOrder.size(); ++w)
            kernelResults[runOrder[w]] = std::move(resultsByItem[w]);

        // Cashflow accumulation stays SERIAL and in ascending kernel order.
        // cashflowAcc_/cashflowCount_ are shared running sums, so threading
        // this would reassociate the additions and make the report depend on
        // how the scheduler happened to split the kernels -- the same reason
        // the scope-sensitivity fold below is serial. It only READS the
        // workspaces the parallel phase already filled, so it is free to run
        // after all of them.
        for (size_t k : runOrder) {
            auto& kernel = kernels_[k];

            // Cashflows are marked OUTPUTS: this reads the workspace the
            // forward pass just filled. Every market tick refreshes the flows
            // with no re-pricing. Neither branch replays.
            if (options.cashflowDetail != CashflowDetail::None &&
                k < flowGroupKey_.size() && !flowGroupKey_[k].empty()) {
                accumulateCashflows(*kernel,
                                    flowGroupKey_[k].data(),
                                    flowGroupRow_[k].data(),
                                    flowGroupWeight_[k].data(),
                                    flowGroupKey_[k].size(),
                                    cashflowAcc_.data(),
                                    cashflowCount_.data(),
                                    cashflowGroupDef_.size());
                if (options.cashflowDetail == CashflowDetail::PerFlow) {
                    // Drill-down cache, keyed by (row, field) -- flat, 3 per row.
                    auto& v = cachedFlowValues_[k];
                    v.clear(); v.reserve(kernel->cashflow_meta.size() * 3);
                    for (size_t r = 0; r < kernel->cashflow_meta.size(); ++r)
                        for (size_t fi = 0; fi < kNumFlowAmountFields; ++fi)
                            v.push_back(kernel->readFlowValue(r, static_cast<FlowAmountField>(fi)));
                }
            }
        }

        // Cache trade-level prices (if tradeLevel is on)
        if (options.tradeLevel) {
            // Set INSIDE the callback, so the flag means "a price was written",
            // not "a price was requested". A scope filter that matches no
            // kernel leaves every slot unwritten; claiming results then made
            // getPrices() return an all-zero book where it used to throw.
            tradeRegistry_.forEachTrade([&](TradeId tradeId, const TradeInfo& info) {
                auto kIt = kernelResults.find(info.kernelIndex);
                if (kIt != kernelResults.end()) {
                    tradePriceFlat_[info.denseSlot] = kIt->second[info.outputIndex];
                    tradeHasPrice_[info.denseSlot] = 1;
                    anyTradePrice_ = true;
                }
            });
        }

        // Always compute scope-level prices for target scopes
        for (ScopeId scopeId : targetScopes) {
            double total = 0.0;
            auto tradeIds = scopeRegistry_.getTradesInScope(scopeId);
            for (TradeId tradeId : tradeIds) {
                const auto& info = tradeRegistry_.getTradeInfo(tradeId);
                auto kIt = kernelResults.find(info.kernelIndex);
                if (kIt != kernelResults.end()) {
                    total += kIt->second[info.outputIndex];
                }
            }
            cachedScopePrices_[scopeId] = total;
            scopesWithPrices_.insert(scopeId);
        }

        // Risk computation: one reverse pass per (kernel, scope) pair.
        //
        // When threaded, the work is REGROUPED BY KERNEL before it is handed
        // out: a kernel's workspace is written by every replay on it, so a
        // kernel is the unit of exclusive ownership, and the natural
        // scope-outer walk would hand the same kernel to two threads whenever
        // it carries trades from two scopes.
        //
        // The reverses then run in parallel but the ACCUMULATION does not,
        // because scopeSensitivities is a genuinely shared running sum and
        // float addition is not associative: merging per-thread partials would
        // give a result that depends on how the scheduler happened to split the
        // kernels. So each (kernel, scope) reverse stages its own nonzeros and
        // a serial pass folds them back in the original order -- byte for byte
        // the order the single-threaded loop used. See mergeScopeRiskStage().
        if (options.computeRisk) {
            // The work list is built in the OLD traversal order -- scope outer,
            // ascending kernel inner -- and kept that way. That is what makes
            // the merge a straight linear walk with no lookup: entry e always
            // belongs to the same (scope, kernel) it did single-threaded, and
            // one scope's entries are contiguous. Only the ORDER THREADS VISIT
            // IT is permuted, through srOrder.
            std::vector<std::pair<size_t, ScopeId>> srWork;
            //! Staged, not inserted into scopesWithRisk_ yet -- see below.
            std::vector<ScopeId> srScopes;
            for (ScopeId scopeId : targetScopes) {
                // Created unconditionally, exactly as the old loop did: a target
                // scope with no kernels still gets an (empty) entry.
                (void)cachedScopeSensitivities_[scopeId];

                auto scopeKernelsIt = scopeToKernels_.find(scopeId);
                if (scopeKernelsIt == scopeToKernels_.end()) continue;

                for (size_t k : scopeKernelsIt->second) {
                    if (kernelsToRun.count(k) == 0) continue;
                    srWork.emplace_back(k, scopeId);
                }
                srScopes.push_back(scopeId);
            }

            if (effectiveThreadCount(srWork.size()) <= 1) {
                // SERIAL FAST PATH, and not an optimisation for its own sake.
                // Staging exists ONLY so that several threads can produce
                // contributions that are folded back in a fixed order; with one
                // thread there is nothing to fold. Taking the general path
                // anyway charges every existing single-threaded caller for the
                // permutation, one vector per (kernel, scope) entry and a
                // second pass over all of it -- measured ~20% on the scope-risk
                // block at 200k FX forwards, for a feature they did not turn
                // on. srWork is already in the old traversal order, so this
                // walk IS the old loop.
                for (const auto& entry : srWork) {
                    auto& kernel = kernels_[entry.first];
                    std::vector<double> seeds(kernel->trade_outputs.size(), 0.0);
                    buildScopeSeeds(entry.first, entry.second, seeds);
                    kernel->runReverse(seeds);

                    auto& scopeSensitivities = cachedScopeSensitivities_[entry.second];
                    for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                        double sens = kernel->getSensitivity(i);
                        if (sens == 0.0) continue;
                        SensitivityId sensiId =
                            sensitivityRegistry_.getSensitivityId(kernel->market_inputs[i].first);
                        if (sensiId != SensitivityId()) scopeSensitivities[sensiId] += sens;
                    }
                }
            } else {
                // Group the work by kernel so a kernel -- and therefore its
                // single workspace -- is touched by one thread only.
                // stable_sort on an index PERMUTATION, not on srWork itself, so
                // the merge order above survives untouched.
                std::vector<uint32_t> srOrder(srWork.size());
                for (uint32_t i = 0; i < srOrder.size(); ++i) srOrder[i] = i;
                std::stable_sort(srOrder.begin(), srOrder.end(),
                                 [&](uint32_t a, uint32_t b) {
                                     return srWork[a].first < srWork[b].first;
                                 });
                std::vector<size_t> srGroup;   // start of each kernel's run in srOrder
                for (size_t p = 0; p < srOrder.size(); ++p) {
                    if (p == 0 || srWork[srOrder[p]].first != srWork[srOrder[p - 1]].first)
                        srGroup.push_back(p);
                }
                srGroup.push_back(srOrder.size());

                // Compact sensitivity slots: the staged pairs carry a dense
                // slot rather than a SensitivityId, so the serial merge is an
                // array increment and not a hash probe. Without this the merge
                // would cost the same millions of unordered_map lookups the
                // accumulation costs, and Amdahl would eat most of the win.
                buildSensitivitySlots();

                std::vector<std::vector<std::pair<uint32_t, double>>> srStage(srWork.size());

                parallelOverKernels(srGroup.size() - 1, [&](size_t g) {
                    const size_t k = srWork[srOrder[srGroup[g]]].first;
                    auto& kernel = kernels_[k];
                    const std::vector<int32_t> inputSlot = kernelInputSlots(*kernel);

                    std::vector<double> seeds(kernel->trade_outputs.size(), 0.0);
                    for (size_t p = srGroup[g]; p < srGroup[g + 1]; ++p) {
                        const size_t e = srOrder[p];
                        buildScopeSeeds(k, srWork[e].second, seeds);
                        kernel->runReverse(seeds);

                        auto& staged = srStage[e];
                        staged.reserve(kernel->market_inputs.size());
                        for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                            double sens = kernel->getSensitivity(i);
                            if (sens == 0.0) continue;
                            if (inputSlot[i] < 0) continue;
                            staged.emplace_back(static_cast<uint32_t>(inputSlot[i]), sens);
                        }
                    }
                });

                mergeScopeRiskStage(targetScopes, srWork, srStage);
            }

            // Marked VALID only now. Setting it in the prepass above -- before
            // a single reverse had run -- meant a caller who catches a replay
            // failure passes the scopesWithRisk_ gate in
            // getScopeSensitivityValues/getScopeBucketValues and reads an
            // all-zero vector as a real answer. Unlike the per-trade path
            // there is no second flag to refuse on, so the gate has to be the
            // thing that moves. The empty cachedScopeSensitivities_ entry is
            // still created in the prepass, unconditionally, as before.
            for (ScopeId scopeId : srScopes) scopesWithRisk_.insert(scopeId);
        }

        // Trade-level risk computation: one reverse pass per trade, kernels
        // partitioned across threads.
        //
        // No merge step and no per-thread buffers here: every trade's
        // sensitivity map is written by exactly one reverse, so the destination
        // nodes can be created SERIALLY up front and then filled in place.
        // std::unordered_map guarantees reference stability for elements, so
        // the pointers survive; what is not safe is the insert itself, which is
        // why the prepass does all of it before any thread starts. The same
        // applies to tradesWithRisk_ -- membership is fully decided by
        // kernelsToRun and the weight, both known before the parallel region.
        if (options.tradeLevelRisk) {
            // Collect trades from target scopes.
            //
            // Skipped entirely when every scope is targeted: addTrades()
            // requires at least one scope, so the union over ALL scopes is
            // simply every registered trade, and kernelToTrades_ already
            // enumerates exactly those. Building the set anyway meant a
            // million-entry unordered_set and a probe per trade to rediscover
            // that nothing is excluded -- pure overhead on the default call.
            const bool allTradesTargeted = options.scopeIds.empty();
            std::unordered_set<TradeId> targetTrades;
            if (!allTradesTargeted) {
                for (ScopeId scopeId : targetScopes) {
                    auto tradeIds = scopeRegistry_.getTradesInScope(scopeId);
                    targetTrades.insert(tradeIds.begin(), tradeIds.end());
                }
            }

            struct TradeRiskItem {
                size_t outputIndex;
                double weight;
                double* out;        //!< start of this trade's dense slice
                size_t denseSlot;   //!< so the flag is set WITH the write
            };
            std::vector<size_t> trKernels;
            std::vector<std::vector<TradeRiskItem>> trItems;

            for (size_t k : kernelsToRun) {
                if (k >= kernelToTrades_.size()) continue;
                std::vector<TradeRiskItem> items;
                for (TradeId tradeId : kernelToTrades_[k]) {
                    if (!allTradesTargeted && targetTrades.count(tradeId) == 0) continue;
                    const auto& info = tradeRegistry_.getTradeInfo(tradeId);
                    if (info.weight == 0.0) continue;  // skip cancelled trades
                    items.push_back({info.outputIndex, info.weight,
                                     tradeSensFlat_.data() + info.denseSlot * sensStride_,
                                     info.denseSlot});
                }
                if (items.empty()) continue;
                trKernels.push_back(k);
                trItems.push_back(std::move(items));
            }

            parallelOverKernels(trKernels.size(), [&](size_t w) {
                auto& kernel = kernels_[trKernels[w]];
                // Resolved ONCE per kernel rather than once per trade: the
                // market-input names of a kernel do not change between its
                // trades, and at 10 trades/kernel this deletes 9 of every 10
                // string hashes without touching a single value.
                const std::vector<int32_t> inputSlot = kernelInputSlots(*kernel);

                std::vector<double> seeds(kernel->trade_outputs.size(), 0.0);
                for (const TradeRiskItem& item : trItems[w]) {
                    // Build seeds: all zeros except this trade's output
                    seeds[item.outputIndex] = item.weight;
                    kernel->runReverse(seeds);
                    seeds[item.outputIndex] = 0.0;

                    // Accumulate sensitivities for this trade
                    // Flag set here, not in the prepass. Marking a trade
                    // "has risk" before its reverse has run means a caller who
                    // catches a replay failure reads all-zero sensitivities
                    // flagged as valid, where the old code refused them.
                    tradeHasRisk_[item.denseSlot] = 1;
                    double* tradeSens = item.out;
                    for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                        double sens = kernel->getSensitivity(i);
                        if (sens == 0.0) continue;
                        if (inputSlot[i] < 0) continue;
                        tradeSens[inputSlot[i]] += sens;
                    }
                }
            });

            // Set with the per-trade flags, not in the prepass. Left in the
            // prepass it could be true with no flag set at all -- if every
            // kernel's reverse threw, the coarse gate said "trade risk was
            // computed" and the per-trade refusal then reported the trade as
            // "not included in the last calculate()", which is the wrong
            // diagnosis for a trade that WAS included and failed.
            if (!trKernels.empty()) anyTradeRisk_ = true;
        }

        // P&L roll-up. Pure arithmetic over the per-trade prices the forward pass
        // just wrote -- no forward, no reverse, no pricing. Requires tradeLevel,
        // because it reads the same dense slots getPrices() reads.
        if (options.computePnl) rollUpPnlAggregates(targetScopes);

        marketInputRegistry_.clearDirty();
        hasCalculated_ = true;

        // Auto-store results if storage is set
        if (resultStorage_) {
            lastCalcStartMs_ = calcStartMs;
            lastPricingEndMs_ = epochMs();
            storeResults(options);
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Price Results
    // ═══════════════════════════════════════════════════════════════════

    //! Get all trade prices (parallel to getAllTradeIds())
    std::vector<double> getPrices() const {
        if (!hasCalculated_) {
            throw std::runtime_error("AADCPricingWorkerT::getPrices: calculate() must be called first");
        }
        if (!anyTradePrice_ && tradeRegistry_.totalCount() > 0) {
            throw std::runtime_error("AADCPricingWorkerT::getPrices: trade-level results not available (tradeLevel=false?)");
        }

        auto allIds = getAllTradeIds();
        std::vector<double> result;
        result.reserve(allIds.size());
        for (const auto& tradeId : allIds) {
            const size_t slot = tradeSlotOf(tradeId);
            result.push_back(slot < tradePriceFlat_.size() && tradeHasPrice_[slot]
                                 ? tradePriceFlat_[slot] : 0.0);
        }
        return result;
    }

    //! Get specific trade prices (parallel to input tradeIds)
    std::vector<double> getPrices(const std::vector<TradeId>& tradeIds) const {
        if (!hasCalculated_) {
            throw std::runtime_error("AADCPricingWorkerT::getPrices: calculate() must be called first");
        }

        std::vector<double> result;
        result.reserve(tradeIds.size());
        for (const auto& tradeId : tradeIds) {
            const size_t slot = tradeSlotOf(tradeId);
            if (slot >= tradePriceFlat_.size() || !tradeHasPrice_[slot]) {
                throw std::runtime_error("AADCPricingWorkerT::getPrices: unknown trade ID " + std::to_string(tradeId.value));
            }
            result.push_back(tradePriceFlat_[slot]);
        }
        return result;
    }

    //! Get single trade price
    double getPrice(TradeId tradeId) const {
        if (!hasCalculated_) {
            throw std::runtime_error("AADCPricingWorkerT::getPrice: calculate() must be called first");
        }

        const size_t slot = tradeSlotOf(tradeId);
        if (slot >= tradePriceFlat_.size() || !tradeHasPrice_[slot]) {
            throw std::runtime_error("AADCPricingWorkerT::getPrice: unknown trade ID");
        }
        return tradePriceFlat_[slot];
    }

    //! Get aggregated price for a scope (uses cached scope prices from calculate)
    double getPriceByScope(ScopeId scopeId) const {
        if (!hasCalculated_) {
            throw std::runtime_error("AADCPricingWorkerT::getPriceByScope: calculate() must be called first");
        }

        if (scopesWithPrices_.count(scopeId) == 0) {
            if (scopeRegistry_.hasScope(scopeId)) {
                throw std::runtime_error("AADCPricingWorkerT::getPriceByScope: scope not included in last calculate()");
            }
            throw std::runtime_error("AADCPricingWorkerT::getPriceByScope: unknown scope ID " + std::to_string(scopeId.value));
        }

        auto it = cachedScopePrices_.find(scopeId);
        return (it != cachedScopePrices_.end()) ? it->second : 0.0;
    }

    //! Get aggregated prices for all calculated scopes (parallel to getAllScopeIds())
    std::vector<double> getPricesByScope() const {
        if (!hasCalculated_) {
            throw std::runtime_error("AADCPricingWorkerT::getPricesByScope: calculate() must be called first");
        }

        auto allIds = getAllScopeIds();
        std::vector<double> result;
        result.reserve(allIds.size());
        for (const auto& scopeId : allIds) {
            auto it = cachedScopePrices_.find(scopeId);
            result.push_back(it != cachedScopePrices_.end() ? it->second : 0.0);
        }
        return result;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Scope-Level Sensitivity Results
    // ═══════════════════════════════════════════════════════════════════

    //! Get sensitivity IDs relevant to a scope
    // ═══════════════════════════════════════════════════════════════════
    // Cashflows
    //
    // Scope level is the FAST PATH (CashflowDetail::ScopeOnly). Per-flow and
    // per-trade accessors need CashflowDetail::PerFlow and are deliberately
    // allowed to be slower - they cost an allocation and a copy, never another
    // revaluation.
    // ═══════════════════════════════════════════════════════════════════

    //! Number of cashflow rows across all kernels (0 if none were recorded).
    size_t cashflowCount() const { return cashflowRegistry_.flowCount(); }

    std::vector<FlowId> getAllFlowIds() const { return cashflowRegistry_.getAllFlowIds(); }

    std::vector<FlowId> getFlowsForTrade(TradeId tradeId) const {
        return cashflowRegistry_.getFlowsForTrade(tradeId);
    }

    std::vector<FlowId> getFlowsForScope(ScopeId scopeId) const {
        std::vector<FlowId> out;
        for (TradeId t : scopeRegistry_.getTradesInScope(scopeId)) {
            auto f = cashflowRegistry_.getFlowsForTrade(t);
            out.insert(out.end(), f.begin(), f.end());
        }
        return out;
    }

    const FlowMeta& getFlowMeta(FlowId flowId) const {
        return cashflowRegistry_.getFlowMeta(flowId);
    }

    const CashflowRegistry& cashflowRegistry() const { return cashflowRegistry_; }

    //! Replayed value of one amount field for one flow.
    double getFlowValue(FlowId flowId, FlowAmountField field) const {
        requirePerFlow("getFlowValue");
        const FlowMeta& m = cashflowRegistry_.getFlowMeta(flowId);
        auto it = cachedFlowValues_.find(m.kernelIndex);
        const size_t slot = m.rowInKernel * kNumFlowAmountFields + static_cast<size_t>(field);
        if (it == cachedFlowValues_.end() || slot >= it->second.size())
            return m.recordingValue[static_cast<size_t>(field)];
        return it->second[slot];
    }


    //! Replayed values of one amount field, parallel to getAllFlowIds().
    std::vector<double> getFlowValues(
        FlowAmountField field = FlowAmountField::PresentValueBase) const {
        requirePerFlow("getFlowValues");
        std::vector<double> out;
        out.reserve(cashflowRegistry_.flowCount());
        for (FlowId id : cashflowRegistry_.getAllFlowIds()) out.push_back(getFlowValue(id, field));
        return out;
    }

    //! Replayed values for a chosen subset, parallel to flowIds.
    std::vector<double> getFlowValues(const std::vector<FlowId>& flowIds,
                                      FlowAmountField field) const {
        requirePerFlow("getFlowValues");
        std::vector<double> out;
        out.reserve(flowIds.size());
        for (FlowId id : flowIds) out.push_back(getFlowValue(id, field));
        return out;
    }

    //! What this backend supplies (markable flows, guaranteed fields, id).
    CashflowCapabilities cashflowCapabilities() const {
        return kernels_.empty() ? CashflowCapabilities{}
                                : kernels_.front()->cashflowCapabilities();
    }

    //! Active->passive conversions summed over every recorded kernel.
    //!
    //! Summed, not taken from the first kernel: each addTrades() records its own
    //! tape, so a book that recorded cleanly in kernel 0 and badly in kernel 3
    //! must not read as clean. See the note on the concept requirement in
    //! CashflowBackend.hpp for why this number is worth asserting on -- both
    //! things it detects are silent at t0 and wrong afterwards.
    //!
    //! This is a RECORD-TIME property. It does not change on a market tick, so
    //! read it once after addTrades() rather than per calculate().
    size_t passiveConversionCount() const {
        size_t n = 0;
        for (const auto& k : kernels_) {
            if (k) n += k->passiveConversionCount();
        }
        return n;
    }

    //! Where the conversions are, concatenated over kernels. Empty when clean.
    //!
    //! Kernel-prefixed because a multi-kernel book gives the same file:line
    //! twice otherwise, and which recording it came from is the part that tells
    //! you which trades to look at.
    std::string passiveConversionLocations() const {
        std::string out;
        for (size_t i = 0; i < kernels_.size(); ++i) {
            if (!kernels_[i]) continue;
            const std::string& s = kernels_[i]->passiveConversionLocations();
            if (s.empty()) continue;
            out += "kernel " + std::to_string(i) + ":\n" + s;
        }
        return out;
    }

    //! Aggregate by scope / flow type / currency. Cheap at either detail level:
    //! O(groups), not O(flows) - it rolls up accumulators filled during replay.
    std::vector<CashflowAggregate> getCashflowAggregates(
        const CashflowAggregationSpec& spec = {}) const {
        if (lastCashflowDetail_ == CashflowDetail::None) {
            throw std::runtime_error(
                "AADCPricingWorkerT::getCashflowAggregates: no cashflow results "
                "(calculate() ran with cashflowDetail=None)");
        }
        return rollUpCashflowAggregates(spec);
    }

    //! Scope total in base currency. The direct analogue of getPriceByScope.
    //! Returns presentValueBase - the only field summable across currencies.
    double getCashflowPvBaseByScope(ScopeId scopeId) const {
        if (lastCashflowDetail_ == CashflowDetail::None) {
            throw std::runtime_error(
                "AADCPricingWorkerT::getCashflowPvBaseByScope: no cashflow results "
                "(calculate() ran with cashflowDetail=None)");
        }
        double total = 0.0;
        for (size_t g = 0; g < cashflowGroupDef_.size(); ++g) {
            if (cashflowGroupDef_[g][0] == static_cast<int32_t>(scopeId.value)) {
                total += cashflowAcc_[g * kCashflowAccSlots + 3];
            }
        }
        return total;
    }

    std::vector<SensitivityId> getSensitivityIdsForScope(ScopeId scopeId) const {
        auto it = scopeToSensitivityIds_.find(scopeId);
        if (it == scopeToSensitivityIds_.end()) {
            return {};
        }
        return std::vector<SensitivityId>(it->second.begin(), it->second.end());
    }

    //! Get scope-level sensitivity values as a vector
    /*!
     * Returns values in the same order as getSensitivityIdsForScope(scopeId).
     * IDs are stable between recalculations; only values change.
     */
    std::vector<double> getScopeSensitivityValues(ScopeId scopeId) const {
        if (scopesWithRisk_.empty()) {
            throw std::runtime_error("AADCPricingWorkerT::getScopeSensitivityValues: calculate() with computeRisk=true must be called first");
        }
        if (scopesWithRisk_.count(scopeId) == 0) {
            if (scopeRegistry_.hasScope(scopeId)) {
                throw std::runtime_error("AADCPricingWorkerT::getScopeSensitivityValues: scope not included in last calculate()");
            }
            throw std::runtime_error("AADCPricingWorkerT::getScopeSensitivityValues: unknown scope ID " + std::to_string(scopeId.value));
        }

        auto ids = getSensitivityIdsForScope(scopeId);
        std::vector<double> result;
        result.reserve(ids.size());

        auto cacheIt = cachedScopeSensitivities_.find(scopeId);
        for (SensitivityId sensiId : ids) {
            double val = 0.0;
            if (cacheIt != cachedScopeSensitivities_.end()) {
                auto valIt = cacheIt->second.find(sensiId);
                if (valIt != cacheIt->second.end()) {
                    val = valIt->second;
                }
            }
            result.push_back(val);
        }
        return result;
    }

    //! Get bucket IDs relevant to a scope
    /*!
     * Derived from the scope's sensitivity→bucket mappings.
     * Order is stable (sorted by BucketId).
     */
    std::vector<BucketId> getScopeBucketIds(ScopeId scopeId) const {
        auto sensiIds = getSensitivityIdsForScope(scopeId);
        std::set<BucketId> bucketSet;
        for (SensitivityId sensiId : sensiIds) {
            auto buckets = sensitivityRegistry_.getBucketsForSensitivity(sensiId);
            bucketSet.insert(buckets.begin(), buckets.end());
        }
        return std::vector<BucketId>(bucketSet.begin(), bucketSet.end());
    }

    //! Get scope-level bucket values as a vector
    /*!
     * Returns values in the same order as getScopeBucketIds(scopeId).
     */
    std::vector<double> getScopeBucketValues(ScopeId scopeId) const {
        if (scopesWithRisk_.empty()) {
            throw std::runtime_error("AADCPricingWorkerT::getScopeBucketValues: calculate() with computeRisk=true must be called first");
        }
        if (scopesWithRisk_.count(scopeId) == 0) {
            if (scopeRegistry_.hasScope(scopeId)) {
                throw std::runtime_error("AADCPricingWorkerT::getScopeBucketValues: scope not included in last calculate()");
            }
            throw std::runtime_error("AADCPricingWorkerT::getScopeBucketValues: unknown scope ID " + std::to_string(scopeId.value));
        }

        // Aggregate sensitivities into buckets
        auto sensiIds = getSensitivityIdsForScope(scopeId);
        auto sensiValues = getScopeSensitivityValues(scopeId);
        auto bucketIds = getScopeBucketIds(scopeId);

        std::unordered_map<BucketId, double> bucketAccum;
        for (size_t i = 0; i < sensiIds.size(); ++i) {
            auto buckets = sensitivityRegistry_.getBucketsForSensitivity(sensiIds[i]);
            for (BucketId bid : buckets) {
                bucketAccum[bid] += sensiValues[i];
            }
        }

        std::vector<double> result;
        result.reserve(bucketIds.size());
        for (BucketId bucketId : bucketIds) {
            auto it = bucketAccum.find(bucketId);
            result.push_back(it != bucketAccum.end() ? it->second : 0.0);
        }
        return result;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade-Level Sensitivity Results
    // ═══════════════════════════════════════════════════════════════════

    //! Get sensitivity IDs relevant to a trade
    std::vector<SensitivityId> getSensitivityIdsForTrade(TradeId tradeId) const {
        auto it = tradeToSensitivityIds_.find(tradeId);
        if (it == tradeToSensitivityIds_.end()) {
            throw std::runtime_error("AADCPricingWorkerT::getSensitivityIdsForTrade: unknown trade ID " + std::to_string(tradeId.value));
        }
        return std::vector<SensitivityId>(it->second.begin(), it->second.end());
    }

    //! Get trade-level sensitivity values as a vector
    /*!
     * Returns values in the same order as getSensitivityIdsForTrade(tradeId).
     */
    std::vector<double> getTradeSensitivityValues(TradeId tradeId) const {
        if (!anyTradeRisk_) {
            throw std::runtime_error("AADCPricingWorkerT::getTradeSensitivityValues: calculate() with tradeLevelRisk=true must be called first");
        }
        if (!tradeHasRisk(tradeId)) {
            if (tradeRegistry_.hasTrade(tradeId)) {
                throw std::runtime_error("AADCPricingWorkerT::getTradeSensitivityValues: trade not included in last calculate()");
            }
            throw std::runtime_error("AADCPricingWorkerT::getTradeSensitivityValues: unknown trade ID " + std::to_string(tradeId.value));
        }

        auto ids = getSensitivityIdsForTrade(tradeId);
        std::vector<double> result;
        result.reserve(ids.size());

        const size_t slot = tradeSlotOf(tradeId);
        const double* row = (slot < tradeHasRisk_.size() && sensStride_)
                                ? tradeSensFlat_.data() + slot * sensStride_ : nullptr;
        for (SensitivityId sensiId : ids) {
            double val = 0.0;
            if (row) {
                auto it = sensitivitySlotOfId_.find(sensiId);
                if (it != sensitivitySlotOfId_.end() &&
                    static_cast<size_t>(it->second) < sensStride_)
                    val = row[it->second];
            }
            result.push_back(val);
        }
        return result;
    }

    //! Get bucket IDs relevant to a trade
    std::vector<BucketId> getTradeBucketIds(TradeId tradeId) const {
        auto sensiIds = getSensitivityIdsForTrade(tradeId);
        std::set<BucketId> bucketSet;
        for (SensitivityId sensiId : sensiIds) {
            auto buckets = sensitivityRegistry_.getBucketsForSensitivity(sensiId);
            bucketSet.insert(buckets.begin(), buckets.end());
        }
        return std::vector<BucketId>(bucketSet.begin(), bucketSet.end());
    }

    //! Get trade-level bucket values as a vector
    std::vector<double> getTradeBucketValues(TradeId tradeId) const {
        if (!anyTradeRisk_) {
            throw std::runtime_error("AADCPricingWorkerT::getTradeBucketValues: calculate() with tradeLevelRisk=true must be called first");
        }
        if (!tradeHasRisk(tradeId)) {
            if (tradeRegistry_.hasTrade(tradeId)) {
                throw std::runtime_error("AADCPricingWorkerT::getTradeBucketValues: trade not included in last calculate()");
            }
            throw std::runtime_error("AADCPricingWorkerT::getTradeBucketValues: unknown trade ID " + std::to_string(tradeId.value));
        }

        auto sensiIds = getSensitivityIdsForTrade(tradeId);
        auto sensiValues = getTradeSensitivityValues(tradeId);
        auto bucketIds = getTradeBucketIds(tradeId);

        std::unordered_map<BucketId, double> bucketAccum;
        for (size_t i = 0; i < sensiIds.size(); ++i) {
            auto buckets = sensitivityRegistry_.getBucketsForSensitivity(sensiIds[i]);
            for (BucketId bid : buckets) {
                bucketAccum[bid] += sensiValues[i];
            }
        }

        std::vector<double> result;
        result.reserve(bucketIds.size());
        for (BucketId bucketId : bucketIds) {
            auto it = bucketAccum.find(bucketId);
            result.push_back(it != bucketAccum.end() ? it->second : 0.0);
        }
        return result;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Result Storage
    // ═══════════════════════════════════════════════════════════════════

    //! Set result storage backend (nullptr to disable)
    void setResultStorage(std::shared_ptr<ResultStorage> storage) {
        resultStorage_ = std::move(storage);
    }

    //! Get current result storage backend
    std::shared_ptr<ResultStorage> getResultStorage() const {
        return resultStorage_;
    }

    //! Push cached results to the result storage backend
    void storeResults(const CalculateOptions& options) {
        if (!resultStorage_) return;
        if (!hasCalculated_) return;

        // Same resolution calculate() used, DE-DUPLICATED. This built its own
        // undeduplicated copy: a repeated scope id pushed the cashflow
        // aggregates twice per tick (measured aggregatePushCount 2 where 1 was
        // expected), which breaks the pack-not-tick contract
        // CashflowTest.SchemaPushedOncePerPackNotPerTick pins and is a
        // duplicated write per duplicate per tick against Hazelcast. The scope
        // NPV and sensitivity stores are idempotent assignments and survived it,
        // which is why only the counted one showed.
        const std::vector<ScopeId> targetScopes = resolveTargetScopes(options);

        resultStorage_->beginStore(options.calculationId);

        for (ScopeId scopeId : targetScopes) {
            // Scope NPV
            if (scopesWithPrices_.count(scopeId)) {
                auto it = cachedScopePrices_.find(scopeId);
                double npv = (it != cachedScopePrices_.end()) ? it->second : 0.0;
                resultStorage_->storeScopeNpv(scopeId, npv);
            }

            // Scope-level bucketed sensitivities
            if (options.computeRisk && scopesWithRisk_.count(scopeId)) {
                auto bucketIds = getScopeBucketIds(scopeId);
                if (!bucketIds.empty()) {
                    auto bucketValues = getScopeBucketValues(scopeId);
                    resultStorage_->storeScopeBucketedSensitivities(scopeId, bucketIds, bucketValues);
                }

                // Scope-level per-input sensitivities (only if storeSensitivities=true)
                if (options.storeSensitivities) {
                    auto sensiIds = getSensitivityIdsForScope(scopeId);
                    auto sensiValues = getScopeSensitivityValues(scopeId);
                    resultStorage_->storeScopeSensitivities(scopeId, sensiIds, sensiValues);
                }
            }

        }

        // Trade-level data: grouped by kernel pack (not by scope)
        if (options.tradeLevel || options.tradeLevelRisk) {
            // Determine target trades (from target scopes)
            std::unordered_set<TradeId> targetTrades;
            for (ScopeId scopeId : targetScopes) {
                auto tradeIds = scopeRegistry_.getTradesInScope(scopeId);
                targetTrades.insert(tradeIds.begin(), tradeIds.end());
            }

            // Iterate per kernel
            for (size_t k = 0; k < kernels_.size(); ++k) {
                auto& kernel = kernels_[k];

                // Collect trades for this kernel that are in target scopes
                std::vector<TradeId> packTradeIds;
                tradeRegistry_.forEachTrade([&](TradeId tradeId, const TradeInfo& info) {
                    if (info.kernelIndex == k && targetTrades.count(tradeId)) {
                        packTradeIds.push_back(tradeId);
                    }
                });

                if (packTradeIds.empty()) continue;

                int64_t packId = static_cast<int64_t>(k);

                // Trade-level NPVs
                if (options.tradeLevel) {
                    std::vector<double> npvs;
                    npvs.reserve(packTradeIds.size());
                    for (TradeId tid : packTradeIds) {
                        const size_t slot = tradeSlotOf(tid);
                        npvs.push_back(slot < tradePriceFlat_.size() && tradeHasPrice_[slot]
                                           ? tradePriceFlat_[slot] : 0.0);
                    }
                    resultStorage_->storeTradeNpvs(packId, packTradeIds, npvs);
                }

                // Trade-level bucketed sensitivities
                if (options.tradeLevelRisk) {
                    // Collect bucket IDs from the kernel's sensitivities
                    std::set<BucketId> bucketSet;
                    for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                        const std::string& name = kernel->market_inputs[i].first;
                        SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(name);
                        if (sensiId != SensitivityId()) {
                            auto buckets = sensitivityRegistry_.getBucketsForSensitivity(sensiId);
                            bucketSet.insert(buckets.begin(), buckets.end());
                        }
                    }
                    std::vector<BucketId> bucketIds(bucketSet.begin(), bucketSet.end());

                    if (!bucketIds.empty()) {
                        std::vector<double> matrix(packTradeIds.size() * bucketIds.size(), 0.0);

                        for (size_t row = 0; row < packTradeIds.size(); ++row) {
                            TradeId tid = packTradeIds[row];
                            if (!tradeHasRisk(tid)) continue;

                            auto tradeBucketIds = getTradeBucketIds(tid);
                            auto tradeBucketValues = getTradeBucketValues(tid);

                            std::unordered_map<BucketId, double> tradeBucketMap;
                            for (size_t j = 0; j < tradeBucketIds.size(); ++j) {
                                tradeBucketMap[tradeBucketIds[j]] = tradeBucketValues[j];
                            }

                            for (size_t col = 0; col < bucketIds.size(); ++col) {
                                auto it = tradeBucketMap.find(bucketIds[col]);
                                if (it != tradeBucketMap.end()) {
                                    matrix[row * bucketIds.size() + col] = it->second;
                                }
                            }
                        }

                        resultStorage_->storeTradeBucketedSensitivities(packId, packTradeIds, bucketIds, matrix);
                    }

                    // Trade-level per-input sensitivities
                    if (options.storeSensitivities) {
                        // Collect sensitivity IDs from the kernel's market inputs
                        std::vector<SensitivityId> sensiIds;
                        for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                            const std::string& name = kernel->market_inputs[i].first;
                            SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(name);
                            if (sensiId != SensitivityId()) {
                                sensiIds.push_back(sensiId);
                            }
                        }

                        if (!sensiIds.empty()) {
                            std::vector<double> matrix(packTradeIds.size() * sensiIds.size(), 0.0);

                            for (size_t row = 0; row < packTradeIds.size(); ++row) {
                                TradeId tid = packTradeIds[row];
                                if (!tradeHasRisk(tid)) continue;

                                auto tradeSensiIds = getSensitivityIdsForTrade(tid);
                                auto tradeSensiValues = getTradeSensitivityValues(tid);

                                std::unordered_map<SensitivityId, double> tradeSensiMap;
                                for (size_t j = 0; j < tradeSensiIds.size(); ++j) {
                                    tradeSensiMap[tradeSensiIds[j]] = tradeSensiValues[j];
                                }

                                for (size_t col = 0; col < sensiIds.size(); ++col) {
                                    auto it = tradeSensiMap.find(sensiIds[col]);
                                    if (it != tradeSensiMap.end()) {
                                        matrix[row * sensiIds.size() + col] = it->second;
                                    }
                                }
                            }

                            resultStorage_->storeTradeSensitivities(packId, packTradeIds, sensiIds, matrix);
                        }
                    }
                }
            }
        }

        // Store name metadata
        {
            std::vector<std::pair<ScopeId, std::string>> scopeNames;
            for (ScopeId sid : scopeRegistry_.getAllScopeIds()) {
                scopeNames.emplace_back(sid, scopeRegistry_.getScopeStringId(sid));
            }

            std::vector<std::pair<BucketId, std::string>> bucketNames;
            for (BucketId bid : sensitivityRegistry_.getAllBucketIds()) {
                bucketNames.emplace_back(bid, sensitivityRegistry_.getBucketName(bid));
            }

            std::vector<std::pair<SensitivityId, std::string>> sensitivityNames;
            for (SensitivityId sid : sensitivityRegistry_.getAllSensitivityIds()) {
                sensitivityNames.emplace_back(sid, sensitivityRegistry_.getSensitivityName(sid));
            }

            std::vector<std::pair<TradeId, std::string>> tradeNames;
            std::vector<std::pair<TradeId, std::vector<ScopeId>>> tradeScopes;
            for (TradeId tid : tradeRegistry_.getAllTradeIds()) {
                tradeNames.emplace_back(tid, tradeRegistry_.getTradeStringId(tid));
                tradeScopes.emplace_back(tid, tradeRegistry_.getScopesForTrade(tid));
            }

            resultStorage_->storeNameMappings(scopeNames, bucketNames, sensitivityNames, tradeNames, tradeScopes);
        }

        // P&L, when the tick computed it. Pushed as parallel vectors so a
        // backend writes one row per scope without re-deriving the order.
        if (options.storePnl && !pnlScopeOrder_.empty()) {
            std::vector<ScopeId> ids;
            std::vector<PnlAggregate> aggs;
            ids.reserve(pnlScopeOrder_.size());
            aggs.reserve(pnlScopeOrder_.size());
            for (ScopeId sid : pnlScopeOrder_) {
                auto it = pnlAggregates_.find(sid);
                if (it == pnlAggregates_.end()) continue;
                ids.push_back(sid);
                aggs.push_back(it->second);
            }
            resultStorage_->storePnlAggregates(options.calculationId, ids, aggs);
        }

        resultStorage_->storeTimings(lastCalcStartMs_, lastPricingEndMs_);
        // ── Cashflows ────────────────────────────────────────────────────
        // Aggregates are the fast-path payload. Per-flow value vectors go only
        // when PerFlow was actually computed. The schema was pushed once at
        // registration -- never here.
        if (options.storeCashflows && lastCashflowDetail_ != CashflowDetail::None &&
            cashflowRegistry_.flowCount() > 0) {
            for (ScopeId scopeId : targetScopes) {
                CashflowAggregationSpec spec; spec.scopeIds = {scopeId};
                resultStorage_->storeCashflowAggregates(scopeId, rollUpCashflowAggregates(spec));
            }
            if (lastCashflowDetail_ == CashflowDetail::PerFlow) {
                for (size_t k = 0; k < kernelFlowIds_.size(); ++k) {
                    if (kernelFlowIds_[k].empty()) continue;
                    std::vector<double> a, pv, pvb;
                    for (FlowId fid : kernelFlowIds_[k]) {
                        a.push_back(getFlowValue(fid, FlowAmountField::Amount));
                        pv.push_back(getFlowValue(fid, FlowAmountField::PresentValue));
                        pvb.push_back(getFlowValue(fid, FlowAmountField::PresentValueBase));
                    }
                    resultStorage_->storeCashflowValues(static_cast<int64_t>(k), a, pv, pvb);
                }
            }
        }

        resultStorage_->endStore();
    }

    // ═══════════════════════════════════════════════════════════════════
    // Kernel Access
    // ═══════════════════════════════════════════════════════════════════

    //! Get number of recorded kernels
    size_t numKernels() const { return kernels_.size(); }

    //! Get kernel by index
    const KernelPtr& getKernel(size_t index) const {
        if (index >= kernels_.size()) {
            throw std::runtime_error("AADCPricingWorkerT::getKernel: index out of range");
        }
        return kernels_[index];
    }

    //! Get all kernels
    const std::vector<KernelPtr>& getKernels() const { return kernels_; }

    // ═══════════════════════════════════════════════════════════════════
    // Configuration Access
    // ═══════════════════════════════════════════════════════════════════

    //! Get the config
    const std::shared_ptr<ConfigT>& config() const { return config_; }

    // ═══════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════

    //! Get total number of trades (including cancelled)
    size_t totalTradeCount() const { return tradeRegistry_.totalCount(); }

    //! Get number of active trades
    size_t activeTradeCount() const { return tradeRegistry_.activeCount(); }

    //! Get number of registered scopes
    size_t scopeCount() const { return scopeRegistry_.totalCount(); }

protected:
    // ─────────────────────────────────────────────────────────────────
    // Helper Methods
    // ─────────────────────────────────────────────────────────────────

    //! Run body(0..nItems-1) over the configured thread count, one KERNEL
    //! work item per call.
    /*! Dynamically scheduled through one atomic counter rather than split into
        contiguous blocks up front. Kernels are not equal-cost -- a pack with a
        Bermudan on it walks a far longer tape than a pack of FX forwards -- and
        a static split leaves the thread that drew the fat kernels running alone
        at the end. Which thread draws which item does NOT affect the numbers:
        every result slot is written by exactly one item, and the one shared
        accumulator (scope sensitivities) is folded afterwards in a fixed order.

        The calling thread runs as worker 0 instead of blocking on join, so
        threads=1 spawns nothing at all and costs one branch over the old loop.

        Exceptions are captured per thread and rethrown after the join --
        letting one escape a std::thread would call std::terminate, and
        getTradeInfo() does throw. */
    //! Threads that would actually be started for nItems work items.
    size_t effectiveThreadCount(size_t nItems) const {
        const size_t n = configuredThreadCount();
        return n > nItems ? nItems : n;
    }

    //! The configured width, resolved but not capped by the item count.
    /*! NOT used to size the pool -- see ensureThreadPool for why that was tried
        and reverted. Kept because effectiveThreadCount is defined in terms of
        it. */
    size_t configuredThreadCount() const {
        size_t n = riskThreadCount_;
        if (n == 0) n = std::thread::hardware_concurrency();
        if (n == 0) n = 1;
        return n;
    }

    //! Seed vector for one (kernel, scope) reverse: this kernel's trades that
    //! belong to `scopeId` carry their weight, everything else is zero.
    /*! Only THIS kernel's trades are consulted, not every trade in the book --
        see kernelToTrades_ for what scanning the whole registry used to cost.
        Zeroes the buffer first so callers can reuse one allocation across the
        scopes of a kernel. */
    void buildScopeSeeds(size_t kernelIndex, ScopeId scopeId, std::vector<double>& seeds) const {
        std::fill(seeds.begin(), seeds.end(), 0.0);
        if (kernelIndex >= kernelToTrades_.size()) return;
        for (TradeId tid : kernelToTrades_[kernelIndex]) {
            const auto& info = tradeRegistry_.getTradeInfo(tid);
            for (ScopeId sid : info.scopeIds) {
                if (sid == scopeId) {
                    seeds[info.outputIndex] = info.weight;
                    break;
                }
            }
        }
    }

    //! Price the freshly recorded kernel and keep each trade's NPV as its
    //! inception mark.
    /*! Free of a market update by construction: the workspace still holds the
        values the tape was recorded against, so one forward replays the trade at
        exactly the market it was booked on. That is the definition of the
        day-1 mark -- taking it from a later tick would fold market movement into
        the markup.

        One forward per kernel, only at add time. At 10 trades/kernel that is
        ~1/10th of a forward per trade against a recording cost measured in
        hundreds of microseconds per trade, so it does not move day-opening. */
    void capturePnlInceptionMarks(const KernelPtr& kernel,
                                  const std::vector<TradeId>& ids) {
        if (!capturePnlInception_ || ids.empty()) return;
        std::vector<double> pv;
        try {
            // The workspace does NOT hold the recorded input values after
            // stopRecording -- measured: replaying without priming returned the
            // notional, not the NPV. Prime from the consolidated registry, the
            // same way calculate()'s forward pass does, so the mark is the
            // trade's price at the market prevailing when it was booked.
            const size_t kernelIndex = kernels_.size() - 1;
            if (kernelIndex < kernelInputToConsolidated_.size()) {
                const auto& mapping = kernelInputToConsolidated_[kernelIndex];
                for (size_t i = 0; i < kernel->market_inputs.size() && i < mapping.size(); ++i)
                    kernel->setInputValue(i, marketInputRegistry_.computeKernelValue(mapping[i]));
            }
            pv = kernel->runForward();
        } catch (...) {
            // A kernel that cannot price has no inception mark. Those trades
            // fall through to tradesMissingBaseline rather than taking a wrong
            // one -- the report says "unknown", which is recoverable, instead of
            // quietly booking a fabricated day-1 P&L, which is not.
            return;
        }
        for (TradeId id : ids) {
            const auto& info = tradeRegistry_.getTradeInfo(id);
            if (info.outputIndex < pv.size()) pnlInception_[id] = pv[info.outputIndex];
        }
    }


    //! The mark a trade's P&L is measured from: its SOD baseline if it existed
    //! at start of day, otherwise the inception mark from when it was booked.
    double pnlReferenceMark(TradeId tradeId) const {
        const auto& sod = pnlBaselines_[static_cast<size_t>(PnlBaselineKind::StartOfDay)];
        auto it = sod.find(tradeId);
        if (it != sod.end()) return it->second;
        auto inc = pnlInception_.find(tradeId);
        return inc != pnlInception_.end() ? inc->second : 0.0;
    }

    //! Difference current per-trade PVs against the stored baselines, per scope.
    /*! Reads the SAME dense slots getPrices() reads, so P&L cannot disagree with
        the trade NPVs or (by the cashflow identity) the cashflow report.

        CANCELLED TRADES ARE SKIPPED ENTIRELY, not carried at weight 0. Both are
        defensible and they differ: skipping makes the dailyPnl change equal the
        NEGATIVE OF THE CANCELLED TRADE'S OWN DAILY P&L, while a weight-0 carry
        would leave -baseline behind and make the change equal -current. The
        design's acceptance criterion 3 specifies the former, and it matches the
        cashflow view, which also drops a weight-0 trade's flows -- so the two
        reports move by the same `current` delta, which is the property that
        makes them reconcilable. */
    void rollUpPnlAggregates(const std::vector<ScopeId>& targetScopes) {
        pnlAggregates_.clear();
        pnlScopeOrder_ = targetScopes;

        const auto& sod = pnlBaselines_[static_cast<size_t>(PnlBaselineKind::StartOfDay)];
        const auto& me  = pnlBaselines_[static_cast<size_t>(PnlBaselineKind::MonthEnd)];
        const auto& ye  = pnlBaselines_[static_cast<size_t>(PnlBaselineKind::YearEnd)];

        for (ScopeId scopeId : targetScopes) {
            PnlAggregate agg;
            for (TradeId tradeId : scopeRegistry_.getTradesInScope(scopeId)) {
                const auto& info = tradeRegistry_.getTradeInfo(tradeId);
                // CANCELLED = erroneous booking. It leaves the report entirely:
                // nothing to `current`, nothing to any P&L line. Not close-out
                // accounting -- see PnlAggregate for why the two differ.
                if (info.cancelled || info.weight == 0.0) continue;

                const size_t slot = info.denseSlot;
                if (slot >= tradePriceFlat_.size() || !tradeHasPrice_[slot]) continue;
                const double cur = tradePriceFlat_[slot];
                agg.current += cur;

                auto itSod = sod.find(tradeId);
                if (itSod != sod.end()) {
                    // ── Present at start of day: pure market P&L ────────────
                    agg.dailyPnl += cur - itSod->second;
                    auto itMe = me.find(tradeId);
                    agg.mtdPnl += cur - (itMe != me.end() ? itMe->second : itSod->second);
                    auto itYe = ye.find(tradeId);
                    agg.ytdPnl += cur - (itYe != ye.end() ? itYe->second : itSod->second);
                    continue;
                }

                auto itInc = pnlInception_.find(tradeId);
                if (itInc == pnlInception_.end()) {
                    // No mark of any kind. Its P&L is unknown, so it is NOT
                    // guessed at -- it is counted and named.
                    ++agg.tradesMissingBaseline;
                    continue;
                }

                // ── Booked intraday: split day-1 markup from market move ────
                const double dayOne = itInc->second;
                const double moved  = cur - dayOne;
                agg.inceptionPnl += dayOne;
                agg.newTradePnl  += moved;
                agg.dailyPnl     += moved;
                agg.mtdPnl       += moved;
                agg.ytdPnl       += moved;
            }
            pnlAggregates_[scopeId] = agg;
        }
    }

    //! Which scopes a request targets: all of them, or the caller's list.
    /*! DE-DUPLICATED, keeping first-appearance order. A repeated scope id was
        accumulated twice: scope SENSITIVITIES doubled (measured 60,023 ->
        120,046 for scopeIds={S,S}) while getPriceByScope was unaffected,
        because the price is an assignment and the sensitivities are a +=. So
        the two disagreed for the same tick.

        It also broke the bitwise-vs-serial guarantee: srWork gets one run of
        entries per occurrence, and the threaded merge folds each run separately
        while the serial path builds one long chain -- different association,
        different last bits. Only NON-ADJACENT duplicates diverged, which is
        exactly the case a caller is most likely to produce by concatenating two
        scope lists.

        Shared by calculate() and storeResults() because they had drifted:
        deduplicating one of them left the other pushing cashflow aggregates
        once per duplicate. Nothing downstream assumes positional
        correspondence with options.scopeIds, and mergeScopeRiskStage's single
        moving cursor actually REQUIRES the uniqueness this gives it. */
    std::vector<ScopeId> resolveTargetScopes(const CalculateOptions& options) const {
        if (options.scopeIds.empty()) return scopeRegistry_.getAllScopeIds();

        std::vector<ScopeId> targetScopes;
        targetScopes.reserve(options.scopeIds.size());
        std::unordered_set<ScopeId> seenScope;
        for (ScopeId sid : options.scopeIds)
            if (seenScope.insert(sid).second) targetScopes.push_back(sid);
        return targetScopes;
    }

    template<typename F>
    void parallelOverKernels(size_t nItems, F&& body) {
        const size_t nThreads = effectiveThreadCount(nItems);

        if (nThreads <= 1) {
            // NOT a bare loop. A bare loop propagates the first throw and skips
            // every later item, so the kernels after a bad one are silently not
            // priced and a caller sees one failure where there were several --
            // and width 1 is the DEFAULT, so that was the shipped behaviour.
            // runSerial runs every item and reports through the same code the
            // pool does, which is what makes "results independent of thread
            // count" true of the error channel too.
            KernelThreadPool::runSerial(nItems, body);
            return;
        }

        // PERSISTENT workers. These used to be spawned and joined here, once
        // per phase and so three times per calculate(). At ~2.7us of work per
        // kernel that spawn tax dominated: 16 threads made the forward pass
        // 0.63x of serial. The pool is built once and parked between phases;
        // the scheduling contract (dynamic, one atomic counter, caller runs as
        // worker 0) is unchanged, so the numbers are unchanged.
        ensureThreadPool(nThreads);
        threadPool_->run(nItems, body);
    }

    //! Build (or rebuild) the pool for this phase's width.
    /*! Sized on effectiveThreadCount(nItems), i.e. CAPPED BY THE ITEM COUNT.
        Sizing it on the uncapped configured width instead was tried, to stop a
        phase with fewer kernels than threads rebuilding the pool. MEASURED, it
        is a pessimisation -- a wide pool waking for a small phase costs far
        more than the rebuild it avoids, because every worker still takes the
        mutex to decrement `remaining_`, every phase, forever:

            width | us/phase, 2 items | us/phase, 16 items
                1 |               4.6 |               14.1
                2 |               9.2 |               12.2
                8 |              36.5 |               26.1
               32 |             131.9 |               86.5

        A 2-item phase on a width-8 pool costs 8x the serial path. And the
        rebuild it was meant to avoid does not fire on the shape that matters:
        with kernels >> threads every phase is capped at the configured width
        anyway, so the two sizings are identical there. They differ only for
        tiny books -- where this one is faster.

        Build into a local first: reset()-then-construct would leave
        threadPool_ null if the ctor throws (std::thread can throw
        system_error under resource exhaustion), destroying a working pool to
        service a request that failed. */
    void ensureThreadPool(size_t width) {
        if (threadPool_ && threadPool_->size() == width) return;
        auto fresh = std::make_unique<KernelThreadPool>(width);
        threadPool_ = std::move(fresh);
    }

    //! Dense 0..N-1 numbering of the registered sensitivities.
    /*! Rebuilt only when the registry grew -- getAllSensitivityIds() sorts, and
        paying O(n log n) on every tick for a table that only changes at
        addTrades() time would be a new per-tick cost in the name of removing
        one. */
    void buildSensitivitySlots() {
        if (sensitivitySlotToId_.size() == sensitivityRegistry_.sensitivityCount()) return;
        sensitivitySlotToId_ = sensitivityRegistry_.getAllSensitivityIds();
        sensitivitySlotOfId_.clear();
        sensitivitySlotOfId_.reserve(sensitivitySlotToId_.size() * 2);
        for (size_t s = 0; s < sensitivitySlotToId_.size(); ++s) {
            sensitivitySlotOfId_.emplace(sensitivitySlotToId_[s], static_cast<int32_t>(s));
        }
    }

    //! kernel market-input index -> sensitivity slot, or -1 for "not registered".
    /*! Resolving the name once per kernel instead of once per reverse is what
        makes the per-trade loop cheap; it is also what lets the scope merge run
        on an array index instead of a hash probe. buildSensitivitySlots() must
        have run first. */
    //! Size the dense per-trade tables to the current book, and zero them.
    /*! memset over contiguous memory, in place of destroying and rebuilding a
        million hash maps. Grows only when trades were added since last tick. */
    void resetTradeTables(bool wantPrices, bool wantRisk) {
        const size_t n = tradeRegistry_.totalCount();

        // VALIDITY FLAGS ARE CLEARED UNCONDITIONALLY. Every read of a value
        // table is gated on its flag, so clearing the flags is what makes last
        // tick's numbers unreachable. Skipping this when a report was not
        // requested is exactly the bug it looks like: calculate(tradeLevel) ->
        // move the market -> calculate(!tradeLevel) -> getPrice() would hand
        // back the PRE-MOVE price, silently, where it used to throw. The old
        // map-based code got this right by clear()ing unconditionally.
        // These are one byte per trade; the expensive arrays below are not.
        tradeHasPrice_.assign(n, 0);
        tradeHasRisk_.assign(n, 0);
        anyTradePrice_ = false;
        anyTradeRisk_ = false;

        // Value arrays are sized only when the report is actually asked for --
        // tradeSensFlat_ is n * stride, which is ~744 MB at 1M trades and 93
        // sensitivities, and there is no reason to touch it for a price-only
        // tick. Nothing can read them while their flags are clear.
        if (wantPrices) tradePriceFlat_.assign(n, 0.0);
        if (wantRisk) {
            sensStride_ = sensitivitySlotToId_.size();
            tradeSensFlat_.assign(n * sensStride_, 0.0);
        }
    }

    //! Dense slot of a trade, or npos when unknown.
    size_t tradeSlotOf(TradeId id) const {
        if (!tradeRegistry_.hasTrade(id)) return static_cast<size_t>(-1);
        return tradeRegistry_.getTradeInfo(id).denseSlot;
    }

    bool tradeHasRisk(TradeId id) const {
        const size_t s = tradeSlotOf(id);
        return s < tradeHasRisk_.size() && tradeHasRisk_[s] != 0;
    }

    std::vector<int32_t> kernelInputSlots(const KernelT& kernel) const {
        std::vector<int32_t> slots(kernel.market_inputs.size(), -1);
        for (size_t i = 0; i < kernel.market_inputs.size(); ++i) {
            SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(kernel.market_inputs[i].first);
            if (sensiId == SensitivityId()) continue;
            auto it = sensitivitySlotOfId_.find(sensiId);
            if (it != sensitivitySlotOfId_.end()) slots[i] = it->second;
        }
        return slots;
    }

    //! Fold the staged per-(kernel, scope) sensitivities into the scope totals.
    /*! THE POINT OF THIS FUNCTION IS THE ORDER, not the arithmetic. `work` was
        built scope-outer / ascending-kernel-inner -- precisely the traversal
        the single-threaded loop used -- and never reordered, so walking it
        front to back replays that traversal exactly: each scope total is the
        same sequence of float additions in the same sequence, and the answer
        does not move when the thread count does. Summing per-thread partials
        instead would be both faster and wrong: float addition is not
        associative, so the last bits of a scope delta would depend on how the
        scheduler happened to split the kernels on that particular tick.

        The running sums live in a dense array keyed by sensitivity slot rather
        than in the unordered_map directly, because this pass is serial and a
        hash probe per nonzero would put the whole single-threaded accumulation
        cost back on the critical path. Only slots that actually received a
        nonzero are written out, which preserves the old loop's `if (sens ==
        0.0) continue` key set exactly. */
    void mergeScopeRiskStage(
        const std::vector<ScopeId>& targetScopes,
        const std::vector<std::pair<size_t, ScopeId>>& work,
        const std::vector<std::vector<std::pair<uint32_t, double>>>& stage) {

        if (work.empty()) return;

        std::vector<double> dense(sensitivitySlotToId_.size(), 0.0);
        std::vector<char> seen(sensitivitySlotToId_.size(), 0);
        std::vector<uint32_t> touched;

        size_t e = 0;
        for (ScopeId scopeId : targetScopes) {
            touched.clear();
            // One scope's entries are contiguous because that is how they were
            // appended; no search and no per-kernel index is needed.
            for (; e < work.size() && work[e].second == scopeId; ++e) {
                for (const auto& entry : stage[e]) {
                    const uint32_t slot = entry.first;
                    if (!seen[slot]) { seen[slot] = 1; touched.push_back(slot); }
                    dense[slot] += entry.second;
                }
            }
            if (touched.empty()) continue;

            auto& scopeSensitivities = cachedScopeSensitivities_[scopeId];
            for (uint32_t slot : touched) {
                scopeSensitivities[sensitivitySlotToId_[slot]] += dense[slot];
                dense[slot] = 0.0;
                seen[slot] = 0;
            }
        }
    }

    //! Register the cashflow rows a kernel captured, then precompute the
    //! (scope, flowType, currency) grouping the ScopeOnly fast path uses.
    /*! Everything string-valued happens HERE, once. The tick loop then walks
     *  int32 indices only. Also pushes the static schema to ResultStorage - once
     *  per pack, never per tick. */
    void registerCashflowsFromKernel(const KernelPtr& kernel, size_t kernelIndex) {
        if (flowGroupKey_.size() <= kernelIndex) {
            flowGroupKey_.resize(kernelIndex + 1);
            flowGroupRow_.resize(kernelIndex + 1);
            flowGroupFlowIdx_.resize(kernelIndex + 1);
            flowGroupWeight_.resize(kernelIndex + 1);
            kernelFlowIds_.resize(kernelIndex + 1);
        }
        if (kernel->cashflow_meta.empty()) return;

        auto flowIds = cashflowRegistry_.registerFlowsFromKernel(
            kernel, kernelIndex,
            [this, kernelIndex](const std::string& sid) {
                // Resolve to a TradeId ONLY if that trade belongs to THIS kernel.
                //
                // registerTradesFromKernel() skips a string id it has already
                // seen, so re-adding the same trade in a second pack leaves it
                // owned by the first. Without the kernelIndex check the second
                // pack's rows still resolved -- to the FIRST pack's TradeId --
                // and the same economic flows were registered twice. Measured on
                // one bond added in two add_trades() calls: 4 flow rows instead
                // of 2, and the cashflow total came to 3,580,545 against a scope
                // NPV of 1,790,272, i.e. exactly double. NPV was right because
                // the trade table already de-duplicates; only the report doubled.
                if (!tradeRegistry_.hasTrade(sid)) return TradeId();
                const TradeId tid = tradeRegistry_.getTradeId(sid);
                if (tradeRegistry_.getTradeInfo(tid).kernelIndex != kernelIndex)
                    return TradeId();
                return tid;
            });
        kernelFlowIds_[kernelIndex] = flowIds;

        if (!kernel->cashflowsReconcileToNpv()) cashflowsReconcile_ = false;

        // One entry per (row, scope) pair. A trade in N scopes contributes to
        // all N groups - the same double-count-on-overlap semantics scope NPV
        // already has, simply precomputed.
        auto& keys = flowGroupKey_[kernelIndex];
        auto& rows = flowGroupRow_[kernelIndex];
        auto& fidx = flowGroupFlowIdx_[kernelIndex];
        // fidx too. Harmless while each index is registered once, but it
        // becomes live the moment a retry reuses kernelIndex: fidx then holds
        // stale entries indexing past the end of kernelFlowIds_[k].
        keys.clear(); rows.clear(); fidx.clear();
        for (size_t i = 0; i < flowIds.size(); ++i) {
            const FlowMeta& m = cashflowRegistry_.getFlowMeta(flowIds[i]);
            const auto& info = tradeRegistry_.getTradeInfo(m.tradeId);
            for (ScopeId s : info.scopeIds) {
                // Pay date is part of the key: the accumulator is a ladder at
                // native date granularity, which downstream buckets as it likes.
                std::array<int32_t, 4> def{{static_cast<int32_t>(s.value),
                                            m.flowTypeIdx, m.currencyIdx,
                                            m.payDateSerial}};
                auto it = cashflowGroupIndex_.find(def);
                int32_t g;
                if (it == cashflowGroupIndex_.end()) {
                    g = static_cast<int32_t>(cashflowGroupDef_.size());
                    cashflowGroupDef_.push_back(def);
                    cashflowGroupIndex_.emplace(def, g);
                } else {
                    g = it->second;
                }
                keys.push_back(g);
                // cashflow_meta row for accumulateCashflows()...
                rows.push_back(static_cast<int32_t>(m.rowInKernel));
                // ...and the compacted flow index for refreshFlowWeights().
                fidx.push_back(static_cast<int32_t>(i));
            }
        }

        // Grow the accumulators to match the group table.
        //
        // THIS MUST COME AFTER THE LOOP ABOVE, which is where cashflowGroupDef_
        // actually grows. An earlier version sized them before it, and therefore
        // to the OLD count, leaving the defect it was meant to fix fully live:
        // getCashflowAggregates() and getCashflowPvBaseByScope() loop over
        // cashflowGroupDef_.size() while indexing a shorter buffer. Measured
        // with MALLOC_PERTURB_=170 after addTrades/calculate/addTrades adding
        // two groups, the new groups' PresentValueBase read 7.04569804e-315 and
        // nan -- heap garbage, and silent without a hardened allocator.
        //
        // Zero-filled: the new groups hold nothing until the next calculate()
        // fills them, which is a correct answer rather than a stale one.
        cashflowAcc_.resize(cashflowGroupDef_.size() * kCashflowAccSlots, 0.0);
        cashflowCount_.resize(cashflowGroupDef_.size() * kCashflowCountSlots, 0);

        flowWeightsDirty_ = true;

        // STATIC schema push - once per pack. Pushed even if the tick loop only
        // ever sends aggregates, so a consumer that later wants per-flow detail
        // already has the row identities.
        if (resultStorage_) {
            std::vector<TradeId> tids; std::vector<int32_t> legs, cfNos, payDates, ftIdx, ccyIdx;
            tids.reserve(flowIds.size());
            for (FlowId fid : flowIds) {
                const FlowMeta& m = cashflowRegistry_.getFlowMeta(fid);
                tids.push_back(m.tradeId);
                legs.push_back(m.legOrdinal);
                cfNos.push_back(m.sequenceNo);
                payDates.push_back(m.payDateSerial);
                ftIdx.push_back(m.flowTypeIdx);
                ccyIdx.push_back(m.currencyIdx);
            }
            const auto caps = kernel->cashflowCapabilities();
            deferredStorage_.emplace_back(
                [this, kernelIndex, flowIds, tids, legs, cfNos, payDates, ftIdx, ccyIdx, caps]() {
                    resultStorage_->registerCashflowSchema(
                        static_cast<int64_t>(kernelIndex), flowIds, tids, legs, cfNos, payDates,
                        ftIdx, ccyIdx, cashflowRegistry_.flowTypes(), cashflowRegistry_.currencies(),
                        caps.backendId, caps.backendVersion);
                });
        }

        if (verbose_) std::cout << "AADCPricingWorkerT: Registered " << flowIds.size()
                  << " cashflow rows from kernel " << kernelIndex
                  << " into " << cashflowGroupDef_.size() << " groups" << std::endl;
    }

    //! Per-flow accessors must fail loudly rather than return stale or empty
    //! data - the same discipline getTradeSensitivityValues uses for
    //! tradeLevelRisk.
    void requirePerFlow(const char* who) const {
        if (lastCashflowDetail_ != CashflowDetail::PerFlow) {
            throw std::runtime_error(
                std::string("AADCPricingWorkerT::") + who +
                ": per-flow cashflow values not available (calculate() ran with "
                "cashflowDetail=ScopeOnly or None; use PerFlow)");
        }
    }

    //! Refresh the per-entry trade weights. Weights change (setTradeWeight,
    //! cancelTrades); the grouping does not, so only this is invalidated.
    void refreshFlowWeights() {
        for (size_t k = 0; k < flowGroupFlowIdx_.size(); ++k) {
            const auto& rows = flowGroupFlowIdx_[k];   // index into kernelFlowIds_, NOT the meta row
            auto& w = flowGroupWeight_[k];
            w.assign(rows.size(), 1.0);
            for (size_t e = 0; e < rows.size(); ++e) {
                const FlowMeta& m = cashflowRegistry_.getFlowMeta(kernelFlowIds_[k][rows[e]]);
                const auto& info = tradeRegistry_.getTradeInfo(m.tradeId);
                // Use the weight alone, exactly as runForward() does for trade
                // NPVs (cancelTrades sets weight 0.0). Consulting `cancelled`
                // as well would make restoreTrades() a no-op for cashflows.
                w[e] = info.weight;
            }
        }
        flowWeightsDirty_ = false;
    }

    //! Roll the finest accumulators up into the requested grouping. O(groups).
    std::vector<CashflowAggregate> rollUpCashflowAggregates(
        const CashflowAggregationSpec& spec) const {

        std::set<ScopeId> wanted(spec.scopeIds.begin(), spec.scopeIds.end());
        std::map<std::array<int32_t, 4>, CashflowAggregate> out;

        for (size_t g = 0; g < cashflowGroupDef_.size(); ++g) {
            const auto& def = cashflowGroupDef_[g];
            ScopeId sid(def[0]);
            if (!wanted.empty() && wanted.count(sid) == 0) continue;

            std::array<int32_t, 4> key{{spec.byScope    ? def[0] : -1,
                                        spec.byFlowType ? def[1] : -1,
                                        spec.byCurrency ? def[2] : -1,
                                        spec.byPayDate  ? def[3] : 0}};
            auto& a = out[key];
            a.scopeId  = spec.byScope    ? sid : ScopeId();
            a.flowType = spec.byFlowType ? cashflowRegistry_.flowTypeName(def[1]) : std::string();
            a.currency = spec.byCurrency ? cashflowRegistry_.currencyName(def[2]) : std::string();
            a.payDateSerial = spec.byPayDate ? def[3] : 0;
            a.inflowAmount     += cashflowAcc_[g * kCashflowAccSlots + 0];   // gross in
            a.outflowAmount    += cashflowAcc_[g * kCashflowAccSlots + 1];   // gross out
            a.presentValue     += cashflowAcc_[g * kCashflowAccSlots + 2];   // net
            a.presentValueBase += cashflowAcc_[g * kCashflowAccSlots + 3];   // net
            a.inflowCount      += cashflowCount_[g * kCashflowCountSlots + 0];
            a.outflowCount     += cashflowCount_[g * kCashflowCountSlots + 1];
            // Incomplete capture is a property of the RECORDING, so it is set on
            // every aggregate rather than attributed per group: a filtered row
            // never became a row, so there is no group to attribute it to.
            if (!cashflowsReconcile_) a.partialCoverage = true;
        }

        std::vector<CashflowAggregate> result;
        result.reserve(out.size());
        for (auto& [key, a] : out) {
            // amount / presentValue are in the flow's own currency, so they are
            // only meaningful when the group is currency-homogeneous. An explicit
            // NaN beats a silently wrong number, and survives the trip to pandas.
            if (!spec.byCurrency) {
                // amount / PV are in each flow's own currency and are not
                // summable across them; an explicit NaN beats a wrong number.
                a.mixedCurrency = true;
                a.inflowAmount = a.outflowAmount = std::nan("");
                a.presentValue = std::nan("");
            }
            result.push_back(a);
        }
        return result;
    }

    //! Register trades from a kernel with frozen scope assignments
    //! Record one kernel from an already-parsed portfolio and register its
    //! trades. The single place a kernel is appended to kernels_, so the
    //! immediate and batched paths cannot drift apart.
    std::vector<TradeId> recordAndRegister(PortfolioParserT& parser,
                                           const std::vector<ScopeId>& scopeIds,
                                           bool sealed = false) {
        auto kernel = kernelRecorder_.record(parser);
        if (!kernel) {
            throw std::runtime_error("AADCPricingWorkerT::addTrades: Failed to record kernel");
        }
        // SEALED = this batch is full, so the kernel will never grow and is
        // worth compiling. A partial flush is left interpreted.
        CompileStats cs{};
        if (sealed && compileSealed_) cs = kernel->compileKernel(compileBackend_);
        // COMMIT kernels_ LAST. registerTradesFromKernel does not merely
        // register: it also consolidates market inputs, which THROWS in strict
        // mode. Pushing the kernel first left three ways to be wrong:
        //   * an orphan kernel that calculate() then forwards over every tick,
        //     with a half-filled input mapping -- measured, a trade priced at
        //     211,622 against a correct 89,396;
        //   * one more orphan appended per retry, and calculate() retries the
        //     flush every tick;
        //   * kernelInputToConsolidated_ never grown for that index, so the
        //     threaded forward lambda indexed it out of range and segfaulted
        //     on a pool worker.
        // Register against the index the kernel WILL have, then publish it only
        // if that returned. This ordering ALONE is not atomicity -- see the
        // pre-validation block at the top of registerTradesFromKernel, which is
        // what actually makes a failure leave no trace. The two go together:
        // without the ordering the kernel is an orphan, without the validation
        // its index is claimed by ghosts.
        const size_t kernelIndex = kernels_.size();
        auto ids = registerTradesFromKernel(kernel, kernelIndex, {}, scopeIds);
        kernels_.push_back(kernel);
        runDeferredStorage();          // only now that the kernel really exists
        capturePnlInceptionMarks(kernel, ids);
        // Counted only once the kernel is committed. Bumped before
        // registration, a rejected kernel inflated them permanently.
        if (cs.compiled) {
            ++compiledKernels_;
            compiledFwdSegs_ += cs.forward_kernels;
            compiledRevSegs_ += cs.reverse_kernels;
        }
        return ids;
    }

    std::vector<TradeId> registerTradesFromKernel(
        const KernelPtr& kernel,
        size_t kernelIndex,
        const std::vector<TradeId>& userProvidedIds,
        const std::vector<ScopeId>& scopeIds) {

        bool useUserIds = !userProvidedIds.empty();
        if (useUserIds && userProvidedIds.size() != kernel->trade_outputs.size()) {
            throw std::runtime_error("AADCPricingWorkerT: userProvidedIds size mismatch");
        }

        // ── EVERYTHING THAT CAN THROW HAPPENS HERE, BEFORE ANY MUTATION ──
        //
        // Reordering kernels_.push_back to the end of the caller was not
        // enough, and made one failure mode worse. This function mutates
        // tradeRegistry_, scopeRegistry_, kernelToTrades_ and resultStorage_
        // BEFORE it calls consolidateMarketInputsFromKernel, which throws in
        // strict mode. So a throw used to leave trades registered against a
        // kernel index that no kernel ever claimed -- and because the push
        // never happened, the NEXT kernel took that index. The ghosts then
        // aliased its outputs: measured, getPriceByScope returned exactly 2x a
        // single trade's PV, and ghosts carrying outputIndex 1 and 2 into a
        // 1-element results vector are a heap-buffer-overflow READ on the
        // default pricing path (caught under ASAN at the
        // tradePriceFlat_[denseSlot] = ...[info.outputIndex] line).
        //
        // A second consequence: the ghosts hold the string ids, so the
        // documented recovery -- fix the cause, retry -- hit the
        // "already registered, skipping" branch and returned ZERO ids, leaving
        // those trades priced but their sensitivities permanently unreachable.
        //
        // Validating up front is exact rather than best-effort because
        // canConsolidate() reads the same members the strict-mode checks do.
        //
        // BOTH registries, not just the market-input one. They carry SEPARATE
        // allowUnregistered_ gates, and an earlier version of this pre-check
        // consulted only MarketInputRegistry -- which left
        // SensitivityRegistry::consolidateFromMarketInput's throw live at the
        // far end of consolidateMarketInputsFromKernel, i.e. well past the
        // point of no return, and reproduced the ghost trades verbatim
        // (measured: a scope NPV of exactly 2x a single trade's PV, and a
        // heap-buffer-overflow READ under ASAN on the default pricing path).
        // Needs no ResultStorage to reach -- only sensitivity strict mode.
        for (const auto& mi : kernel->market_inputs) {
            if (!marketInputRegistry_.canConsolidate(mi.first)) {
                throw std::runtime_error(
                    "AADCPricingWorkerT: unregistered market input '" + mi.first +
                    "' in kernel " + std::to_string(kernelIndex) +
                    ". Either register it before addTrades(), or call "
                    "setAllowUnregistered(true) to auto-allocate. "
                    "No trades from this kernel were registered.");
            }
            if (!sensitivityRegistry_.canConsolidate(mi.first)) {
                throw std::runtime_error(
                    "AADCPricingWorkerT: unregistered sensitivity '" + mi.first +
                    "' in kernel " + std::to_string(kernelIndex) +
                    ". Either register it before addTrades(), or call "
                    "setAllowUnregisteredSensitivities(true) to auto-allocate. "
                    "No trades from this kernel were registered.");
            }
        }
        if (useUserIds) {
            // registerTradeWithId throws on a collision. The public entry point
            // checks the ids against the registry, but not against EACH OTHER,
            // so a payload carrying the same id twice would throw halfway
            // through the loop below -- past the point of no return.
            std::unordered_set<uint64_t> seenId;
            for (TradeId id : userProvidedIds) {
                if (!seenId.insert(id.value).second) {
                    throw std::runtime_error(
                        "AADCPricingWorkerT: duplicate trade ID " +
                        std::to_string(id.value) + " in userProvidedIds");
                }
            }
        }

        // DE-DUPLICATE the registration-side scope list too. resolveTargetScopes
        // deduplicates what calculate() is ASKED for; this deduplicates what a
        // trade is FILED under, and they are different lists. Registering with
        // {S, S} filed the trade into S twice, so getPriceByScope and the
        // cashflow aggregates double while scope SENSITIVITIES do not
        // (buildScopeSeeds assigns, the price accumulates) -- the mirror image
        // of the calculate()-side bug, disagreeing on the same tick.
        // Measured: 89,396.46 -> 178,792.92 for scopeIds={S,S}.
        std::vector<ScopeId> uniqueScopes;
        uniqueScopes.reserve(scopeIds.size());
        {
            std::unordered_set<ScopeId> seenScope;
            for (ScopeId sid : scopeIds)
                if (seenScope.insert(sid).second) uniqueScopes.push_back(sid);
        }
        const std::vector<ScopeId>& scopeIdsU = uniqueScopes;

        std::vector<TradeId> result;
        result.reserve(kernel->trade_outputs.size());

        for (size_t i = 0; i < kernel->trade_outputs.size(); ++i) {
            const std::string& stringId = kernel->trade_outputs[i].first;

            // Check if trade string ID already exists
            if (tradeRegistry_.hasTrade(stringId)) {
                if (verbose_) std::cout << "AADCPricingWorkerT: Trade '" << stringId << "' already registered, skipping" << std::endl;
                continue;
            }

            TradeId tradeId;
            if (useUserIds) {
                tradeId = userProvidedIds[i];
                tradeRegistry_.registerTradeWithId(tradeId, stringId, kernelIndex, i, scopeIdsU);
            } else {
                tradeId = tradeRegistry_.registerTrade(stringId, kernelIndex, i, scopeIdsU);
            }

            // Add trade to each scope
            scopeRegistry_.addTradeToScopes(scopeIdsU, tradeId);

            if (kernelToTrades_.size() <= kernelIndex)
                kernelToTrades_.resize(kernelIndex + 1);
            kernelToTrades_[kernelIndex].push_back(tradeId);

            result.push_back(tradeId);
        }

        if (verbose_) std::cout << "AADCPricingWorkerT: Registered " << result.size() << " trades from kernel " << kernelIndex
                  << " with " << scopeIds.size() << " scopes" << std::endl;

        if (resultStorage_) {
            deferredStorage_.emplace_back(
                [this, kernelIndex, result]() {
                    resultStorage_->registerTradePack(static_cast<int64_t>(kernelIndex), result);
                });
        }

        // Consolidate market inputs from this kernel
        consolidateMarketInputsFromKernel(kernel, kernelIndex);

        // Register cashflow rows (no-op when the kernel recorded none).
        registerCashflowsFromKernel(kernel, kernelIndex);

        // Build scope → kernel, scope → sensitivity, and trade → sensitivity mappings
        for (ScopeId scopeId : scopeIdsU) {
            scopeToKernels_[scopeId].insert(kernelIndex);

            for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                const std::string& name = kernel->market_inputs[i].first;
                SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(name);
                if (sensiId != SensitivityId()) {
                    scopeToSensitivityIds_[scopeId].insert(sensiId);
                }
            }
        }

        // Build trade → sensitivity mapping (all trades in this kernel share the same sensitivity IDs)
        std::set<SensitivityId> kernelSensiIds;
        for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
            const std::string& name = kernel->market_inputs[i].first;
            SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(name);
            if (sensiId != SensitivityId()) {
                kernelSensiIds.insert(sensiId);
            }
        }
        for (TradeId tradeId : result) {
            tradeToSensitivityIds_[tradeId] = kernelSensiIds;
        }

        return result;
    }

    //! Consolidate market inputs from a newly added kernel
    void consolidateMarketInputsFromKernel(const KernelPtr& kernel, size_t kernelIndex) {
        // Resize the mapping vector to accommodate this kernel
        if (kernelInputToConsolidated_.size() <= kernelIndex) {
            kernelInputToConsolidated_.resize(kernelIndex + 1);
        }

        auto& mapping = kernelInputToConsolidated_[kernelIndex];
        mapping.resize(kernel->market_inputs.size());

        for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
            const std::string& name = kernel->market_inputs[i].first;

            double kernelTime = (i < kernel->recording_market_input_times.size())
                ? kernel->recording_market_input_times[i] : 1.0;
            double kernelValue = (i < kernel->recording_market_input_values.size())
                ? kernel->recording_market_input_values[i] : 1.0;
            MarketInputType kernelType = kernel->recording_market_input_types[i];

            size_t consolidatedIndex = marketInputRegistry_.consolidateInput(
                name, kernelTime, kernelValue, kernelType);
            mapping[i] = consolidatedIndex;

            // Register fine-grained sensitivity for this market input
            MarketInputId marketInputId = marketInputRegistry_.getInputId(name);
            sensitivityRegistry_.consolidateFromMarketInput(name, marketInputId);
        }

        if (verbose_) std::cout << "AADCPricingWorkerT: Consolidated " << kernel->market_inputs.size()
                  << " inputs from kernel " << kernelIndex
                  << ", total inputs now: " << marketInputRegistry_.getCount()
                  << ", sensitivities: " << sensitivityRegistry_.sensitivityCount() << std::endl;
    }

    // ─────────────────────────────────────────────────────────────────
    // State
    // ─────────────────────────────────────────────────────────────────
    //! Storage notifications held until the kernel is actually published.
    /*! registerTradePack/registerCashflowSchema are VIRTUAL calls into a user
        backend -- HazelcastResultStorage ends in a blocking map_->set().get(),
        which throws whenever the cluster is unreachable. Called from inside
        registration they threw past the point of no return and left ghost
        trades; a retry then hit "already registered, skipping", returned zero
        ids, and (for the schema push) re-registered every cashflow row a second
        time. Queued here and drained after kernels_.push_back, so a storage
        outage is a storage outage rather than corruption of the worker. */
    //! [StartOfDay, MonthEnd, YearEnd] -> (trade -> reference PV, base ccy).
    std::array<std::unordered_map<TradeId, double>, 3> pnlBaselines_;
    //! Trade -> NPV at the instant it was recorded. The reference mark for a
    //! trade booked intraday, and the day-1 markup it was written at.
    std::unordered_map<TradeId, double> pnlInception_;
    bool capturePnlInception_ = true;
    std::unordered_map<ScopeId, PnlAggregate> pnlAggregates_;
    std::vector<ScopeId> pnlScopeOrder_;

    std::vector<std::function<void()>> deferredStorage_;

    void runDeferredStorage() {
        auto pending = std::move(deferredStorage_);
        deferredStorage_.clear();
        for (auto& fn : pending) fn();
    }

    std::shared_ptr<ConfigT> config_;
    KernelRecorderT kernelRecorder_;
    std::shared_ptr<ResultStorage> resultStorage_;

    CashflowRegistry cashflowRegistry_;

    // ── Cashflow FAST PATH state. Built ONCE at registration, read per tick. ──
    //! Per kernel: flat bucket index for each (row, scope) entry, or -1 to skip.
    //! Precomputing this is what keeps the tick loop free of string comparisons
    //! and hash lookups - the grouping never changes, only the values do.
    std::vector<std::vector<int32_t>> flowGroupKey_;
    //! Per kernel: the cashflow_meta row each groupKey entry refers to.
    std::vector<std::vector<int32_t>> flowGroupRow_;
    //! Parallel to flowGroupRow_, but holding the index into kernelFlowIds_[k]
    //! rather than the cashflow_meta row. THE TWO ARE NOT THE SAME NUMBER and
    //! conflating them silently misattributes values: CashflowRegistry skips any
    //! row whose trade never registered (a trade that failed to price), so the
    //! compacted flow list is shorter than cashflow_meta and the two indexings
    //! drift apart by the number of skipped rows from the first skip onward.
    //! accumulateCashflows() wants the meta row; refreshFlowWeights() wants this.
    std::vector<std::vector<int32_t>> flowGroupFlowIdx_;
    //! Per kernel: the owning trade's weight for each entry. Rebuilt only when
    //! setTradeWeight / cancelTrades runs, never per tick.
    std::vector<std::vector<double>>  flowGroupWeight_;
    //! Per kernel: FlowId of each cashflow_meta row (registration order).
    std::vector<std::vector<FlowId>>  kernelFlowIds_;
    //! Group definitions: flat index -> (scopeId, flowTypeIdx, currencyIdx).
    std::vector<std::array<int32_t, 4>> cashflowGroupDef_;
    std::map<std::array<int32_t, 4>, int32_t> cashflowGroupIndex_;
    //! nGroups * 3 accumulators + nGroups counters, zeroed each calculate().
    //! AND over every kernel's flag: one non-reconciling pack makes the whole
    //! report non-reconciling, because the report is read as a whole.
    bool cashflowsReconcile_ = true;
    std::vector<double>  cashflowAcc_;
    std::vector<int64_t> cashflowCount_;
    bool flowWeightsDirty_ = true;
    CashflowDetail lastCashflowDetail_ = CashflowDetail::None;
    //! Per kernel, per output: replayed values. PerFlow only.
    std::unordered_map<size_t, std::vector<double>> cachedFlowValues_;

    TradeRegistry tradeRegistry_;
    ScopeRegistry scopeRegistry_;
    MarketInputRegistry marketInputRegistry_;
    SensitivityRegistry sensitivityRegistry_;

    std::vector<KernelPtr> kernels_;

    //! Mapping from kernel input index to consolidated input index
    std::vector<std::vector<size_t>> kernelInputToConsolidated_;

    //! Scope → set of kernel indices that contain its trades
    std::unordered_map<ScopeId, std::set<size_t>> scopeToKernels_;

    //! kernel index -> the trades recorded on that kernel.
    /*! Maintained at registration so the risk loops can find a kernel's trades
        directly. Without it, seeding kernel k meant scanning EVERY registered
        trade to find the ones with kernelIndex == k, which is O(kernels x
        trades) overall -- quadratic in the one-kernel-per-trade layout, where
        kernels == trades. Measured on 50k FX forwards, one kernel each:
        calculate(compute_risk) took 89.9s, and doubling the book quadrupled it
        (12.5k: 5.7s, 25k: 23.4s, 50k: 89.9s). */
    std::vector<std::vector<TradeId>> kernelToTrades_;

    //! Scope → set of sensitivity IDs relevant to it
    std::unordered_map<ScopeId, std::set<SensitivityId>> scopeToSensitivityIds_;

    //! Trade → set of sensitivity IDs relevant to it (from kernel's market inputs)
    std::unordered_map<TradeId, std::set<SensitivityId>> tradeToSensitivityIds_;

    //! Threads the reverse passes in calculate() may use. 1 = the old serial
    //! loop, and the default (see setRiskThreadCount for why it must stay 1).
    size_t riskThreadCount_ = 1;

    //! Incremental-recording batch. 1 = record every add_trades call on its
    //! own (the default; see setTradeBatchSize). The pending parser holds
    //! trades accepted but not yet recorded, and pendingScopeIds_ is the scope
    //! list they will all be filed under -- one kernel, one scope list.
    //! Persistent workers for the per-kernel phases; see KernelThreadPool.
    //! Built on first threaded phase, rebuilt only if the width changes.
    std::unique_ptr<KernelThreadPool> threadPool_;

    bool verbose_ = false;
    //! Seal-and-compile a kernel when its batch is full. See
    //! setCompileSealedKernels for why partial batches stay interpreted.
    bool compileSealed_ = false;
    int compileBackend_ = -1;   // negative = host-native scalar JIT, chosen by the kernel
    size_t compiledKernels_ = 0;
    uint64_t compiledFwdSegs_ = 0, compiledRevSegs_ = 0;
    size_t tradeBatchSize_ = 1;
    std::unique_ptr<PortfolioParserT> pendingParser_;
    std::vector<ScopeId> pendingScopeIds_;

    //! Dense sensitivity numbering used by the risk loops. Slot -> id and back.
    std::vector<SensitivityId> sensitivitySlotToId_;
    std::unordered_map<SensitivityId, int32_t> sensitivitySlotOfId_;

    // ─────────────────────────────────────────────────────────────────
    // Cached Calculation Results
    // ─────────────────────────────────────────────────────────────────
    bool hasCalculated_ = false;
    int64_t lastCalcStartMs_ = 0;
    int64_t lastPricingEndMs_ = 0;
    std::unordered_set<ScopeId> scopesWithPrices_;
    std::unordered_set<ScopeId> scopesWithRisk_;
    //! Per-trade results, DENSE, indexed by TradeInfo::denseSlot.
    /*! These were unordered_map<TradeId,double> and
        unordered_map<TradeId, unordered_map<SensitivityId,double>>. At 1M
        trades that second one is a MILLION inner hash maps, and calculate()
        clear()s it every tick -- so every tick destroyed ~1M maps and ~24M
        nodes and built them again. Profiled at 1M trades / 32 threads:

          clear()            202 ms   SERIAL
          per-trade prepass  170 ms   SERIAL   (node creation + set inserts)
          map accumulation   776 ms   thread-sum, vs 1084 ms for the REVERSES

        45% of the tick was unparallelisable map churn, the accumulation cost
        nearly as much as the AAD it was storing, and both grew with thread
        count (365 -> 776 ms from 1 -> 32 threads) because every thread was
        allocating hash nodes from the same global allocator.

        Both axes were already dense -- TradeInfo::denseSlot and the
        sensitivity slot table -- so the hashing bought nothing. Flat vectors
        make clear() a memset, delete the prepass entirely, and give each trade
        a disjoint slice, so the parallel region allocates nothing at all. */
    std::vector<double> tradePriceFlat_;          //!< [denseSlot]
    std::vector<double> tradeSensFlat_;           //!< [denseSlot * sensStride_ + slot]
    std::vector<char>   tradeHasPrice_;           //!< [denseSlot]
    std::vector<char>   tradeHasRisk_;            //!< [denseSlot], replaces tradesWithRisk_
    size_t sensStride_ = 0;                       //!< sensitivity slots per trade
    bool anyTradeRisk_ = false;                   //!< replaces tradesWithRisk_.empty()
    bool anyTradePrice_ = false;
    std::unordered_map<ScopeId, double> cachedScopePrices_;
    std::unordered_map<ScopeId, std::unordered_map<SensitivityId, double>> cachedScopeSensitivities_;

};

} // namespace aadc_liverisk
