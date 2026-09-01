/*
 * AADC Live Risk Sensitivity Registry
 *
 * Manages sensitivity IDs for risk reporting. Supports two levels:
 * - Fine-grained: 1:1 with market inputs (daily DFs, FX quotes)
 * - Bucketed: aggregated risk factors (e.g., "DiscountCurve/USD/1Y")
 *
 * Independent of ORE - can be used with any pricing library.
 */

#pragma once

#include "CommonTypes.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

//! Registry for managing sensitivity IDs in the live risk system
/*!
 * SensitivityRegistry manages:
 * - Fine-grained sensitivities: auto-created from market inputs during kernel
 *   consolidation, or pre-registered by user with custom IDs
 * - Bucketed sensitivities: user-registered aggregated risk factors with
 *   mapping from fine-grained sensitivities
 *
 * Fine-grained sensitivities are linked to market inputs via marketInputId.
 * Bucketed sensitivities aggregate multiple fine-grained sensitivities.
 */
class SensitivityRegistry {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    SensitivityRegistry() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Fine-Grained Sensitivity Registration
    // ═══════════════════════════════════════════════════════════════════

    //! Register a sensitivity with auto-allocated ID
    /*!
     * \param name String identifier (e.g., "USD-SOFR/45671")
     * \return Auto-allocated numeric ID, or existing ID if already registered
     */
    SensitivityId registerSensitivity(const std::string& name) {
        auto it = sensiNameToId_.find(name);
        if (it != sensiNameToId_.end()) {
            return it->second;  // Already registered
        }

        SensitivityId sensiId(nextSensiId_++);
        registerSensitivityImpl(sensiId, name);
        return sensiId;
    }

    //! Register a sensitivity with user-provided ID
    /*!
     * \param name String identifier
     * \param sensiId User-provided numeric ID
     * \throws std::runtime_error if name or sensiId is already in use
     */
    void registerSensitivityWithId(const std::string& name, SensitivityId sensiId) {
        if (sensiNameToId_.count(name)) {
            throw std::runtime_error("SensitivityRegistry: name '" + name + "' already registered");
        }
        if (sensitivities_.count(sensiId)) {
            throw std::runtime_error("SensitivityRegistry: ID " + std::to_string(sensiId.value) + " already in use");
        }

        registerSensitivityImpl(sensiId, name);

        // Update nextSensiId_ to avoid collision
        if (sensiId.value >= nextSensiId_) {
            nextSensiId_ = sensiId.value + 1;
        }

        // User is explicitly registering - enable strict mode
        allowUnregistered_ = false;
    }

    //! Bulk register sensitivities with auto-allocated IDs
    std::vector<SensitivityId> registerSensitivities(const std::vector<std::string>& names) {
        std::vector<SensitivityId> result;
        result.reserve(names.size());
        for (const auto& name : names) {
            result.push_back(registerSensitivity(name));
        }
        return result;
    }

