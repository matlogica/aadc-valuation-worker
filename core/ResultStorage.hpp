/*
 * ResultStorage - Abstract interface and InMemoryResultStorage
 *
 * Pluggable storage backend for calculation results (NPV, sensitivities).
 * Results are pushed here after calculate() so they can be routed to
 * external systems (filesystem, HazelCast, in-memory, etc.).
 *
 * Trade-level data is grouped by kernel pack (not by scope).
 * Pack ID = kernel index (sequential: 0, 1, 2, ...).
 */

#pragma once

#include "CommonTypes.hpp"

#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

inline int64_t epochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// ═══════════════════════════════════════════════════════════════════════════
// Abstract Interface
// ═══════════════════════════════════════════════════════════════════════════

class ResultStorage {
public:
    virtual ~ResultStorage() = default;

    // Lifecycle hooks (begin/end of a store cycle)
    virtual void beginStore(int64_t calculationId) { (void)calculationId; }
    virtual void endStore() {}

    // Timing metadata (called between beginStore/endStore)
    virtual void storeTimings(int64_t calcStartMs, int64_t pricingEndMs) {
        (void)calcStartMs; (void)pricingEndMs;
    }

    // Registration: called from addTrades() to persist TradeId→(packId, index) mapping
    virtual void registerTradePack(int64_t packId, const std::vector<TradeId>& tradeIds) {
        (void)packId; (void)tradeIds;
    }

    // Per-scope NPV
    virtual void storeScopeNpv(ScopeId scopeId, double npv) = 0;

    // Per-scope bucketed risk (parallel vectors: bucketIds[i] <-> values[i])
    virtual void storeScopeBucketedSensitivities(
        ScopeId scopeId,
        const std::vector<BucketId>& bucketIds,
        const std::vector<double>& values) = 0;

    // Per-scope sensitivities (only called when storeSensitivities=true)
    virtual void storeScopeSensitivities(
        ScopeId scopeId,
        const std::vector<SensitivityId>& sensitivityIds,
        const std::vector<double>& values) = 0;

    // Per-trade NPVs (batched: tradeIds[i] <-> npvs[i]), grouped by kernel pack
    virtual void storeTradeNpvs(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<double>& npvs) = 0;

    // Per-trade bucketed risk (batched matrix: rows=trades, cols=bucketIds), grouped by kernel pack
    // riskMatrix is row-major: riskMatrix[i * bucketIds.size() + j] = trade i, bucket j
    virtual void storeTradeBucketedSensitivities(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<BucketId>& bucketIds,
        const std::vector<double>& riskMatrix) = 0;

    // Per-trade sensitivities (batched matrix, only called when storeSensitivities=true), grouped by kernel pack
    virtual void storeTradeSensitivities(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<SensitivityId>& sensitivityIds,
        const std::vector<double>& riskMatrix) = 0;

    // Name metadata: called from storeResults() to persist human-readable names
    virtual void storeNameMappings(
        const std::vector<std::pair<ScopeId, std::string>>& scopeNames,
        const std::vector<std::pair<BucketId, std::string>>& bucketNames,
        const std::vector<std::pair<SensitivityId, std::string>>& sensitivityNames,
        const std::vector<std::pair<TradeId, std::string>>& tradeNames,
        const std::vector<std::pair<TradeId, std::vector<ScopeId>>>& tradeScopes
    ) {
        (void)scopeNames; (void)bucketNames; (void)sensitivityNames;
        (void)tradeNames; (void)tradeScopes;
    }

    // ═══════════════════════════════════════════════════════════════════════
    // Cashflows
    //
    // Split STATIC-once / NUMERIC-per-tick, the same way storeNameMappings is
    // split from the hot sensitivity stores. Per-flow metadata never changes
    // between ticks -- only the amounts move -- so pushing strings every tick
    // would transmit identical bytes and dominate the wire.
    // ═══════════════════════════════════════════════════════════════════════

