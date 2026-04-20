/*
 * Mock Pricing Worker for AADC Live Risk Testing
 *
 * Type alias for AADCPricingWorkerT instantiated with mock types.
 */

#pragma once

#include "../core/AADCPricingWorkerT.hpp"
#include "MockConfig.hpp"
#include "MockPortfolioParser.hpp"
#include "MockKernelRecorder.hpp"

namespace aadc_liverisk {
namespace mock {

//! Mock pricing worker for testing
/*!
 * MockPricingWorker is an instantiation of AADCPricingWorkerT with mock types.
 * It can be used to test the pricing worker logic without ORE/AADC dependencies.
 *
 * Usage:
 * \code
 * auto config = std::make_shared<MockConfig>();
 * config->build();
 *
 * MockPricingWorker worker(config);
 *
 * // Add trades using simple format: "TradeId:Type:Notional:NPV;..."
 * auto tradeIds = worker.addTrades("Trade1:Swap:1000000:50000;Trade2:FxFwd:500000:2500");
 *
 * // Calculate
 * worker.calculate();
 *
 * // Get prices
 * auto prices = worker.getPrices();
 * \endcode
 */
using MockPricingWorker = AADCPricingWorkerT<
    MockConfig,
    MockPortfolioParser,
    MockKernelRecorder,
    MockKernel
>;

// ValuationWorker alias for Python bindings
using MockValuationWorker = MockPricingWorker;

} // namespace mock
} // namespace aadc_liverisk