    //! Bulk register sensitivities with user-provided IDs
    void registerSensitivitiesWithIds(const std::vector<std::string>& names,
                                       const std::vector<SensitivityId>& sensiIds) {
        if (names.size() != sensiIds.size()) {
            throw std::runtime_error("SensitivityRegistry: names size (" + std::to_string(names.size()) +
                                     ") != sensiIds size (" + std::to_string(sensiIds.size()) + ")");
        }

        for (size_t i = 0; i < names.size(); ++i) {
            registerSensitivityWithId(names[i], sensiIds[i]);
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Consolidation from Market Inputs
    // ═══════════════════════════════════════════════════════════════════

    //! Consolidate a sensitivity from a market input
    /*!
     * Called during kernel consolidation. Creates a fine-grained sensitivity
     * entry for each market input (idempotent by name). Links the sensitivity
     * to the market input ID.
     *
     * \param marketInputName Market input name (e.g., "USD-SOFR/45671")
     * \param marketInputId Numeric market input ID from MarketInputRegistry
     * \return Sensitivity ID for this input
     * \throws std::runtime_error if strict mode and input not pre-registered
     */
    //! Would consolidateFromMarketInput(name, ...) succeed? Decidable without mutating.
    /*! Mirrors MarketInputRegistry::canConsolidate, and exists for the same
        reason: registration must be able to reject a kernel BEFORE it starts
        mutating registries. This registry has its OWN strict-mode gate,
        independent of the market-input one, and a pre-check that consulted
        only the latter left this throw live after the point of no return. */
    bool canConsolidate(const std::string& marketInputName) const {
        return allowUnregistered_ || sensiNameToId_.find(marketInputName) != sensiNameToId_.end();
    }

    SensitivityId consolidateFromMarketInput(const std::string& marketInputName, MarketInputId marketInputId) {
        auto it = sensiNameToId_.find(marketInputName);
        if (it != sensiNameToId_.end()) {
            // Already registered - update market input link
            sensitivities_[it->second].marketInputId = marketInputId;
            return it->second;
        }

        // New sensitivity - check strict mode
        if (!allowUnregistered_) {
            throw std::runtime_error("SensitivityRegistry: unregistered sensitivity '" + marketInputName + "'. "
                                     "Either register it before addTrades(), or call "
                                     "setAllowUnregistered(true) to auto-allocate.");
        }

        // Auto-allocate new sensitivity
        SensitivityId sensiId(nextSensiId_++);
        registerSensitivityImpl(sensiId, marketInputName);
        sensitivities_[sensiId].marketInputId = marketInputId;
        return sensiId;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Bucketed Sensitivity Registration
    // ═══════════════════════════════════════════════════════════════════

    //! Register a bucket with auto-allocated ID
    /*!
     * \param name String identifier (e.g., "DiscountCurve/USD/1Y")
     * \return Auto-allocated numeric ID, or existing ID if already registered
     */
    BucketId registerBucket(const std::string& name) {
        auto it = bucketNameToId_.find(name);
        if (it != bucketNameToId_.end()) {
            return it->second;  // Already registered
        }

        BucketId bucketId(nextBucketId_++);
        registerBucketImpl(bucketId, name);
        return bucketId;
    }

    //! Register a bucket with user-provided ID
    /*!
     * \param name String identifier
     * \param bucketId User-provided numeric ID
     * \throws std::runtime_error if name or bucketId is already in use
     */
    void registerBucketWithId(const std::string& name, BucketId bucketId) {
        if (bucketNameToId_.count(name)) {
            throw std::runtime_error("SensitivityRegistry: bucket name '" + name + "' already registered");
        }
        if (buckets_.count(bucketId)) {
            throw std::runtime_error("SensitivityRegistry: bucket ID " + std::to_string(bucketId.value) + " already in use");
        }

        registerBucketImpl(bucketId, name);

        // Update nextBucketId_ to avoid collision
        if (bucketId.value >= nextBucketId_) {
            nextBucketId_ = bucketId.value + 1;
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    // Mapping: Fine-Grained → Bucket
    // ═══════════════════════════════════════════════════════════════════

    //! Map a fine-grained sensitivity to a bucket by IDs (many-to-many)
    void mapSensitivityToBucket(SensitivityId sensiId, BucketId bucketId) {
        auto sensiIt = sensitivities_.find(sensiId);
        if (sensiIt == sensitivities_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown sensitivity ID " + std::to_string(sensiId.value));
        }
        auto bucketIt = buckets_.find(bucketId);
        if (bucketIt == buckets_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown bucket ID " + std::to_string(bucketId.value));
        }

        sensiIt->second.bucketIds.push_back(bucketId);
        bucketIt->second.sensiIds.push_back(sensiId);
    }

    //! Map a fine-grained sensitivity to a bucket by names
    void mapSensitivityToBucket(const std::string& sensiName, const std::string& bucketName) {
        SensitivityId sensiId = getSensitivityId(sensiName);
        if (sensiId == SensitivityId()) {
            throw std::runtime_error("SensitivityRegistry: unknown sensitivity '" + sensiName + "'");
        }
        BucketId bucketId = getBucketId(bucketName);
        if (bucketId == BucketId()) {
            throw std::runtime_error("SensitivityRegistry: unknown bucket '" + bucketName + "'");
        }

        mapSensitivityToBucket(sensiId, bucketId);
    }

    // ═══════════════════════════════════════════════════════════════════
    // Sensitivity Queries
    // ═══════════════════════════════════════════════════════════════════

    //! Get sensitivity ID by name
    /*! \return Numeric ID, or default SensitivityId() if not found */
    SensitivityId getSensitivityId(const std::string& name) const {
        auto it = sensiNameToId_.find(name);
        return (it != sensiNameToId_.end()) ? it->second : SensitivityId();
    }

    //! Get sensitivity name by ID
    const std::string& getSensitivityName(SensitivityId sensiId) const {
        auto it = sensitivities_.find(sensiId);
        if (it == sensitivities_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown sensitivity ID " + std::to_string(sensiId.value));
        }
        return it->second.name;
    }

    //! Check if sensitivity exists by name
    bool hasSensitivity(const std::string& name) const {
        return sensiNameToId_.count(name) > 0;
    }

    //! Check if sensitivity exists by ID
    bool hasSensitivity(SensitivityId sensiId) const {
        return sensitivities_.count(sensiId) > 0;
    }

    //! Get number of fine-grained sensitivities
    size_t sensitivityCount() const { return sensitivities_.size(); }

    //! Get all sensitivity IDs (sorted by ID for deterministic ordering)
    std::vector<SensitivityId> getAllSensitivityIds() const {
        std::vector<SensitivityId> result;
        result.reserve(sensitivities_.size());
        for (const auto& [id, info] : sensitivities_) {
            result.push_back(id);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    //! Get linked market input ID for a sensitivity
    /*! \return Market input ID, or default MarketInputId() if not linked */
    MarketInputId getMarketInputId(SensitivityId sensiId) const {
        auto it = sensitivities_.find(sensiId);
        if (it == sensitivities_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown sensitivity ID " + std::to_string(sensiId.value));
        }
        return it->second.marketInputId;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Bucket Queries
    // ═══════════════════════════════════════════════════════════════════

    //! Get bucket ID by name
    /*! \return Numeric ID, or default BucketId() if not found */
    BucketId getBucketId(const std::string& name) const {
        auto it = bucketNameToId_.find(name);
        return (it != bucketNameToId_.end()) ? it->second : BucketId();
    }

    //! Get bucket name by ID
    const std::string& getBucketName(BucketId bucketId) const {
        auto it = buckets_.find(bucketId);
        if (it == buckets_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown bucket ID " + std::to_string(bucketId.value));
        }
        return it->second.name;
    }

    //! Check if bucket exists by name
    bool hasBucket(const std::string& name) const {
        return bucketNameToId_.count(name) > 0;
    }

    //! Check if bucket exists by ID
    bool hasBucket(BucketId bucketId) const {
        return buckets_.count(bucketId) > 0;
    }

    //! Get number of buckets
    size_t bucketCount() const { return buckets_.size(); }

    //! Get all bucket IDs (sorted by ID for deterministic ordering)
    std::vector<BucketId> getAllBucketIds() const {
        std::vector<BucketId> result;
        result.reserve(buckets_.size());
        for (const auto& [id, info] : buckets_) {
            result.push_back(id);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    //! Get all bucket IDs for a fine-grained sensitivity (many-to-many)
    /*! \return Vector of bucket IDs (empty if unmapped) */
    std::vector<BucketId> getBucketsForSensitivity(SensitivityId sensiId) const {
        auto it = sensitivities_.find(sensiId);
        if (it == sensitivities_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown sensitivity ID " + std::to_string(sensiId.value));
        }
        return it->second.bucketIds;
    }

    //! Get all fine-grained sensitivities mapped to a bucket
    std::vector<SensitivityId> getSensitivitiesInBucket(BucketId bucketId) const {
        auto it = buckets_.find(bucketId);
        if (it == buckets_.end()) {
            throw std::runtime_error("SensitivityRegistry: unknown bucket ID " + std::to_string(bucketId.value));
        }
        return it->second.sensiIds;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Strict Mode
    // ═══════════════════════════════════════════════════════════════════

    //! Set whether unregistered sensitivities are allowed during consolidation
    void setAllowUnregistered(bool allow) { allowUnregistered_ = allow; }

    //! Check if unregistered sensitivities are allowed
    bool getAllowUnregistered() const { return allowUnregistered_; }

    // ═══════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════

    //! Check if registry is empty
    bool empty() const { return sensitivities_.empty() && buckets_.empty(); }

private:
    //! Internal implementation of sensitivity registration
    void registerSensitivityImpl(SensitivityId sensiId, const std::string& name) {
        SensitivityInfo info;
        info.sensiId = sensiId;
        info.name = name;
        // marketInputId defaults to MarketInputId() (value = -1)
        // bucketIds starts empty

        sensitivities_[sensiId] = std::move(info);
        sensiNameToId_[name] = sensiId;
    }

    //! Internal implementation of bucket registration
    void registerBucketImpl(BucketId bucketId, const std::string& name) {
        BucketInfo info;
        info.bucketId = bucketId;
        info.name = name;
        // sensiIds starts empty

        buckets_[bucketId] = std::move(info);
        bucketNameToId_[name] = bucketId;
    }

    // Fine-grained sensitivities
    std::unordered_map<SensitivityId, SensitivityInfo> sensitivities_;
    std::unordered_map<std::string, SensitivityId> sensiNameToId_;
    int64_t nextSensiId_ = 1;

    // Bucketed sensitivities
    std::unordered_map<BucketId, BucketInfo> buckets_;
    std::unordered_map<std::string, BucketId> bucketNameToId_;
    int64_t nextBucketId_ = 1;

    // State
    bool allowUnregistered_ = true;
};

} // namespace aadc_liverisk
