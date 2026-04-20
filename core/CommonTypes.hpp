/*
 * AADC Live Risk Common Types
 *
 * Shared data structures used across the live risk system.
 * This header is independent of AADC and ORE - pure C++ standard library.
 */

#pragma once
#ifndef AADC_LIVERISK_COMMON_TYPES_HPP
#define AADC_LIVERISK_COMMON_TYPES_HPP

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Strong ID Types
// ═══════════════════════════════════════════════════════════════════════════

struct TradeId {
    int64_t value = -1;
    explicit TradeId(int64_t v) : value(v) {}
    TradeId() = default;
    bool operator==(const TradeId& o) const { return value == o.value; }
    bool operator!=(const TradeId& o) const { return value != o.value; }
    bool operator<(const TradeId& o) const { return value < o.value; }
};

struct ScopeId {
    int64_t value = -1;
    explicit ScopeId(int64_t v) : value(v) {}
    ScopeId() = default;
    bool operator==(const ScopeId& o) const { return value == o.value; }
    bool operator!=(const ScopeId& o) const { return value != o.value; }
    bool operator<(const ScopeId& o) const { return value < o.value; }
};

struct MarketInputId {
    int64_t value = -1;
    explicit MarketInputId(int64_t v) : value(v) {}
    MarketInputId() = default;
    bool operator==(const MarketInputId& o) const { return value == o.value; }
    bool operator!=(const MarketInputId& o) const { return value != o.value; }
    bool operator<(const MarketInputId& o) const { return value < o.value; }
};

struct SensitivityId {
    int64_t value = -1;
    explicit SensitivityId(int64_t v) : value(v) {}
    SensitivityId() = default;
    bool operator==(const SensitivityId& o) const { return value == o.value; }
    bool operator!=(const SensitivityId& o) const { return value != o.value; }
    bool operator<(const SensitivityId& o) const { return value < o.value; }
};

struct BucketId {
    int64_t value = -1;
    explicit BucketId(int64_t v) : value(v) {}
    BucketId() = default;
    bool operator==(const BucketId& o) const { return value == o.value; }
    bool operator!=(const BucketId& o) const { return value != o.value; }
    bool operator<(const BucketId& o) const { return value < o.value; }
};

} // namespace aadc_liverisk

// Hash specializations (must be in namespace std)
namespace std {

template<> struct hash<aadc_liverisk::TradeId> {
    size_t operator()(const aadc_liverisk::TradeId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::ScopeId> {
    size_t operator()(const aadc_liverisk::ScopeId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::MarketInputId> {
    size_t operator()(const aadc_liverisk::MarketInputId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::SensitivityId> {
    size_t operator()(const aadc_liverisk::SensitivityId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::BucketId> {
    size_t operator()(const aadc_liverisk::BucketId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

} // namespace std

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Market Input Types
// ═══════════════════════════════════════════════════════════════════════════

//! Type of market input for type-aware handling during calculation
enum class MarketInputType {
    DiscountFactor = 0,  //!< DF - accepts zero rate, converts with exp(-r*t)
    Quote = 1,           //!< FX, vol, etc. - accepts raw value
    Fixing = 2           //!< Index fixing - accepts raw value
};

//! Helper to check if a market input is a discount factor
inline bool isDiscountFactorType(MarketInputType type) {
    return type == MarketInputType::DiscountFactor;
}

// ═══════════════════════════════════════════════════════════════════════════
// Trade Information
// ═══════════════════════════════════════════════════════════════════════════

//! Trade information for the consolidated registry
struct TradeInfo {
    TradeId tradeId;                    //!< Numeric trade ID
    std::string stringId;               //!< String trade ID (for external interface)
    size_t kernelIndex;                 //!< Index of kernel containing this trade
    size_t outputIndex;                 //!< Index within kernel's trade outputs
    double weight = 1.0;               //!< Weight for portfolio aggregation
    bool cancelled = false;            //!< Whether trade is cancelled
    std::vector<ScopeId> scopeIds;     //!< Scopes this trade belongs to (frozen at add time)
};

// ═══════════════════════════════════════════════════════════════════════════
// Scope Information
// ═══════════════════════════════════════════════════════════════════════════

//! Scope information for aggregation
struct ScopeInfo {
    ScopeId scopeId;                    //!< Numeric scope ID
    std::string stringId;               //!< String scope ID (for external interface)
    std::vector<TradeId> tradeIds;      //!< Trades in this scope
};

// ═══════════════════════════════════════════════════════════════════════════
// Consolidated Market Input
// ═══════════════════════════════════════════════════════════════════════════

//! Consolidated market input with metadata for external interface
struct ConsolidatedMarketInput {
    std::string name;                   //!< e.g., "EUR-ESTR/43567" (for external interface)
    MarketInputId inputId;              //!< Numeric ID (used in kernels)
    double recordingValue;              //!< Value used during kernel recording
    double timeToMaturity;              //!< For DF conversion: time in years
    MarketInputType type;               //!< Input type (DF, Quote, Fixing)
};

// ═══════════════════════════════════════════════════════════════════════════
// Sensitivity Information
// ═══════════════════════════════════════════════════════════════════════════

//! Fine-grained sensitivity information
struct SensitivityInfo {
    SensitivityId sensiId;              //!< Numeric sensitivity ID
    std::string name;                   //!< String name (e.g., "USD-SOFR/45671")
    MarketInputId marketInputId;        //!< Linked market input ID (default if none)
    std::vector<BucketId> bucketIds;    //!< Linked bucket IDs (many-to-many)
};

//! Bucket information for aggregated sensitivities
struct BucketInfo {
    BucketId bucketId;                  //!< Numeric bucket ID
    std::string name;                   //!< String name (e.g., "DiscountCurve/USD/1Y")
    std::vector<SensitivityId> sensiIds; //!< Fine-grained sensitivities mapped to this bucket
};

// ═══════════════════════════════════════════════════════════════════════════
// Calculate Options
// ═══════════════════════════════════════════════════════════════════════════

//! Options for calculate() controlling pricing vs risk, scope filtering, and trade-level caching
struct CalculateOptions {
    bool computeRisk = false;              //!< Run reverse pass for scope-level sensitivities
    bool tradeLevelRisk = false;           //!< Run reverse pass for per-trade sensitivities
    bool tradeLevel = true;                //!< Cache per-trade results
    bool storeSensitivities = false;       //!< Store per-input sensitivities to ResultStorage (not just bucketed)
    int64_t calculationId = 0;             //!< User-provided calculation update ID, passed to ResultStorage
    std::vector<ScopeId> scopeIds;         //!< Empty = all scopes
};

} // namespace aadc_liverisk

#endif // AADC_LIVERISK_COMMON_TYPES_HPP
