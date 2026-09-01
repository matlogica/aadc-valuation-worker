/*
 * Tests for AADC Mock Pricing
 *
 * Validates real AADC kernel recording with mock pricing functions.
 * Tests the full pipeline: recording -> forward pass -> market data bump -> sensitivities.
 */

#include "AADCMockPricing.hpp"
#include <algorithm>
#include "../core/KernelThreadPool.hpp"
#include "AADCMockPricingWorker.hpp"

#include <gtest/gtest.h>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace aadc_liverisk;
using namespace aadc_liverisk::mock;

// ═══════════════════════════════════════════════════════════════════════════
// Date and market data constants
// ═══════════════════════════════════════════════════════════════════════════

// Excel serial dates
static const int32_t kAsOf = 45306;           // 2024-01-15
static const int32_t k1Y   = kAsOf + 365;     // 45671 = 14-Jan-2025
static const int32_t k5Y   = kAsOf + 5 * 365; // 47131 = 13-Jan-2029

// Recording-time market data (USD-SOFR rate = 0.03)
static const double kRate = 0.03;
static const double kDF1Y = std::exp(-kRate * 1.0);
static const double kDF2Y = std::exp(-kRate * 2.0);
static const double kDF3Y = std::exp(-kRate * 3.0);
static const double kDF4Y = std::exp(-kRate * 4.0);
static const double kDF5Y = std::exp(-kRate * 5.0);
static const double kFxEURUSD = 1.10;

// EUR-ESTR rate = 0.025
static const double kRateEUR = 0.025;
static const double kDF1Y_EUR = std::exp(-kRateEUR * 1.0);
static const double kDF2Y_EUR = std::exp(-kRateEUR * 2.0);
static const double kDF3Y_EUR = std::exp(-kRateEUR * 3.0);
static const double kDF4Y_EUR = std::exp(-kRateEUR * 4.0);
static const double kDF5Y_EUR = std::exp(-kRateEUR * 5.0);

// Swap NPV helper: fixed leg - float leg
// Fixed leg = N * R * sum(DF_1Y..DF_5Y)
// Float leg = N * (1 - DF_5Y)
static double swapNPV(double notional, double fixedRate, double df1, double df2,
                      double df3, double df4, double df5) {
    double fixedLeg = notional * fixedRate * (df1 + df2 + df3 + df4 + df5);
    double floatLeg = notional * (1.0 - df5);
    return fixedLeg - floatLeg;
}

// Trade string suffix for dates (start=kAsOf, end=k5Y for 5Y trades)
// Format: "TradeId:Type:Notional:Param:Curve:FxPair:StartDate:EndDate"

// ═══════════════════════════════════════════════════════════════════════════
// Excel date utility tests
// ═══════════════════════════════════════════════════════════════════════════

TEST(ExcelDateTest, KnownDates) {
    EXPECT_EQ(excelDateToString(45306), "15-Jan-2024");
    EXPECT_EQ(excelDateToString(45671), "14-Jan-2025");
    EXPECT_EQ(excelDateToString(47131), "13-Jan-2029");
}

TEST(ExcelDateTest, RoundTrip) {
    EXPECT_EQ(stringToExcelDate("15-Jan-2024"), 45306);
    EXPECT_EQ(stringToExcelDate("14-Jan-2025"), 45671);
    EXPECT_EQ(stringToExcelDate("13-Jan-2029"), 47131);
    // Round-trip: string -> int -> string
    EXPECT_EQ(excelDateToString(stringToExcelDate("15-Jan-2024")), "15-Jan-2024");
    EXPECT_EQ(excelDateToString(stringToExcelDate("13-Jan-2029")), "13-Jan-2029");
}

TEST(ExcelDateTest, YearFraction) {
    EXPECT_NEAR(excelDateToYearFrac(k1Y, kAsOf), 1.0, 1e-10);
    EXPECT_NEAR(excelDateToYearFrac(k5Y, kAsOf), 5.0, 1e-10);
}

// ═══════════════════════════════════════════════════════════════════════════
// Direct kernel tests (AADCMockKernelRecorder + AADCMockKernel)
// ═══════════════════════════════════════════════════════════════════════════

TEST(AADCMockPricingTest, Recording) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    ASSERT_NE(kernel, nullptr);
    ASSERT_NE(kernel->aadcFunc, nullptr);
    ASSERT_NE(kernel->workspace, nullptr);
    // NG port (#332): KernelRunner was removed; AADCFunctions is itself the
    // replay drive and the workspace holds the per-block state.
    ASSERT_NE(kernel->aadcFunc, nullptr);

    // 6 market inputs:
    //   T1 Swap registers DF at 1Y,2Y,3Y,4Y,5Y (5 unique DFs)
    //   T2 FxFwd registers DF at 1Y (dedups with T1's 1Y) + FX/EURUSD
    //   Total: 5 DFs + 1 FX = 6
    EXPECT_EQ(kernel->market_inputs.size(), 6u);
    EXPECT_EQ(kernel->inputArgs.size(), 6u);
    EXPECT_EQ(kernel->recording_market_input_values.size(), 6u);
    EXPECT_EQ(kernel->recording_market_input_times.size(), 6u);
    EXPECT_EQ(kernel->recording_market_input_types.size(), 6u);

    // 2 trade outputs
    EXPECT_EQ(kernel->trade_outputs.size(), 2u);
    EXPECT_EQ(kernel->outputResults.size(), 2u);
    EXPECT_EQ(kernel->trade_weights.size(), 2u);
}

TEST(AADCMockPricingTest, ForwardPass) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    // Set inputs to recording values
    kernel->setRecordingValues();

    auto results = kernel->runForward();
    ASSERT_EQ(results.size(), 2u);

    // Swap: fixed leg - float leg
    double expectedSwap = swapNPV(1000000.0, 0.05, kDF1Y, kDF2Y, kDF3Y, kDF4Y, kDF5Y);
    // FxFwd: NPV = 500000 * (1.10 - 1.08) * DF_1Y
    double expectedFxFwd = 500000.0 * (kFxEURUSD - 1.08) * kDF1Y;

    EXPECT_NEAR(results[0], expectedSwap, 0.01);
    EXPECT_NEAR(results[1], expectedFxFwd, 0.01);
}

TEST(AADCMockPricingTest, MarketDataBump) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");
    parser.build();

    auto kernel = recorder.record(parser);

    // Single swap: 5 inputs (USD-SOFR at 1Y,2Y,3Y,4Y,5Y)
    ASSERT_EQ(kernel->market_inputs.size(), 5u);
    size_t df5yIdx = kernel->getInputIndex("USD-SOFR/47131");

    // Base case
    kernel->setRecordingValues();
    auto baseResults = kernel->runForward();

    // Bump DF_5Y up (higher DF = lower rate = higher swap value)
    double bumpedDF5Y = std::exp(-0.02 * 5.0);  // rate 2% instead of 3%
    kernel->setInputValue(df5yIdx, bumpedDF5Y);
    auto bumpedResults = kernel->runForward();

    // Swap NPV should change because DF_5Y changed
    // Fixed leg 5Y coupon uses bumped DF, float leg uses bumped DF
    double expectedBumped = swapNPV(1000000.0, 0.05, kDF1Y, kDF2Y, kDF3Y, kDF4Y, bumpedDF5Y);
    EXPECT_NEAR(bumpedResults[0], expectedBumped, 0.01);
    EXPECT_NE(baseResults[0], bumpedResults[0]);
}

TEST(AADCMockPricingTest, FxBump) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("T1:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    // FxFwd: 2 inputs (USD-SOFR/45671, FX/EURUSD)
    ASSERT_EQ(kernel->market_inputs.size(), 2u);
    size_t fxIdx = kernel->getInputIndex("FX/EURUSD");

    // Base case
    kernel->setRecordingValues();
    auto baseResults = kernel->runForward();
    double expectedBase = 500000.0 * (1.10 - 1.08) * kDF1Y;
    EXPECT_NEAR(baseResults[0], expectedBase, 0.01);

    // Bump FX rate up
    double bumpedFx = 1.15;
    kernel->setInputValue(fxIdx, bumpedFx);
    auto bumpedResults = kernel->runForward();
    double expectedBumped = 500000.0 * (bumpedFx - 1.08) * kDF1Y;
    EXPECT_NEAR(bumpedResults[0], expectedBumped, 0.01);
    EXPECT_GT(bumpedResults[0], baseResults[0]);
}

TEST(AADCMockPricingTest, MultipleTradeTypes) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("S1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;F1:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025;B1:Bond:750000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029");
    parser.build();

    auto kernel = recorder.record(parser);

    // 6 inputs: 5 DFs for USD-SOFR (1Y-5Y, shared by swap+bond, 1Y also by FxFwd) + FX/EURUSD
    EXPECT_EQ(kernel->market_inputs.size(), 6u);

    kernel->setRecordingValues();

    auto results = kernel->runForward();
    ASSERT_EQ(results.size(), 3u);

    // Note: std::map orders by key, so B1 < F1 < S1
    double expectedBond = 750000.0 * (1.0 + 0.04) * kDF5Y;
    double expectedFxFwd = 500000.0 * (kFxEURUSD - 1.08) * kDF1Y;
    double expectedSwap = swapNPV(1000000.0, 0.05, kDF1Y, kDF2Y, kDF3Y, kDF4Y, kDF5Y);

    EXPECT_NEAR(results[0], expectedBond, 0.01);
    EXPECT_NEAR(results[1], expectedFxFwd, 0.01);
    EXPECT_NEAR(results[2], expectedSwap, 0.01);
}

TEST(AADCMockPricingTest, TradeWeights) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    kernel->setRecordingValues();

    // Full weights
    auto fullResults = kernel->runForward();

    // Cancel first trade
    kernel->trade_weights[0] = 0.0;
    auto partialResults = kernel->runForward();

    EXPECT_NEAR(partialResults[0], 0.0, 0.01);
    EXPECT_NEAR(partialResults[1], fullResults[1], 0.01);

    // Restore
    kernel->trade_weights[0] = 1.0;
    auto restoredResults = kernel->runForward();
    EXPECT_NEAR(restoredResults[0], fullResults[0], 0.01);
}

TEST(AADCMockPricingTest, ReverseSensitivities) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    // Single swap: fixed leg (5 annual coupons) minus float leg
    parser.parse("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");
    parser.build();

    auto kernel = recorder.record(parser);

    // 5 inputs: USD-SOFR at 1Y,2Y,3Y,4Y,5Y
    ASSERT_EQ(kernel->market_inputs.size(), 5u);

    kernel->setRecordingValues();

    // Forward pass first
    kernel->runForward();

    // Reverse pass
    kernel->runReverse();

    // dNPV/d(DF_iY) for i=1..4: only fixed leg coupon = N * R = 1000000 * 0.05 = 50000
    for (int i = 0; i < 4; ++i) {
        double sens = kernel->getSensitivity(i);
        EXPECT_NEAR(sens, 1000000.0 * 0.05, 0.01)
            << "Sensitivity mismatch for input " << i
            << " (" << kernel->market_inputs[i].first << ")";
    }

    // dNPV/d(DF_5Y): fixed leg coupon + float leg derivative
    // fixed leg: N * R = 50000
    // float leg: N * (1 - DF_5Y) => d/dDF_5Y = -N => contributes +N to swap (swap = fixed - float)
    // total: N * R + N = 1000000 * 0.05 + 1000000 = 1050000
    double sensDF5Y = kernel->getSensitivity(4);
    EXPECT_NEAR(sensDF5Y, 1000000.0 * 0.05 + 1000000.0, 0.01);
}

TEST(AADCMockPricingTest, FxFwdReverseSensitivities) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    // FxFwd: NPV = Notional * (FX - Strike) * DF(USD-SOFR, endDate)
    parser.parse("T1:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    // 2 inputs: USD-SOFR/45671, FX/EURUSD
    ASSERT_EQ(kernel->market_inputs.size(), 2u);
    size_t df1yIdx = kernel->getInputIndex("USD-SOFR/45671");
    size_t fxIdx = kernel->getInputIndex("FX/EURUSD");

    kernel->setRecordingValues();

    kernel->runForward();
    kernel->runReverse();

    // dNPV/d(FX_EURUSD) = Notional * DF_1Y = 500000 * DF_1Y
    double sensFx = kernel->getSensitivity(fxIdx);
    EXPECT_NEAR(sensFx, 500000.0 * kDF1Y, 0.01);

    // dNPV/d(DF_1Y) = Notional * (FX - Strike) = 500000 * (1.10 - 1.08) = 10000
    double sensDF1Y = kernel->getSensitivity(df1yIdx);
    EXPECT_NEAR(sensDF1Y, 500000.0 * (kFxEURUSD - 1.08), 0.01);
}

// Verify reverse-mode sensitivities match finite-difference approximation
TEST(AADCMockPricingTest, SensitivityVsFiniteDifference) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("S1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;F1:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    const double h = 1e-6;  // bump size

    // For each market input, compare AD sensitivity vs finite difference
    for (size_t i = 0; i < kernel->inputArgs.size(); ++i) {
        double baseVal = kernel->recording_market_input_values[i];

        // Base NPV
        kernel->setRecordingValues();
        auto baseResults = kernel->runForward();
        double baseTotal = 0;
        for (double r : baseResults) baseTotal += r;

        // AD sensitivity
        kernel->runReverse();
        double adSens = kernel->getSensitivity(i);

        // Finite difference: bump up
        kernel->setInputValue(i, baseVal + h);
        auto bumpedResults = kernel->runForward();
        double bumpedTotal = 0;
        for (double r : bumpedResults) bumpedTotal += r;

        double fdSens = (bumpedTotal - baseTotal) / h;

        EXPECT_NEAR(adSens, fdSens, 1.0)
            << "Sensitivity mismatch for input " << i
            << " (" << kernel->market_inputs[i].first << ")";
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Worker-level tests (AADCMockPricingWorker)
// ═══════════════════════════════════════════════════════════════════════════

TEST(AADCMockPricingWorkerTest, Basic) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    EXPECT_EQ(worker.totalTradeCount(), 0u);
    EXPECT_EQ(worker.numKernels(), 0u);
    EXPECT_EQ(worker.scopeCount(), 1u);  // DEFAULT scope
}

TEST(AADCMockPricingWorkerTest, AddTradesAndCalculate) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    auto tradeIds = worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");

    EXPECT_EQ(tradeIds.size(), 2u);
    EXPECT_EQ(worker.totalTradeCount(), 2u);
    EXPECT_EQ(worker.numKernels(), 1u);

    // Calculate
    worker.calculate();

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    EXPECT_EQ(allTradeIds.size(), 2u);
    EXPECT_EQ(prices.size(), allTradeIds.size());

    // Verify prices are non-zero and reasonable
    for (double price : prices) {
        EXPECT_NE(price, 0.0);
    }
}

