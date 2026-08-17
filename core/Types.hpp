/*
 * AADC Live Risk Core Types
 *
 * AADC-dependent data structures for AADC-based live risk computation.
 * For AADC-independent types see CommonTypes.hpp.
 */

#pragma once

#include "CommonTypes.hpp"

#include <aadcNG/aadcNG.h>
#include <memory>
#include <string>
#include <vector>

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Kernel-Level Structures (use int64_t IDs for performance)
// ═══════════════════════════════════════════════════════════════════════════

//! Market input reference at kernel level
struct KernelMarketInput {
    int64_t inputId;              //!< Consolidated input ID (not string)
    aadcNG::AADCArgument arg;     //!< AADC workspace position
};

//! Trade output reference at kernel level
struct KernelTradeOutput {
    int64_t tradeId;              //!< Numeric trade ID
    aadcNG::AADCResult result;    //!< AADC workspace position
};

//! AADC computation kernel with market inputs and trade outputs
struct AADCKernel {
    //! Recorded AADC computation graph.
    //! NG port: AADCFunctions is no longer templated on an mm element type —
    //! aadc-ng replay is scalar and the width lives in the workspace descriptor.
    std::shared_ptr<aadcNG::AADCFunctions> aadcFunc;

    //! Execution workspace. The template parameter is a backend DESCRIPTOR,
    //! not an element type; AADCScalarF64 is the scalar-f64 default that
    //! AADCFunctions::createWorkSpace() hands back.
    std::shared_ptr<aadcNG::AADCWorkSpace<aadcNG::AADCScalarF64>> workspace;

    // NG port: aadc-ng issue #332 removed KernelRunner. AADCFunctions itself is
    // the canonical replay drive — it walks the tape-owned ComputeBlock tree, so
    // SPECIALIZED blocks still dispatch their strategy, and the per-block state
    // the runner used to hold now lives on the WORKSPACE. Hence
    // `aadcFunc->forward(*workspace)` rather than `kernelRunner->forward()`.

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
