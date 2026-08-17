/*
 * AADC Live Risk Kernel Manager
 *
 * Generic AADC kernel storage and execution for live risk computation.
 * Independent of ORE - can be used with any pricing library.
 */

#pragma once

#include "Types.hpp"


#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace aadc_liverisk {

//! Manager for AADC kernels in the live risk system
/*!
 * KernelManager stores recorded AADC kernels and provides methods for
 * setting input values, running forward passes, and extracting output values.
 *
 * Each kernel has a mapping from its local input indices to consolidated
 * input indices (maintained by MarketInputRegistry).
 */
class KernelManager {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    KernelManager() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Kernel Storage
    // ═══════════════════════════════════════════════════════════════════

    //! Add a kernel with its input mapping
    /*!
     * \param kernel The recorded AADC kernel
     * \param inputMapping Mapping from kernel input index to consolidated index
     * \return Index of the added kernel
     */
    size_t addKernel(std::shared_ptr<AADCKernel> kernel,
                     std::vector<size_t> inputMapping) {
        size_t index = kernels_.size();
        kernels_.push_back(std::move(kernel));
        kernelInputToConsolidated_.push_back(std::move(inputMapping));
        return index;
    }

    //! Get kernel by index
    const std::shared_ptr<AADCKernel>& getKernel(size_t index) const {
        if (index >= kernels_.size()) {
            throw std::runtime_error("KernelManager: kernel index " + std::to_string(index) +
                                     " out of range (size: " + std::to_string(kernels_.size()) + ")");
        }
        return kernels_[index];
    }

    //! Get all kernels
    const std::vector<std::shared_ptr<AADCKernel>>& getKernels() const {
        return kernels_;
    }

    //! Get number of kernels
    size_t getCount() const { return kernels_.size(); }

    //! Check if any kernels are stored
    bool empty() const { return kernels_.empty(); }

    //! Get input mapping for a kernel
    const std::vector<size_t>& getInputMapping(size_t kernelIndex) const {
        if (kernelIndex >= kernelInputToConsolidated_.size()) {
            throw std::runtime_error("KernelManager: kernel index " + std::to_string(kernelIndex) +
                                     " out of range");
        }
        return kernelInputToConsolidated_[kernelIndex];
    }

    // ═══════════════════════════════════════════════════════════════════
    // Kernel Execution
    // ═══════════════════════════════════════════════════════════════════

    //! Set input values in a kernel's workspace
    /*!
     * \param kernelIndex Index of the kernel
     * \param consolidatedValues Values indexed by consolidated input index
     */
    void setInputValues(size_t kernelIndex, const std::vector<double>& consolidatedValues) {
        if (kernelIndex >= kernels_.size()) {
            throw std::runtime_error("KernelManager: kernel index out of range");
        }

        auto& kernel = kernels_[kernelIndex];
        auto& mapping = kernelInputToConsolidated_[kernelIndex];

        for (size_t i = 0; i < kernel->marketInputs.size(); ++i) {
            size_t consolidatedIdx = mapping[i];
            double value = consolidatedValues[consolidatedIdx];
            // NG port: valp() hands back a read view at the workspace's natural
            // width and is a dirty-ledger-UNTRACKED write. setVal() is the write
            // route, and the only one that notes the ledger on a partial-replay
            // workspace.
            kernel->workspace->setVal(kernel->marketInputs[i].arg, value);
        }
    }

    //! Run forward pass for a specific kernel
    void runForwardPass(size_t kernelIndex) {
        if (kernelIndex >= kernels_.size()) {
            throw std::runtime_error("KernelManager: kernel index out of range");
        }

        // NG port (#332): AADCFunctions is the replay drive; the workspace
        // carries the per-block state the old KernelRunner held.
        auto& k = kernels_[kernelIndex];
        k->aadcFunc->forward(*k->workspace);
    }

    //! Run forward pass for all kernels
    void runAllForwardPasses() {
        for (size_t k = 0; k < kernels_.size(); ++k) {
            runForwardPass(k);
        }
    }

    //! Get output value from a kernel
    /*!
     * \param kernelIndex Index of the kernel
     * \param outputIndex Index within kernel's trade outputs
     * \return Output value (NPV)
     */
    double getOutputValue(size_t kernelIndex, size_t outputIndex) const {
        if (kernelIndex >= kernels_.size()) {
            throw std::runtime_error("KernelManager: kernel index out of range");
        }

        auto& kernel = kernels_[kernelIndex];
        if (outputIndex >= kernel->tradeOutputs.size()) {
            throw std::runtime_error("KernelManager: output index out of range");
        }

        // NG port: read through val(), NOT valp(). val() resolves all three
        // cases in one place (workspace.h:1138-1143) - frozen cell, constants-
        // pool c-ref, ordinary slot - whereas valp() throws on a frozen handle.
        //
        // No bank guard: a fully-passive NPV interns as a bank-0 c-ref and its
        // value is still perfectly readable. Gating on bankHasDiff() would turn
        // that constant into 0.0 and report a wrong NPV with no error.
        return kernel->workspace->val(kernel->tradeOutputs[outputIndex].result);
    }

    // ═══════════════════════════════════════════════════════════════════
    // Combined Operations
    // ═══════════════════════════════════════════════════════════════════

    //! Set inputs and run forward pass for all kernels
    /*!
     * \param consolidatedValues Values indexed by consolidated input index
     */
    void setInputsAndRunForward(const std::vector<double>& consolidatedValues) {
        for (size_t k = 0; k < kernels_.size(); ++k) {
            setInputValues(k, consolidatedValues);
            runForwardPass(k);
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade Output Extraction
    // ═══════════════════════════════════════════════════════════════════

    //! Extract all trade outputs from all kernels
    /*!
     * \param tradeCallback Callback function(kernelIndex, outputIndex, tradeId, npv)
     */
    template<typename Func>
    void extractAllOutputs(Func&& tradeCallback) const {
        for (size_t k = 0; k < kernels_.size(); ++k) {
            auto& kernel = kernels_[k];
            for (size_t i = 0; i < kernel->tradeOutputs.size(); ++i) {
                int64_t tradeId = kernel->tradeOutputs[i].tradeId;
                tradeCallback(k, i, tradeId, getOutputValue(k, i));
            }
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════

    //! Get total number of trade outputs across all kernels
    size_t totalTradeOutputCount() const {
        size_t total = 0;
        for (const auto& kernel : kernels_) {
            total += kernel->tradeOutputs.size();
        }
        return total;
    }

private:
    //! Stored kernels
    std::vector<std::shared_ptr<AADCKernel>> kernels_;

    //! Mapping from kernel input index to consolidated input index
    //! kernelInputToConsolidated_[kernelIndex][kernelInputIndex] = consolidatedIndex
    std::vector<std::vector<size_t>> kernelInputToConsolidated_;
};

} // namespace aadc_liverisk