TEST(AADCMockPricingWorkerTest, MultipleKernels) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");
    worker.addTrades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    worker.addTrades("T3:Bond:750000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029");

    EXPECT_EQ(worker.numKernels(), 3u);
    EXPECT_EQ(worker.totalTradeCount(), 3u);

    worker.calculate();

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    EXPECT_EQ(allTradeIds.size(), 3u);
    EXPECT_EQ(prices.size(), allTradeIds.size());
}

TEST(AADCMockPricingWorkerTest, ScopeAggregation) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    ScopeId deskA = worker.registerAggregationScope("DESK_A");
    ScopeId deskB = worker.registerAggregationScope("DESK_B");

    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
    worker.addTrades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {deskB});

    worker.calculate();

    double deskAPrice = worker.getPriceByScope(deskA);
    double deskBPrice = worker.getPriceByScope(deskB);

    // deskA has only the swap, deskB has only the FxFwd
    EXPECT_NE(deskAPrice, 0.0);
    EXPECT_NE(deskBPrice, 0.0);
    EXPECT_NE(deskAPrice, deskBPrice);

    auto allScopeIds = worker.getAllScopeIds();
    auto pricesByScope = worker.getPricesByScope();
    EXPECT_EQ(allScopeIds.size(), 3u);  // DEFAULT, DESK_A, DESK_B
    EXPECT_EQ(pricesByScope.size(), allScopeIds.size());
}

TEST(AADCMockPricingWorkerTest, CancelRestoreWithAADC) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);
    ScopeId scope = worker.registerAggregationScope("SCOPE");

    auto tradeIds = worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {scope});

    // Full calculation
    worker.calculate();
    double fullPrice = worker.getPriceByScope(scope);

    // Cancel first trade
    worker.cancelTrades({tradeIds[0]});
    worker.calculate();
    double partialPrice = worker.getPriceByScope(scope);

    EXPECT_LT(std::abs(partialPrice), std::abs(fullPrice));

    // Restore
    worker.restoreTrades({tradeIds[0]});
    worker.calculate();
    double restoredPrice = worker.getPriceByScope(scope);

    EXPECT_NEAR(restoredPrice, fullPrice, 0.01);
}

// ═══════════════════════════════════════════════════════════════════════════
// Market input string ID tests
// ═══════════════════════════════════════════════════════════════════════════

TEST(AADCMockPricingTest, MarketInputStringIds) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    parser.parse("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    parser.build();

    auto kernel = recorder.record(parser);

    // Verify Excel-int market input IDs
    // T1 Swap registers 5 DFs (1Y-5Y), T2 FxFwd reuses 1Y + adds FX
    ASSERT_EQ(kernel->market_inputs.size(), 6u);

    // Inputs are registered in pricing order: T1 first (swap 1Y,2Y,3Y,4Y,5Y), then T2 (FX only since 1Y dedups)
    EXPECT_EQ(kernel->market_inputs[0].first, "USD-SOFR/45671");
    EXPECT_EQ(kernel->market_inputs[1].first, "USD-SOFR/46036");
    EXPECT_EQ(kernel->market_inputs[2].first, "USD-SOFR/46401");
    EXPECT_EQ(kernel->market_inputs[3].first, "USD-SOFR/46766");
    EXPECT_EQ(kernel->market_inputs[4].first, "USD-SOFR/47131");
    EXPECT_EQ(kernel->market_inputs[5].first, "FX/EURUSD");

    // Verify types
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(kernel->recording_market_input_types[i], MarketInputType::DiscountFactor);
    }
    EXPECT_EQ(kernel->recording_market_input_types[5], MarketInputType::Quote);

    // Verify times (year fractions)
    EXPECT_NEAR(kernel->recording_market_input_times[0], 1.0, 0.001);
    EXPECT_NEAR(kernel->recording_market_input_times[1], 2.0, 0.001);
    EXPECT_NEAR(kernel->recording_market_input_times[2], 3.0, 0.001);
    EXPECT_NEAR(kernel->recording_market_input_times[3], 4.0, 0.001);
    EXPECT_NEAR(kernel->recording_market_input_times[4], 5.0, 0.001);
    EXPECT_NEAR(kernel->recording_market_input_times[5], 0.0, 0.001);

    // Verify recording values
    EXPECT_NEAR(kernel->recording_market_input_values[0], kDF1Y, 1e-10);
    EXPECT_NEAR(kernel->recording_market_input_values[1], kDF2Y, 1e-10);
    EXPECT_NEAR(kernel->recording_market_input_values[2], kDF3Y, 1e-10);
    EXPECT_NEAR(kernel->recording_market_input_values[3], kDF4Y, 1e-10);
    EXPECT_NEAR(kernel->recording_market_input_values[4], kDF5Y, 1e-10);
    EXPECT_NEAR(kernel->recording_market_input_values[5], kFxEURUSD, 1e-10);

    // Verify getInputIndex works
    EXPECT_EQ(kernel->getInputIndex("USD-SOFR/45671"), 0u);
    EXPECT_EQ(kernel->getInputIndex("USD-SOFR/46036"), 1u);
    EXPECT_EQ(kernel->getInputIndex("USD-SOFR/46401"), 2u);
    EXPECT_EQ(kernel->getInputIndex("USD-SOFR/46766"), 3u);
    EXPECT_EQ(kernel->getInputIndex("USD-SOFR/47131"), 4u);
    EXPECT_EQ(kernel->getInputIndex("FX/EURUSD"), 5u);
}

TEST(AADCMockPricingWorkerTest, WorkerMarketInputNames) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");

    // Verify worker-level market input name lookup
    MarketInputId df1yId = worker.getMarketInputId("USD-SOFR/45671");
    MarketInputId df5yId = worker.getMarketInputId("USD-SOFR/47131");
    MarketInputId fxId = worker.getMarketInputId("FX/EURUSD");

    EXPECT_NE(df1yId, MarketInputId());
    EXPECT_NE(df5yId, MarketInputId());
    EXPECT_NE(fxId, MarketInputId());

    // Verify reverse lookup
    EXPECT_EQ(worker.getMarketInputName(df1yId), "USD-SOFR/45671");
    EXPECT_EQ(worker.getMarketInputName(df5yId), "USD-SOFR/47131");
    EXPECT_EQ(worker.getMarketInputName(fxId), "FX/EURUSD");

    // Verify total count (5 DFs + 1 FX = 6)
    EXPECT_EQ(worker.getMarketInputCount(), 6u);
}

// ═══════════════════════════════════════════════════════════════════════════
// Sensitivity registration tests
// ═══════════════════════════════════════════════════════════════════════════

TEST(AADCMockPricingWorkerTest, SensitivityAutoRegistration) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    // Add a swap (5 DFs) + FxFwd (1 DF dedup + 1 FX) = 6 market inputs
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");

    // Should have 6 fine-grained sensitivities (1:1 with market inputs)
    EXPECT_EQ(worker.sensitivityCount(), 6u);
    EXPECT_EQ(worker.bucketCount(), 0u);

    // Each sensitivity name should match its market input name
    auto sensiIds = worker.getAllSensitivityIds();
    EXPECT_EQ(sensiIds.size(), 6u);

    for (SensitivityId sensiId : sensiIds) {
        const std::string& name = worker.getSensitivityName(sensiId);
        // The sensitivity should be linked to a market input
        MarketInputId marketInputId = worker.getSensitivityMarketInputId(sensiId);
        EXPECT_NE(marketInputId, MarketInputId()) << "Sensitivity '" << name << "' not linked to market input";

        // The market input should have the same name
        EXPECT_EQ(worker.getMarketInputName(marketInputId), name);
    }

    // Verify specific sensitivities exist
    EXPECT_NE(worker.getSensitivityId("USD-SOFR/45671"), SensitivityId());
    EXPECT_NE(worker.getSensitivityId("USD-SOFR/47131"), SensitivityId());
    EXPECT_NE(worker.getSensitivityId("FX/EURUSD"), SensitivityId());
}

TEST(AADCMockPricingWorkerTest, SensitivityUserProvided) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    // Pre-register some sensitivities with user-provided IDs
    worker.registerSensitivityWithId("USD-SOFR/45671", SensitivityId(1001));
    worker.registerSensitivityWithId("FX/EURUSD", SensitivityId(2001));

    // Re-enable auto-allocation for remaining sensitivities
    worker.setAllowUnregisteredSensitivities(true);

    // Add trades - pre-registered keep their IDs, others get auto-allocated
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");

    // Should have 6 sensitivities total
    EXPECT_EQ(worker.sensitivityCount(), 6u);

    // Pre-registered ones should have user-provided IDs
    EXPECT_EQ(worker.getSensitivityId("USD-SOFR/45671"), SensitivityId(1001));
    EXPECT_EQ(worker.getSensitivityId("FX/EURUSD"), SensitivityId(2001));

    // Others should have auto-allocated IDs (not 1001 or 2001)
    SensitivityId df2yId = worker.getSensitivityId("USD-SOFR/46036");
    EXPECT_NE(df2yId, SensitivityId());
    EXPECT_NE(df2yId, SensitivityId(1001));
    EXPECT_NE(df2yId, SensitivityId(2001));
}

TEST(AADCMockPricingWorkerTest, BucketRegistration) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    // Add trades first to create fine-grained sensitivities
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");

    EXPECT_EQ(worker.sensitivityCount(), 5u);  // 5 DFs

    // Register buckets
    worker.registerBucketWithId("DiscountCurve/USD/1Y", BucketId(100));
    worker.registerBucketWithId("DiscountCurve/USD/5Y", BucketId(105));
    EXPECT_EQ(worker.bucketCount(), 2u);

    // Map fine-grained sensitivities to buckets
    worker.mapSensitivityToBucket("USD-SOFR/45671", "DiscountCurve/USD/1Y");
    worker.mapSensitivityToBucket("USD-SOFR/47131", "DiscountCurve/USD/5Y");

    // Verify bucket lookups (many-to-many)
    SensitivityId sensi1Y = worker.getSensitivityId("USD-SOFR/45671");
    SensitivityId sensi5Y = worker.getSensitivityId("USD-SOFR/47131");

    auto buckets1Y = worker.getBucketsForSensitivity(sensi1Y);
    ASSERT_EQ(buckets1Y.size(), 1u);
    EXPECT_EQ(buckets1Y[0], BucketId(100));

    auto buckets5Y = worker.getBucketsForSensitivity(sensi5Y);
    ASSERT_EQ(buckets5Y.size(), 1u);
    EXPECT_EQ(buckets5Y[0], BucketId(105));

    // Verify reverse lookup
    auto sensisIn1Y = worker.getSensitivitiesInBucket(BucketId(100));
    ASSERT_EQ(sensisIn1Y.size(), 1u);
    EXPECT_EQ(sensisIn1Y[0], sensi1Y);

    // Unmapped sensitivities should return empty vector
    SensitivityId sensi2Y = worker.getSensitivityId("USD-SOFR/46036");
    EXPECT_TRUE(worker.getBucketsForSensitivity(sensi2Y).empty());

    // Many-to-many: map sensi1Y to a second bucket
    worker.registerBucketWithId("DiscountCurve/USD/ShortEnd", BucketId(200));
    worker.mapSensitivityToBucket(sensi1Y, BucketId(200));

    auto buckets1Y_updated = worker.getBucketsForSensitivity(sensi1Y);
    EXPECT_EQ(buckets1Y_updated.size(), 2u);

    // Both buckets should contain sensi1Y
    auto sensisInShortEnd = worker.getSensitivitiesInBucket(BucketId(200));
    ASSERT_EQ(sensisInShortEnd.size(), 1u);
    EXPECT_EQ(sensisInShortEnd[0], sensi1Y);

    // Map sensi2Y to the 1Y bucket too (multiple sensitivities per bucket)
    worker.mapSensitivityToBucket(sensi2Y, BucketId(100));
    auto sensisIn1Y_updated = worker.getSensitivitiesInBucket(BucketId(100));
    EXPECT_EQ(sensisIn1Y_updated.size(), 2u);
}

TEST(AADCMockPricingWorkerTest, SensitivityStrictMode) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    // Pre-register only some sensitivities (this enables strict mode)
    worker.registerSensitivityWithId("USD-SOFR/45671", SensitivityId(1001));

    // Strict mode is on - adding trades with unknown sensitivities should throw
    EXPECT_THROW(
        worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029"),
        std::runtime_error
    );
}

TEST(AADCMockPricingTest, MultipleCurves) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockKernelRecorder recorder(config);
    AADCMockPortfolioParser parser(config);
    // Two swaps on different curves
    parser.parse("S1:Swap:1000000:0.05:EUR-ESTR::15-Jan-2024:13-Jan-2029;S2:Swap:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029");
    parser.build();

    auto kernel = recorder.record(parser);

    // 10 inputs: 5 DFs for EUR-ESTR + 5 DFs for USD-SOFR
    ASSERT_EQ(kernel->market_inputs.size(), 10u);

    // std::map orders S1 < S2, so EUR-ESTR first (5 DFs), then USD-SOFR (5 DFs)
    EXPECT_EQ(kernel->market_inputs[0].first, "EUR-ESTR/45671");
    EXPECT_EQ(kernel->market_inputs[4].first, "EUR-ESTR/47131");
    EXPECT_EQ(kernel->market_inputs[5].first, "USD-SOFR/45671");
    EXPECT_EQ(kernel->market_inputs[9].first, "USD-SOFR/47131");

    // Verify different recording values (different rates)
    EXPECT_NEAR(kernel->recording_market_input_values[4], kDF5Y_EUR, 1e-10);
    EXPECT_NEAR(kernel->recording_market_input_values[9], kDF5Y, 1e-10);
    EXPECT_NE(kernel->recording_market_input_values[4], kernel->recording_market_input_values[9]);

    // Verify forward pass produces correct NPVs
    kernel->setRecordingValues();
    auto results = kernel->runForward();
    ASSERT_EQ(results.size(), 2u);

    double expectedS1 = swapNPV(1000000.0, 0.05, kDF1Y_EUR, kDF2Y_EUR, kDF3Y_EUR, kDF4Y_EUR, kDF5Y_EUR);
    double expectedS2 = swapNPV(2000000.0, 0.04, kDF1Y, kDF2Y, kDF3Y, kDF4Y, kDF5Y);
    EXPECT_NEAR(results[0], expectedS1, 0.01);
    EXPECT_NEAR(results[1], expectedS2, 0.01);

    // Verify sensitivities via finite difference for all inputs
    kernel->runForward();
    kernel->runReverse();

    const double h = 1e-6;
    for (size_t i = 0; i < kernel->inputArgs.size(); ++i) {
        double baseVal = kernel->recording_market_input_values[i];

        kernel->setRecordingValues();
        auto baseRes = kernel->runForward();
        double baseTotal = 0;
        for (double r : baseRes) baseTotal += r;

        kernel->runReverse();
        double adSens = kernel->getSensitivity(i);

        kernel->setInputValue(i, baseVal + h);
        auto bumpRes = kernel->runForward();
        double bumpTotal = 0;
        for (double r : bumpRes) bumpTotal += r;

        double fdSens = (bumpTotal - baseTotal) / h;

        EXPECT_NEAR(adSens, fdSens, 1.0)
            << "Sensitivity mismatch for input " << i
            << " (" << kernel->market_inputs[i].first << ")";
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Scope-level sensitivity tests (calculate with risk)
// ═══════════════════════════════════════════════════════════════════════════

TEST(AADCMockPricingWorkerTest, CalculateWithRisk) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    // Single swap in DEFAULT scope
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");

    // Calculate with risk
    CalculateOptions opts;
    opts.computeRisk = true;
    worker.calculate(opts);

    // Verify scope-level sensitivities exist for DEFAULT scope
    auto sensiIds = worker.getSensitivityIdsForScope(worker.getDefaultScopeId());
    EXPECT_EQ(sensiIds.size(), 5u);  // 5 DFs for the swap

    auto sensiValues = worker.getScopeSensitivityValues(worker.getDefaultScopeId());
    EXPECT_EQ(sensiValues.size(), 5u);

    // dNPV/d(DF_iY) for i=1..4: N * R = 1000000 * 0.05 = 50000
    // dNPV/d(DF_5Y): N * R + N = 50000 + 1000000 = 1050000
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(sensiIds[i]);
        if (name == "USD-SOFR/47131") {
            EXPECT_NEAR(sensiValues[i], 1050000.0, 0.01) << "DF_5Y sensitivity mismatch";
        } else {
            EXPECT_NEAR(sensiValues[i], 50000.0, 0.01) << "Sensitivity mismatch for " << name;
        }
    }
}

