/*
 * AADC Live Risk Trade Registry
 *
 * Generic trade management for AADC-based live risk computation.
 * Independent of ORE - can be used with any pricing library.
 */

#pragma once

#include "CommonTypes.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

//! Registry for managing trades in the live risk system
/*!
 * TradeRegistry maintains the mapping between trade IDs (numeric and string),
 * trade metadata (kernel index, output index, weight), and scope assignments.
 *
 * Trades can be registered with auto-allocated or user-provided IDs.
 * Scope assignments are frozen at registration time.
 */
class TradeRegistry {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    TradeRegistry() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Trade Registration
    // ═══════════════════════════════════════════════════════════════════

    //! Register a trade with auto-allocated ID
    /*!
     * \param stringId String identifier for the trade
     * \param kernelIndex Index of kernel containing this trade
     * \param outputIndex Index within kernel's trade outputs
     * \param scopeIds Scope IDs this trade belongs to (frozen at registration)
     * \return Auto-allocated numeric trade ID
     * \throws std::runtime_error if stringId is already registered
     */
    TradeId registerTrade(const std::string& stringId,
                          size_t kernelIndex,
                          size_t outputIndex,
                          const std::vector<ScopeId>& scopeIds) {
        if (stringToId_.count(stringId)) {
            throw std::runtime_error("TradeRegistry: trade '" + stringId + "' already registered");
        }

        TradeId tradeId(nextId_++);
        registerTradeImpl(tradeId, stringId, kernelIndex, outputIndex, scopeIds);
        return tradeId;
    }

