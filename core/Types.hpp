/*
 * AADC Live Risk Core Types
 *
 * AADC-dependent data structures for AADC-based live risk computation.
 * For AADC-independent types see CommonTypes.hpp.
 */

#pragma once

#include "CommonTypes.hpp"

#include <aadc/aadc.h>
#include <memory>
#include <string>
#include <vector>

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Kernel-Level Structures (use int64_t IDs for performance)
// ═══════════════════════════════════════════════════════════════════════════

//! Market input reference at kernel level
struct KernelMarketInput {
    int64_t inputId;           //!< Consolidated input ID (not string)
    aadc::AADCArgument arg;    //!< AADC workspace position
};

//! Trade output reference at kernel level
struct KernelTradeOutput {
    int64_t tradeId;           //!< Numeric trade ID
    aadc::AADCResult result;   //!< AADC workspace position
};

//! AADC computation kernel with market inputs and trade outputs
struct AADCKernel {
    //! Compiled AADC computation graph
    std::shared_ptr<aadc::AADCFunctions<__m256d>> aadcFunc;

    //! Execution workspace
    std::shared_ptr<aadc::AADCWorkSpace<__m256d>> workspace;

    //! Kernel runner for forward/reverse passes
    std::shared_ptr<aadc::KernelRunner> kernelRunner;

    //! Market inputs with int64_t IDs for fast lookup
    std::vector<KernelMarketInput> marketInputs;

    //! Trade outputs with int64_t IDs
    std::vector<KernelTradeOutput> tradeOutputs;

    //! Trade weights for portfolio aggregation
    std::vector<double> tradeWeights;

    // ─────────────────────────────────────────────────────────────────────
    // Recording metadata (for diagnostics)
    // ─────────────────────────────────────────────────────────────────────

    int numActiveToPassive = 0;
    std::string activeToPassiveLocs;
    std::string opsStats;
    std::string recStats;
    double kernelTimeSec = 0.0;
};

} // namespace aadc_liverisk
