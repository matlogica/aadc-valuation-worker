/*
 * Tests for ResultStorage
 *
 * Validates InMemoryResultStorage integration with AADCMockPricingWorker.
 * Tests the full pipeline: calculate -> storeResults -> read-back from storage.
 *
 * Trade-level data is grouped by kernel pack (packId = kernel index).
 * In our test setup: kernel 0 has T1, kernel 1 has T2.
 */

#include "AADCMockPricingWorker.hpp"
#include "../core/ResultStorage.hpp"

#include <gtest/gtest.h>
#include <cmath>
#include <memory>
#include "CashflowWire.hpp"
#include <map>

using namespace aadc_liverisk;
using namespace aadc_liverisk::mock;

// ═══════════════════════════════════════════════════════════════════════════
// Helper: create a worker with standard test trades and buckets
// ═══════════════════════════════════════════════════════════════════════════

static std::shared_ptr<MockConfig> makeConfig() {
    auto config = std::make_shared<MockConfig>();
    config->build();
    return config;
}

static const double kRate = 0.03;
static const double kDF1Y = std::exp(-kRate * 1.0);
static const double kDF5Y = std::exp(-kRate * 5.0);
static const double kFxEURUSD = 1.10;

static double swapNPV(double notional, double fixedRate, double df1, double df2,
                      double df3, double df4, double df5) {
    double fixedLeg = notional * fixedRate * (df1 + df2 + df3 + df4 + df5);
    double floatLeg = notional * (1.0 - df5);
    return fixedLeg - floatLeg;
}

static double expectedSwapNPV() {
    double df2 = std::exp(-kRate * 2.0);
    double df3 = std::exp(-kRate * 3.0);
    double df4 = std::exp(-kRate * 4.0);
    return swapNPV(1000000.0, 0.05, kDF1Y, df2, df3, df4, kDF5Y);
}

static double expectedFxFwdNPV() {
    return 500000.0 * (kFxEURUSD - 1.08) * kDF1Y;
}

// Setup helper: worker with two trades, two custom scopes, and two buckets
struct WorkerFixture {
    AADCMockPricingWorker worker;
    ScopeId deskA;
    ScopeId deskB;
    std::vector<TradeId> tradeIdsA;
    std::vector<TradeId> tradeIdsB;

    WorkerFixture() : worker(makeConfig()) {
        deskA = worker.registerAggregationScope("DESK_A");
        deskB = worker.registerAggregationScope("DESK_B");

        tradeIdsA = worker.addTrades(
            "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
        tradeIdsB = worker.addTrades(
            "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {deskB});

        // Register buckets
        worker.registerBucketWithId("DiscountCurve/USD/1Y", BucketId(100));
        worker.registerBucketWithId("DiscountCurve/USD/5Y", BucketId(105));
        worker.registerBucketWithId("FX/EUR", BucketId(200));

        worker.mapSensitivityToBucket("USD-SOFR/45671", "DiscountCurve/USD/1Y");
        worker.mapSensitivityToBucket("USD-SOFR/47131", "DiscountCurve/USD/5Y");
        worker.mapSensitivityToBucket("FX/EURUSD", "FX/EUR");
    }
};

// ═══════════════════════════════════════════════════════════════════════════
// Tests
// ═══════════════════════════════════════════════════════════════════════════

TEST(ResultStorageTestSuite, ResultStorageBasic) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    EXPECT_EQ(f.worker.getResultStorage(), storage);

    f.worker.calculate();

    // Verify scope NPVs stored
    auto storedScopes = storage->getStoredScopeIds();
    EXPECT_GE(storedScopes.size(), 2u);  // at least DESK_A and DESK_B

    double deskANpv = storage->getScopeNpv(f.deskA);
    EXPECT_NEAR(deskANpv, expectedSwapNPV(), 0.01);

    double deskBNpv = storage->getScopeNpv(f.deskB);
    EXPECT_NEAR(deskBNpv, expectedFxFwdNPV(), 0.01);
}

TEST(ResultStorageTestSuite, ResultStorageBucketedSensitivities) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    CalculateOptions opts;
    opts.computeRisk = true;
    f.worker.calculate(opts);

    // DESK_A: should have bucket 100 (1Y) and 105 (5Y)
    auto bucketIds = storage->getScopeBucketIds(f.deskA);
    auto bucketValues = storage->getScopeBucketValues(f.deskA);
    EXPECT_EQ(bucketIds.size(), bucketValues.size());
    EXPECT_GE(bucketIds.size(), 2u);