TEST(AADCMockPricingWorkerTest, ScopeSpecificSensitivities) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    ScopeId deskA = worker.registerAggregationScope("DESK_A");
    ScopeId deskB = worker.registerAggregationScope("DESK_B");

    // DESK_A: 5Y swap (5 DFs)
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
    // DESK_B: 1Y FxFwd (1 DF + 1 FX = 2 inputs)
    worker.addTrades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {deskB});

    CalculateOptions opts;
    opts.computeRisk = true;
    worker.calculate(opts);

    // DESK_A should have 5 sensitivities (5 DFs)
    auto deskASensiIds = worker.getSensitivityIdsForScope(deskA);
    EXPECT_EQ(deskASensiIds.size(), 5u);

    // DESK_B should have 2 sensitivities (1 DF + 1 FX)
    auto deskBSensiIds = worker.getSensitivityIdsForScope(deskB);
    EXPECT_EQ(deskBSensiIds.size(), 2u);

    // Verify DESK_A sensitivities
    auto deskASensiValues = worker.getScopeSensitivityValues(deskA);
    EXPECT_EQ(deskASensiValues.size(), 5u);
    for (size_t i = 0; i < deskASensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(deskASensiIds[i]);
        if (name == "USD-SOFR/47131") {
            EXPECT_NEAR(deskASensiValues[i], 1050000.0, 0.01);
        } else {
            EXPECT_NEAR(deskASensiValues[i], 50000.0, 0.01);
        }
    }

    // Verify DESK_B sensitivities
    auto deskBSensiValues = worker.getScopeSensitivityValues(deskB);
    EXPECT_EQ(deskBSensiValues.size(), 2u);

    // FxFwd: dNPV/d(FX) = N * DF_1Y = 500000 * DF_1Y
    // FxFwd: dNPV/d(DF_1Y) = N * (FX - Strike) = 500000 * (1.10 - 1.08) = 10000
    // Look up values by finding index of each sensitivity ID
    for (size_t i = 0; i < deskBSensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(deskBSensiIds[i]);
        if (name == "FX/EURUSD") {
            EXPECT_NEAR(deskBSensiValues[i], 500000.0 * kDF1Y, 0.01);
        } else if (name == "USD-SOFR/45671") {
            EXPECT_NEAR(deskBSensiValues[i], 500000.0 * (kFxEURUSD - 1.08), 0.01);
        }
    }
}

TEST(AADCMockPricingWorkerTest, CalculateScopeFilter) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    ScopeId deskA = worker.registerAggregationScope("DESK_A");
    ScopeId deskB = worker.registerAggregationScope("DESK_B");

    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
    worker.addTrades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {deskB});

    // Calculate only DESK_A
    CalculateOptions opts;
    opts.computeRisk = true;
    opts.scopeIds = {deskA};
    worker.calculate(opts);

    // DESK_A should have results
    auto deskASensiValues = worker.getScopeSensitivityValues(deskA);
    EXPECT_EQ(deskASensiValues.size(), 5u);

    double deskAPrice = worker.getPriceByScope(deskA);
    double expectedSwap = swapNPV(1000000.0, 0.05, kDF1Y, kDF2Y, kDF3Y, kDF4Y, kDF5Y);
    EXPECT_NEAR(deskAPrice, expectedSwap, 0.01);

    // DESK_B was not in the target list — should throw
    EXPECT_THROW(worker.getScopeSensitivityValues(deskB), std::runtime_error);
    EXPECT_THROW(worker.getPriceByScope(deskB), std::runtime_error);
}

TEST(AADCMockPricingWorkerTest, CalculateTradeLevelOff) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    ScopeId scope = worker.registerAggregationScope("SCOPE");
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {scope});

    // Calculate with tradeLevel=false
    CalculateOptions opts;
    opts.tradeLevel = false;
    worker.calculate(opts);

    // getPrices() should throw (no trade-level results)
    EXPECT_THROW(worker.getPrices(), std::runtime_error);

    // getPriceByScope() should work
    double scopePrice = worker.getPriceByScope(scope);
    double expectedSwap = swapNPV(1000000.0, 0.05, kDF1Y, kDF2Y, kDF3Y, kDF4Y, kDF5Y);
    double expectedFxFwd = 500000.0 * (kFxEURUSD - 1.08) * kDF1Y;
    EXPECT_NEAR(scopePrice, expectedSwap + expectedFxFwd, 0.01);
}

TEST(AADCMockPricingWorkerTest, VectorSensitivityAccessors) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    // Add swap and register buckets
    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");

    worker.registerBucketWithId("DiscountCurve/USD/1Y", BucketId(100));
    worker.registerBucketWithId("DiscountCurve/USD/5Y", BucketId(105));
    worker.mapSensitivityToBucket("USD-SOFR/45671", "DiscountCurve/USD/1Y");
    worker.mapSensitivityToBucket("USD-SOFR/47131", "DiscountCurve/USD/5Y");

    CalculateOptions opts;
    opts.computeRisk = true;
    worker.calculate(opts);

    ScopeId defaultScope = worker.getDefaultScopeId();

    // Sensitivity IDs and values should be parallel vectors
    auto sensiIds = worker.getSensitivityIdsForScope(defaultScope);
    auto sensiValues = worker.getScopeSensitivityValues(defaultScope);

    ASSERT_EQ(sensiIds.size(), sensiValues.size());
    EXPECT_EQ(sensiIds.size(), 5u);  // 5 DFs for the swap

    // Verify expected sensitivity values
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(sensiIds[i]);
        if (name == "USD-SOFR/47131") {
            EXPECT_NEAR(sensiValues[i], 1050000.0, 0.01);
        } else {
            EXPECT_NEAR(sensiValues[i], 50000.0, 0.01);
        }
    }

    // Bucket IDs and values should be parallel vectors
    auto bucketIds = worker.getScopeBucketIds(defaultScope);
    auto bucketValues = worker.getScopeBucketValues(defaultScope);

    ASSERT_EQ(bucketIds.size(), bucketValues.size());
    EXPECT_EQ(bucketIds.size(), 2u);  // 1Y and 5Y buckets

    // Verify expected bucket values (1Y = 50000, 5Y = 1050000)
    for (size_t i = 0; i < bucketIds.size(); ++i) {
        if (bucketIds[i] == BucketId(100)) {
            EXPECT_NEAR(bucketValues[i], 50000.0, 0.01) << "1Y bucket mismatch";
        } else if (bucketIds[i] == BucketId(105)) {
            EXPECT_NEAR(bucketValues[i], 1050000.0, 0.01) << "5Y bucket mismatch";
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Trade-level risk tests
// ═══════════════════════════════════════════════════════════════════════════

TEST(AADCMockPricingWorkerTest, TradeLevelRiskSingleSwap) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    auto tradeIds = worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");
    ASSERT_EQ(tradeIds.size(), 1u);
    TradeId t1 = tradeIds[0];

    // getSensitivityIdsForTrade should return 5 IDs (5 DFs)
    auto sensiIds = worker.getSensitivityIdsForTrade(t1);
    EXPECT_EQ(sensiIds.size(), 5u);

    // Calculate with tradeLevelRisk
    CalculateOptions opts;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto sensiValues = worker.getTradeSensitivityValues(t1);
    ASSERT_EQ(sensiValues.size(), 5u);

    // dNPV/d(DF_iY) for i=1..4: N * R = 50000
    // dNPV/d(DF_5Y): N * R + N = 1050000
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(sensiIds[i]);
        if (name == "USD-SOFR/47131") {
            EXPECT_NEAR(sensiValues[i], 1050000.0, 0.01) << "DF_5Y sensitivity mismatch";
        } else {
            EXPECT_NEAR(sensiValues[i], 50000.0, 0.01) << "Sensitivity mismatch for " << name;
        }
    }
}

TEST(AADCMockPricingWorkerTest, TradeLevelRiskTwoTrades) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    auto tradeIds = worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025");
    ASSERT_EQ(tradeIds.size(), 2u);
    TradeId t1 = tradeIds[0];
    TradeId t2 = tradeIds[1];

    CalculateOptions opts;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    // T1 (Swap): 6 sensitivity IDs (shares kernel with T2, so sees all 6 inputs)
    auto t1SensiIds = worker.getSensitivityIdsForTrade(t1);
    EXPECT_EQ(t1SensiIds.size(), 6u);

    auto t1SensiValues = worker.getTradeSensitivityValues(t1);
    ASSERT_EQ(t1SensiValues.size(), 6u);

    // T1 swap sensitivities: DF_1Y-4Y = 50000, DF_5Y = 1050000, FX = 0
    for (size_t i = 0; i < t1SensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(t1SensiIds[i]);
        if (name == "FX/EURUSD") {
            EXPECT_NEAR(t1SensiValues[i], 0.0, 0.01) << "Swap should have no FX sensitivity";
        } else if (name == "USD-SOFR/47131") {
            EXPECT_NEAR(t1SensiValues[i], 1050000.0, 0.01);
        } else {
            EXPECT_NEAR(t1SensiValues[i], 50000.0, 0.01) << "Sensitivity mismatch for " << name;
        }
    }

    // T2 (FxFwd): 6 sensitivity IDs
    auto t2SensiIds = worker.getSensitivityIdsForTrade(t2);
    EXPECT_EQ(t2SensiIds.size(), 6u);

    auto t2SensiValues = worker.getTradeSensitivityValues(t2);
    ASSERT_EQ(t2SensiValues.size(), 6u);

    // T2 FxFwd sensitivities: only DF_1Y and FX are non-zero
    for (size_t i = 0; i < t2SensiIds.size(); ++i) {
        const std::string& name = worker.getSensitivityName(t2SensiIds[i]);
        if (name == "FX/EURUSD") {
            EXPECT_NEAR(t2SensiValues[i], 500000.0 * kDF1Y, 0.01);
        } else if (name == "USD-SOFR/45671") {
            EXPECT_NEAR(t2SensiValues[i], 500000.0 * (kFxEURUSD - 1.08), 0.01);
        } else {
            EXPECT_NEAR(t2SensiValues[i], 0.0, 0.01)
                << "FxFwd should have no sensitivity to " << name;
        }
    }
}

TEST(AADCMockPricingWorkerTest, TradeLevelRiskScopeFilter) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    ScopeId deskA = worker.registerAggregationScope("DESK_A");
    ScopeId deskB = worker.registerAggregationScope("DESK_B");

    auto t1Ids = worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
    auto t2Ids = worker.addTrades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", {deskB});

    // Calculate with tradeLevelRisk, only for DESK_A
    CalculateOptions opts;
    opts.tradeLevelRisk = true;
    opts.scopeIds = {deskA};
    worker.calculate(opts);

    // T1 (in DESK_A) should have trade-level risk
    auto t1Values = worker.getTradeSensitivityValues(t1Ids[0]);
    EXPECT_EQ(t1Values.size(), 5u);

    // T2 (in DESK_B) should throw - not in target scopes
    EXPECT_THROW(worker.getTradeSensitivityValues(t2Ids[0]), std::runtime_error);
}

TEST(AADCMockPricingWorkerTest, TradeLevelRiskWithBuckets) {
    auto config = std::make_shared<MockConfig>();
    config->build();

    AADCMockPricingWorker worker(config);

    worker.addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029");
    auto tradeIds = worker.getAllTradeIds();
    ASSERT_EQ(tradeIds.size(), 1u);
    TradeId t1 = tradeIds[0];

    // Register buckets
    worker.registerBucketWithId("DiscountCurve/USD/1Y", BucketId(100));
    worker.registerBucketWithId("DiscountCurve/USD/5Y", BucketId(105));
    worker.mapSensitivityToBucket("USD-SOFR/45671", "DiscountCurve/USD/1Y");
    worker.mapSensitivityToBucket("USD-SOFR/47131", "DiscountCurve/USD/5Y");

    CalculateOptions opts;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    // Trade bucket IDs
    auto bucketIds = worker.getTradeBucketIds(t1);
    EXPECT_EQ(bucketIds.size(), 2u);

    // Trade bucket values
    auto bucketValues = worker.getTradeBucketValues(t1);
    ASSERT_EQ(bucketValues.size(), 2u);

    for (size_t i = 0; i < bucketIds.size(); ++i) {
        if (bucketIds[i] == BucketId(100)) {
            EXPECT_NEAR(bucketValues[i], 50000.0, 0.01) << "1Y bucket mismatch";
        } else if (bucketIds[i] == BucketId(105)) {
            EXPECT_NEAR(bucketValues[i], 1050000.0, 0.01) << "5Y bucket mismatch";
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Cashflow report
//
// The mock synthesises flows that decompose its own pricing exactly, so
// sum(flow PV) == trade NPV is a real conformance check, not a tautology.
// Flow amounts are marked as AADC OUTPUTS, so a market tick refreshes them
// from the replay with no re-pricing -- that is what CashflowTickRefresh tests.
// ═══════════════════════════════════════════════════════════════════════════

namespace {
std::shared_ptr<AADCMockValuationWorker> makeCashflowWorker(ScopeId& scope,
                                                            std::vector<TradeId>& ids) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_shared<AADCMockValuationWorker>(config);
    auto o = w->kernelRecorder().options();
    o.recordCashflows = true;                 // RECORD-TIME switch, before addTrades
    w->kernelRecorder().setOptions(o);
    scope = w->registerAggregationScope("DESK");
    ids = w->addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                       "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025;"
                       "T3:Bond:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029",
                       {scope});
    return w;
}
} // namespace

TEST(CashflowTest, FlowsAreRecordedAndMarked) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    EXPECT_GT(w->cashflowCount(), 0u);
    EXPECT_TRUE(w->cashflowCapabilities().markableFlows);
    EXPECT_EQ(w->cashflowCapabilities().backendId, "mock");
}