    //! STATIC. Called ONCE per kernel pack, at registration.
    /*! backendId/backendVersion identify which flow-type VOCABULARY these rows
     *  speak: types are backend-bound, so a consumer must know whose strings it
     *  is looking at, and neither ORE nor rateslib treats its type set as a
     *  stability contract. */
    virtual void registerCashflowSchema(
        int64_t packId,
        const std::vector<FlowId>&  flowIds,
        const std::vector<TradeId>& tradeIds,
        const std::vector<int32_t>& legOrdinals,
        const std::vector<int32_t>& sequenceNos,
        const std::vector<int32_t>& payDateSerials,
        const std::vector<int32_t>& flowTypeIdx,
        const std::vector<int32_t>& currencyIdx,
        const std::vector<std::string>& flowTypeDict,
        const std::vector<std::string>& currencyDict,
        const std::string& backendId,
        const std::string& backendVersion
    ) {
        (void)packId; (void)flowIds; (void)tradeIds; (void)legOrdinals;
        (void)sequenceNos; (void)payDateSerials; (void)flowTypeIdx; (void)currencyIdx;
        (void)flowTypeDict; (void)currencyDict; (void)backendId; (void)backendVersion;
    }

    //! HOT, PerFlow only. Three float64 vectors. No strings, no ids.
    virtual void storeCashflowValues(
        int64_t packId,
        const std::vector<double>& amounts,
        const std::vector<double>& presentValues,
        const std::vector<double>& presentValuesBase
    ) {
        (void)packId; (void)amounts; (void)presentValues; (void)presentValuesBase;
    }

    //! HOT and small -- the fast-path payload.
    virtual void storeCashflowAggregates(
        ScopeId scopeId,
        const std::vector<CashflowAggregate>& aggregates
    ) {
        (void)scopeId; (void)aggregates;
    }

    //! Per-scope P&L roll-up. Defaulted to a no-op so every existing subclass
    //! compiles untouched -- this arrived after the interface was in use.
    virtual void storePnlAggregates(
        int64_t calculationId,
        const std::vector<ScopeId>& scopeIds,
        const std::vector<PnlAggregate>& aggregates
    ) {
        (void)calculationId; (void)scopeIds; (void)aggregates;
    }
};

// ═══════════════════════════════════════════════════════════════════════════
// In-Memory Implementation
// ═══════════════════════════════════════════════════════════════════════════

class InMemoryResultStorage : public ResultStorage {
public:
    void beginStore(int64_t calculationId) override {
        calculationId_ = calculationId;
        scopeData_.clear();
        tradeGroupData_.clear();
    }

    int64_t getCalculationId() const { return calculationId_; }

    void endStore() override {}

    void storeTimings(int64_t calcStartMs, int64_t pricingEndMs) override {
        calcStartMs_ = calcStartMs;
        pricingEndMs_ = pricingEndMs;
    }

    int64_t getCalcStartMs() const { return calcStartMs_; }
    int64_t getPricingEndMs() const { return pricingEndMs_; }

    void registerTradePack(int64_t packId, const std::vector<TradeId>& tradeIds) override {
        auto& pack = registeredPacks_[packId];
        pack = tradeIds;
        for (size_t i = 0; i < tradeIds.size(); ++i) {
            tradeToPackMapping_[tradeIds[i]] = {packId, static_cast<int32_t>(i)};
        }
    }

    void storeScopeNpv(ScopeId scopeId, double npv) override {
        scopeData_[scopeId].npv = npv;
    }

    void storeScopeBucketedSensitivities(
        ScopeId scopeId,
        const std::vector<BucketId>& bucketIds,
        const std::vector<double>& values) override {
        auto& d = scopeData_[scopeId];
        d.bucketIds = bucketIds;
        d.bucketValues = values;
    }

    void storeScopeSensitivities(
        ScopeId scopeId,
        const std::vector<SensitivityId>& sensitivityIds,
        const std::vector<double>& values) override {
        auto& d = scopeData_[scopeId];
        d.sensitivityIds = sensitivityIds;
        d.sensitivityValues = values;
    }

    void storeTradeNpvs(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<double>& npvs) override {
        auto& d = tradeGroupData_[packId];
        d.tradeIds = tradeIds;
        d.npvs = npvs;
    }

    void storeTradeBucketedSensitivities(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<BucketId>& bucketIds,
        const std::vector<double>& riskMatrix) override {
        auto& d = tradeGroupData_[packId];
        d.tradeIds = tradeIds;
        d.bucketIds = bucketIds;
        d.bucketedSensitivities = riskMatrix;
    }

