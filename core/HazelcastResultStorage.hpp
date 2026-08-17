/*
 * HazelcastResultStorage - Pushes calculation results to a Hazelcast cluster
 *
 * Binary serialization format for each key type:
 *
 * Scope pricing:       "Scope:{scopeId}:pricing"       → [double npv]
 * Scope risk:          "Scope:{scopeId}:risk"           → [int32 numBuckets][int64 bucketId_0]...[double val_0]...
 * Scope sensitivities: "Scope:{scopeId}:sensitivities"  → [int32 numSensi][int64 sensiId_0]...[double val_0]...
 * Trade pricing:       "Trade:{packId}:pricing"          → [int32 numTrades][int64 tradeId_0]...[double npv_0]...
 * Trade risk:          "Trade:{packId}:risk"             → [int32 numTrades][int32 numBuckets][int64 tradeId_0]...[int64 bucketId_0]...[double matrix...]
 * Trade sensitivities: "Trade:{packId}:sensitivities"    → [int32 numTrades][int32 numSensi][int64 tradeId_0]...[int64 sensiId_0]...[double matrix...]
 * Trade mapping:       "TradeMapping"                    → [int32 numEntries][int64 tradeId][int64 packId][int32 indexInPack]...
 * Calculation ID:      "CalculationId"                   → [int64 calculationId]
 *
 * endStore() flushes all accumulated entries via put_all() in one network round-trip.
 * registerTradePack() writes immediately (outside calculation cycle).
 */

#pragma once

#include "ResultStorage.hpp"
#include "CashflowWire.hpp"

#include <hazelcast/client/hazelcast_client.h>

#include <chrono>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

class HazelcastResultStorage : public ResultStorage {
public:
    struct Config {
        std::string clusterName = "liverisk-cluster";
        std::string address = "127.0.0.1";
        int port = 5701;
        std::string mapName = "risk_results";
    };

    explicit HazelcastResultStorage(const Config& config)
        : config_(config),
          client_(createClient(config)),
          map_(client_.get_map(config.mapName).get()) {
    }

    ~HazelcastResultStorage() override = default;

    void beginStore(int64_t calculationId) override {
        batch_.clear();
        // Store calculation ID
        std::vector<hazelcast::byte> buf(sizeof(int64_t), 0);
        std::memcpy(buf.data(), &calculationId, sizeof(int64_t));
        batch_["CalculationId"] = std::move(buf);
    }

    void storeTimings(int64_t calcStartMs, int64_t pricingEndMs) override {
        pendingCalcStartMs_ = calcStartMs;
        pendingPricingEndMs_ = pricingEndMs;
    }

    void endStore() override {
        if (!batch_.empty()) {
            map_->put_all<std::string, std::vector<hazelcast::byte>>(batch_).get();
            auto pushEndMs = epochMs();
            batch_.clear();

            // Write timings as separate put (after the batch)
            std::string json = "{\"calcStartMs\":" + std::to_string(pendingCalcStartMs_)
                + ",\"pricingEndMs\":" + std::to_string(pendingPricingEndMs_)
                + ",\"pushEndMs\":" + std::to_string(pushEndMs) + "}";
            std::vector<hazelcast::byte> buf(json.begin(), json.end());
            map_->put<std::string, std::vector<hazelcast::byte>>("Meta:Timings", buf).get();
        }
    }

    void registerTradePack(int64_t packId, const std::vector<TradeId>& tradeIds) override {
        // Accumulate into persistent mapping
        for (size_t i = 0; i < tradeIds.size(); ++i) {
            tradeMappingEntries_.push_back({tradeIds[i].value, packId, static_cast<int32_t>(i)});
        }

        // Serialize full TradeMapping and write immediately
        size_t numEntries = tradeMappingEntries_.size();
        size_t bufSize = sizeof(int32_t) + numEntries * (sizeof(int64_t) + sizeof(int64_t) + sizeof(int32_t));
        std::vector<hazelcast::byte> buf(bufSize, 0);
        auto* p = reinterpret_cast<char*>(buf.data());

        int32_t n = static_cast<int32_t>(numEntries);
        std::memcpy(p, &n, sizeof(int32_t)); p += sizeof(int32_t);

        for (const auto& e : tradeMappingEntries_) {
            std::memcpy(p, &e.tradeId, sizeof(int64_t)); p += sizeof(int64_t);
            std::memcpy(p, &e.packId, sizeof(int64_t)); p += sizeof(int64_t);
            std::memcpy(p, &e.indexInPack, sizeof(int32_t)); p += sizeof(int32_t);
        }

        map_->set("TradeMapping", buf).get();
    }