TEST(CashflowTest, SumOfFlowPvEqualsTradeNpv) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::PerFlow;
    w->calculate(o);
    for (TradeId t : ids) {
        auto flows = w->getFlowsForTrade(t);
        ASSERT_FALSE(flows.empty());
        double sum = 0.0;
        for (FlowId f : flows) sum += w->getFlowValue(f, FlowAmountField::PresentValueBase);
        EXPECT_NEAR(sum, w->getPrice(t), 1e-6)
            << "flow decomposition must reproduce the trade NPV";
    }
}

TEST(CashflowTest, ScopeAggregateEqualsSumOfFlows) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::PerFlow;
    w->calculate(o);
    double perFlow = 0.0;
    for (TradeId t : ids)
        for (FlowId f : w->getFlowsForTrade(t))
            perFlow += w->getFlowValue(f, FlowAmountField::PresentValueBase);
    EXPECT_NEAR(w->getCashflowPvBaseByScope(scope), perFlow, 1e-6);
    EXPECT_NEAR(w->getCashflowPvBaseByScope(scope), w->getPriceByScope(scope), 1e-6);
}

TEST(CashflowTest, TickRefreshesFlowsFromReplay) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);
    const double before = w->getCashflowPvBaseByScope(scope);

    // Bump the market: flows must move, and must still tie to NPV.
    auto mids = w->getMarketInputIds();
    auto vals = w->getMarketData();
    for (auto& v : vals) v += 0.001;
    w->updateMarketData(mids, vals);
    w->calculate(o);
    const double after = w->getCashflowPvBaseByScope(scope);

    EXPECT_NE(before, after) << "flows must refresh on a market tick";
    EXPECT_NEAR(after, w->getPriceByScope(scope), 1e-6)
        << "refreshed flows must still reconcile to NPV";
}

TEST(CashflowTest, PerFlowAccessorsRequirePerFlowDetail) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);
    EXPECT_THROW(w->getFlowValues(FlowAmountField::PresentValueBase), std::runtime_error);
    // ...but aggregates work at either detail level.
    EXPECT_NO_THROW(w->getCashflowAggregates());
}

TEST(CashflowTest, FlowTypesAreBackendBound) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);
    std::set<std::string> types;
    for (const auto& a : w->getCashflowAggregates()) types.insert(a.flowType);
    // The mock's own vocabulary -- deliberately shares no string with ORE or
    // rateslib. The worker groups them without interpreting them.
    EXPECT_TRUE(types.count("FixedCoupon"));
    EXPECT_TRUE(types.count("Redemption"));
    EXPECT_FALSE(types.count("Interest"));      // ORE's word
    EXPECT_FALSE(types.count("FixedPeriod"));   // rateslib's word
}

TEST(CashflowTest, CancellationDropsFlowsFromAggregate) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);
    const double npv0 = w->getPriceByScope(scope), cf0 = w->getCashflowPvBaseByScope(scope);
    w->cancelTrades({ids[0]});
    w->calculate(o);
    // The cashflow view and the NPV view must never disagree about a cancellation.
    EXPECT_NEAR(w->getPriceByScope(scope) - npv0,
                w->getCashflowPvBaseByScope(scope) - cf0, 1e-6);
}

TEST(CashflowTest, SchemaPushedOncePerPackNotPerTick) {
    ScopeId scope; std::vector<TradeId> ids;
    auto store = std::make_shared<InMemoryResultStorage>();
    auto config = std::make_shared<MockConfig>(); config->build();
    auto w = std::make_shared<AADCMockValuationWorker>(config);
    auto o = w->kernelRecorder().options();
    o.recordCashflows = true; w->kernelRecorder().setOptions(o);
    w->setResultStorage(store);                       // BEFORE addTrades
    scope = w->registerAggregationScope("DESK");
    ids = w->addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});

    // NB: calculate() AUTO-STORES when a result storage is set (see the
    // `if (resultStorage_) storeResults(options)` tail of calculate). Calling
    // storeResults explicitly as well would double every push.
    CalculateOptions c; c.cashflowDetail = CashflowDetail::ScopeOnly; c.storeCashflows = true;
    for (int i = 0; i < 5; ++i) w->calculate(c);

    EXPECT_EQ(store->schemaPushCount(), 1) << "static schema must not leak into the tick loop";
    // One aggregate push per TARGET SCOPE per calculate; targetScopes defaults
    // to every registered scope, so scale the expectation rather than assume one.
    const int64_t nScopes = static_cast<int64_t>(w->getAllScopeIds().size());
    EXPECT_EQ(store->aggregatePushCount(), 5 * nScopes);
    EXPECT_EQ(store->valuePushCount(), 0) << "ScopeOnly must not serialise per-flow vectors";
    EXPECT_EQ(store->getCashflowBackendId(0), "mock");
}

TEST(CashflowTest, ScopeAggregateCarriesPayDate) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);

    // Default grouping keeps the flow's own pay date, so the fast path is
    // already a ladder at native granularity -- no PerFlow needed to build one.
    auto aggs = w->getCashflowAggregates();
    std::set<int32_t> dates;
    for (const auto& a : aggs) { EXPECT_NE(a.payDateSerial, 0); dates.insert(a.payDateSerial); }
    EXPECT_GT(dates.size(), 1u) << "a cashflow report must resolve flows in time";

    // Downstream ladder: sum adjacent dates into whatever pillars are wanted.
    double ladderTotal = 0.0;
    for (const auto& a : aggs) ladderTotal += a.presentValueBase;
    EXPECT_NEAR(ladderTotal, w->getPriceByScope(scope), 1e-6);

    // Collapsing time is still available for a pure by-type PV summary.
    CashflowAggregationSpec flat; flat.byPayDate = false;
    auto collapsed = w->getCashflowAggregates(flat);
    EXPECT_LT(collapsed.size(), aggs.size());
    double flatTotal = 0.0;
    for (const auto& a : collapsed) { EXPECT_EQ(a.payDateSerial, 0); flatTotal += a.presentValueBase; }
    EXPECT_NEAR(flatTotal, ladderTotal, 1e-6) << "collapsing time must not change the total";
}

TEST(CashflowTest, GrossInflowOutflowSurvivesBucketing) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);
    auto aggs = w->getCashflowAggregates();

    // Both directions must actually occur, or the test proves nothing.
    double grossIn = 0.0, grossOut = 0.0;
    for (const auto& a : aggs) { grossIn += a.inflowAmount; grossOut += a.outflowAmount; }
    EXPECT_GT(grossIn, 0.0);
    EXPECT_LT(grossOut, 0.0) << "sign convention: pay is negative";

    // Net is derivable, and reconciles to NPV.
    double net = 0.0;
    for (const auto& a : aggs) net += a.presentValueBase;
    EXPECT_NEAR(net, w->getPriceByScope(scope), 1e-6);

    // THE POINT: gross survives an arbitrary downstream bucketing, because the
    // split happened at the flow. Bucket every date into one bucket -- the
    // most aggressive collapse possible -- and gross must be unchanged.
    double bIn = 0.0, bOut = 0.0;
    std::map<std::string, std::pair<double,double>> byCcy;   // a coarser ladder
    for (const auto& a : aggs) {
        bIn += a.inflowAmount; bOut += a.outflowAmount;
        byCcy[a.currency].first  += a.inflowAmount;
        byCcy[a.currency].second += a.outflowAmount;
    }
    EXPECT_NEAR(bIn, grossIn, 1e-9);
    EXPECT_NEAR(bOut, grossOut, 1e-9);
    double ccyIn = 0.0; for (auto& kv : byCcy) ccyIn += kv.second.first;
    EXPECT_NEAR(ccyIn, grossIn, 1e-9) << "gross must be associative under re-bucketing";

    // Counts split too, and add back up.
    int64_t nIn = 0, nOut = 0;
    for (const auto& a : aggs) { nIn += a.inflowCount; nOut += a.outflowCount; }
    EXPECT_EQ(nIn + nOut, static_cast<int64_t>(w->cashflowCount()));
}

// ═══════════════════════════════════════════════════════════════════════════
// The plugin seam itself. These are compile-time assertions: a backend that
// does not satisfy the contract must fail to build, with a readable error,
// rather than compile and then write the wrong accumulator slots.
// ═══════════════════════════════════════════════════════════════════════════
namespace {
struct NotABackend {                       // missing readFlowValue + capabilities
    std::vector<int> cashflow_meta;
};
static_assert(CashflowBackend<AADCMockKernel>,
              "the mock must satisfy the cashflow backend contract");
static_assert(!CashflowBackend<NotABackend>,
              "an incomplete backend must be REJECTED at compile time");
// Layout is owned by the contract, never by a backend.
static_assert(kCashflowAccSlots == 4 && kCashflowCountSlots == 2,
              "accumulator layout changed -- bump kCashflowContractVersion");
} // namespace

TEST(CashflowBackendSeam, WorkerOwnsAccumulationNotTheBackend) {
    ScopeId scope; std::vector<TradeId> ids;
    auto w = makeCashflowWorker(scope, ids);
    CalculateOptions o; o.cashflowDetail = CashflowDetail::ScopeOnly;
    w->calculate(o);

    // The backend supplies only readFlowValue(); the shared accumulator in
    // core/CashflowBackend.hpp does the grouping, the sign split and the slot
    // arithmetic. Same numbers as when each backend hand-rolled it.
    double in = 0.0, out = 0.0, net = 0.0;
    for (const auto& a : w->getCashflowAggregates()) {
        in += a.inflowAmount; out += a.outflowAmount; net += a.presentValueBase;
    }
    EXPECT_GT(in, 0.0);
    EXPECT_LT(out, 0.0);
    EXPECT_NEAR(net, w->getPriceByScope(scope), 1e-6);
    EXPECT_EQ(w->cashflowCapabilities().backendId, "mock");
}

// ═══════════════════════════════════════════════════════════════════════════
// Multi-threaded risk
//
// The contract these pin down is not "MT is fast" but "MT changes nothing".
// Threads partition KERNELS because a kernel owns one workspace, and the one
// genuinely shared accumulator (scope sensitivities) is folded back in
// ascending kernel order -- so the answer has to be BITWISE identical to the
// serial loop, not merely close. EXPECT_DOUBLE_EQ would pass on a merge that
// summed per-thread partials in scheduler order and silently made the last
// bits of a scope delta depend on machine load; memcmp does not.
// ═══════════════════════════════════════════════════════════════════════════
namespace {

//! Book laid out so the threading has something to get wrong: many kernels,
//! several trades per kernel, and kernels shared between two scopes (which is
//! what makes a kernel carry more than one reverse pass in the scope loop).
std::unique_ptr<AADCMockPricingWorker> makeMtRiskWorker(
    ScopeId& all, ScopeId& evens, ScopeId& odds, size_t nKernels, size_t perKernel) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);

    all   = w->registerAggregationScope("ALL");
    evens = w->registerAggregationScope("EVENS");
    odds  = w->registerAggregationScope("ODDS");

    for (size_t k = 0; k < nKernels; ++k) {
        std::string data;
        for (size_t t = 0; t < perKernel; ++t) {
            size_t n = k * perKernel + t;
            if (!data.empty()) data += ";";
            if (n % 3 == 0) {
                data += "T" + std::to_string(n) + ":Swap:" + std::to_string(100000 + n * 7) +
                        ":0.05:USD-SOFR::15-Jan-2024:13-Jan-2029";
            } else if (n % 3 == 1) {
                data += "T" + std::to_string(n) + ":FxFwd:" + std::to_string(50000 + n * 3) +
                        ":1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025";
            } else {
                data += "T" + std::to_string(n) + ":Swap:" + std::to_string(250000 + n * 11) +
                        ":0.04:EUR-ESTR::15-Jan-2024:13-Jan-2029";
            }
        }
        w->addTrades(data, {all, (k % 2 == 0) ? evens : odds});
    }
    return w;
}

//! Every scope value then every trade value, in a fixed order, so two runs can
//! be compared byte for byte.
std::vector<double> riskSnapshot(AADCMockPricingWorker& w, bool withTrades) {
    std::vector<double> out;
    for (ScopeId s : w.getAllScopeIds()) {
        // DEFAULT holds no trades in this book, and a scope with no kernels is
        // deliberately absent from the risk results in both the old loop and
        // the new one -- asking for its values throws.
        if (w.getTradesInScope(s).empty()) continue;
        auto v = w.getScopeSensitivityValues(s);
        out.insert(out.end(), v.begin(), v.end());
    }
    if (withTrades) {
        for (TradeId t : w.getAllTradeIds()) {
            auto v = w.getTradeSensitivityValues(t);
            out.insert(out.end(), v.begin(), v.end());
        }
    }
    return out;
}

bool bitwiseEqual(const std::vector<double>& a, const std::vector<double>& b) {
    return a.size() == b.size() &&
           std::memcmp(a.data(), b.data(), a.size() * sizeof(double)) == 0;
}

//! Every scope PRICE then every trade PRICE, fixed order. The forward pricing
//! loop is threaded over kernels too, so prices need the same bitwise contract
//! the sensitivities have -- and a scope price is a running sum over trades,
//! which is exactly the kind of accumulation reassociation would move.
std::vector<double> priceSnapshot(AADCMockPricingWorker& w) {
    std::vector<double> out;
    for (ScopeId s : w.getAllScopeIds()) {
        if (w.getTradesInScope(s).empty()) continue;
        out.push_back(w.getPriceByScope(s));
    }
    for (TradeId t : w.getAllTradeIds()) out.push_back(w.getPrice(t));
    return out;
}

} // namespace