    // Find and verify bucket values
    for (size_t i = 0; i < bucketIds.size(); ++i) {
        if (bucketIds[i] == BucketId(100)) {
            EXPECT_NEAR(bucketValues[i], 50000.0, 0.01);  // dNPV/dDF_1Y = N*R
        } else if (bucketIds[i] == BucketId(105)) {
            EXPECT_NEAR(bucketValues[i], 1050000.0, 0.01);  // dNPV/dDF_5Y = N*R + N
        }
    }

    // DESK_B: should have bucket 100 (1Y DF) and 200 (FX)
    auto bucketIdsB = storage->getScopeBucketIds(f.deskB);
    auto bucketValuesB = storage->getScopeBucketValues(f.deskB);
    EXPECT_EQ(bucketIdsB.size(), bucketValuesB.size());
    EXPECT_GE(bucketIdsB.size(), 2u);
}

TEST(ResultStorageTestSuite, ResultStorageSensitivities) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.storeSensitivities = true;
    f.worker.calculate(opts);

    // DESK_A should have per-input sensitivities
    EXPECT_TRUE(storage->hasScopeSensitivities(f.deskA));
    auto sensiIds = storage->getScopeSensitivityIds(f.deskA);
    auto sensiValues = storage->getScopeSensitivityValues(f.deskA);
    EXPECT_EQ(sensiIds.size(), sensiValues.size());
    EXPECT_EQ(sensiIds.size(), 5u);  // 5 DFs for the swap

    // Verify at least one sensitivity value is non-zero
    bool hasNonZero = false;
    for (double v : sensiValues) {
        if (v != 0.0) hasNonZero = true;
    }
    EXPECT_TRUE(hasNonZero);
}

TEST(ResultStorageTestSuite, ResultStorageSensitivitiesOff) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.storeSensitivities = false;  // default
    f.worker.calculate(opts);

    // Sensitivities should NOT be stored
    EXPECT_FALSE(storage->hasScopeSensitivities(f.deskA));
    EXPECT_FALSE(storage->hasScopeSensitivities(f.deskB));

    auto sensiIds = storage->getScopeSensitivityIds(f.deskA);
    EXPECT_TRUE(sensiIds.empty());
}

TEST(ResultStorageTestSuite, ResultStorageTradeBatched) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    f.worker.calculate(opts);

    // Pack 0 = kernel 0 = T1 (DESK_A)
    auto tradeIdsPack0 = storage->getTradeIds(0);
    EXPECT_EQ(tradeIdsPack0.size(), 1u);  // T1 only

    auto tradeNpvsPack0 = storage->getTradeNpvs(0);
    EXPECT_EQ(tradeNpvsPack0.size(), 1u);
    EXPECT_NEAR(tradeNpvsPack0[0], expectedSwapNPV(), 0.01);

    // Check bucketed sensitivity matrix dimensions
    auto tradeBucketIds = storage->getTradeBucketIds(0);
    auto tradeRiskMatrix = storage->getTradeBucketedSensitivities(0);
    size_t cols = storage->getTradeBucketedSensitivityCols(0);

    EXPECT_EQ(cols, tradeBucketIds.size());
    EXPECT_EQ(tradeRiskMatrix.size(), tradeIdsPack0.size() * cols);

    // Pack 1 = kernel 1 = T2 (DESK_B)
    auto tradeIdsPack1 = storage->getTradeIds(1);
    EXPECT_EQ(tradeIdsPack1.size(), 1u);  // T2 only

    // Verify pack IDs
    auto packIds = storage->getTradePackIds();
    EXPECT_EQ(packIds.size(), 2u);
    EXPECT_EQ(packIds[0], 0);
    EXPECT_EQ(packIds[1], 1);
}

TEST(ResultStorageTestSuite, ResultStorageScopeFilter) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.scopeIds = {f.deskA};
    f.worker.calculate(opts);

    // Only DESK_A should be stored
    auto storedScopes = storage->getStoredScopeIds();
    EXPECT_EQ(storedScopes.size(), 1u);
    EXPECT_EQ(storedScopes[0], f.deskA);

    // DESK_B should not be stored
    EXPECT_THROW(storage->getScopeNpv(f.deskB), std::runtime_error);
}

TEST(ResultStorageTestSuite, ResultStorageNoStorage) {
    WorkerFixture f;
    // No storage set — calculate should work without crashing
    EXPECT_EQ(f.worker.getResultStorage(), nullptr);

    f.worker.calculate();
    EXPECT_NEAR(f.worker.getPriceByScope(f.deskA), expectedSwapNPV(), 0.01);
}