    void storeTradeSensitivities(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<SensitivityId>& sensitivityIds,
        const std::vector<double>& riskMatrix) override {
        auto& d = tradeGroupData_[packId];
        d.tradeIds = tradeIds;
        d.sensitivityIds = sensitivityIds;
        d.sensitivities = riskMatrix;
    }

    void storeNameMappings(
        const std::vector<std::pair<ScopeId, std::string>>& scopeNames,
        const std::vector<std::pair<BucketId, std::string>>& bucketNames,
        const std::vector<std::pair<SensitivityId, std::string>>& sensitivityNames,
        const std::vector<std::pair<TradeId, std::string>>& tradeNames,
        const std::vector<std::pair<TradeId, std::vector<ScopeId>>>& tradeScopes
    ) override {
        scopeNames_.clear();
        for (const auto& p : scopeNames) scopeNames_[p.first] = p.second;
        bucketNames_.clear();
        for (const auto& p : bucketNames) bucketNames_[p.first] = p.second;
        sensitivityNames_.clear();
        for (const auto& p : sensitivityNames) sensitivityNames_[p.first] = p.second;
        tradeNames_.clear();
        for (const auto& p : tradeNames) tradeNames_[p.first] = p.second;
        tradeScopes_.clear();
        for (const auto& p : tradeScopes) tradeScopes_[p.first] = p.second;
    }

    // ───────────────────────────────────────────────────────────────────
    // Read-back: name metadata
    // ───────────────────────────────────────────────────────────────────

    const std::unordered_map<ScopeId, std::string>& getScopeNames() const { return scopeNames_; }
    const std::unordered_map<BucketId, std::string>& getBucketNames() const { return bucketNames_; }
    const std::unordered_map<SensitivityId, std::string>& getSensitivityNames() const { return sensitivityNames_; }
    const std::unordered_map<TradeId, std::string>& getTradeNames() const { return tradeNames_; }
    const std::unordered_map<TradeId, std::vector<ScopeId>>& getTradeScopes() const { return tradeScopes_; }

    std::string getScopeName(ScopeId id) const {
        auto it = scopeNames_.find(id); return it != scopeNames_.end() ? it->second : "";
    }
    std::string getBucketName(BucketId id) const {
        auto it = bucketNames_.find(id); return it != bucketNames_.end() ? it->second : "";
    }
    std::string getTradeName(TradeId id) const {
        auto it = tradeNames_.find(id); return it != tradeNames_.end() ? it->second : "";
    }

    // ───────────────────────────────────────────────────────────────────
    // Read-back: per-scope
    // ───────────────────────────────────────────────────────────────────

    double getScopeNpv(ScopeId scopeId) const {
        auto it = scopeData_.find(scopeId);
        if (it == scopeData_.end())
            throw std::runtime_error("InMemoryResultStorage::getScopeNpv: scope not stored");
        return it->second.npv;
    }

    std::vector<BucketId> getScopeBucketIds(ScopeId scopeId) const {
        auto it = scopeData_.find(scopeId);
        if (it == scopeData_.end()) return {};
        return it->second.bucketIds;
    }

    std::vector<double> getScopeBucketValues(ScopeId scopeId) const {
        auto it = scopeData_.find(scopeId);
        if (it == scopeData_.end()) return {};
        return it->second.bucketValues;
    }

    bool hasScopeSensitivities(ScopeId scopeId) const {
        auto it = scopeData_.find(scopeId);
        if (it == scopeData_.end()) return false;
        return !it->second.sensitivityIds.empty();
    }

    std::vector<SensitivityId> getScopeSensitivityIds(ScopeId scopeId) const {
        auto it = scopeData_.find(scopeId);
        if (it == scopeData_.end()) return {};
        return it->second.sensitivityIds;
    }

    std::vector<double> getScopeSensitivityValues(ScopeId scopeId) const {
        auto it = scopeData_.find(scopeId);
        if (it == scopeData_.end()) return {};
        return it->second.sensitivityValues;
    }

    // ───────────────────────────────────────────────────────────────────
    // Read-back: per-pack trade group
    // ───────────────────────────────────────────────────────────────────

