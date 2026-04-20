/*
 * Mock Configuration for AADC Live Risk Testing
 *
 * Provides a simple configuration interface for testing without ORE dependencies.
 * Matches the interface expected by AADCPricingWorker template parameters.
 */

#pragma once

#include <cstdint>
#include <string>
#include <memory>

namespace aadc_liverisk {
namespace mock {

//! Mock configuration for testing
/*!
 * MockConfig provides a minimal configuration interface for testing
 * the AADC pricing infrastructure without full ORE dependencies.
 *
 * Usage:
 * \code
 * auto config = std::make_shared<MockConfig>();
 * config->setAsOfDate("2024-01-15");
 * config->setBaseCurrency("USD");
 * config->build();
 * \endcode
 */
class MockConfig {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    MockConfig() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Configuration
    // ═══════════════════════════════════════════════════════════════════

    //! Set the as-of date (YYYY-MM-DD format)
    void setAsOfDate(const std::string& date) { asOfDate_ = date; }

    //! Get the as-of date
    const std::string& asOfDate() const { return asOfDate_; }

    //! Get the as-of date as Excel serial number (45306 = 2024-01-15)
    int32_t asOfExcelDate() const { return 45306; }

    //! Set the base currency
    void setBaseCurrency(const std::string& ccy) { baseCurrency_ = ccy; }

    //! Get the base currency
    const std::string& baseCurrency() const { return baseCurrency_; }

    // ═══════════════════════════════════════════════════════════════════
    // Build
    // ═══════════════════════════════════════════════════════════════════

    //! Build the configuration (no-op for mock)
    void build() { built_ = true; }

    //! Check if built
    bool isBuilt() const { return built_; }

private:
    std::string asOfDate_ = "2024-01-15";
    std::string baseCurrency_ = "USD";
    bool built_ = false;
};

} // namespace mock
} // namespace aadc_liverisk