TEST(ResultStorageTestSuite, ResultStorageBeginStoreClears) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    f.worker.calculate();
    auto storedScopes1 = storage->getStoredScopeIds();
    EXPECT_GE(storedScopes1.size(), 2u);

    // Calculate again — beginStore should clear previous results
    f.worker.calculate();
    auto storedScopes2 = storage->getStoredScopeIds();
    EXPECT_EQ(storedScopes1.size(), storedScopes2.size());
}

TEST(ResultStorageTestSuite, ResultStorageTradeSensitivities) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    opts.storeSensitivities = true;
    f.worker.calculate(opts);

    // Trade-level sensitivities for pack 0 (kernel 0 = T1)
    EXPECT_TRUE(storage->hasTradeSensitivities(0));
    auto sensiIds = storage->getTradeSensitivityIds(0);
    auto sensiMatrix = storage->getTradeSensitivities(0);
    auto tradeIds = storage->getTradeIds(0);

    EXPECT_EQ(sensiIds.size(), 5u);  // 5 DFs
    EXPECT_EQ(sensiMatrix.size(), tradeIds.size() * sensiIds.size());

    // Without storeSensitivities, should not be stored
    CalculateOptions opts2;
    opts2.computeRisk = true;
    opts2.tradeLevelRisk = true;
    opts2.storeSensitivities = false;
    f.worker.calculate(opts2);
    EXPECT_FALSE(storage->hasTradeSensitivities(0));
}

TEST(ResultStorageTestSuite, ResultStorageCalculationId) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    EXPECT_EQ(storage->getCalculationId(), 0);

    CalculateOptions opts;
    opts.calculationId = 42;
    f.worker.calculate(opts);
    EXPECT_EQ(storage->getCalculationId(), 42);

    // Next calculate with different ID replaces it
    opts.calculationId = 100;
    f.worker.calculate(opts);
    EXPECT_EQ(storage->getCalculationId(), 100);
}

TEST(ResultStorageTestSuite, ResultStorageTradePackMapping) {
    WorkerFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.worker.setResultStorage(storage);

    // registerTradePack is called during addTrades, but storage was set after addTrades.
    // Set storage first, then add trades to test registerTradePack.
    AADCMockPricingWorker worker2(makeConfig());
    auto storage2 = std::make_shared<InMemoryResultStorage>();
    worker2.setResultStorage(storage2);

    ScopeId dA = worker2.registerAggregationScope("A");
    auto tids = worker2.addTrades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {dA});

    // Verify trade pack registration
    auto packIds = storage2->getRegisteredPackIds();
    EXPECT_EQ(packIds.size(), 1u);
    EXPECT_EQ(packIds[0], 0);

    auto packTrades = storage2->getRegisteredPackTradeIds(0);
    EXPECT_EQ(packTrades.size(), 1u);
    EXPECT_EQ(packTrades[0], tids[0]);

    // Verify trade → pack mapping
    EXPECT_EQ(storage2->getTradePackId(tids[0]), 0);
    EXPECT_EQ(storage2->getTradeIndexInPack(tids[0]), 0);

    // Add a second kernel
    auto tids2 = worker2.addTrades(
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {dA});

    auto packIds2 = storage2->getRegisteredPackIds();
    EXPECT_EQ(packIds2.size(), 2u);
    EXPECT_EQ(storage2->getTradePackId(tids2[0]), 1);
    EXPECT_EQ(storage2->getTradeIndexInPack(tids2[0]), 0);
}

// ═══════════════════════════════════════════════════════════════════════════
// Cashflow wire format (core/CashflowWire.hpp)
//
// HazelcastResultStorage cannot be compiled here -- BUILD_HAZELCAST defaults
// OFF and hazelcast-cpp-client is not vendored -- so the ENCODING is separated
// from the client call and tested directly. The byte layout is the part that
// can be silently wrong; the map put is not.
// ═══════════════════════════════════════════════════════════════════════════

TEST(CashflowWire, FixedWidthColumnRoundTrips) {
    std::vector<double> v{1.5, -2.25, 0.0, 1e300};
    auto buf = aadc_liverisk::wire::encodeColumn(v);
    // int32 count prefix + payload, tightly packed
    EXPECT_EQ(buf.size(), sizeof(int32_t) + v.size() * sizeof(double));
    EXPECT_EQ(aadc_liverisk::wire::decodeColumn<double>(buf), v);
}