    //! Register a trade with user-provided ID
    /*!
     * \param tradeId User-provided numeric ID
     * \param stringId String identifier for the trade
     * \param kernelIndex Index of kernel containing this trade
     * \param outputIndex Index within kernel's trade outputs
     * \param scopeIds Scope IDs this trade belongs to (frozen at registration)
     * \throws std::runtime_error if tradeId or stringId is already registered
     */
    void registerTradeWithId(TradeId tradeId,
                             const std::string& stringId,
                             size_t kernelIndex,
                             size_t outputIndex,
                             const std::vector<ScopeId>& scopeIds) {
        if (trades_.count(tradeId)) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " already registered");
        }
        if (stringToId_.count(stringId)) {
            throw std::runtime_error("TradeRegistry: trade '" + stringId + "' already registered");
        }

        registerTradeImpl(tradeId, stringId, kernelIndex, outputIndex, scopeIds);

        // Update nextId_ to avoid collision with user-provided IDs
        if (tradeId.value >= nextId_) {
            nextId_ = tradeId.value + 1;
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade Lifecycle
    // ═══════════════════════════════════════════════════════════════════

    //! Cancel trades (set weight to 0)
    void cancelTrades(const std::vector<TradeId>& tradeIds) {
        for (TradeId tradeId : tradeIds) {
            auto it = trades_.find(tradeId);
            if (it != trades_.end()) {
                it->second.weight = 0.0;
                it->second.cancelled = true;
            }
        }
    }

    //! Restore cancelled trades (set weight back to 1)
    void restoreTrades(const std::vector<TradeId>& tradeIds) {
        for (TradeId tradeId : tradeIds) {
            auto it = trades_.find(tradeId);
            if (it != trades_.end()) {
                it->second.weight = 1.0;
                it->second.cancelled = false;
            }
        }
    }

    //! Set trade weight
    void setTradeWeight(TradeId tradeId, double weight) {
        auto it = trades_.find(tradeId);
        if (it == trades_.end()) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " not found");
        }
        it->second.weight = weight;
        it->second.cancelled = (weight == 0.0);
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade Queries
    // ═══════════════════════════════════════════════════════════════════

    //! Get all active (non-cancelled) trade IDs
    std::vector<TradeId> getActiveTradeIds() const {
        std::vector<TradeId> result;
        result.reserve(trades_.size());
        for (const auto& [id, info] : trades_) {
            if (!info.cancelled) {
                result.push_back(id);
            }
        }
        return result;
    }

    //! Get all trade IDs (including cancelled)
    std::vector<TradeId> getAllTradeIds() const {
        std::vector<TradeId> result;
        result.reserve(trades_.size());
        for (const auto& [id, info] : trades_) {
            result.push_back(id);
        }
        return result;
    }

    //! Get trade string ID by numeric ID
    const std::string& getTradeStringId(TradeId tradeId) const {
        auto it = trades_.find(tradeId);
        if (it == trades_.end()) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " not found");
        }
        return it->second.stringId;
    }

    //! Get trade ID by string ID
    /*!
     * \return Numeric trade ID, or default TradeId() if not found
     */
    TradeId getTradeId(const std::string& stringId) const {
        auto it = stringToId_.find(stringId);
        return (it != stringToId_.end()) ? it->second : TradeId();
    }

    //! Get trade info
    const TradeInfo& getTradeInfo(TradeId tradeId) const {
        auto it = trades_.find(tradeId);
        if (it == trades_.end()) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " not found");
        }
        return it->second;
    }

    //! Get mutable trade info (for internal use)
    TradeInfo& getTradeInfoMutable(TradeId tradeId) {
        auto it = trades_.find(tradeId);
        if (it == trades_.end()) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " not found");
        }
        return it->second;
    }

    //! Check if trade is cancelled
    bool isTradeCancelled(TradeId tradeId) const {
        auto it = trades_.find(tradeId);
        if (it == trades_.end()) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " not found");
        }
        return it->second.cancelled;
    }

    //! Check if trade exists
    bool hasTrade(TradeId tradeId) const {
        return trades_.count(tradeId) > 0;
    }

    //! Check if trade exists by string ID
    bool hasTrade(const std::string& stringId) const {
        return stringToId_.count(stringId) > 0;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Scope Queries (read-only, scope membership is frozen at registration)
    // ═══════════════════════════════════════════════════════════════════

    //! Get scopes containing a trade
    std::vector<ScopeId> getScopesForTrade(TradeId tradeId) const {
        auto it = trades_.find(tradeId);
        if (it == trades_.end()) {
            throw std::runtime_error("TradeRegistry: trade ID " + std::to_string(tradeId.value) + " not found");
        }
        return it->second.scopeIds;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════

    //! Get total number of trades (including cancelled)
    size_t totalCount() const { return trades_.size(); }

    //! Get number of active (non-cancelled) trades
    size_t activeCount() const {
        size_t count = 0;
        for (const auto& [id, info] : trades_) {
            if (!info.cancelled) {
                ++count;
            }
        }
        return count;
    }

    //! Check if registry is empty
    bool empty() const { return trades_.empty(); }

    // ═══════════════════════════════════════════════════════════════════
    // Iteration (for advanced use)
    // ═══════════════════════════════════════════════════════════════════

    //! Iterate over all trades
    template<typename Func>
    void forEachTrade(Func&& func) const {
        for (const auto& [id, info] : trades_) {
            func(id, info);
        }
    }

    //! Iterate over active trades only
    template<typename Func>
    void forEachActiveTrade(Func&& func) const {
        for (const auto& [id, info] : trades_) {
            if (!info.cancelled) {
                func(id, info);
            }
        }
    }

private:
    //! Internal implementation of trade registration
    void registerTradeImpl(TradeId tradeId,
                           const std::string& stringId,
                           size_t kernelIndex,
                           size_t outputIndex,
                           const std::vector<ScopeId>& scopeIds) {
        TradeInfo info;
        info.tradeId = tradeId;
        info.stringId = stringId;
        info.kernelIndex = kernelIndex;
        info.outputIndex = outputIndex;
        info.weight = 1.0;
        info.cancelled = false;
        info.scopeIds = scopeIds;
        // Registration order == dense slot. trades_ never shrinks, so this is
        // stable and contiguous over [0, totalCount).
        info.denseSlot = trades_.size();

        trades_[tradeId] = std::move(info);
        stringToId_[stringId] = tradeId;
    }

    std::unordered_map<TradeId, TradeInfo> trades_;
    std::unordered_map<std::string, TradeId> stringToId_;
    int64_t nextId_ = 1;
};

} // namespace aadc_liverisk