TEST(MultiThreadedRisk, BitwiseIdenticalToSerial) {
    ScopeId all, evens, odds;
    auto w = makeMtRiskWorker(all, evens, odds, 37, 4);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;

    ASSERT_EQ(w->riskThreadCount(), 1u) << "the default must stay serial";
    w->calculate(opts);
    const std::vector<double> serial = riskSnapshot(*w, true);
    ASSERT_FALSE(serial.empty());

    for (size_t threads : {2u, 3u, 4u, 8u, 16u}) {
        w->setRiskThreadCount(threads);
        w->calculate(opts);
        EXPECT_TRUE(bitwiseEqual(serial, riskSnapshot(*w, true)))
            << "risk moved at " << threads << " threads";
    }

    // 0 means "ask the hardware" -- still an opt-in, and still exact.
    w->setRiskThreadCount(0);
    w->calculate(opts);
    EXPECT_TRUE(bitwiseEqual(serial, riskSnapshot(*w, true)));
    w->setRiskThreadCount(1);
}

//! The forward pricing loop is threaded over kernels as well, so PRICES carry
//! the same contract as the sensitivities: identical to the last bit, not
//! merely close. Trade prices come straight out of one kernel's workspace, but
//! a SCOPE price is a running sum across kernels -- if that sum were ever folded
//! in scheduler order instead of ascending kernel order, this is what would
//! catch it.
TEST(MultiThreadedRisk, PricesAreBitwiseIdenticalToSerial) {
    ScopeId all, evens, odds;
    auto w = makeMtRiskWorker(all, evens, odds, 31, 4);

    CalculateOptions opts;
    opts.tradeLevel = true;

    ASSERT_EQ(w->riskThreadCount(), 1u) << "the default must stay serial";
    w->calculate(opts);
    const std::vector<double> serial = priceSnapshot(*w);
    ASSERT_FALSE(serial.empty());

    for (size_t threads : {2u, 3u, 4u, 8u, 16u}) {
        w->setRiskThreadCount(threads);
        w->calculate(opts);
        EXPECT_TRUE(bitwiseEqual(serial, priceSnapshot(*w)))
            << "prices moved at " << threads << " threads";
    }

    w->setRiskThreadCount(0);
    w->calculate(opts);
    EXPECT_TRUE(bitwiseEqual(serial, priceSnapshot(*w)));
    w->setRiskThreadCount(1);
}

//! Cashflow accumulation reads the workspaces the threaded forward filled, but
//! folds into ONE shared accumulator, so it is deliberately left serial and in
//! ascending kernel order. This pins that: turning threads up must not move a
//! single bit of the flow report.
TEST(MultiThreadedRisk, CashflowsAreBitwiseIdenticalToSerial) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    auto ro = w->kernelRecorder().options();
    ro.recordCashflows = true;               // RECORD-TIME switch, before addTrades
    w->kernelRecorder().setOptions(ro);

    ScopeId all = w->registerAggregationScope("ALL");
    for (size_t k = 0; k < 17; ++k) {
        std::string data;
        for (size_t t = 0; t < 3; ++t) {
            size_t n = k * 3 + t;
            if (!data.empty()) data += ";";
            data += "T" + std::to_string(n) + ":Swap:" + std::to_string(100000 + n * 13) +
                    ":0.05:USD-SOFR::15-Jan-2024:13-Jan-2029";
        }
        w->addTrades(data, {all});
    }

    CalculateOptions opts;
    opts.cashflowDetail = CashflowDetail::ScopeOnly;

    // Every aggregate's value columns, in the order the roll-up emits them.
    auto flowSnapshot = [&]() {
        std::vector<double> out;
        for (const auto& a : w->getCashflowAggregates()) {
            out.push_back(a.presentValueBase);
            out.push_back(a.presentValue);
            out.push_back(a.inflowAmount);
            out.push_back(a.outflowAmount);
        }
        out.push_back(w->getCashflowPvBaseByScope(all));
        return out;
    };

    ASSERT_EQ(w->riskThreadCount(), 1u);
    w->calculate(opts);
    const std::vector<double> serial = flowSnapshot();
    ASSERT_FALSE(serial.empty());

    for (size_t threads : {2u, 4u, 8u, 16u}) {
        w->setRiskThreadCount(threads);
        w->calculate(opts);
        EXPECT_TRUE(bitwiseEqual(serial, flowSnapshot()))
            << "cashflows moved at " << threads << " threads";
    }
    w->setRiskThreadCount(1);
}

// ═══════════════════════════════════════════════════════════════════════════
// Incremental recording, batched
//
// A live feed adds one trade at a time. Each add_trades call recorded its own
// kernel, and a kernel carries a tape, a workspace and a copy of the marked
// market universe -- fixed cost paid once PER TRADE. Batching amortises it.
// The contract is that it changes the memory, never the numbers.
// ═══════════════════════════════════════════════════════════════════════════
namespace {

//! Exact bits of a double, so a comparison cannot be rounded into passing.
std::uint64_t bitsOf(double d) {
    std::uint64_t u;
    std::memcpy(&u, &d, sizeof u);
    return u;
}

//! Drip `n` trades in one at a time, as a live feed would.
std::unique_ptr<AADCMockPricingWorker> dripWorker(size_t n, size_t batchSize,
                                                  ScopeId& scope) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(batchSize);
    scope = w->registerAggregationScope("DESK");
    for (size_t i = 0; i < n; ++i) {
        w->addTrades("T" + std::to_string(i) + ":Swap:" +
                     std::to_string(100000 + i * 17) +
                     ":0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    }
    return w;
}

} // namespace

TEST(IncrementalBatching, TenTradesPerKernelInsteadOfOne) {
    ScopeId s1, s2;
    auto unbatched = dripWorker(30, 1, s1);
    auto batched   = dripWorker(30, 10, s2);

    EXPECT_EQ(unbatched->getKernels().size(), 30u) << "one kernel per add, as before";
    EXPECT_EQ(batched->getKernels().size(), 3u)    << "30 trades / 10 per batch";
    EXPECT_EQ(unbatched->totalTradeCount(), 30u);
    EXPECT_EQ(batched->totalTradeCount(), 30u) << "no trade may be lost to batching";
}

TEST(IncrementalBatching, ResultsAreBitwiseIdenticalToUnbatched) {
    ScopeId s1, s2;
    auto unbatched = dripWorker(30, 1, s1);
    auto batched   = dripWorker(30, 10, s2);

    CalculateOptions opts;
    opts.tradeLevel = true;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    unbatched->calculate(opts);
    batched->calculate(opts);

    // Compare by trade STRING id: batching changes which kernel a trade lands
    // in, so numeric ids and kernel indices legitimately differ.
    for (TradeId t : unbatched->getAllTradeIds()) {
        const std::string name = unbatched->getTradeStringId(t);
        const TradeId b = batched->getTradeId(name);
        EXPECT_EQ(bitsOf(unbatched->getPrice(t)), bitsOf(batched->getPrice(b)))
            << "price moved for " << name;
        EXPECT_TRUE(bitwiseEqual(unbatched->getTradeSensitivityValues(t),
                                 batched->getTradeSensitivityValues(b)))
            << "risk moved for " << name;
    }
    EXPECT_EQ(bitsOf(unbatched->getPriceByScope(s1)),
              bitsOf(batched->getPriceByScope(s2)));
}

//! A batch left half full is still real trades. calculate() must close it, or
//! it would price a book quietly missing its most recent adds.
TEST(IncrementalBatching, CalculateFlushesAPartialBatch) {
    ScopeId scope;
    auto w = dripWorker(7, 10, scope);      // 7 < 10, so nothing recorded yet

    EXPECT_EQ(w->pendingTradeCount(), 7u);
    EXPECT_EQ(w->getKernels().size(), 0u);

    CalculateOptions opts;
    opts.tradeLevel = true;
    w->calculate(opts);

    EXPECT_EQ(w->pendingTradeCount(), 0u);
    EXPECT_EQ(w->getKernels().size(), 1u);
    EXPECT_EQ(w->totalTradeCount(), 7u);
}

//! One kernel carries ONE scope list, so a scope change has to close the batch.
//! Getting this wrong files trades under the wrong scope, which is silent.
TEST(IncrementalBatching, ScopeChangeClosesTheBatch) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(10);
    ScopeId deskA = w->registerAggregationScope("A");
    ScopeId deskB = w->registerAggregationScope("B");

    w->addTrades("A1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
    w->addTrades("A2:Swap:110000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskA});
    // Different scope: must flush A1+A2 rather than merge.
    w->addTrades("B1:Swap:120000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {deskB});
    w->flushPendingTrades();

    EXPECT_EQ(w->getKernels().size(), 2u) << "A batch and B batch are separate kernels";
    EXPECT_EQ(w->getTradesInScope(deskA).size(), 2u);
    EXPECT_EQ(w->getTradesInScope(deskB).size(), 1u);
}

//! A BURST -- many trades in ONE call -- must still be split into batch-sized
//! kernels. Kernel size enters per-trade risk quadratically (one reverse per
//! trade over the whole kernel tape), so letting one call produce one fat
//! kernel would silently make trade-level risk far more expensive.
TEST(IncrementalBatching, ABurstIsSplitIntoBatchSizedKernels) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(10);
    ScopeId scope = w->registerAggregationScope("DESK");

    std::string burst;
    for (size_t i = 0; i < 250; ++i) {
        if (!burst.empty()) burst += ";";
        burst += "B" + std::to_string(i) + ":Swap:" + std::to_string(100000 + i * 7) +
                 ":0.05:USD-SOFR::15-Jan-2024:13-Jan-2029";
    }
    auto ids = w->addTrades(burst, {scope});           // ONE call, 250 trades

    EXPECT_EQ(ids.size(), 250u) << "every trade registered by the closing call";
    EXPECT_EQ(w->getKernels().size(), 25u) << "250 / 10 per kernel";
    EXPECT_EQ(w->pendingTradeCount(), 0u);
    for (const auto& k : w->getKernels())
        EXPECT_LE(k->trade_outputs.size(), 10u) << "no kernel may exceed the batch";
}

//! A burst that is not a whole multiple leaves the remainder pending.
TEST(IncrementalBatching, BurstRemainderStaysPending) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(10);
    ScopeId scope = w->registerAggregationScope("DESK");

    std::string burst;
    for (size_t i = 0; i < 25; ++i) {
        if (!burst.empty()) burst += ";";
        burst += "R" + std::to_string(i) + ":Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029";
    }
    auto ids = w->addTrades(burst, {scope});

    EXPECT_EQ(ids.size(), 20u)  << "two full kernels closed";
    EXPECT_EQ(w->getKernels().size(), 2u);
    EXPECT_EQ(w->pendingTradeCount(), 5u) << "remainder waits for more or a flush";

    auto rest = w->flushPendingTrades();
    EXPECT_EQ(rest.size(), 5u);
    EXPECT_EQ(w->totalTradeCount(), 25u);
}

//! A report NOT requested this tick must not be readable from the last one.
//! The dense tables are cleared by flag, and the flags must be cleared even for
//! reports nobody asked for -- otherwise calculate(tradeLevel) -> market move
//! -> calculate(!tradeLevel) -> getPrice() hands back the PRE-MOVE price.
TEST(DenseResultStorage, StalePricesAreNotReadableAfterAPriceLessTick) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");
    auto ids = w->addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
                            {scope});
    ASSERT_EQ(ids.size(), 1u);

    CalculateOptions on;  on.tradeLevel = true;
    CalculateOptions off; off.tradeLevel = false;

    w->calculate(on);
    const double before = w->getPrice(ids[0]);

    // A real market move, so a stale read is unambiguous.
    auto mids = w->getMarketInputIds();
    auto vals = w->getMarketData();
    for (auto& v : vals) v *= 1.05;
    w->updateMarketData(mids, vals);

    w->calculate(off);
    EXPECT_THROW((void)w->getPrice(ids[0]), std::runtime_error)
        << "price from a tick that did not compute prices must not be readable "
           "(was " << before << ")";
}

//! anyTradePrice_ must mean "a price was written", not "prices were requested".
//! A scope filter matching no kernel writes nothing; claiming results then
//! returns an all-zero book instead of refusing.
TEST(DenseResultStorage, EmptyScopeFilterDoesNotFabricateZeroPrices) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId used = w->registerAggregationScope("USED");
    ScopeId empty = w->registerAggregationScope("EMPTY");
    w->addTrades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {used});

    CalculateOptions o;
    o.tradeLevel = true;
    o.scopeIds = {empty};                 // no kernels behind it
    w->calculate(o);

    EXPECT_THROW((void)w->getPrices(), std::runtime_error)
        << "no trade price was computed, so reading them must refuse";
}

//! size() counts deduped ids; takeFirst() walks arrival order. If a duplicate
//! id inflated the order list they would disagree and a chunk could come back
//! EMPTY -- which then recorded a zero-trade kernel that every later tick
//! forwarded over.
TEST(IncrementalBatching, DuplicateIdsInOneBurstDoNotYieldAnEmptyKernel) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(2);
    ScopeId scope = w->registerAggregationScope("DESK");

    w->addTrades("a:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                 "b:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                 "a:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                 "a:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                 "c:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                 "d:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    w->flushPendingTrades();

    EXPECT_EQ(w->totalTradeCount(), 4u) << "a, b, c, d -- duplicates collapse";
    for (const auto& k : w->getKernels())
        EXPECT_GT(k->trade_outputs.size(), 0u) << "no zero-trade kernel may be recorded";
}

//! addTradesWithIds must close the pending batch first: a batched trade is not
//! in the registry yet, so the id-collision check cannot see it, and the later
//! flush would silently drop one copy.
TEST(IncrementalBatching, AddTradesWithIdsFlushesThePendingBatch) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(10);
    ScopeId scope = w->registerAggregationScope("DESK");

    auto pending = w->addTrades("T1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
                                {scope});
    EXPECT_TRUE(pending.empty()) << "still filling";

    auto withIds = w->addTradesWithIds(
        "T2:Swap:200000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
        {TradeId(7)}, {scope});

    EXPECT_EQ(withIds.size(), 1u);
    EXPECT_EQ(w->pendingTradeCount(), 0u) << "the pending batch was flushed";
    EXPECT_EQ(w->totalTradeCount(), 2u)   << "T1 must not be lost";
    EXPECT_NE(w->getTradeId("T1"), TradeId()) << "T1 must not be lost";
    EXPECT_NE(w->getTradeId("T2"), TradeId());
}