    std::vector<int64_t> getTradePackIds() const {
        std::vector<int64_t> result;
        for (const auto& kv : tradeGroupData_) {
            result.push_back(kv.first);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    std::vector<TradeId> getTradeIds(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return {};
        return it->second.tradeIds;
    }

    std::vector<double> getTradeNpvs(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return {};
        return it->second.npvs;
    }

    std::vector<BucketId> getTradeBucketIds(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return {};
        return it->second.bucketIds;
    }

    std::vector<double> getTradeBucketedSensitivities(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return {};
        return it->second.bucketedSensitivities;
    }

    size_t getTradeBucketedSensitivityCols(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return 0;
        return it->second.bucketIds.size();
    }

    bool hasTradeSensitivities(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return false;
        return !it->second.sensitivityIds.empty();
    }

    std::vector<SensitivityId> getTradeSensitivityIds(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return {};
        return it->second.sensitivityIds;
    }

    std::vector<double> getTradeSensitivities(int64_t packId) const {
        auto it = tradeGroupData_.find(packId);
        if (it == tradeGroupData_.end()) return {};
        return it->second.sensitivities;
    }

    // ───────────────────────────────────────────────────────────────────
    // Read-back: trade pack registration mapping
    // ───────────────────────────────────────────────────────────────────

    std::vector<int64_t> getRegisteredPackIds() const {
        std::vector<int64_t> result;
        for (const auto& kv : registeredPacks_) {
            result.push_back(kv.first);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    std::vector<TradeId> getRegisteredPackTradeIds(int64_t packId) const {
        auto it = registeredPacks_.find(packId);
        if (it == registeredPacks_.end()) return {};
        return it->second;
    }

    int64_t getTradePackId(TradeId tradeId) const {
        auto it = tradeToPackMapping_.find(tradeId);
        if (it == tradeToPackMapping_.end())
            throw std::runtime_error("InMemoryResultStorage::getTradePackId: trade not registered");
        return it->second.first;
    }

    int32_t getTradeIndexInPack(TradeId tradeId) const {
        auto it = tradeToPackMapping_.find(tradeId);
        if (it == tradeToPackMapping_.end())
            throw std::runtime_error("InMemoryResultStorage::getTradeIndexInPack: trade not registered");
        return it->second.second;
    }

    // ───────────────────────────────────────────────────────────────────
    // Query
    // ───────────────────────────────────────────────────────────────────

    std::vector<ScopeId> getStoredScopeIds() const {
        std::vector<ScopeId> result;
        for (const auto& kv : scopeData_) {
            result.push_back(kv.first);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    // ── Cashflows ──────────────────────────────────────────────────────
    void registerCashflowSchema(
        int64_t packId, const std::vector<FlowId>& flowIds,
        const std::vector<TradeId>& tradeIds, const std::vector<int32_t>& legOrdinals,
        const std::vector<int32_t>& sequenceNos, const std::vector<int32_t>& payDateSerials,
        const std::vector<int32_t>& flowTypeIdx, const std::vector<int32_t>& currencyIdx,
        const std::vector<std::string>& flowTypeDict,
        const std::vector<std::string>& currencyDict,
        const std::string& backendId, const std::string& backendVersion) override {
        auto& sc = cashflowSchema_[packId];
        sc.flowIds=flowIds; sc.tradeIds=tradeIds; sc.legOrdinals=legOrdinals;
        sc.sequenceNos=sequenceNos; sc.payDateSerials=payDateSerials;
        sc.flowTypeIdx=flowTypeIdx; sc.currencyIdx=currencyIdx;
        sc.flowTypeDict=flowTypeDict; sc.currencyDict=currencyDict;
        sc.backendId=backendId; sc.backendVersion=backendVersion;
        ++schemaPushCount_;
    }
    void storeCashflowValues(int64_t packId, const std::vector<double>& a,
                             const std::vector<double>& pv,
                             const std::vector<double>& pvb) override {
        auto& v = cashflowValues_[packId];
        v.amounts=a; v.presentValues=pv; v.presentValuesBase=pvb;
        ++valuePushCount_;
    }
    void storeCashflowAggregates(ScopeId scopeId,
                                 const std::vector<CashflowAggregate>& aggs) override {
        cashflowAggregates_[scopeId] = aggs; ++aggregatePushCount_;
    }

    std::vector<CashflowAggregate> getCashflowAggregates(ScopeId s) const {
        auto it = cashflowAggregates_.find(s);
        return it==cashflowAggregates_.end() ? std::vector<CashflowAggregate>{} : it->second;
    }
    std::vector<double> getCashflowValues(int64_t packId, FlowAmountField f) const {
        auto it = cashflowValues_.find(packId);
        if (it == cashflowValues_.end()) return {};
        switch (f) {
        case FlowAmountField::Amount:       return it->second.amounts;
        case FlowAmountField::PresentValue: return it->second.presentValues;
        default:                            return it->second.presentValuesBase;
        }
    }
    std::string getCashflowBackendId(int64_t packId) const {
        auto it = cashflowSchema_.find(packId);
        return it==cashflowSchema_.end() ? std::string() : it->second.backendId;
    }
    //! The schema must be pushed ONCE per pack, never per tick.
    int64_t schemaPushCount()    const { return schemaPushCount_; }
    int64_t valuePushCount()     const { return valuePushCount_; }
    int64_t aggregatePushCount() const { return aggregatePushCount_; }

    void storePnlAggregates(int64_t calculationId,
                            const std::vector<ScopeId>& scopeIds,
                            const std::vector<PnlAggregate>& aggregates) override {
        (void)calculationId;
        for (size_t i = 0; i < scopeIds.size() && i < aggregates.size(); ++i)
            pnlAggregates_[scopeIds[i]] = aggregates[i];
        ++pnlPushCount_;
    }
    const std::unordered_map<ScopeId, PnlAggregate>& pnlAggregates() const { return pnlAggregates_; }
    int64_t pnlPushCount() const { return pnlPushCount_; }

private:
    struct CashflowSchema {
        std::vector<FlowId> flowIds; std::vector<TradeId> tradeIds;
        std::vector<int32_t> legOrdinals, sequenceNos, payDateSerials, flowTypeIdx, currencyIdx;
        std::vector<std::string> flowTypeDict, currencyDict;
        std::string backendId, backendVersion;
    };
    struct CashflowValues { std::vector<double> amounts, presentValues, presentValuesBase; };
    std::unordered_map<int64_t, CashflowSchema> cashflowSchema_;
    std::unordered_map<int64_t, CashflowValues> cashflowValues_;
    std::unordered_map<ScopeId, std::vector<CashflowAggregate>> cashflowAggregates_;
    int64_t schemaPushCount_ = 0, valuePushCount_ = 0, aggregatePushCount_ = 0;
    std::unordered_map<ScopeId, PnlAggregate> pnlAggregates_;
    int64_t pnlPushCount_ = 0;

    struct ScopeData {
        double npv = 0.0;
        std::vector<BucketId> bucketIds;
        std::vector<double> bucketValues;
        std::vector<SensitivityId> sensitivityIds;
        std::vector<double> sensitivityValues;
    };
    struct TradeGroupData {
        std::vector<TradeId> tradeIds;
        std::vector<double> npvs;
        std::vector<BucketId> bucketIds;
        std::vector<double> bucketedSensitivities;     // row-major matrix
        std::vector<SensitivityId> sensitivityIds;
        std::vector<double> sensitivities;             // row-major matrix
    };
    int64_t calculationId_ = 0;
    int64_t calcStartMs_ = 0;
    int64_t pricingEndMs_ = 0;
    std::unordered_map<ScopeId, ScopeData> scopeData_;
    std::unordered_map<int64_t, TradeGroupData> tradeGroupData_;

    // Trade pack registration mapping (persisted across calculations)
    std::unordered_map<int64_t, std::vector<TradeId>> registeredPacks_;
    std::unordered_map<TradeId, std::pair<int64_t, int32_t>> tradeToPackMapping_;

    // Name metadata
    std::unordered_map<ScopeId, std::string> scopeNames_;
    std::unordered_map<BucketId, std::string> bucketNames_;
    std::unordered_map<SensitivityId, std::string> sensitivityNames_;
    std::unordered_map<TradeId, std::string> tradeNames_;
    std::unordered_map<TradeId, std::vector<ScopeId>> tradeScopes_;
};

} // namespace aadc_liverisk