TEST(CashflowWire, EmptyColumnIsCountZeroNotEmptyBuffer) {
    auto buf = aadc_liverisk::wire::encodeColumn(std::vector<int32_t>{});
    EXPECT_EQ(buf.size(), sizeof(int32_t));   // a reader must see "0 rows", not EOF
    EXPECT_TRUE(aadc_liverisk::wire::decodeColumn<int32_t>(buf).empty());
}

TEST(CashflowWire, TruncatedBufferRefusedRatherThanGuessed) {
    auto buf = aadc_liverisk::wire::encodeColumn(std::vector<double>{1.0, 2.0, 3.0});
    buf.resize(buf.size() - 4);               // lose part of the last element
    EXPECT_TRUE(aadc_liverisk::wire::decodeColumn<double>(buf).empty())
        << "a short read must fail closed, not return a partial column";
}

TEST(CashflowWire, StrongIdsTravelAsInt64) {
    std::vector<aadc_liverisk::FlowId> ids{
        aadc_liverisk::FlowId(0), aadc_liverisk::FlowId(7), aadc_liverisk::FlowId(1'000'000)};
    auto raw = aadc_liverisk::wire::decodeColumn<int64_t>(
        aadc_liverisk::wire::encodeIdColumn(ids));
    ASSERT_EQ(raw.size(), 3u);
    EXPECT_EQ(raw[0], 0);
    EXPECT_EQ(raw[1], 7);
    EXPECT_EQ(raw[2], 1'000'000);
}

TEST(CashflowWire, StringColumnIsJsonAndEscapes) {
    auto buf = aadc_liverisk::wire::encodeStringColumn({"Interest", "Notional (units)", "a\"b\\c"});
    std::string s(buf.begin(), buf.end());
    EXPECT_EQ(s.front(), '[');
    EXPECT_EQ(s.back(), ']');
    EXPECT_NE(s.find("\"Notional (units)\""), std::string::npos);
    EXPECT_NE(s.find("a\\\"b\\\\c"), std::string::npos) << "quotes and backslashes must escape";
}

TEST(CashflowWire, AggregatesEncodeColumnWise) {
    std::vector<aadc_liverisk::CashflowAggregate> aggs(2);
    aggs[0].payDateSerial = 45000; aggs[0].inflowAmount = 100.0;
    aggs[0].outflowAmount = -25.0; aggs[0].presentValueBase = 70.0;
    aggs[0].inflowCount = 1; aggs[0].flowType = "Interest"; aggs[0].currency = "EUR";
    aggs[1].payDateSerial = 45365; aggs[1].outflowAmount = -50.0;
    aggs[1].presentValueBase = -48.0; aggs[1].outflowCount = 2;
    aggs[1].flowType = "Notional"; aggs[1].currency = "USD";

    std::map<std::string, std::vector<char>> cols;
    for (auto& [k, v] : aadc_liverisk::wire::encodeAggregates(aggs)) cols[k] = v;

    // One entry PER COLUMN -- an Arrow-IPC consumer maps these 1:1.
    EXPECT_EQ(cols.size(), 9u);
    auto dates = aadc_liverisk::wire::decodeColumn<int32_t>(cols["payDateSerial"]);
    ASSERT_EQ(dates.size(), 2u);
    EXPECT_EQ(dates[0], 45000);

    // Gross stays split -- the sink must not net it on the way out.
    auto in  = aadc_liverisk::wire::decodeColumn<double>(cols["inflowAmount"]);
    auto out = aadc_liverisk::wire::decodeColumn<double>(cols["outflowAmount"]);
    EXPECT_DOUBLE_EQ(in[0], 100.0);
    EXPECT_DOUBLE_EQ(out[0], -25.0);
    EXPECT_DOUBLE_EQ(in[1], 0.0);

    std::string ft(cols["flowType"].begin(), cols["flowType"].end());
    EXPECT_EQ(ft, "[\"Interest\",\"Notional\"]");
}

TEST(CashflowWire, KeysSeparateSchemaFromValues) {
    namespace w = aadc_liverisk::wire;
    // Static and hot payloads must not collide: the schema is written once and
    // must survive every subsequent per-tick value write.
    EXPECT_NE(w::schemaKey(0, w::col::kPayDate), w::valuesKey(0, w::col::kPayDate));
    EXPECT_EQ(w::schemaKey(3, "x"), "Cashflow:3:schema:x");
    EXPECT_EQ(w::valuesKey(3, "x"), "Cashflow:3:values:x");
    EXPECT_EQ(w::aggregateKey(2, "y"), "Scope:2:cashflowagg:y");
}
