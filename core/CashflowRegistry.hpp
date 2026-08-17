/*
 * AADC Live Risk Cashflow Registry
 *
 * Registry of cashflow rows harvested from recorded kernels.
 *
 * Flow -> trade is many-to-one and frozen at registration time, exactly as
 * trade -> scope is frozen in TradeRegistry.
 *
 * Independent of AADC and ORE - pure C++ standard library. Kernels are
 * consumed duck-typed (they only need `cashflow_meta`), the same way
 * AADCPricingWorkerT consumes KernelT.
 */

#pragma once
#ifndef AADC_LIVERISK_CASHFLOW_REGISTRY_HPP
#define AADC_LIVERISK_CASHFLOW_REGISTRY_HPP

#include "CommonTypes.hpp"

#include <algorithm>
#include <functional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

class CashflowRegistry {
public:
    //! Register one flow row; allocates a FlowId. Interns the string keys.
    FlowId registerFlow(TradeId tradeId,
                        FlowMeta meta,
                        const std::string& flowType,
                        const std::string& currency,
                        const std::string& tradeType) {
        FlowId flowId(static_cast<int64_t>(flows_.size()));
        meta.flowId       = flowId;
        meta.tradeId      = tradeId;
        meta.flowTypeIdx  = intern(flowTypes_,  flowTypeIdx_,  flowType);
        meta.currencyIdx  = intern(currencies_, currencyIdx_,  currency);
        meta.tradeTypeIdx = intern(tradeTypes_, tradeTypeIdx_, tradeType);
        flows_.push_back(std::move(meta));
        byTrade_[tradeId].push_back(flowId);
        return flowId;
    }

    //! Bulk-register every cashflow row a kernel captured.
    /*! \param kernel     recorded kernel exposing cashflow_meta (duck-typed)
     *  \param kernelIndex index of the kernel in the worker's kernels_ vector
     *  \param tradeIdOf  resolves a kernel-side string trade id to a TradeId;
     *                    return TradeId() for a trade that is not registered
     *                    (its flows are then skipped). */
    template <typename KernelPtrT>
    std::vector<FlowId> registerFlowsFromKernel(
        const KernelPtrT& kernel,
        size_t kernelIndex,
        const std::function<TradeId(const std::string&)>& tradeIdOf) {

        std::vector<FlowId> result;
        result.reserve(kernel->cashflow_meta.size());

        for (const auto& rc : kernel->cashflow_meta) {
            TradeId tradeId = tradeIdOf(rc.tradeId);
            if (tradeId == TradeId()) {
                continue;  // trade not registered (e.g. failed to price) - skip its flows
            }

            FlowMeta m;
            m.legOrdinal         = rc.legOrdinal;
            m.legLabelIdx        = internLegLabel(rc.legLabel);
            m.sequenceNo         = rc.sequenceNo;
            m.present            = rc.present;
            m.payDateSerial      = rc.payDateSerial;
            m.accrualStartSerial = rc.accrualStartSerial;
            m.accrualEndSerial   = rc.accrualEndSerial;
            m.fixingDateSerial   = rc.fixingDateSerial;
            m.recordingDiscountFactor  = rc.recordingDiscountFactor;
            m.recordingFxRateLocalBase = rc.recordingFxRateLocalBase;
            m.recordingNotional        = rc.recordingNotional;
            m.recordingCoupon          = rc.recordingCoupon;
            m.recordingAccrual         = rc.recordingAccrual;
            for (const auto& kv : rc.extras) {
                m.extraKeyIdx.push_back(internExtraKey(kv.first));
                m.extraValueIdx.push_back(internExtraValue(kv.second));
            }
            m.kernelIndex    = kernelIndex;
            m.rowInKernel    = static_cast<size_t>(&rc - kernel->cashflow_meta.data());
            m.outputIndex    = rc.outputIndex;
            m.recordingValue = rc.recordingValue;

            result.push_back(
                registerFlow(tradeId, std::move(m), rc.flowType, rc.currency, rc.tradeType));
        }
        return result;
    }

    size_t flowCount() const { return flows_.size(); }

    bool hasFlow(FlowId id) const {
        return id.value >= 0 && static_cast<size_t>(id.value) < flows_.size();
    }

    const FlowMeta& getFlowMeta(FlowId id) const {
        if (!hasFlow(id)) {
            throw std::runtime_error("CashflowRegistry::getFlowMeta: unknown FlowId " +
                                     std::to_string(id.value));
        }
        return flows_[static_cast<size_t>(id.value)];
    }

