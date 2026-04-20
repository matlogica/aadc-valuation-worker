/*
 * AADC Live Risk Scope Registry
 *
 * Generic scope (aggregation group) management for AADC-based live risk computation.
 * Independent of ORE - can be used with any pricing library.
 */

#pragma once

#include "CommonTypes.hpp"

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

//! Registry for managing aggregation scopes in the live risk system
/*!
 * ScopeRegistry maintains the mapping between scope IDs (numeric and string)
 * and the trades belonging to each scope. A DEFAULT scope is automatically
 * created and can be used when no specific scope is needed.
 *
 * Trades are added to scopes at registration time (frozen assignment).
 */
class ScopeRegistry {
public:
    //! Default scope ID (always available, auto-created in constructor)
    static inline const ScopeId DEFAULT_SCOPE_ID = ScopeId(0);

    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    //! Constructor - creates DEFAULT scope automatically
    ScopeRegistry() {
        // Register the DEFAULT scope with ID 0
        ScopeInfo defaultScope;
        defaultScope.scopeId = DEFAULT_SCOPE_ID;
        defaultScope.stringId = "DEFAULT";
        scopes_[DEFAULT_SCOPE_ID] = defaultScope;
        stringToId_["DEFAULT"] = DEFAULT_SCOPE_ID;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Scope Registration
    // ═══════════════════════════════════════════════════════════════════

    //! Register a scope with auto-allocated ID
    /*!
     * \param stringId String identifier for the scope
     * \return Auto-allocated numeric scope ID
     * \note If scope already exists, returns existing ID (idempotent)
     */
    ScopeId registerScope(const std::string& stringId) {
        auto it = stringToId_.find(stringId);
        if (it != stringToId_.end()) {
            return it->second;  // Already registered
        }

        ScopeId scopeId(nextId_++);
        registerScopeImpl(scopeId, stringId);
        return scopeId;
    }

    //! Register a scope with user-provided ID
    /*!
     * \param scopeId User-provided numeric ID
     * \param stringId String identifier for the scope
     * \throws std::runtime_error if scopeId or stringId is already in use
     */
    void registerScopeWithId(ScopeId scopeId, const std::string& stringId) {
        if (scopes_.count(scopeId)) {
            throw std::runtime_error("ScopeRegistry: scope ID " + std::to_string(scopeId.value) + " already registered");
        }
        if (stringToId_.count(stringId)) {
            throw std::runtime_error("ScopeRegistry: scope '" + stringId + "' already registered");
        }

        registerScopeImpl(scopeId, stringId);

        // Update nextId_ to avoid collision with user-provided IDs
        if (scopeId.value >= nextId_) {
            nextId_ = scopeId.value + 1;
        }
    }

    //! Bulk register scopes with auto-allocated IDs
    /*!
     * \param stringIds Vector of string identifiers
     * \return Vector of numeric scope IDs (same order as stringIds)
     */
    std::vector<ScopeId> registerScopes(const std::vector<std::string>& stringIds) {
        std::vector<ScopeId> result;
        result.reserve(stringIds.size());
        for (const auto& stringId : stringIds) {
            result.push_back(registerScope(stringId));
        }
        return result;
    }

    //! Bulk register scopes with user-provided IDs
    /*!
     * \param scopeIds Map of string ID to numeric ID
     * \throws std::runtime_error if any ID is already in use
     */
    void registerScopesWithIds(const std::map<std::string, ScopeId>& scopeIds) {
        // Validate all first
        for (const auto& [stringId, scopeId] : scopeIds) {
            if (scopes_.count(scopeId)) {
                throw std::runtime_error("ScopeRegistry: scope ID " + std::to_string(scopeId.value) + " already registered");
            }
            if (stringToId_.count(stringId)) {
                throw std::runtime_error("ScopeRegistry: scope '" + stringId + "' already registered");
            }
        }

        // Register all
        for (const auto& [stringId, scopeId] : scopeIds) {
            registerScopeWithId(scopeId, stringId);
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Scope Queries
    // ═══════════════════════════════════════════════════════════════════

    //! Get scope ID by string ID
    /*!
     * \return Numeric scope ID, or default ScopeId() if not found
     */
    ScopeId getScopeId(const std::string& stringId) const {
        auto it = stringToId_.find(stringId);
        return (it != stringToId_.end()) ? it->second : ScopeId();
    }

    //! Get scope string ID by numeric ID
    const std::string& getScopeStringId(ScopeId scopeId) const {
        auto it = scopes_.find(scopeId);
        if (it == scopes_.end()) {
            throw std::runtime_error("ScopeRegistry: unknown scope ID " + std::to_string(scopeId.value));
        }
        return it->second.stringId;
    }

    //! Get all registered scope IDs
    std::vector<ScopeId> getAllScopeIds() const {
        std::vector<ScopeId> result;
        result.reserve(scopes_.size());
        for (const auto& [id, info] : scopes_) {
            result.push_back(id);
        }
        return result;
    }

    //! Check if scope exists
    bool hasScope(ScopeId scopeId) const {
        return scopes_.count(scopeId) > 0;
    }

    //! Check if scope exists by string ID
    bool hasScope(const std::string& stringId) const {
        return stringToId_.count(stringId) > 0;
    }

    //! Get scope info
    const ScopeInfo& getScopeInfo(ScopeId scopeId) const {
        auto it = scopes_.find(scopeId);
        if (it == scopes_.end()) {
            throw std::runtime_error("ScopeRegistry: unknown scope ID " + std::to_string(scopeId.value));
        }
        return it->second;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade-Scope Association
    // ═══════════════════════════════════════════════════════════════════

    //! Add a trade to a scope
    /*!
     * Called when registering trades to associate them with scopes.
     * \param scopeId Scope ID
     * \param tradeId Trade ID to add
     * \throws std::runtime_error if scope doesn't exist
     */
    void addTradeToScope(ScopeId scopeId, TradeId tradeId) {
        auto it = scopes_.find(scopeId);
        if (it == scopes_.end()) {
            throw std::runtime_error("ScopeRegistry: unknown scope ID " + std::to_string(scopeId.value));
        }
        it->second.tradeIds.push_back(tradeId);
    }

    //! Add a trade to multiple scopes
    void addTradeToScopes(const std::vector<ScopeId>& scopeIds, TradeId tradeId) {
        for (ScopeId scopeId : scopeIds) {
            addTradeToScope(scopeId, tradeId);
        }
    }

    //! Get trades in a scope
    std::vector<TradeId> getTradesInScope(ScopeId scopeId) const {
        auto it = scopes_.find(scopeId);
        if (it == scopes_.end()) {
            throw std::runtime_error("ScopeRegistry: unknown scope ID " + std::to_string(scopeId.value));
        }
        return it->second.tradeIds;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════

    //! Get total number of scopes (including DEFAULT)
    size_t totalCount() const { return scopes_.size(); }

    //! Get the default scope ID (convenience method)
    static ScopeId getDefaultScopeId() { return DEFAULT_SCOPE_ID; }

    // ═══════════════════════════════════════════════════════════════════
    // Iteration (for advanced use)
    // ═══════════════════════════════════════════════════════════════════

    //! Iterate over all scopes
    template<typename Func>
    void forEachScope(Func&& func) const {
        for (const auto& [id, info] : scopes_) {
            func(id, info);
        }
    }

private:
    //! Internal implementation of scope registration
    void registerScopeImpl(ScopeId scopeId, const std::string& stringId) {
        ScopeInfo info;
        info.scopeId = scopeId;
        info.stringId = stringId;
        // tradeIds starts empty

        scopes_[scopeId] = std::move(info);
        stringToId_[stringId] = scopeId;
    }

    std::unordered_map<ScopeId, ScopeInfo> scopes_;
    std::unordered_map<std::string, ScopeId> stringToId_;
    int64_t nextId_ = 1;  // Start at 1 since DEFAULT uses 0
};

} // namespace aadc_liverisk
