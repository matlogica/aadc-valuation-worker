/*
 * AADC Mock Pricing Worker
 *
 * Type alias for AADCPricingWorkerT instantiated with AADC mock types.
 * Uses real AADC recording with simple analytical pricing functions.
 */

#pragma once

#include "../core/AADCPricingWorkerT.hpp"
#include "MockConfig.hpp"
#include "AADCMockPricing.hpp"

namespace aadc_liverisk {
namespace mock {

//! Pricing worker using real AADC kernels with mock pricing functions
using AADCMockPricingWorker = AADCPricingWorkerT<
    MockConfig,
    AADCMockPortfolioParser,
    AADCMockKernelRecorder,
    AADCMockKernel
>;

// ValuationWorker alias for Python bindings
using AADCMockValuationWorker = AADCMockPricingWorker;

} // namespace mock
} // namespace aadc_liverisk