    std::vector<FlowId> getAllFlowIds() const {
        std::vector<FlowId> ids;
        ids.reserve(flows_.size());
        for (size_t i = 0; i < flows_.size(); ++i) ids.push_back(FlowId(static_cast<int64_t>(i)));
        return ids;
    }

    //! Flows of one trade, in the GUARANTEED drill-down order:
    //! (legOrdinal, payDate, sequenceNo) ascending, stable across calls.
    //! Without this a drill-down reorders between ticks and looks broken.
    std::vector<FlowId> getFlowsForTrade(TradeId tradeId) const {
        auto it = byTrade_.find(tradeId);
        if (it == byTrade_.end()) return {};
        std::vector<FlowId> ids = it->second;
        std::sort(ids.begin(), ids.end(), [this](FlowId a, FlowId b) {
            const FlowMeta& x = flows_[static_cast<size_t>(a.value)];
            const FlowMeta& y = flows_[static_cast<size_t>(b.value)];
            if (x.legOrdinal    != y.legOrdinal)    return x.legOrdinal    < y.legOrdinal;
            if (x.payDateSerial != y.payDateSerial) return x.payDateSerial < y.payDateSerial;
            return x.sequenceNo < y.sequenceNo;
        });
        return ids;
    }

    void forEachFlow(const std::function<void(FlowId, const FlowMeta&)>& fn) const {
        for (size_t i = 0; i < flows_.size(); ++i) fn(FlowId(static_cast<int64_t>(i)), flows_[i]);
    }

    //! Interned key tables. FlowMeta::flowTypeIdx / ::currencyIdx index these.
    const std::vector<std::string>& flowTypes()  const { return flowTypes_; }
    const std::vector<std::string>& currencies() const { return currencies_; }
    const std::vector<std::string>& tradeTypes() const { return tradeTypes_; }
    const std::vector<std::string>& legLabels()  const { return legLabels_; }
    const std::vector<std::string>& extraKeys()  const { return extraKeys_; }
    const std::vector<std::string>& extraValues()const { return extraValues_; }
    //! Intern a backend-specific extra key/value. Returns the index.
    int32_t internExtraKey(const std::string& s)   { return intern(extraKeys_,   extraKeyIdx_,   s); }
    int32_t internExtraValue(const std::string& s) { return intern(extraValues_, extraValueIdx_, s); }
    int32_t internLegLabel(const std::string& s)   { return intern(legLabels_,   legLabelIdx_,   s); }

    const std::string& flowTypeName(int32_t idx) const { return nameAt(flowTypes_, idx); }
    const std::string& currencyName(int32_t idx) const { return nameAt(currencies_, idx); }
    const std::string& tradeTypeName(int32_t idx) const { return nameAt(tradeTypes_, idx); }
    const std::string& legLabelName(int32_t idx)  const { return nameAt(legLabels_, idx); }
    const std::string& extraKeyName(int32_t idx)  const { return nameAt(extraKeys_, idx); }
    const std::string& extraValueName(int32_t idx)const { return nameAt(extraValues_, idx); }

    void clear() {
        flows_.clear();
        byTrade_.clear();
        flowTypes_.clear();  flowTypeIdx_.clear();
        currencies_.clear(); currencyIdx_.clear();
        tradeTypes_.clear(); tradeTypeIdx_.clear();
        legLabels_.clear();  legLabelIdx_.clear();
        extraKeys_.clear();  extraKeyIdx_.clear();
        extraValues_.clear(); extraValueIdx_.clear();
    }

private:
    static int32_t intern(std::vector<std::string>& table,
                          std::unordered_map<std::string, int32_t>& index,
                          const std::string& s) {
        auto it = index.find(s);
        if (it != index.end()) return it->second;
        int32_t idx = static_cast<int32_t>(table.size());
        table.push_back(s);
        index.emplace(s, idx);
        return idx;
    }

    const std::string& nameAt(const std::vector<std::string>& table, int32_t idx) const {
        static const std::string kEmpty;
        if (idx < 0 || static_cast<size_t>(idx) >= table.size()) return kEmpty;
        return table[static_cast<size_t>(idx)];
    }

    std::vector<FlowMeta> flows_;                                   // FlowId.value == index
    std::unordered_map<TradeId, std::vector<FlowId>> byTrade_;
    std::vector<std::string> flowTypes_, currencies_, tradeTypes_, legLabels_, extraKeys_, extraValues_;
    std::unordered_map<std::string, int32_t> flowTypeIdx_, currencyIdx_, tradeTypeIdx_,
                                             legLabelIdx_, extraKeyIdx_, extraValueIdx_;
};

} // namespace aadc_liverisk

#endif // AADC_LIVERISK_CASHFLOW_REGISTRY_HPP