    void storeScopeNpv(ScopeId scopeId, double npv) override {
        std::string key = "Scope:" + std::to_string(scopeId.value) + ":pricing";
        std::vector<hazelcast::byte> buf(sizeof(double), 0);
        std::memcpy(buf.data(), &npv, sizeof(double));
        batch_[key] = std::move(buf);
    }

    void storeScopeBucketedSensitivities(
        ScopeId scopeId,
        const std::vector<BucketId>& bucketIds,
        const std::vector<double>& values) override {

        std::string key = "Scope:" + std::to_string(scopeId.value) + ":risk";
        int32_t numBuckets = static_cast<int32_t>(bucketIds.size());
        size_t bufSize = sizeof(int32_t) + numBuckets * sizeof(int64_t) + numBuckets * sizeof(double);
        std::vector<hazelcast::byte> buf(bufSize, 0);
        auto* p = reinterpret_cast<char*>(buf.data());

        std::memcpy(p, &numBuckets, sizeof(int32_t)); p += sizeof(int32_t);
        for (const auto& bid : bucketIds) {
            std::memcpy(p, &bid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        std::memcpy(p, values.data(), numBuckets * sizeof(double));

        batch_[key] = std::move(buf);
    }

    void storeScopeSensitivities(
        ScopeId scopeId,
        const std::vector<SensitivityId>& sensitivityIds,
        const std::vector<double>& values) override {

        std::string key = "Scope:" + std::to_string(scopeId.value) + ":sensitivities";
        int32_t numSensi = static_cast<int32_t>(sensitivityIds.size());
        size_t bufSize = sizeof(int32_t) + numSensi * sizeof(int64_t) + numSensi * sizeof(double);
        std::vector<hazelcast::byte> buf(bufSize, 0);
        auto* p = reinterpret_cast<char*>(buf.data());

        std::memcpy(p, &numSensi, sizeof(int32_t)); p += sizeof(int32_t);
        for (const auto& sid : sensitivityIds) {
            std::memcpy(p, &sid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        std::memcpy(p, values.data(), numSensi * sizeof(double));

        batch_[key] = std::move(buf);
    }

    void storeTradeNpvs(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<double>& npvs) override {

        std::string key = "Trade:" + std::to_string(packId) + ":pricing";
        int32_t numTrades = static_cast<int32_t>(tradeIds.size());
        size_t bufSize = sizeof(int32_t) + numTrades * sizeof(int64_t) + numTrades * sizeof(double);
        std::vector<hazelcast::byte> buf(bufSize, 0);
        auto* p = reinterpret_cast<char*>(buf.data());

        std::memcpy(p, &numTrades, sizeof(int32_t)); p += sizeof(int32_t);
        for (const auto& tid : tradeIds) {
            std::memcpy(p, &tid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        std::memcpy(p, npvs.data(), numTrades * sizeof(double));

        batch_[key] = std::move(buf);
    }

    void storeTradeBucketedSensitivities(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<BucketId>& bucketIds,
        const std::vector<double>& riskMatrix) override {

        std::string key = "Trade:" + std::to_string(packId) + ":risk";
        int32_t numTrades = static_cast<int32_t>(tradeIds.size());
        int32_t numBuckets = static_cast<int32_t>(bucketIds.size());
        size_t matrixSize = static_cast<size_t>(numTrades) * numBuckets;
        size_t bufSize = sizeof(int32_t) * 2
            + numTrades * sizeof(int64_t)
            + numBuckets * sizeof(int64_t)
            + matrixSize * sizeof(double);
        std::vector<hazelcast::byte> buf(bufSize, 0);
        auto* p = reinterpret_cast<char*>(buf.data());

        std::memcpy(p, &numTrades, sizeof(int32_t)); p += sizeof(int32_t);
        std::memcpy(p, &numBuckets, sizeof(int32_t)); p += sizeof(int32_t);
        for (const auto& tid : tradeIds) {
            std::memcpy(p, &tid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        for (const auto& bid : bucketIds) {
            std::memcpy(p, &bid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        std::memcpy(p, riskMatrix.data(), matrixSize * sizeof(double));

        batch_[key] = std::move(buf);
    }

    void storeTradeSensitivities(
        int64_t packId,
        const std::vector<TradeId>& tradeIds,
        const std::vector<SensitivityId>& sensitivityIds,
        const std::vector<double>& riskMatrix) override {

        std::string key = "Trade:" + std::to_string(packId) + ":sensitivities";
        int32_t numTrades = static_cast<int32_t>(tradeIds.size());
        int32_t numSensi = static_cast<int32_t>(sensitivityIds.size());
        size_t matrixSize = static_cast<size_t>(numTrades) * numSensi;
        size_t bufSize = sizeof(int32_t) * 2
            + numTrades * sizeof(int64_t)
            + numSensi * sizeof(int64_t)
            + matrixSize * sizeof(double);
        std::vector<hazelcast::byte> buf(bufSize, 0);
        auto* p = reinterpret_cast<char*>(buf.data());

        std::memcpy(p, &numTrades, sizeof(int32_t)); p += sizeof(int32_t);
        std::memcpy(p, &numSensi, sizeof(int32_t)); p += sizeof(int32_t);
        for (const auto& tid : tradeIds) {
            std::memcpy(p, &tid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        for (const auto& sid : sensitivityIds) {
            std::memcpy(p, &sid.value, sizeof(int64_t)); p += sizeof(int64_t);
        }
        std::memcpy(p, riskMatrix.data(), matrixSize * sizeof(double));

        batch_[key] = std::move(buf);
    }

    // ═══════════════════════════════════════════════════════════════════
    // Cashflows -- COLUMNAR, one map entry per column.
    //
    // The consumer is an Arrow-IPC columnar pipeline feeding an in-memory grid,
    // so per-column entries land 1:1 on what it already expects; a single
    // row-oriented blob would have to be parsed and transposed on arrival.
    //
    // Encoding lives in CashflowWire.hpp, deliberately free of any Hazelcast
    // type, so the byte layout is unit-tested even though this file cannot be
    // compiled without hazelcast-cpp-client (BUILD_HAZELCAST defaults OFF).
    // ═══════════════════════════════════════════════════════════════════

    //! STATIC. Once per pack at registration -- never per tick.
    void registerCashflowSchema(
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
        const std::string& backendVersion) override {

        namespace w = aadc_liverisk::wire;
        auto put = [&](const char* c, std::vector<char> v) {
            batch_[w::schemaKey(packId, c)] =
                std::vector<hazelcast::byte>(v.begin(), v.end());
        };
        put(w::col::kFlowId,       w::encodeIdColumn(flowIds));
        put(w::col::kTradeId,      w::encodeIdColumn(tradeIds));
        put(w::col::kLegOrdinal,   w::encodeColumn(legOrdinals));
        put(w::col::kSequenceNo,   w::encodeColumn(sequenceNos));
        put(w::col::kPayDate,      w::encodeColumn(payDateSerials));
        put(w::col::kFlowTypeIdx,  w::encodeColumn(flowTypeIdx));
        put(w::col::kCurrencyIdx,  w::encodeColumn(currencyIdx));
        put(w::col::kFlowTypeDict, w::encodeStringColumn(flowTypeDict));
        put(w::col::kCurrencyDict, w::encodeStringColumn(currencyDict));
        // Which vocabulary these rows speak. Flow types are backend-bound, and
        // neither ORE nor rateslib treats its type set as a stability contract,
        // so a consumer must be able to tell what it is reading.
        put(w::col::kBackend, w::encodeStringColumn({backendId, backendVersion}));
    }

    //! HOT, PerFlow only. Three float64 columns. No strings, no ids.
    void storeCashflowValues(
        int64_t packId,
        const std::vector<double>& amounts,
        const std::vector<double>& presentValues,
        const std::vector<double>& presentValuesBase) override {

        namespace w = aadc_liverisk::wire;
        auto put = [&](const char* c, std::vector<char> v) {
            batch_[w::valuesKey(packId, c)] =
                std::vector<hazelcast::byte>(v.begin(), v.end());
        };
        put(w::col::kAmount,       w::encodeColumn(amounts));
        put(w::col::kPresentValue, w::encodeColumn(presentValues));
        put(w::col::kPvBase,       w::encodeColumn(presentValuesBase));
    }

    //! HOT and small -- the fast-path payload.
    void storeCashflowAggregates(
        ScopeId scopeId,
        const std::vector<CashflowAggregate>& aggregates) override {

        namespace w = aadc_liverisk::wire;
        for (auto& [column, payload] : w::encodeAggregates(aggregates)) {
            batch_[w::aggregateKey(scopeId.value, column)] =
                std::vector<hazelcast::byte>(payload.begin(), payload.end());
        }
    }

    void storeNameMappings(
        const std::vector<std::pair<ScopeId, std::string>>& scopeNames,
        const std::vector<std::pair<BucketId, std::string>>& bucketNames,
        const std::vector<std::pair<SensitivityId, std::string>>& sensitivityNames,
        const std::vector<std::pair<TradeId, std::string>>& tradeNames,
        const std::vector<std::pair<TradeId, std::vector<ScopeId>>>& tradeScopes
    ) override {
        auto toBytes = [](const std::string& s) {
            return std::vector<hazelcast::byte>(s.begin(), s.end());
        };
        auto escapeJson = [](const std::string& s) {
            std::string out;
            for (char c : s) {
                if (c == '"') out += "\\\"";
                else if (c == '\\') out += "\\\\";
                else out += c;
            }
            return out;
        };

        // Meta:ScopeNames → {"1":"DESK_A","2":"DESK_B"}
        {
            std::string json = "{";
            for (size_t i = 0; i < scopeNames.size(); ++i) {
                if (i > 0) json += ",";
                json += "\"" + std::to_string(scopeNames[i].first.value) + "\":\"" + escapeJson(scopeNames[i].second) + "\"";
            }
            json += "}";
            batch_["Meta:ScopeNames"] = toBytes(json);
        }

        // Meta:BucketNames
        {
            std::string json = "{";
            for (size_t i = 0; i < bucketNames.size(); ++i) {
                if (i > 0) json += ",";
                json += "\"" + std::to_string(bucketNames[i].first.value) + "\":\"" + escapeJson(bucketNames[i].second) + "\"";
            }
            json += "}";
            batch_["Meta:BucketNames"] = toBytes(json);
        }

        // Meta:SensitivityNames
        {
            std::string json = "{";
            for (size_t i = 0; i < sensitivityNames.size(); ++i) {
                if (i > 0) json += ",";
                json += "\"" + std::to_string(sensitivityNames[i].first.value) + "\":\"" + escapeJson(sensitivityNames[i].second) + "\"";
            }
            json += "}";
            batch_["Meta:SensitivityNames"] = toBytes(json);
        }

        // Meta:TradeNames
        {
            std::string json = "{";
            for (size_t i = 0; i < tradeNames.size(); ++i) {
                if (i > 0) json += ",";
                json += "\"" + std::to_string(tradeNames[i].first.value) + "\":\"" + escapeJson(tradeNames[i].second) + "\"";
            }
            json += "}";
            batch_["Meta:TradeNames"] = toBytes(json);
        }

        // Meta:TradeScopes → {"1":[0,1],"2":[0,2]}
        {
            std::string json = "{";
            for (size_t i = 0; i < tradeScopes.size(); ++i) {
                if (i > 0) json += ",";
                json += "\"" + std::to_string(tradeScopes[i].first.value) + "\":[";
                for (size_t j = 0; j < tradeScopes[i].second.size(); ++j) {
                    if (j > 0) json += ",";
                    json += std::to_string(tradeScopes[i].second[j].value);
                }
                json += "]";
            }
            json += "}";
            batch_["Meta:TradeScopes"] = toBytes(json);
        }
    }

private:
    static hazelcast::client::hazelcast_client createClient(const Config& config) {
        auto clientConfig = hazelcast::client::client_config();
        clientConfig.set_cluster_name(config.clusterName);
        clientConfig.get_network_config().add_address(
            hazelcast::client::address(config.address, config.port));
        return hazelcast::new_client(std::move(clientConfig)).get();
    }

    struct TradeMappingEntry {
        int64_t tradeId;
        int64_t packId;
        int32_t indexInPack;
    };

    Config config_;
    hazelcast::client::hazelcast_client client_;
    std::shared_ptr<hazelcast::client::imap> map_;
    std::unordered_map<std::string, std::vector<hazelcast::byte>> batch_;
    std::vector<TradeMappingEntry> tradeMappingEntries_;
    int64_t pendingCalcStartMs_ = 0;
    int64_t pendingPricingEndMs_ = 0;
};

} // namespace aadc_liverisk
