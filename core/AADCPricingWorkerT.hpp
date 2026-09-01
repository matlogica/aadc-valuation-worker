/*
 * AADCPricingWorkerT - Template class for AADC Live Risk pricing
 *
 * This template enables testing with mock implementations and
 * decouples the pricing logic from ORE-specific types.
 */

#pragma once

#include "CommonTypes.hpp"
#include "ResultStorage.hpp"
#include "TradeRegistry.hpp"
#include "ScopeRegistry.hpp"
#include "MarketInputRegistry.hpp"
#include "SensitivityRegistry.hpp"
#include "CashflowRegistry.hpp"
#include "CashflowBackend.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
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

        // Parse portfolio
        PortfolioParserT parser(config_);
        parser.parse(tradesData);

        if (parser.empty()) {
            std::cout << "AADCPricingWorkerT::addTrades: No trades in data" << std::endl;
            return {};
        }

        std::cout << "AADCPricingWorkerT::addTrades: Parsed " << parser.size() << " trades" << std::endl;

        // Record kernel (also builds the portfolio inside the recording session)
        auto kernel = kernelRecorder_.record(parser);
        if (!kernel) {
            throw std::runtime_error("AADCPricingWorkerT::addTrades: Failed to record kernel");
        }

        // Store kernel
        size_t kernelIndex = kernels_.size();
        kernels_.push_back(kernel);

        // Register trades
        return registerTradesFromKernel(kernel, kernelIndex, {}, effectiveScopeIds);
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
            std::cout << "AADCPricingWorkerT::addTradesWithIds: No trades in data" << std::endl;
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

        std::cout << "AADCPricingWorkerT::addTradesWithIds: Parsed " << parser.size() << " trades" << std::endl;

        // Record kernel (also builds the portfolio inside the recording session)
        auto kernel = kernelRecorder_.record(parser);
        if (!kernel) {
            throw std::runtime_error("AADCPricingWorkerT::addTradesWithIds: Failed to record kernel");
        }

        // Store kernel
        size_t kernelIndex = kernels_.size();
        kernels_.push_back(kernel);

        // Register trades with user-provided IDs
        return registerTradesFromKernel(kernel, kernelIndex, tradeIds, effectiveScopeIds);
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

    //! Run forward pricing calculation with options
    void calculate(const CalculateOptions& options = {}) {
        int64_t calcStartMs = epochMs();

        if (kernels_.empty()) {
            throw std::runtime_error("AADCPricingWorkerT::calculate: no kernels recorded");
        }

        cachedTradePrices_.clear();
        cachedScopePrices_.clear();
        cachedScopeSensitivities_.clear();
        scopesWithPrices_.clear();
        scopesWithRisk_.clear();
        tradesWithRisk_.clear();
        cachedTradeSensitivities_.clear();

        // Determine which scopes to calculate
        std::vector<ScopeId> targetScopes;
        if (options.scopeIds.empty()) {
            targetScopes = scopeRegistry_.getAllScopeIds();
        } else {
            targetScopes = options.scopeIds;
        }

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

        // Run forward pass for each relevant kernel; cache results per kernel
        std::unordered_map<size_t, std::vector<double>> kernelResults;
        for (size_t k : kernelsToRun) {
            auto& kernel = kernels_[k];
            auto& mapping = kernelInputToConsolidated_[k];

            // Set input values in the kernel workspace (convert per-kernel, not globally)
            for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                size_t consolidatedIdx = mapping[i];
                double value = marketInputRegistry_.computeKernelValue(consolidatedIdx);
                kernel->setInputValue(i, value);
            }

            // Run kernel forward pass
            kernelResults[k] = kernel->runForward();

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
            tradeRegistry_.forEachTrade([&](TradeId tradeId, const TradeInfo& info) {
                auto kIt = kernelResults.find(info.kernelIndex);
                if (kIt != kernelResults.end()) {
                    cachedTradePrices_[tradeId] = kIt->second[info.outputIndex];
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

        // Risk computation: reverse pass per scope
        if (options.computeRisk) {
            for (ScopeId scopeId : targetScopes) {
                auto& scopeSensitivities = cachedScopeSensitivities_[scopeId];

                // Find kernels relevant to this scope
                auto scopeKernelsIt = scopeToKernels_.find(scopeId);
                if (scopeKernelsIt == scopeToKernels_.end()) continue;

                for (size_t k : scopeKernelsIt->second) {
                    if (kernelsToRun.count(k) == 0) continue;

                    auto& kernel = kernels_[k];

                    // Build output seeds: for each output in kernel k,
                    // if the trade belongs to this scope and is active, seed = weight; else 0
                    // Only THIS kernel's trades, not every trade in the book.
                    std::vector<double> seeds(kernel->trade_outputs.size(), 0.0);
                    if (k < kernelToTrades_.size()) {
                        for (TradeId tid : kernelToTrades_[k]) {
                            const auto& info = tradeRegistry_.getTradeInfo(tid);
                            for (ScopeId sid : info.scopeIds) {
                                if (sid == scopeId) {
                                    seeds[info.outputIndex] = info.weight;
                                    break;
                                }
                            }
                        }
                    }

                    // Run reverse pass with scope-specific seeds
                    kernel->runReverse(seeds);

                    // Accumulate sensitivities
                    for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                        double sens = kernel->getSensitivity(i);
                        if (sens == 0.0) continue;

                        const std::string& name = kernel->market_inputs[i].first;
                        SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(name);
                        if (sensiId != SensitivityId()) {
                            scopeSensitivities[sensiId] += sens;
                        }
                    }
                }
                scopesWithRisk_.insert(scopeId);
            }
        }

        // Trade-level risk computation: one reverse pass per trade
        if (options.tradeLevelRisk) {
            // Collect trades from target scopes
            std::unordered_set<TradeId> targetTrades;
            for (ScopeId scopeId : targetScopes) {
                auto tradeIds = scopeRegistry_.getTradesInScope(scopeId);
                targetTrades.insert(tradeIds.begin(), tradeIds.end());
            }

            for (TradeId tradeId : targetTrades) {
                const auto& info = tradeRegistry_.getTradeInfo(tradeId);
                size_t k = info.kernelIndex;
                if (kernelsToRun.count(k) == 0) continue;
                if (info.weight == 0.0) continue;  // skip cancelled trades

                auto& kernel = kernels_[k];

                // Build seeds: all zeros except this trade's output
                std::vector<double> seeds(kernel->trade_outputs.size(), 0.0);
                seeds[info.outputIndex] = info.weight;

                kernel->runReverse(seeds);

                // Accumulate sensitivities for this trade
                auto& tradeSens = cachedTradeSensitivities_[tradeId];
                for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
                    double sens = kernel->getSensitivity(i);
                    if (sens == 0.0) continue;

                    const std::string& name = kernel->market_inputs[i].first;
                    SensitivityId sensiId = sensitivityRegistry_.getSensitivityId(name);
                    if (sensiId != SensitivityId()) {
                        tradeSens[sensiId] += sens;
                    }
                }
                tradesWithRisk_.insert(tradeId);
            }
        }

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
        if (cachedTradePrices_.empty() && tradeRegistry_.totalCount() > 0) {
            throw std::runtime_error("AADCPricingWorkerT::getPrices: trade-level results not available (tradeLevel=false?)");
        }

        auto allIds = getAllTradeIds();
        std::vector<double> result;
        result.reserve(allIds.size());
        for (const auto& tradeId : allIds) {
            auto it = cachedTradePrices_.find(tradeId);
            result.push_back(it != cachedTradePrices_.end() ? it->second : 0.0);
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
            auto it = cachedTradePrices_.find(tradeId);
            if (it == cachedTradePrices_.end()) {
                throw std::runtime_error("AADCPricingWorkerT::getPrices: unknown trade ID " + std::to_string(tradeId.value));
            }
            result.push_back(it->second);
        }
        return result;
    }

    //! Get single trade price
    double getPrice(TradeId tradeId) const {
        if (!hasCalculated_) {
            throw std::runtime_error("AADCPricingWorkerT::getPrice: calculate() must be called first");
        }

        auto it = cachedTradePrices_.find(tradeId);
        if (it == cachedTradePrices_.end()) {
            throw std::runtime_error("AADCPricingWorkerT::getPrice: unknown trade ID");
        }
        return it->second;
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
        if (tradesWithRisk_.empty()) {
            throw std::runtime_error("AADCPricingWorkerT::getTradeSensitivityValues: calculate() with tradeLevelRisk=true must be called first");
        }
        if (tradesWithRisk_.count(tradeId) == 0) {
            if (tradeRegistry_.hasTrade(tradeId)) {
                throw std::runtime_error("AADCPricingWorkerT::getTradeSensitivityValues: trade not included in last calculate()");
            }
            throw std::runtime_error("AADCPricingWorkerT::getTradeSensitivityValues: unknown trade ID " + std::to_string(tradeId.value));
        }

        auto ids = getSensitivityIdsForTrade(tradeId);
        std::vector<double> result;
        result.reserve(ids.size());

        auto cacheIt = cachedTradeSensitivities_.find(tradeId);
        for (SensitivityId sensiId : ids) {
            double val = 0.0;
            if (cacheIt != cachedTradeSensitivities_.end()) {
                auto valIt = cacheIt->second.find(sensiId);
                if (valIt != cacheIt->second.end()) {
                    val = valIt->second;
                }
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
        if (tradesWithRisk_.empty()) {
            throw std::runtime_error("AADCPricingWorkerT::getTradeBucketValues: calculate() with tradeLevelRisk=true must be called first");
        }
        if (tradesWithRisk_.count(tradeId) == 0) {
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

        // Determine target scopes
        std::vector<ScopeId> targetScopes;
        if (options.scopeIds.empty()) {
            targetScopes = scopeRegistry_.getAllScopeIds();
        } else {
            targetScopes = options.scopeIds;
        }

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
                        auto it = cachedTradePrices_.find(tid);
                        npvs.push_back(it != cachedTradePrices_.end() ? it->second : 0.0);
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
                            if (tradesWithRisk_.count(tid) == 0) continue;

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
                                if (tradesWithRisk_.count(tid) == 0) continue;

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
        keys.clear(); rows.clear();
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
            resultStorage_->registerCashflowSchema(
                static_cast<int64_t>(kernelIndex), flowIds, tids, legs, cfNos, payDates,
                ftIdx, ccyIdx, cashflowRegistry_.flowTypes(), cashflowRegistry_.currencies(),
                caps.backendId, caps.backendVersion);
        }

        std::cout << "AADCPricingWorkerT: Registered " << flowIds.size()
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
    std::vector<TradeId> registerTradesFromKernel(
        const KernelPtr& kernel,
        size_t kernelIndex,
        const std::vector<TradeId>& userProvidedIds,
        const std::vector<ScopeId>& scopeIds) {

        bool useUserIds = !userProvidedIds.empty();
        if (useUserIds && userProvidedIds.size() != kernel->trade_outputs.size()) {
            throw std::runtime_error("AADCPricingWorkerT: userProvidedIds size mismatch");
        }

        std::vector<TradeId> result;
        result.reserve(kernel->trade_outputs.size());

        for (size_t i = 0; i < kernel->trade_outputs.size(); ++i) {
            const std::string& stringId = kernel->trade_outputs[i].first;

            // Check if trade string ID already exists
            if (tradeRegistry_.hasTrade(stringId)) {
                std::cout << "AADCPricingWorkerT: Trade '" << stringId << "' already registered, skipping" << std::endl;
                continue;
            }

            TradeId tradeId;
            if (useUserIds) {
                tradeId = userProvidedIds[i];
                tradeRegistry_.registerTradeWithId(tradeId, stringId, kernelIndex, i, scopeIds);
            } else {
                tradeId = tradeRegistry_.registerTrade(stringId, kernelIndex, i, scopeIds);
            }

            // Add trade to each scope
            scopeRegistry_.addTradeToScopes(scopeIds, tradeId);

            if (kernelToTrades_.size() <= kernelIndex)
                kernelToTrades_.resize(kernelIndex + 1);
            kernelToTrades_[kernelIndex].push_back(tradeId);

            result.push_back(tradeId);
        }

        std::cout << "AADCPricingWorkerT: Registered " << result.size() << " trades from kernel " << kernelIndex
                  << " with " << scopeIds.size() << " scopes" << std::endl;

        // Notify result storage of the trade pack mapping
        if (resultStorage_) {
            resultStorage_->registerTradePack(static_cast<int64_t>(kernelIndex), result);
        }

        // Consolidate market inputs from this kernel
        consolidateMarketInputsFromKernel(kernel, kernelIndex);

        // Register cashflow rows (no-op when the kernel recorded none).
        registerCashflowsFromKernel(kernel, kernelIndex);

        // Build scope → kernel, scope → sensitivity, and trade → sensitivity mappings
        for (ScopeId scopeId : scopeIds) {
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

        std::cout << "AADCPricingWorkerT: Consolidated " << kernel->market_inputs.size()
                  << " inputs from kernel " << kernelIndex
                  << ", total inputs now: " << marketInputRegistry_.getCount()
                  << ", sensitivities: " << sensitivityRegistry_.sensitivityCount() << std::endl;
    }

    // ─────────────────────────────────────────────────────────────────
    // State
    // ─────────────────────────────────────────────────────────────────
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

    // ─────────────────────────────────────────────────────────────────
    // Cached Calculation Results
    // ─────────────────────────────────────────────────────────────────
    bool hasCalculated_ = false;
    int64_t lastCalcStartMs_ = 0;
    int64_t lastPricingEndMs_ = 0;
    std::unordered_set<ScopeId> scopesWithPrices_;
    std::unordered_set<ScopeId> scopesWithRisk_;
    std::unordered_map<TradeId, double> cachedTradePrices_;
    std::unordered_map<ScopeId, double> cachedScopePrices_;
    std::unordered_map<ScopeId, std::unordered_map<SensitivityId, double>> cachedScopeSensitivities_;

    std::unordered_set<TradeId> tradesWithRisk_;
    std::unordered_map<TradeId, std::unordered_map<SensitivityId, double>> cachedTradeSensitivities_;
};

} // namespace aadc_liverisk