//! COMMIT ON SUCCESS. A failed record must leave the pending batch intact,
//! not consume it. The old order -- remove from pending, then record --
//! destroyed the chunk on the way out with no way for the caller to learn
//! which trades were lost.
TEST(IncrementalBatching, AFailedRecordLeavesThePendingBatchIntact) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(2);
    ScopeId scope = w->registerAggregationScope("DESK");

    auto o = w->kernelRecorder().options();
    o.failRecording = true;                       // every record() returns null
    w->kernelRecorder().setOptions(o);

    EXPECT_THROW(w->addTrades(
        "F1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "F2:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope}),
        std::runtime_error);

    EXPECT_EQ(w->pendingTradeCount(), 2u) << "the batch must survive the failure";
    EXPECT_EQ(w->getKernels().size(), 0u) << "nothing may have been recorded";
    EXPECT_EQ(w->totalTradeCount(), 0u);

    // Recovery path 1: fix the cause and retry -- the same trades still record.
    o.failRecording = false;
    w->kernelRecorder().setOptions(o);
    auto ids = w->flushPendingTrades();
    EXPECT_EQ(ids.size(), 2u) << "the retained batch records once the fault clears";
    EXPECT_EQ(w->totalTradeCount(), 2u);
    EXPECT_EQ(w->pendingTradeCount(), 0u);
}

//! Recovery path 2: a trade that can NEVER record would otherwise be retried by
//! every flush -- and calculate() flushes -- so one bad trade would throw on
//! every tick forever. discardPendingTrades() is the way out, and it reports
//! how many were given up rather than dropping them silently.
TEST(IncrementalBatching, DiscardPendingTradesUnblocksAPoisonBatch) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(10);
    ScopeId scope = w->registerAggregationScope("DESK");

    auto o = w->kernelRecorder().options();
    o.failRecording = true;
    w->kernelRecorder().setOptions(o);
    w->addTrades("P1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    EXPECT_EQ(w->pendingTradeCount(), 1u);

    CalculateOptions co; co.tradeLevel = true;
    EXPECT_THROW(w->calculate(co), std::runtime_error)
        << "calculate() flushes, so the poison surfaces on the tick";

    EXPECT_EQ(w->discardPendingTrades(), 1u) << "reports what it gave up";
    EXPECT_EQ(w->pendingTradeCount(), 0u);

    // The worker is usable again.
    o.failRecording = false;
    w->kernelRecorder().setOptions(o);
    auto ids = w->addTrades("G1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
                            {scope});
    w->flushPendingTrades();
    EXPECT_EQ(w->totalTradeCount(), 1u);
    w->calculate(co);
}

//! KernelThreadPool, driven directly -- it is a standalone header and these
//! paths cannot be reached through calculate() without corrupting a kernel.

//! ONE failure keeps its original type, so a caller's typed catch still fires.
TEST(KernelThreadPool, SingleFailureKeepsItsOriginalType) {
    KernelThreadPool pool(4);
    EXPECT_THROW(
        pool.run(16, [](size_t i) { if (i == 7) throw std::domain_error("only me"); }),
        std::domain_error);
}

//! THE ONE THAT MATTERS. With the try/catch outside the item loop, a throwing
//! worker abandoned the loop -- so items were left UNEXECUTED (kernels silently
//! not priced) and at most one failure per worker survived, capping the
//! reported count at the thread count rather than the truth.
TEST(KernelThreadPool, AFailingItemDoesNotStopTheOthersFromRunning) {
    for (size_t width : {size_t(1), size_t(2), size_t(4), size_t(8)}) {
        KernelThreadPool pool(width);
        std::vector<std::atomic<int>> ran(200);
        for (auto& r : ran) r = 0;
        std::string what;
        try {
            pool.run(200, [&](size_t i) {
                ++ran[i];
                if (i == 3 || i == 90 || i == 150)
                    throw std::runtime_error("kernel-" + std::to_string(i));
            });
            FAIL() << "expected a throw at width " << width;
        } catch (const std::exception& e) { what = e.what(); }

        for (size_t i = 0; i < 200; ++i)
            EXPECT_EQ(ran[i].load(), 1)
                << "item " << i << " not executed exactly once at width " << width;

        // All three failures reported, and the count is the truth -- not the
        // worker count.
        EXPECT_NE(what.find("3 of 200 work items threw"), std::string::npos)
            << "width " << width << ": " << what;
        for (int bad : {3, 90, 150})
            EXPECT_NE(what.find("item " + std::to_string(bad) + ":"), std::string::npos)
                << "width " << width << " missing item " << bad << ": " << what;
    }
}

//! The message must be stable run to run. Slot-indexed reporting came out in
//! scheduling order, so two reports of the same failure did not diff.
TEST(KernelThreadPool, FailureReportIsDeterministic) {
    KernelThreadPool pool(8);
    std::string first;
    for (int rep = 0; rep < 50; ++rep) {
        try {
            pool.run(200, [](size_t i) {
                if (i == 3 || i == 90 || i == 150)
                    throw std::runtime_error("kernel-" + std::to_string(i));
            });
            FAIL();
        } catch (const std::exception& e) {
            if (rep == 0) first = e.what();
            else EXPECT_EQ(first, std::string(e.what())) << "report order moved";
        }
    }
}

//! Failure behaviour must not depend on the thread count -- this engine
//! promises results independent of it, and the error channel should match.
TEST(KernelThreadPool, FailureBehaviourIsIndependentOfWidth) {
    std::string ref;
    for (size_t width : {size_t(1), size_t(2), size_t(4), size_t(16)}) {
        KernelThreadPool pool(width);
        try {
            pool.run(64, [](size_t i) {
                if (i % 10 == 0) throw std::runtime_error("k" + std::to_string(i));
            });
            FAIL() << "width " << width;
        } catch (const std::exception& e) {
            if (ref.empty()) ref = e.what();
            else EXPECT_EQ(ref, std::string(e.what()))
                << "width " << width << " reported differently";
        }
    }
}

TEST(KernelThreadPool, ErrorsDoNotLeakIntoTheNextRun) {
    KernelThreadPool pool(4);
    EXPECT_THROW(pool.run(8, [](size_t) { throw std::runtime_error("boom"); }),
                 std::runtime_error);
    std::atomic<int> ran{0};
    EXPECT_NO_THROW(pool.run(8, [&](size_t) { ++ran; }));
    EXPECT_EQ(ran.load(), 8);
}

//! Fewer items than workers: idle workers must park rather than wedge, and
//! every item must still run exactly once.
TEST(KernelThreadPool, FewerItemsThanWorkersStillRunsEachItemOnce) {
    KernelThreadPool pool(8);
    for (size_t nItems : {size_t(1), size_t(2), size_t(3), size_t(7)}) {
        std::vector<std::atomic<int>> hits(nItems);
        for (auto& h : hits) h = 0;
        pool.run(nItems, [&](size_t i) { ++hits[i]; });
        for (size_t i = 0; i < nItems; ++i)
            EXPECT_EQ(hits[i].load(), 1) << "item " << i << " of " << nItems;
    }
}

//! A repeated scope id must not be counted twice. It doubled the scope
//! SENSITIVITIES while leaving getPriceByScope alone (assignment vs +=), so the
//! two disagreed for the same tick -- and the threaded merge folded each
//! occurrence's run separately while the serial path built one chain, breaking
//! bitwise equality for NON-ADJACENT duplicates.
TEST(ScopeFilter, DuplicateScopeIdIsNotCountedTwice) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId s = w->registerAggregationScope("S");
    for (int i = 0; i < 12; ++i)
        w->addTrades("T" + std::to_string(i) + ":Swap:" +
                     std::to_string(100000 + i * 7) +
                     ":0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {s});

    CalculateOptions once;  once.computeRisk = true;  once.scopeIds = {s};
    CalculateOptions twice; twice.computeRisk = true; twice.scopeIds = {s, s};

    w->calculate(once);
    const std::vector<double> ref = w->getScopeSensitivityValues(s);
    const double refPrice = w->getPriceByScope(s);

    w->calculate(twice);
    EXPECT_TRUE(bitwiseEqual(ref, w->getScopeSensitivityValues(s)))
        << "a repeated scope id changed the sensitivities";
    EXPECT_EQ(bitsOf(refPrice), bitsOf(w->getPriceByScope(s)));
}

//! Non-adjacent duplicates are the case that also broke bitwise-vs-serial.
TEST(ScopeFilter, RepeatedScopesStayBitwiseIdenticalAcrossThreadCounts) {
    ScopeId all, evens, odds;
    auto w = makeMtRiskWorker(all, evens, odds, 31, 3);

    CalculateOptions o;
    o.computeRisk = true;
    o.scopeIds = {all, evens, all, odds, evens};   // non-adjacent repeats

    w->setRiskThreadCount(1);
    w->calculate(o);
    const std::vector<double> serial = riskSnapshot(*w, false);
    ASSERT_FALSE(serial.empty());
    for (size_t th : {2u, 4u, 8u, 16u}) {
        w->setRiskThreadCount(th);
        w->calculate(o);
        EXPECT_TRUE(bitwiseEqual(serial, riskSnapshot(*w, false)))
            << "risk moved at " << th << " threads with repeated scope ids";
    }
    w->setRiskThreadCount(1);
}

//! A payload addTrades REJECTS must leave nothing behind. appendParse mutated
//! the pending batch in place, so trades before a malformed field stayed
//! pending and calculate() then priced them -- after the caller was told the
//! call failed.
TEST(IncrementalBatching, ARejectedPayloadCommitsNothing) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(10);
    ScopeId scope = w->registerAggregationScope("DESK");

    // 'B' has a non-numeric notional: the parser throws partway through.
    EXPECT_ANY_THROW(w->addTrades(
        "A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "B:Swap:NOT_A_NUMBER:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "C:Swap:300000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope}));

    EXPECT_EQ(w->pendingTradeCount(), 0u)
        << "a rejected payload left trades pending";
    CalculateOptions o; o.tradeLevel = true;
    EXPECT_THROW(w->calculate(o), std::runtime_error);   // no kernels at all
    EXPECT_EQ(w->totalTradeCount(), 0u)
        << "a rejected payload got priced anyway";
}

//! The ids come back on the call that CLOSES the batch, not before.
TEST(IncrementalBatching, IdsArriveWhenTheBatchCloses) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(3);
    ScopeId scope = w->registerAggregationScope("DESK");

    auto a = w->addTrades("X1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    auto b = w->addTrades("X2:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    EXPECT_TRUE(a.empty()) << "still filling";
    EXPECT_TRUE(b.empty()) << "still filling";

    auto c = w->addTrades("X3:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    EXPECT_EQ(c.size(), 3u) << "the closing call returns the whole batch";
    EXPECT_EQ(w->getKernels().size(), 1u);
}

TEST(MultiThreadedRisk, ScopeOnlyAndTradeOnlyAgreeWithSerial) {
    ScopeId all, evens, odds;
    auto w = makeMtRiskWorker(all, evens, odds, 23, 5);

    // Scope risk alone: the path with the shared accumulator and no per-trade
    // maps, so a broken merge shows up here and nowhere else.
    CalculateOptions scopeOnly;
    scopeOnly.computeRisk = true;
    w->calculate(scopeOnly);
    const std::vector<double> serialScope = riskSnapshot(*w, false);

    w->setRiskThreadCount(8);
    w->calculate(scopeOnly);
    EXPECT_TRUE(bitwiseEqual(serialScope, riskSnapshot(*w, false)));

    // Trade risk alone: no scope reverse runs at all, so this also checks that
    // the per-trade loop does not depend on the scope loop having primed
    // anything on the kernel.
    w->setRiskThreadCount(1);
    CalculateOptions tradeOnly;
    tradeOnly.tradeLevelRisk = true;
    w->calculate(tradeOnly);
    std::vector<double> serialTrade;
    for (TradeId t : w->getAllTradeIds()) {
        auto v = w->getTradeSensitivityValues(t);
        serialTrade.insert(serialTrade.end(), v.begin(), v.end());
    }

    w->setRiskThreadCount(8);
    w->calculate(tradeOnly);
    std::vector<double> mtTrade;
    for (TradeId t : w->getAllTradeIds()) {
        auto v = w->getTradeSensitivityValues(t);
        mtTrade.insert(mtTrade.end(), v.begin(), v.end());
    }
    EXPECT_TRUE(bitwiseEqual(serialTrade, mtTrade));
}

TEST(MultiThreadedRisk, CancelledTradesAndScopeFilterSurviveThreading) {
    ScopeId all, evens, odds;
    auto w = makeMtRiskWorker(all, evens, odds, 17, 3);

    // Cancelling zeroes the weight, which is what makes a trade drop out of
    // the risk set. That decision is taken in the SERIAL prepass -- if it ever
    // moved into the parallel body it would be inserting into
    // tradesWithRisk_ from several threads at once.
    auto ids = w->getAllTradeIds();
    std::vector<TradeId> cancel{ids[1], ids[4], ids[9], ids[30]};
    w->cancelTrades(cancel);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    opts.scopeIds = {evens};       // only half the kernels run
    w->calculate(opts);

    std::vector<double> serial;
    for (TradeId t : w->getTradesInScope(evens)) {
        if (w->isTradeCancelled(t)) continue;
        auto v = w->getTradeSensitivityValues(t);
        serial.insert(serial.end(), v.begin(), v.end());
    }
    auto sv = w->getScopeSensitivityValues(evens);
    serial.insert(serial.end(), sv.begin(), sv.end());
    ASSERT_FALSE(serial.empty());

    for (TradeId t : cancel) {
        EXPECT_THROW(w->getTradeSensitivityValues(t), std::runtime_error)
            << "a cancelled trade must not appear in the risk set";
    }

    w->setRiskThreadCount(8);
    w->calculate(opts);
    std::vector<double> mt;
    for (TradeId t : w->getTradesInScope(evens)) {
        if (w->isTradeCancelled(t)) continue;
        auto v = w->getTradeSensitivityValues(t);
        mt.insert(mt.end(), v.begin(), v.end());
    }
    auto mv = w->getScopeSensitivityValues(evens);
    mt.insert(mt.end(), mv.begin(), mv.end());
    EXPECT_TRUE(bitwiseEqual(serial, mt));

    for (TradeId t : cancel) {
        EXPECT_THROW(w->getTradeSensitivityValues(t), std::runtime_error);
    }
}

// ═══════════════════════════════════════════════════════════════════════
// Round-3 review: registration atomicity, and failure semantics at width 1
// ═══════════════════════════════════════════════════════════════════════

//! Strict mode rejects a kernel whose market inputs were never pre-registered.
//! Registration must then leave NOTHING behind: it mutates the trade registry,
//! the scope registry, kernelToTrades_ and the result storage BEFORE it
//! consolidates inputs, so a throw used to leave trades registered against a
//! kernel index that no kernel ever claimed. Because kernels_.push_back is the
//! last step, the NEXT kernel takes that index and the ghosts alias its
//! outputs -- measured as a doubled scope price, and as an out-of-bounds read
//! for any ghost whose outputIndex exceeds the real kernel's output count.
TEST(RegistrationAtomicity, ARejectedKernelLeavesNoGhostTrades) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");

    w->setAllowUnregisteredMarketInputs(false);   // nothing is pre-registered

    EXPECT_THROW(w->addTrades(
        "A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "B:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "C:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope}),
        std::runtime_error);

    EXPECT_EQ(w->totalTradeCount(), 0u) << "no trade may survive a rejected kernel";
    EXPECT_EQ(w->getKernels().size(), 0u);
    EXPECT_EQ(w->getTradesInScope(scope).size(), 0u);

    // The next kernel takes index 0. With ghosts present it aliased their
    // output slots, so the scope price came out an exact multiple of the truth.
    w->setAllowUnregisteredMarketInputs(true);
    auto ids = w->addTrades(
        "D:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    ASSERT_EQ(ids.size(), 1u);

    CalculateOptions opts;
    opts.tradeLevel = true;
    w->calculate(opts);

    EXPECT_EQ(w->totalTradeCount(), 1u);
    EXPECT_DOUBLE_EQ(w->getPriceByScope(scope), w->getPrice(ids[0]))
        << "the scope total must be D alone, not D plus its own ghosts";
}

//! Direct consequence of the above, and the one that survives a "successful"
//! retry: the ghosts hold the string ids, so re-recording the same trades hit
//! the "already registered, skipping" branch, returned zero ids, and never
//! populated tradeToSensitivityIds_. The trades then priced correctly while
//! their sensitivities stayed unreachable for the life of the worker.
TEST(RegistrationAtomicity, RetryAfterARejectedKernelReturnsTheIds) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");

    const std::string payload =
        "A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "B:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029";

    w->setAllowUnregisteredMarketInputs(false);
    EXPECT_THROW(w->addTrades(payload, {scope}), std::runtime_error);

    w->setAllowUnregisteredMarketInputs(true);
    auto ids = w->addTrades(payload, {scope});
    ASSERT_EQ(ids.size(), 2u) << "the retry must register the trades it reports";

    CalculateOptions opts;
    opts.tradeLevel = true;
    opts.tradeLevelRisk = true;
    w->calculate(opts);
    for (TradeId t : ids) {
        EXPECT_NO_THROW(w->getSensitivityIdsForTrade(t))
            << "a trade returned by addTrades must have reachable sensitivities";
        EXPECT_GT(w->getTradeSensitivityValues(t).size(), 0u);
    }
}

//! addTradesWithIds is the sibling path and had been left on the old ordering.
TEST(RegistrationAtomicity, WithIdsIsAtomicToo) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");

    w->setAllowUnregisteredMarketInputs(false);
    EXPECT_THROW(w->addTradesWithIds(
        "A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
        {TradeId(7001)}, {scope}), std::runtime_error);

    EXPECT_EQ(w->getKernels().size(), 0u) << "no orphan kernel for calculate() to forward over";
    EXPECT_EQ(w->totalTradeCount(), 0u);

    w->setAllowUnregisteredMarketInputs(true);
    auto ids = w->addTradesWithIds(
        "A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
        {TradeId(7001)}, {scope});
    ASSERT_EQ(ids.size(), 1u);
    EXPECT_EQ(ids[0].value, 7001u);
}

//! Ids repeated WITHIN one payload used to throw halfway through the
//! registration loop, past the point of no return.
TEST(RegistrationAtomicity, DuplicateUserIdsInOnePayloadAreRejectedUpFront) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");

    EXPECT_THROW(w->addTradesWithIds(
        "A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "B:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029",
        {TradeId(9001), TradeId(9001)}, {scope}), std::runtime_error);

    EXPECT_EQ(w->totalTradeCount(), 0u);
    EXPECT_EQ(w->getKernels().size(), 0u);
}

