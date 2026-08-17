/*
 * Tests for AADC Mock Pricing
 *
 * Validates real AADC kernel recording with mock pricing functions.
 * Tests the full pipeline: recording -> forward pass -> market data bump -> sensitivities.
 */

#include "AADCMockPricing.hpp"
#include "AADCMockPricingWorker.hpp"

#include <gtest/gtest.h>
#include <cmath>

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
