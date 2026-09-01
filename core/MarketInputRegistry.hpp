/*
 * AADC Live Risk Market Input Registry
 *
 * Generic market input management for AADC-based live risk computation.
 * Independent of ORE - can be used with any pricing library.
 */

#pragma once

#include "CommonTypes.hpp"

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace aadc_liverisk {

//! Registry for managing market inputs in the live risk system
/*!
 * MarketInputRegistry maintains the mapping between market input IDs (numeric and string),
 * input values, times (for DF conversion), and types (DiscountFactor, Quote, Fixing).
 *
 * Inputs can be pre-registered before kernel recording, or auto-discovered during
 * kernel consolidation. The registry supports type-aware value handling:
 * - DiscountFactor: input value is zero rate, converted to DF via exp(-r*t)
 * - Quote/Fixing: input value is used directly
 */
class MarketInputRegistry {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    MarketInputRegistry() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Input Registration (call before kernel recording)
    // ═══════════════════════════════════════════════════════════════════

    //! Register an input with auto-allocated ID
    /*!
     * \param name String identifier (e.g., "EUR-ESTR/43567")
     * \return Auto-allocated numeric ID, or existing ID if already registered
     */
    MarketInputId registerInput(const std::string& name) {
        auto it = nameToId_.find(name);
        if (it != nameToId_.end()) {
            return it->second;  // Already registered
        }

        MarketInputId inputId(nextId_++);
        registerInputImpl(inputId, name);
        return inputId;
    }

    //! Register an input with user-provided ID
    /*!
     * \param name String identifier
     * \param inputId User-provided numeric ID
     * \throws std::runtime_error if name or inputId is already in use
     */
    void registerInputWithId(const std::string& name, MarketInputId inputId) {
        if (nameToId_.count(name)) {
            throw std::runtime_error("MarketInputRegistry: name '" + name + "' already registered");
        }
        if (idToIndex_.count(inputId)) {
            throw std::runtime_error("MarketInputRegistry: ID " + std::to_string(inputId.value) + " already in use");
        }

        registerInputImpl(inputId, name);

        // Update nextId_ to avoid collision
        if (inputId.value >= nextId_) {
            nextId_ = inputId.value + 1;
        }

        // User is explicitly registering input with ID - enable strict mode
        allowUnregistered_ = false;
    }

    //! Bulk register inputs with auto-allocated IDs
    std::vector<MarketInputId> registerInputs(const std::vector<std::string>& names) {
        std::vector<MarketInputId> result;
        result.reserve(names.size());
        for (const auto& name : names) {
            result.push_back(registerInput(name));
        }
        return result;
    }

    //! Bulk register inputs with user-provided IDs
    /*!
     * Also enables strict mode (disallows unregistered inputs).
     */
    void registerInputsWithIds(const std::vector<std::string>& names,
                               const std::vector<MarketInputId>& inputIds) {
        if (names.size() != inputIds.size()) {
            throw std::runtime_error("MarketInputRegistry: names size (" + std::to_string(names.size()) +
                                     ") != inputIds size (" + std::to_string(inputIds.size()) + ")");
        }

        for (size_t i = 0; i < names.size(); ++i) {
            registerInputWithId(names[i], inputIds[i]);
        }

        // Enable strict mode
        allowUnregistered_ = false;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Kernel Consolidation
    // ═══════════════════════════════════════════════════════════════════

    //! Consolidate an input from a kernel recording
    /*!
     * Called during kernel consolidation to register/update inputs discovered
     * during kernel recording.
     *
     * \param name Input name from kernel
     * \param time Time to maturity (for DF conversion)
     * \param recordingValue Value used during recording
     * \param type Input type (DiscountFactor, Quote, Fixing)
     * \return Consolidated index for this input
     * \throws std::runtime_error if strict mode and input not pre-registered
     */
    //! Would consolidateInput(name, ...) succeed? Decidable without mutating.
    /*! consolidateInput has exactly one throw -- the strict-mode check on an
        unregistered name -- and that check reads only `allowUnregistered_` and
        `nameToId_`. So this is EXACT, not a heuristic: a caller that gets true
        for every name of a kernel can consolidate the whole kernel without it
        throwing. That is what makes trade registration all-or-nothing. */
    bool canConsolidate(const std::string& name) const {
        return allowUnregistered_ || nameToId_.find(name) != nameToId_.end();
    }

    size_t consolidateInput(const std::string& name,
                            double time,
                            double recordingValue,
                            MarketInputType type) {
        auto existingIt = nameToId_.find(name);
        if (existingIt != nameToId_.end()) {
            // Input already registered - refresh metadata, KEEP THE LIVE VALUE.
            //
            // Overwriting values_[index] here reset the whole book's market data
            // to record-time values on every add_trades(): book a deal at 11:00
            // and every curve snapped back to this morning, silently. Measured
            // on testdata/fxzero -- a 2% bump applied at 10:00 was gone after
            // the next add, taking the day's P&L with it.
            //
            // The live value belongs to updateMarketData(). Recording only
            // discovers WHICH inputs exist and what they were worth when the
            // tape was cut; the recordingValue is kept for that purpose
            // (getRecordingValue) and no longer leaks into the live market.
            size_t index = idToIndex_[existingIt->second];
            times_[index] = time;
            types_[index] = type;
            recordingValues_[index] = recordingValue;

            return index;
        }

        // New input - check strict mode
        if (!allowUnregistered_) {
            throw std::runtime_error("MarketInputRegistry: unregistered input '" + name + "'. "
                                     "Either register it before addTrades(), or call "
                                     "setAllowUnregistered(true) to auto-allocate.");
        }

        // Auto-allocate new input
        MarketInputId inputId(nextId_++);
        size_t index = ids_.size();

        ids_.push_back(inputId);
        idToIndex_[inputId] = index;
        nameToId_[name] = inputId;
        idToName_[inputId] = name;

        times_.push_back(time);
        types_.push_back(type);

        // Set initial value based on type
        if (type == MarketInputType::DiscountFactor) {
            double zr = (time > 0.0) ? -std::log(recordingValue) / time : 0.0;
            values_.push_back(zr);
        } else {
            values_.push_back(recordingValue);
        }

        recordingValues_.push_back(recordingValue);

        return index;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Input Queries
    // ═══════════════════════════════════════════════════════════════════

    //! Get input ID by name
    /*!
     * \return Numeric ID, or default MarketInputId() if not found
     */
    MarketInputId getInputId(const std::string& name) const {
        auto it = nameToId_.find(name);
        return (it != nameToId_.end()) ? it->second : MarketInputId();
    }

    //! Get input name by ID
    const std::string& getInputName(MarketInputId inputId) const {
        auto it = idToName_.find(inputId);
        if (it == idToName_.end()) {
            throw std::runtime_error("MarketInputRegistry: unknown input ID " + std::to_string(inputId.value));
        }
        return it->second;
    }

    //! Get all input IDs
    const std::vector<MarketInputId>& getInputIds() const { return ids_; }

    //! Get number of inputs
    size_t getCount() const { return ids_.size(); }

    //! Check if input exists by ID
    bool hasInput(MarketInputId inputId) const {
        return idToIndex_.count(inputId) > 0;
    }

    //! Check if input exists by name
    bool hasInput(const std::string& name) const {
        return nameToId_.count(name) > 0;
    }

    //! Get consolidated index for an input ID
    size_t getConsolidatedIndex(MarketInputId inputId) const {
        auto it = idToIndex_.find(inputId);
        if (it == idToIndex_.end()) {
            throw std::runtime_error("MarketInputRegistry: unknown input ID " + std::to_string(inputId.value));
        }
        return it->second;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Market Data Access
    // ═══════════════════════════════════════════════════════════════════

    //! Set all market data values
    /*!
     * \param values Vector of values (same order as getInputIds())
     *               Interpretation depends on input type (see class doc)
     */
    void setValues(const std::vector<double>& values) {
        if (values.size() != ids_.size()) {
            throw std::runtime_error("MarketInputRegistry: expected " + std::to_string(ids_.size()) +
                                     " values, got " + std::to_string(values.size()));
        }
        values_ = values;
        dirty_ = true;
    }

    //! Update specific market data points
    void updateValues(const std::vector<MarketInputId>& inputIds,
                      const std::vector<double>& values) {
        if (inputIds.size() != values.size()) {
            throw std::runtime_error("MarketInputRegistry: inputIds and values size mismatch");
        }

        for (size_t i = 0; i < inputIds.size(); ++i) {
            auto it = idToIndex_.find(inputIds[i]);
            if (it == idToIndex_.end()) {
                throw std::runtime_error("MarketInputRegistry: unknown input ID " + std::to_string(inputIds[i].value));
            }
            values_[it->second] = values[i];
        }
        dirty_ = true;
    }

    //! Get all current values
    const std::vector<double>& getValues() const { return values_; }

    //! Get specific values by input IDs
    std::vector<double> getValues(const std::vector<MarketInputId>& inputIds) const {
        std::vector<double> result;
        result.reserve(inputIds.size());
        for (MarketInputId inputId : inputIds) {
            auto it = idToIndex_.find(inputId);
            if (it == idToIndex_.end()) {
                throw std::runtime_error("MarketInputRegistry: unknown input ID " + std::to_string(inputId.value));
            }
            result.push_back(values_[it->second]);
        }
        return result;
    }

    //! Get all input types
    const std::vector<MarketInputType>& getTypes() const { return types_; }

    //! Get all input times (for DF conversion)
    const std::vector<double>& getTimes() const { return times_; }

    // ═══════════════════════════════════════════════════════════════════
    // Type-Aware Value Computation
    // ═══════════════════════════════════════════════════════════════════

    //! Compute a single kernel input value based on type
    /*!
     * \param index Consolidated input index
     * \return Value ready for kernel workspace
     */
    double computeKernelValue(size_t index) const {
        if (types_[index] == MarketInputType::DiscountFactor) {
            return std::exp(-values_[index] * times_[index]);
        }
        return values_[index];
    }

    //! Compute kernel input values based on types
    /*!
     * Converts stored values to kernel-compatible format:
     * - DiscountFactor: converts zero rate to DF via exp(-r*t)
     * - Quote/Fixing: uses raw value
     *
     * \return Vector of values ready for kernel workspace
     */
    std::vector<double> computeKernelValues() const {
        if (types_.size() != values_.size()) {
            throw std::runtime_error("MarketInputRegistry: types/values size mismatch");
        }

        std::vector<double> kernelValues(values_.size());
        for (size_t i = 0; i < values_.size(); ++i) {
            kernelValues[i] = computeKernelValue(i);
        }
        return kernelValues;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Strict Mode
    // ═══════════════════════════════════════════════════════════════════

    //! Set whether unregistered inputs are allowed during consolidation
    void setAllowUnregistered(bool allow) { allowUnregistered_ = allow; }

    //! Check if unregistered inputs are allowed
    bool getAllowUnregistered() const { return allowUnregistered_; }

    // ═══════════════════════════════════════════════════════════════════
    // Dirty Flag
    // ═══════════════════════════════════════════════════════════════════

    //! Check if values have been modified since last clearDirty()
    bool isDirty() const { return dirty_; }

    //! Clear dirty flag (call after calculate)
    void clearDirty() { dirty_ = false; }

    //! Set dirty flag
    void markDirty() { dirty_ = true; }

    // ═══════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════

    //! Check if registry is empty
    bool empty() const { return ids_.empty(); }

private:
    //! Internal implementation of input registration
    void registerInputImpl(MarketInputId inputId, const std::string& name) {
        size_t index = ids_.size();

        ids_.push_back(inputId);
        idToIndex_[inputId] = index;
        nameToId_[name] = inputId;
        idToName_[inputId] = name;

        // Initialize with defaults (will be updated during consolidation)
        values_.push_back(0.0);
        times_.push_back(0.0);
        recordingValues_.push_back(0.0);
        types_.push_back(MarketInputType::DiscountFactor);  // Default
    }

    // ID management
    std::vector<MarketInputId> ids_;
    std::unordered_map<MarketInputId, size_t> idToIndex_;
    std::unordered_map<std::string, MarketInputId> nameToId_;
    std::unordered_map<MarketInputId, std::string> idToName_;
    int64_t nextId_ = 1;

    // Values and metadata (parallel vectors, same order as ids_)
    std::vector<double> values_;           //!< Current values (zero rates for DFs)
    std::vector<double> times_;            //!< Time to maturity
    std::vector<double> recordingValues_;  //!< Original values from recording
    std::vector<MarketInputType> types_;   //!< Input types

    // State
    bool allowUnregistered_ = true;
    bool dirty_ = true;
};

} // namespace aadc_liverisk