//! KernelThreadPool guarantees every item runs and every failure is reported.
//! The engine bypassed the pool entirely at width 1 -- the DEFAULT -- with a
//! bare loop, so the first throw skipped every later kernel and only one of
//! several failures was ever seen. Driving the pool directly, as the existing
//! width tests do, cannot catch that; this exercises the engine's own helper.
TEST(KernelThreadPool, SerialHelperRunsEveryItemAndReportsAll) {
    std::vector<int> ran(6, 0);
    auto body = [&](size_t i) {
        ran[i] = 1;
        if (i == 1 || i == 3) throw std::runtime_error("k" + std::to_string(i));
    };

    std::string msg;
    try {
        aadc_liverisk::KernelThreadPool::runSerial(6, body);
        FAIL() << "expected a throw";
    } catch (const std::exception& e) {
        msg = e.what();
    }

    for (size_t i = 0; i < ran.size(); ++i)
        EXPECT_EQ(ran[i], 1) << "item " << i << " was never executed";
    EXPECT_NE(msg.find("2 of 6"), std::string::npos) << msg;
    EXPECT_NE(msg.find("item 1: k1"), std::string::npos) << msg;
    EXPECT_NE(msg.find("item 3: k3"), std::string::npos) << msg;
}

//! One failure keeps its original type on the serial path too, so a caller's
//! typed catch does not start firing or stop firing with the thread count.
TEST(KernelThreadPool, SerialHelperKeepsASingleFailuresType) {
    auto body = [](size_t i) { if (i == 2) throw std::out_of_range("only me"); };
    EXPECT_THROW(aadc_liverisk::KernelThreadPool::runSerial(5, body), std::out_of_range);
}

//! storeResults built its own undeduplicated target-scope list, so a repeated
//! scope id pushed the cashflow aggregates once per occurrence -- breaking the
//! once-per-pack contract SchemaPushedOncePerPackNotPerTick pins.
TEST(ScopeFilter, DuplicateScopeIdDoesNotDoubleTheStoredAggregates) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    auto o = w->kernelRecorder().options();
    o.recordCashflows = true;                 // RECORD-TIME switch, before addTrades
    w->kernelRecorder().setOptions(o);
    ScopeId scope = w->registerAggregationScope("DESK");
    w->addTrades("A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});

    auto storage = std::make_shared<InMemoryResultStorage>();
    w->setResultStorage(storage);

    CalculateOptions once;
    once.tradeLevel = true;
    once.scopeIds = {scope};
    once.cashflowDetail = CashflowDetail::ScopeOnly;
    once.storeCashflows = true;
    w->calculate(once);
    const size_t single = storage->aggregatePushCount();

    auto twice = once;
    twice.scopeIds = {scope, scope};
    w->calculate(twice);
    EXPECT_EQ(storage->aggregatePushCount() - single, single)
        << "a repeated scope id must not push its aggregates twice";
}

//! Through calculate(), not through the pool. At width 1 -- the DEFAULT --
//! parallelOverKernels used a bare loop, so the first bad kernel abandoned the
//! phase and every LATER kernel was silently not priced. The pool's own width
//! tests could not see this: they construct KernelThreadPool directly, which
//! is the one call path the engine skips.
TEST(KernelThreadPool, ABadKernelDoesNotStopTheLaterOnesThroughCalculate) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(1);                  // one trade per kernel
    ScopeId scope = w->registerAggregationScope("DESK");
    for (int i = 0; i < 5; ++i) {
        w->addTrades("T" + std::to_string(i) +
                     ":Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    }
    ASSERT_EQ(w->getKernels().size(), 5u);

    // Kernels 1 and 3 fail; 0, 2 and 4 must still run, and BOTH failures must
    // be reported. A bare loop gives one failure and two survivors.
    w->getKernels()[1]->setReplayFault(true);
    w->getKernels()[3]->setReplayFault(true);

    CalculateOptions opts;
    opts.tradeLevel = true;
    w->setRiskThreadCount(1);

    std::string msg;
    try {
        w->calculate(opts);
        FAIL() << "expected a throw";
    } catch (const std::exception& e) {
        msg = e.what();
    }
    EXPECT_NE(msg.find("2 of 5"), std::string::npos)
        << "both failures must survive at width 1; got: " << msg;
}

//! Same shape for the scope-risk phase: the VALIDITY flag used to be set in the
//! prepass, before any reverse had run, so a caller who catches the failure
//! passed the scopesWithRisk_ gate and read an all-zero vector as a real
//! answer. There is no second per-scope flag to refuse on, so the gate itself
//! has to move.
TEST(MultiThreadedRisk, AFailedScopeReverseDoesNotPublishZeroSensitivities) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(1);
    ScopeId scope = w->registerAggregationScope("DESK");
    for (int i = 0; i < 3; ++i) {
        w->addTrades("T" + std::to_string(i) +
                     ":Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    }
    for (auto& k : w->getKernels()) k->setReverseFault(true);   // forward still works

    CalculateOptions opts;
    opts.tradeLevel = true;
    opts.computeRisk = true;
    w->setRiskThreadCount(1);
    EXPECT_THROW(w->calculate(opts), std::exception);

    EXPECT_THROW(w->getScopeSensitivityValues(scope), std::runtime_error)
        << "sensitivities that were never computed must not read back as valid";
}

// ═══════════════════════════════════════════════════════════════════════
// Compiled backends. Nothing covered this in C++ -- the compile path was
// only ever driven from Python/ORE -- which is why a hardcoded backend id
// could reach a release. aadc-ng #659: the backend id and its dispatch tag
// are a PAIR, and hardcoding the x86 id installs ZERO segments on aarch64,
// silently, with the interpreter quietly answering instead.
// ═══════════════════════════════════════════════════════════════════════

//! A sealed kernel must actually get compiled code, not silently stay
//! interpreted. Segment counts are the only observable that distinguishes
//! "compiled" from "compile() returned success and installed nothing".
TEST(CompiledBackend, SealingAKernelInstallsRealSegments) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    w->setTradeBatchSize(2);
    w->setCompileSealedKernels(true);
    ScopeId scope = w->registerAggregationScope("DESK");

    w->addTrades("A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
                 "B:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});

    EXPECT_EQ(w->compiledKernelCount(), 1u) << "a full batch must seal and compile";
    EXPECT_GT(w->compiledForwardSegments(), 0u)
        << "compile() reported success but installed no forward segments -- "
           "on a host whose JIT backend id was chosen wrongly this is exactly "
           "what a silent fallback looks like";
    EXPECT_GT(w->compiledReverseSegments(), 0u)
        << "no reverse segments installed";
}

//! Compiled and interpreted must agree BITWISE. A backend that computes
//! almost the same answer is a worse failure than one that installs nothing,
//! because nothing reports it.
TEST(CompiledBackend, CompiledResultsAreBitwiseIdenticalToInterpreted) {
    const std::string book =
        "A:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "B:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025;"
        "C:Bond:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "D:Swap:750000:0.03:USD-SOFR::15-Jan-2024:13-Jan-2029";

    auto run = [&](bool compile) {
        auto config = std::make_shared<MockConfig>();
        config->build();
        auto w = std::make_unique<AADCMockPricingWorker>(config);
        w->setTradeBatchSize(4);
        w->setCompileSealedKernels(compile);
        ScopeId scope = w->registerAggregationScope("DESK");
        auto ids = w->addTrades(book, {scope});

        CalculateOptions opts;
        opts.tradeLevel = true;
        opts.computeRisk = true;
        opts.tradeLevelRisk = true;
        w->calculate(opts);

        std::vector<double> out;
        for (TradeId t : ids) {
            out.push_back(w->getPrice(t));
            auto v = w->getTradeSensitivityValues(t);
            out.insert(out.end(), v.begin(), v.end());
        }
        auto sv = w->getScopeSensitivityValues(scope);
        out.insert(out.end(), sv.begin(), sv.end());
        out.push_back(w->getPriceByScope(scope));
        if (compile) EXPECT_GT(w->compiledForwardSegments(), 0u);
        return out;
    };

    const auto interpreted = run(false);
    const auto compiled    = run(true);
    ASSERT_EQ(interpreted.size(), compiled.size());
    EXPECT_TRUE(bitwiseEqual(interpreted, compiled))
        << "compiled backend disagrees with the interpreter";
}

//! The backend is RESOLVED, never hardcoded. -1 means "ask the SDK for the
//! host-native scalar JIT"; that is the default and it must stay the default,
//! because the id that is right on x86 installs nothing on aarch64.
TEST(CompiledBackend, DefaultBackendIsHostResolvedNotHardcoded) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    EXPECT_LT(w->compileBackend(), 0)
        << "default compile backend must be host-resolved (negative), not a "
           "literal backend id (aadc-ng #659)";
}

// ═══════════════════════════════════════════════════════════════════════
// Round-4 review: the pre-validation was not exhaustive, and the
// registration-side scope list was never deduplicated.
// ═══════════════════════════════════════════════════════════════════════

//! SensitivityRegistry carries its OWN strict-mode gate, independent of
//! MarketInputRegistry's. A pre-check that consulted only the latter left this
//! throw live at the far end of consolidateMarketInputsFromKernel -- past the
//! point where the trade/scope registries have already been written. Needs no
//! ResultStorage to reach.
TEST(RegistrationAtomicity, SensitivityStrictModeLeavesNoGhosts) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");

    // Registering ANY sensitivity by id turns on strict mode for the registry.
    w->registerSensitivityWithId("NOT-A-REAL-INPUT", SensitivityId(1001));

    EXPECT_THROW(w->addTrades(
        "G0:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "G1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "G2:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope}),
        std::runtime_error);

    EXPECT_EQ(w->getKernels().size(), 0u);
    EXPECT_EQ(w->totalTradeCount(), 0u) << "ghost trades survived a rejected kernel";
    EXPECT_EQ(w->getTradesInScope(scope).size(), 0u);

    // Documented recovery: fix the cause, retry. The next kernel takes index 0;
    // with ghosts present it aliased their output slots.
    w->setAllowUnregisteredSensitivities(true);
    auto ids = w->addTrades(
        "GOOD:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    ASSERT_EQ(ids.size(), 1u);

    CalculateOptions opts;
    opts.tradeLevel = true;
    w->calculate(opts);
    EXPECT_DOUBLE_EQ(w->getPriceByScope(scope), w->getPrice(ids[0]))
        << "scope total must be the one real trade, not a multiple of it";
}

//! resolveTargetScopes deduplicates what calculate() is ASKED for. This is the
//! other list: what a trade is FILED under at registration. Registering with
//! {S,S} filed the trade twice, doubling scope NPV while sensitivities stayed
//! single-counted -- price and risk disagreeing on the same tick.
TEST(ScopeFilter, DuplicateScopeAtRegistrationIsNotCountedTwice) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId s = w->registerAggregationScope("DESK");

    auto ids = w->addTrades(
        "T1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {s, s});
    ASSERT_EQ(ids.size(), 1u);
    EXPECT_EQ(w->getTradesInScope(s).size(), 1u) << "filed under the same scope twice";

    CalculateOptions opts;
    opts.tradeLevel = true;
    w->calculate(opts);
    EXPECT_DOUBLE_EQ(w->getPriceByScope(s), w->getPrice(ids[0]));
}

//! The immediate path of addTrades did not flush the pending batch, so a trade
//! still queued under its ORIGINAL scope was re-registered here and then
//! dropped by the later flush, which also pushed an empty kernel.
TEST(IncrementalBatching, ImmediatePathFlushesThePendingBatch) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId s1 = w->registerAggregationScope("DESK1");
    ScopeId s2 = w->registerAggregationScope("DESK2");

    w->setTradeBatchSize(5);
    w->addTrades("T1:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {s1});
    ASSERT_EQ(w->pendingTradeCount(), 1u);

    w->setTradeBatchSize(1);            // immediate path from here on
    w->addTrades("T2:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {s2});

    EXPECT_EQ(w->pendingTradeCount(), 0u) << "the pending batch must be flushed first";
    EXPECT_EQ(w->getTradesInScope(s1).size(), 1u) << "T1 lost its original scope filing";
    EXPECT_EQ(w->totalTradeCount(), 2u);
    for (const auto& k : w->getKernels())
        EXPECT_GT(k->trade_outputs.size(), 0u) << "an empty kernel is replayed every tick";
}

// ═══════════════════════════════════════════════════════════════════════
// P&L baseline store. Acceptance criteria 1-6 of docs/pnl-baseline-store.md.
// The roll-up adds NO pricing: it differences the per-trade PVs the forward
// pass already wrote against supplied reference marks.
// ═══════════════════════════════════════════════════════════════════════

namespace {
//! Book, price, and return (worker, scope, ids) with per-trade results live.
struct PnlFixture {
    std::shared_ptr<MockConfig> config = std::make_shared<MockConfig>();
    std::unique_ptr<AADCMockPricingWorker> w;
    ScopeId scope;
    std::vector<TradeId> ids;

    explicit PnlFixture(int n = 4) {
        config->build();
        w = std::make_unique<AADCMockPricingWorker>(config);
        scope = w->registerAggregationScope("DESK");
        std::string book;
        for (int i = 0; i < n; ++i)
            book += (i ? ";" : "") + std::string("T") + std::to_string(i) +
                    ":Swap:" + std::to_string(100000 + i * 10000) +
                    ":0.05:USD-SOFR::15-Jan-2024:13-Jan-2029";
        ids = w->addTrades(book, {scope});
    }
    CalculateOptions opts(bool pnl = true) {
        CalculateOptions o;
        o.tradeLevel = true;
        o.computePnl = pnl;
        return o;
    }
    std::vector<double> prices() {
        std::vector<double> v;
        for (TradeId t : ids) v.push_back(w->getPrice(t));
        return v;
    }
};
}  // namespace

//! Criterion 1: with SOD baselines from a prior tick, `current` per scope equals
//! getPriceByScope. P&L and trade NPVs agree by construction, not by tolerance.
TEST(PnlBaselineStore, CurrentReconcilesToScopeNpv) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, f.prices());
    f.w->calculate(o);

    const auto& agg = f.w->getPnlAggregate(f.scope);
    EXPECT_DOUBLE_EQ(agg.current, f.w->getPriceByScope(f.scope));
    EXPECT_DOUBLE_EQ(agg.dailyPnl, 0.0) << "unmoved market must show zero daily P&L";
    EXPECT_EQ(agg.tradesMissingBaseline, 0);
}

//! A trade booked intraday is marked at INCEPTION, and its contribution splits:
//! day-1 markup (what it was worth the moment it was written) vs market move
//! since. Mixing them means a desk cannot tell a good trade from a lucky
//! afternoon.
TEST(PnlBaselineStore, NewDealSplitsDayOneFromMarketMove) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, f.prices());

    auto fresh = f.w->addTrades(
        "LATE:Swap:500000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {f.scope});
    ASSERT_EQ(fresh.size(), 1u);
    f.w->calculate(o);

    const auto& agg = f.w->getPnlAggregate(f.scope);
    const double dayOne = f.w->getPnlReferenceMark(fresh[0]);
    EXPECT_NE(dayOne, 0.0) << "inception mark must be captured at add time";

    // No market move since booking, so ALL of it is day-1 and none is P&L.
    EXPECT_NEAR(agg.inceptionPnl, dayOne, 1e-6);
    EXPECT_NEAR(agg.newTradePnl, 0.0, 1e-6) << "unmoved market earns nothing";
    EXPECT_NEAR(agg.dailyPnl, 0.0, 1e-6)   << "day-1 markup is not market P&L";
    EXPECT_EQ(agg.tradesMissingBaseline, 0) << "it has an inception mark";

    // The trade still shows up in the position.
    EXPECT_DOUBLE_EQ(agg.current, f.w->getPriceByScope(f.scope));
    // ... and total contribution is its full MTM: day-1 + move.
    EXPECT_NEAR(agg.inceptionPnl + agg.newTradePnl, f.w->getPrice(fresh[0]), 1e-6);
}

//! Once the market moves, the new trade earns market P&L from its inception
//! mark -- not from zero, which would double-count the day-1 markup.
TEST(PnlBaselineStore, NewDealEarnsFromItsInceptionMark) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, f.prices());

    auto fresh = f.w->addTrades(
        "LATE:Swap:500000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {f.scope});
    const double dayOne = f.w->getPnlReferenceMark(fresh[0]);

    // Move the market, then re-tick.
    auto ids = f.w->getMarketInputIds();
    auto vals = f.w->getMarketData(ids);
    for (auto& v : vals) v *= 1.05;
    f.w->updateMarketData(ids, vals);
    f.w->calculate(o);

    const auto& agg = f.w->getPnlAggregate(f.scope);
    EXPECT_NEAR(agg.newTradePnl, f.w->getPrice(fresh[0]) - dayOne, 1e-6);
    EXPECT_NEAR(agg.inceptionPnl, dayOne, 1e-6) << "day-1 does not drift with the market";
}

//! A cancelled trade is an ERRONEOUS BOOKING: it leaves the report entirely.
//! Nothing to `current`, nothing to `dailyPnl` -- no trace. Money "made" by a
//! trade that should never have been booked was never made.
TEST(PnlBaselineStore, CancellationErasesTheTradeCompletely) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);

    auto base = f.prices();
    for (auto& b : base) b -= 1000.0;          // each trade is up 1000 on the day
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, base);
    f.w->calculate(o);

    const double dailyBefore = f.w->getPnlAggregate(f.scope).dailyPnl;
    const double curBefore   = f.w->getPnlAggregate(f.scope).current;
    const double victimCur   = f.w->getPrice(f.ids[0]);
    const double victimDaily = victimCur - base[0];

    f.w->cancelTrades({f.ids[0]});
    f.w->calculate(o);
    const auto& after = f.w->getPnlAggregate(f.scope);

    EXPECT_NEAR(after.dailyPnl, dailyBefore - victimDaily, 1e-6)
        << "an erroneous booking must take its P&L with it";
    EXPECT_NEAR(after.current, curBefore - victimCur, 1e-6);
    EXPECT_DOUBLE_EQ(after.current, f.w->getPriceByScope(f.scope));
}

//! And it stays gone: later market moves cannot resurrect any part of it.
TEST(PnlBaselineStore, CancelledTradeStaysOutAfterAMarketMove) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);
    auto base = f.prices();
    for (auto& b : base) b -= 1000.0;
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, base);
    f.w->cancelTrades({f.ids[0]});
    f.w->calculate(o);

    auto ids = f.w->getMarketInputIds();
    auto vals = f.w->getMarketData(ids);
    for (auto& v : vals) v *= 1.10;
    f.w->updateMarketData(ids, vals);
    f.w->calculate(o);

    // The scope total is exactly the three surviving trades.
    double expected = 0.0;
    for (size_t i = 1; i < f.ids.size(); ++i) expected += f.w->getPrice(f.ids[i]);
    EXPECT_NEAR(f.w->getPnlAggregate(f.scope).current, expected, 1e-6);
    EXPECT_DOUBLE_EQ(f.w->getPnlAggregate(f.scope).current,
                     f.w->getPriceByScope(f.scope));
}

//! Restoring puts it back, counted exactly once.
TEST(PnlBaselineStore, RestoreBringsTheTradeBackOnce) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);
    auto base = f.prices();
    for (auto& b : base) b -= 1000.0;
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, base);
    f.w->calculate(o);
    const double dailyBefore = f.w->getPnlAggregate(f.scope).dailyPnl;

    f.w->cancelTrades({f.ids[0]});
    f.w->calculate(o);
    f.w->restoreTrades({f.ids[0]});
    f.w->calculate(o);

    EXPECT_NEAR(f.w->getPnlAggregate(f.scope).dailyPnl, dailyBefore, 1e-6);
}

//! Criterion 4: a trade with NO mark of any kind never throws and never
//! pollutes dailyPnl -- its P&L is unknown, so it is named, not guessed at.
//! Reachable only with inception capture off, which is the point of the switch.
TEST(PnlBaselineStore, MissingBaselineIsSafeAndCounted) {
    PnlFixture f;
    f.w->setCapturePnlInception(false);
    auto o = f.opts();
    f.w->calculate(o);

    auto late = f.w->addTrades(
        "LATE:Swap:500000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {f.scope});
    ASSERT_EQ(late.size(), 1u);
    EXPECT_NO_THROW(f.w->calculate(o));

    const auto& agg = f.w->getPnlAggregate(f.scope);
    // The fixture's morning trades were added before capture was switched off,
    // so they carry marks; only the late one does not.
    EXPECT_EQ(agg.tradesMissingBaseline, 1);
    EXPECT_DOUBLE_EQ(agg.current, f.w->getPriceByScope(f.scope))
        << "position value is still reported even with no marks";
}

//! MTD/YTD fall back to the SOD mark when no period baseline was supplied, and
//! use the period mark when it was. The fallback is a reporting decision, so it
//! is pinned rather than left to be discovered.
TEST(PnlBaselineStore, PeriodBaselinesAndTheirFallback) {
    PnlFixture f;
    auto o = f.opts();
    f.w->calculate(o);
    auto cur = f.prices();

    auto sod = cur; for (auto& v : sod) v -= 100.0;
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, sod);
    f.w->calculate(o);
    EXPECT_NEAR(f.w->getPnlAggregate(f.scope).mtdPnl,
                f.w->getPnlAggregate(f.scope).dailyPnl, 1e-9)
        << "with no month-end mark, MTD falls back to SOD";

    auto me = cur; for (auto& v : me) v -= 500.0;
    f.w->setPnlBaselines(PnlBaselineKind::MonthEnd, f.ids, me);
    f.w->calculate(o);
    const auto& agg = f.w->getPnlAggregate(f.scope);
    EXPECT_NEAR(agg.mtdPnl, 500.0 * static_cast<double>(f.ids.size()), 1e-6);
    EXPECT_NEAR(agg.dailyPnl, 100.0 * static_cast<double>(f.ids.size()), 1e-6);
    EXPECT_NEAR(agg.ytdPnl, agg.dailyPnl, 1e-9) << "no year-end mark -> SOD";
}

//! Criterion 5: the roll-up adds no pricing. Cheap proxy for "within noise":
//! the prices are bit-identical with and without it.
TEST(PnlBaselineStore, RollUpAddsNoPricing) {
    PnlFixture f;
    auto off = f.opts(false);
    f.w->calculate(off);
    auto without = f.prices();
    const double npvWithout = f.w->getPriceByScope(f.scope);

    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, without);
    auto on = f.opts(true);
    f.w->calculate(on);
    auto with = f.prices();

    EXPECT_TRUE(bitwiseEqual(without, with)) << "computePnl must not perturb pricing";
    EXPECT_DOUBLE_EQ(f.w->getPriceByScope(f.scope), npvWithout);
}

//! Reading P&L without asking for it must fail loudly, not return zeros -- the
//! same discipline getTradeSensitivityValues uses for tradeLevelRisk.
TEST(PnlBaselineStore, ReadingWithoutComputePnlThrows) {
    PnlFixture f;
    f.w->calculate(f.opts(false));
    EXPECT_THROW(f.w->getPnlAggregate(f.scope), std::runtime_error);
}

//! Mismatched vector lengths are a caller bug worth naming at the call site.
TEST(PnlBaselineStore, MismatchedBaselineVectorsThrow) {
    PnlFixture f;
    EXPECT_THROW(f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, {1.0}),
                 std::runtime_error);
}

//! storePnl pushes one row per scope through the ResultStorage hook.
TEST(PnlBaselineStore, StorePnlPushesAggregates) {
    PnlFixture f;
    auto storage = std::make_shared<InMemoryResultStorage>();
    f.w->setResultStorage(storage);

    auto o = f.opts();
    o.storePnl = true;
    f.w->calculate(o);
    f.w->setPnlBaselines(PnlBaselineKind::StartOfDay, f.ids, f.prices());
    f.w->calculate(o);

    EXPECT_GT(storage->pnlPushCount(), 0);
    ASSERT_EQ(storage->pnlAggregates().count(f.scope), 1u);
    EXPECT_DOUBLE_EQ(storage->pnlAggregates().at(f.scope).current,
                     f.w->getPnlAggregate(f.scope).current);
}

//! Booking a trade must not move the market. consolidateInput used to overwrite
//! the live value of an ALREADY-KNOWN input with its record-time value, so every
//! add_trades() silently reset the whole book to the morning's market -- and took
//! the day's P&L with it, because every trade was suddenly back at its SOD mark.
TEST(MarketInputRegistryLiveValues, AddingTradesDoesNotResetTheMarket) {
    auto config = std::make_shared<MockConfig>();
    config->build();
    auto w = std::make_unique<AADCMockPricingWorker>(config);
    ScopeId scope = w->registerAggregationScope("DESK");
    w->addTrades("A:Swap:100000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});

    CalculateOptions o; o.tradeLevel = true; o.computePnl = true;
    w->calculate(o);

    auto mkt = w->getMarketInputIds();
    auto bumped = w->getMarketData(mkt);
    for (auto& v : bumped) v *= 1.02;
    w->updateMarketData(mkt, bumped);
    w->calculate(o);
    const double movedPrice = w->getPrice(w->getTradeId("A"));

    // Book a second trade. The market must be untouched by it.
    w->addTrades("B:Swap:200000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", {scope});
    auto afterAdd = w->getMarketData(mkt);
    EXPECT_TRUE(bitwiseEqual(bumped, afterAdd))
        << "add_trades reset the live market to record-time values";

    w->calculate(o);
    EXPECT_DOUBLE_EQ(w->getPrice(w->getTradeId("A")), movedPrice)
        << "an existing trade must not re-price because a new one was booked";
}
