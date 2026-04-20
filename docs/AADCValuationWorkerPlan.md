# Implementation Plan for AADCLiveRiskModule

Based on the current `oreaadc.cpp` and the `AADCLiveRiskModule.md` specification.

## Progress Summary

| Phase | Status | Description |
|-------|--------|-------------|
| Phase 1 | ✅ Complete | OREConfig - Configuration and ID Registry |
| Phase 2 | ✅ Complete | AADCPricingWorker Core |
| Phase 3 | ✅ Complete | Market Data & Pricing (no risk/sensitivities yet) |
| Phase 4 | 🟡 In Progress | Fine-Grained Sensitivities (scope-level ✅, trade-level ✅, CSR format 🔲) |
| Phase 5 | 🔲 Not Started | Bucketed Sensitivities |
| Phase 6 | 🟡 In Progress | Performance Optimization & Publishing (Hazelcast storage ✅, latency instrumentation ✅, perf optimization 🔲) |
| Python Bindings | ✅ Complete | pybind11 wrappers for OREConfig and AADCPricingWorker |

---

## Data Structures Needed

```cpp
// ═══════════════════════════════════════════════════════════════════
// OREConfig - Configuration and ID Registry
// ═══════════════════════════════════════════════════════════════════

class OREConfig;

// ═══════════════════════════════════════════════════════════════════
// AADCPricingWorker - Main Worker with State
// ═══════════════════════════════════════════════════════════════════

class AADCPricingWorker;
```

---

## Implementation Phases

### Phase 1: OREConfig (foundation) ✅ COMPLETE

| Method | Description | Status |
|--------|-------------|--------|
| `fromOreXml()` | Parse ore.xml, load all configs | ✅ Implemented |
| `loadMarketConfig()` | Load todaysmarket.xml | ✅ Implemented |
| `loadCurveConfig()` | Load curveconfig.xml | ✅ Implemented |
| `loadConventions()` | Load conventions.xml | ✅ Implemented |
| `loadPricingEngine()` | Load pricingengine.xml | ✅ Implemented |
| `loadSensitivityConfig()` | Load sensitivity.xml | ✅ Implemented |
| `loadIborFallbackConfig()` | Load IBOR fallback config | ✅ Implemented |
| `loadRefData()` | Load reference data | ✅ Implemented |
| `loadMarketData()` | Load CSV into loader | ✅ Implemented |
| `build()` | Build TodaysMarket + EngineFactory | ✅ Implemented |
| ID registry methods | Get/set/auto-allocate IDs | ✅ Implemented |

**Files:**
- `OREAnalytics/orea/aadc/OREConfig.hpp` - Class declaration
- `OREAnalytics/orea/aadc/OREConfig.cpp` - Implementation
- `OREAnalytics/test/oreconfig.cpp` - Test driver

**Key Implementation Notes:**
1. **Builder Registration**: Must call `ore::analytics::initBuilders()` BEFORE `config.build()` to register trade and engine builders with the singleton factories.
2. **Date Validation**: Use `asofDate_ != Date()` instead of `.empty()` (QuantLib::Date has no `empty()` method).
3. **XMLDocument**: Use constructor `XMLDocument(filename)` to load from file, not `fromFile()` method.

**Test Cases:**
- `testIdRegistry` - ID auto-allocation and lookup
- `testOREConfigLoadConfigs` - Individual config file loading
- `testOREConfigBuild` - Market and EngineFactory construction
- `testOREConfigIdRegistries` - Market input and risk ID registries
- `testOREConfigPricing` - End-to-end portfolio pricing

### Phase 2: AADCPricingWorker Core ✅ COMPLETE

| Method | Description | Status |
|--------|-------------|--------|
| Constructor | Initialize from OREConfig | ✅ Implemented |
| `registerAggregationScope()` | Add scope with auto-allocated ID | ✅ Implemented |
| `registerAggregationScopeWithId()` | Add scope with user-provided ID | ✅ Implemented |
| `registerAggregationScopes()` | Bulk add scopes (auto IDs) | ✅ Implemented |
| `registerAggregationScopesWithIds()` | Bulk add scopes (user IDs) | ✅ Implemented |
| `addTrades()` | Parse XML, record kernel, register trades | ✅ Implemented |
| `addTradesWithIds()` | Add trades with user-provided IDs | ✅ Implemented |
| `addTradesFromFile()` | Load from file | ✅ Implemented |
| `addTradesFromFileWithIds()` | Load from file with user IDs | ✅ Implemented |
| `cancelTrades()` | Set weight=0 | ✅ Implemented |
| `restoreTrades()` | Set weight=1 | ✅ Implemented |
| `setTradeWeight()` | Set arbitrary weight | ✅ Implemented |
| `getActiveTradeIds()` | Return active trade IDs | ✅ Implemented |
| `getAllTradeIds()` | Return all trade IDs | ✅ Implemented |
| `getTradeStringId()` | Lookup string ID by numeric | ✅ Implemented |
| `getTradeId()` | Lookup numeric ID by string | ✅ Implemented |
| `assignTradeToScope()` | Assign trade to scope | ✅ Implemented |
| `removeTradeFromScope()` | Remove trade from scope | ✅ Implemented |
| `getTradesInScope()` | Get trades in scope | ✅ Implemented |
| `getScopesForTrade()` | Get scopes for trade | ✅ Implemented |

**Files:**
- `OREAnalytics/orea/aadc/AADCPricingWorker.hpp` - Class declaration
- `OREAnalytics/orea/aadc/AADCPricingWorker.cpp` - Implementation
- `OREAnalytics/test/aadcpricingworker.cpp` - Test driver

**Key Implementation Notes:**
1. **User-Provided IDs**: Methods with `WithId`/`WithIds` suffix accept user-provided numeric IDs. If an ID is already in use, throws `std::runtime_error`.
2. **ID Collision Prevention**: When user provides IDs, `nextTradeId_`/`nextScopeId_` is updated to avoid future auto-allocation collisions.
3. **Trade ID Order**: `addTradesWithIds()` expects IDs in same order as trades appear in XML.
4. **Atomic Operations**: `registerAggregationScopesWithIds()` validates all IDs first before registering any (all-or-nothing).

**Test Cases:**
- `testScopeManagement` - Scope registration and lookup
- `testAddTrades` - Trade addition with auto IDs
- `testAddTradesFromFile` - File-based trade loading
- `testCancelRestoreTrades` - Cancel/restore functionality
- `testTradeScopeAssignment` - Trade-scope relationships
- `testKernelAccess` - Kernel retrieval
- `testMultipleAddTrades` - Multiple addTrades calls
- `testRegisterScopeWithId` - User-provided scope IDs
- `testRegisterScopesWithIds` - Bulk user-provided scope IDs
- `testAddTradesWithIds` - User-provided trade IDs
- `testAddTradesWithIdsDuplicateError` - ID validation

### Phase 3: Market Data & Pricing ✅ COMPLETE

| Method | Description | Status |
|--------|-------------|--------|
| `getMarketInputIds()` | Get all consolidated market input IDs | ✅ Implemented |
| `getMarketInputCount()` | Get number of market inputs | ✅ Implemented |
| `getMarketInputName()` | Get string name for a market input ID | ✅ Implemented |
| `getMarketInputId()` | Get numeric ID from string name | ✅ Implemented |
| `setMarketData()` | Full update, convert zero rates→DFs | ✅ Implemented |
| `updateMarketData()` | Partial update | ✅ Implemented |
| `getMarketData()` | Return current zero rates | ✅ Implemented |
| `isMarketDataDirty()` | Check if data changed since last calculate | ✅ Implemented |
| `calculate()` | Forward pass kernel evaluation | ✅ Implemented |
| `getPrices()` | Return cached trade NPVs | ✅ Implemented |
| `getPrice()` | Get single trade price | ✅ Implemented |
| `getPriceByScope()` | Aggregate by scope | ✅ Implemented |
| `getPricesByScope()` | All scope aggregations | ✅ Implemented |

**Key Implementation Notes:**

1. **Market Input Consolidation**: When kernels are recorded, market inputs are consolidated across all kernels by name. Inputs with the same name (e.g., "EUR-ESTR/43567") share the same consolidated ID.

2. **Market Input Registration**:
   - Users can pre-register market inputs with `registerMarketInputsWithIds()` before `addTrades()`
   - This defines the order for `setMarketData()` and enables user-provided IDs
   - Calling `registerMarketInputsWithIds()` enables strict mode (errors on unregistered inputs)
   - Default behavior: auto-allocate IDs for unregistered inputs (backward compatible)
   - Use `setAllowUnregisteredMarketInputs(false)` for strict mode without user IDs

3. **Type-Aware Market Input Handling**:
   - Each input has a type: `AADCInputDiscountFactor`, `AADCInputQuote`, or `AADCInputFixing`
   - DiscountFactors: User provides zero rates → converted to DFs: `DF = exp(-r * t)`
   - Quotes/Fixings: User provides raw values → passed directly to kernel
   - Time `t` is captured during recording using the curve's day count convention

4. **Market Input Capture During Recording**:
   - **AADCTask.hpp**: `input_times`, `input_types` vectors in `AADCKernelInputOutputRegistry`
   - **yieldtermstructure.hpp**: Stores `timeFromReference(d)` and `AADCInputDiscountFactor`
   - **aadcquote.hpp**: Stores time=0 and `AADCInputQuote`
   - **index.hpp**: Stores time=0 and `AADCInputFixing`
   - **AADCT0Kernel.hpp**: `recording_market_input_times`, `recording_market_input_types`

5. **Kernel Input Mapping**: `kernelInputToConsolidated_[kernelIndex][kernelInputIndex]` maps each kernel's inputs to consolidated indices for efficient calculation.

6. **Caching**: Prices are cached after `calculate()`. Market data changes invalidate cache (`marketDataDirty_`).

**Test Cases:**
- `testMarketInputConsolidation` - Market input consolidation from kernels
- `testMarketInputRegistration` - Pre-registration with user-provided IDs
- `testMarketInputRegistrationStrictMode` - Error on unregistered inputs when strict mode enabled
- `testGetSetMarketData` - Get/set market data
- `testUpdateMarketData` - Partial market data updates
- `testCalculateAndGetPrices` - Forward pass and price retrieval
- `testPriceWithMarketDataChange` - Price sensitivity to market data
- `testPriceByScope` - Scope aggregation
- `testCancelledTradePricing` - Cancelled trade handling

### Phase 4: Fine-Grained Sensitivities (Zero Rates & FX)

Compute sensitivities at the granularity of individual market inputs (zero rates at specific dates, FX spots).

#### 4a. Scope-Level Sensitivities ✅ COMPLETE

| Method | Description | Status |
|--------|-------------|--------|
| `calculate(computeRisk=true)` | Run forward + reverse AD per scope | ✅ Implemented |
| `getSensitivityIdsForScope()` | Get sensitivity IDs for a scope | ✅ Implemented |
| `getScopeSensitivityValues()` | Get sensitivity values for a scope | ✅ Implemented |
| `getScopeBucketIds()` | Get bucket IDs for a scope | ✅ Implemented |
| `getScopeBucketValues()` | Get bucket values for a scope | ✅ Implemented |

#### 4b. Trade-Level Sensitivities ✅ COMPLETE

Per-trade sensitivities (dNPV_trade/dInput) via individual reverse passes.

| Method | Description | Status |
|--------|-------------|--------|
| `calculate(tradeLevelRisk=true)` | Run one reverse pass per trade | ✅ Implemented |
| `getSensitivityIdsForTrade()` | Get sensitivity IDs for a trade | ✅ Implemented |
| `getTradeSensitivityValues()` | Get per-trade sensitivity values | ✅ Implemented |
| `getTradeBucketIds()` | Get bucket IDs for a trade | ✅ Implemented |
| `getTradeBucketValues()` | Get per-trade bucket values | ✅ Implemented |

**Key Implementation:**
- `CalculateOptions::tradeLevelRisk` triggers per-trade reverse passes
- `tradeToSensitivityIds_` mapping built during `registerTradesFromKernel()` (all trades in a kernel share the same set of sensitivity IDs)
- Trade-level reverse pass: seeds vector with all zeros except `seeds[trade.outputIndex] = trade.weight`
- Scope filtering: only trades in target scopes are included; trades outside target scopes throw on access
- Results cached in `cachedTradeSensitivities_` (cleared at start of each `calculate()`)

**Test Cases (mock/test_aadc_mock_pricing.cpp):**
- `TradeLevelRiskSingleSwap` - 5Y swap: 5 DF sensitivities match analytical values (50000 for 1Y-4Y, 1050000 for 5Y)
- `TradeLevelRiskTwoTrades` - Swap + FxFwd: each trade gets distinct sensitivities (swap has zero FX sensitivity, FxFwd has zero 2Y-5Y sensitivity)
- `TradeLevelRiskScopeFilter` - Only trades in target scopes computed; others throw
- `TradeLevelRiskWithBuckets` - Bucket aggregation works at trade level

#### 4c. Remaining

| Method | Description | Status |
|--------|-------------|--------|
| `getSensitivities()` | Sparse CSR format per trade | 🔲 Not Started |
| `getSensitivitiesByScope()` | Sparse CSR aggregated by scope | 🔲 Not Started |
| `computePnl()` | Linear P&L estimate | 🔲 Not Started |

**Output Format (CSR-like sparse):**
```python
trade_ids, offsets, risk_ids, values = worker.get_sensitivities()
# For trade i: risks at risk_ids[offsets[i]:offsets[i+1]]
#              values at values[offsets[i]:offsets[i+1]]
```

### Phase 5: Bucketed Sensitivities

Aggregate fine-grained sensitivities to standard risk buckets defined in sensitivity.xml.

#### 5a. Risk ID Registry from sensitivity.xml

| Method | Description | Status |
|--------|-------------|--------|
| `buildRiskIds()` | Parse sensitivity config, register all risk bucket IDs | ✅ Implemented |
| `getRiskIdCount()` | Total number of risk IDs | ✅ Implemented |
| `getRiskIds()` | Get all risk IDs | ✅ Implemented |
| `getRiskIdsByType()` | Get risk IDs filtered by type | ✅ Implemented |

**Risk ID Format:** `{RiskType}/{Identifier}/{Bucket}`

| Risk Type | Identifier | Buckets | Example |
|-----------|------------|---------|---------|
| DiscountCurve | currency | ShiftTenors | `DiscountCurve/EUR/5Y` |
| IndexCurve | index name | ShiftTenors | `IndexCurve/EUR-EURIBOR-6M/10Y` |
| YieldCurve | curve name | ShiftTenors | `YieldCurve/BENCHMARK_EUR/1Y` |
| FxSpot | ccy pair | (none) | `FxSpot/USDEUR` |
| FxVol | ccy pair | ShiftExpiries | `FxVol/USDEUR/1Y` |
| SwaptionVol | currency | Expiry x Term | `SwaptionVol/EUR/5Y/10Y` |
| CapFloorVol | currency | Expiry x Strike | `CapFloorVol/EUR/1Y/0.02` |
| CDSVol | name | ShiftExpiries | `CDSVol/CDXIG/6M` |
| CreditCurve | name | ShiftTenors | `CreditCurve/CPTY_1/5Y` |
| EquitySpot | equity | (none) | `EquitySpot/SPX` |
| EquityVol | equity | ShiftExpiries | `EquityVol/SPX/1Y` |
| ZeroInflation | index | ShiftTenors | `ZeroInflation/EUHICPXT/5Y` |
| YYInflation | index | ShiftTenors | `YYInflation/EUHICPXT/5Y` |
| DividendYield | equity | ShiftTenors | `DividendYield/SPX/1Y` |
| BaseCorrelation | index | Term x LossLevel | `BaseCorrelation/CDXIG/1D/0.03` |
| SecuritySpread | security | (none) | `SecuritySpread/SECURITY_1` |
| CommodityCurve | commodity | ShiftTenors | `CommodityCurve/GOLD/1Y` |
| CommodityVol | commodity | ShiftExpiries | `CommodityVol/GOLD/1Y` |

#### 5b. Bucket Aggregation

| Method | Description | Status |
|--------|-------------|--------|
| `calculate(risk="bucketed")` | Fine sensitivities + bucket aggregation | 🔲 Not Started |
| `getBucketedRisk()` | Sparse bucketed risk per trade | 🔲 Not Started |
| `getBucketedRiskByScope()` | Bucketed, aggregated by scope | 🔲 Not Started |

**Bucket Mapping Logic:**
1. Parse curveId and date from market input name
2. Convert date to time-to-maturity
3. Find bracketing ShiftTenors from sensitivity.xml
4. Interpolate sensitivity to buckets (linear in time)
5. Sum contributions from all market inputs

### Phase 6: Performance Optimization & Publishing (Hazelcast)

Optimize for production-scale performance and publish results to external systems.

#### 6a. Performance Optimization

| Optimization | Description | Status |
|--------------|-------------|--------|
| AVX multi-scenario | Process 4 scenarios in parallel with `__m256d` | 🔲 Not Started |
| Kernel batching | Group trades for optimal cache usage | 🔲 Not Started |
| Sparse delta optimization | Skip zero-sensitivity market inputs | 🔲 Not Started |
| Memory pooling | Reuse workspace allocations | 🔲 Not Started |

**Performance Targets:**
- Forward pass: < 100μs per trade (amortized)
- Reverse AD: < 200μs per trade (amortized)
- Full 1M trade update (prices + risks): < 2 seconds

#### 6b. Result Publishing ✅ HazelcastResultStorage COMPLETE

Publish calculation results to external caching systems for downstream consumption via the `ResultStorage` abstraction.

| Component | Description | Status |
|-----------|-------------|--------|
| `ResultStorage` interface | Abstract base with pack-based trade grouping | ✅ Implemented |
| `InMemoryResultStorage` | In-memory backend with read-back | ✅ Implemented |
| `HazelcastResultStorage` | Hazelcast IMap backend with binary serialization | ✅ Implemented |
| `registerTradePack()` | TradeId→(packId, index) mapping persisted at addTrades() | ✅ Implemented |
| CMake `BUILD_HAZELCAST` option | Optional Hazelcast build via FetchContent | ✅ Implemented |
| Hazelcast integration test | `mock/test_hazelcast_storage.cpp` | ✅ Implemented |

**Architecture:**
- Trade-level data grouped by **kernel pack** (packId = kernel index), not by scope
- `registerTradePack()` called during `addTrades()` for trade→pack mapping
- Binary serialization format for all key types (compact, no JSON)
- `endStore()` flushes via `put_all()` in one network round-trip
- See `AADCLiveRiskModule.md` for full key layout and binary format

#### 6c. End-to-End Latency Instrumentation ✅ COMPLETE

Measures timing breakdown across the full pipeline: C++ pricing, Hazelcast push, Hazelcast pull, WebSocket delivery.

| Component | Description | Status |
|-----------|-------------|--------|
| `ResultStorage::storeTimings()` | Virtual method for timing metadata | ✅ Implemented |
| `AADCPricingWorkerT::calculate()` | Records `calcStartMs` and `pricingEndMs` | ✅ Implemented |
| `HazelcastResultStorage::endStore()` | Measures `put_all()` duration, writes `Meta:Timings` JSON | ✅ Implemented |
| `dashboard/app.py` | Reads `Meta:Timings`, adds `pullEndMs`/`wsSendMs` | ✅ Implemented |
| `dashboard/index.html` | Timing bar with per-stage breakdown (Pricing/HC Push/HC Pull/WS/Total) | ✅ Implemented |

#### 6d. Next Steps

| Task | Description | Status |
|------|-------------|--------|
| Proper bucket mapping | Curve-based sensitivity→bucket mapping using tenor interpolation from sensitivity config | 🔲 Not Started |
| Par rate mapping | Convert zero-rate sensitivities to par-rate sensitivities (Jacobian) | 🔲 Not Started |

**Remaining:**

| Backend | Use Case | Status |
|---------|----------|--------|
| **Kafka** | Event streaming, audit trail | 🔲 Not Started |

---

## Key Conversion Logic

### Type-Aware Market Input Handling

```cpp
// Market input types (from AADCTask.hpp):
// - AADCInputDiscountFactor: DF from yield curves, accepts zero rate
// - AADCInputQuote: FX, vols from quotes, accepts raw value
// - AADCInputFixing: Index fixings, accepts raw value

// Convert user value to kernel input based on type
double userValueToKernelInput(double userValue, AADCMarketInputType type, double time) {
    switch (type) {
        case AADCInputDiscountFactor:
            return std::exp(-userValue * time);  // zero rate → DF
        case AADCInputQuote:
        case AADCInputFixing:
            return userValue;  // raw value, no conversion
    }
}

// Convert kernel input to user value based on type
double kernelInputToUserValue(double kernelValue, AADCMarketInputType type, double time) {
    switch (type) {
        case AADCInputDiscountFactor:
            return -std::log(kernelValue) / time;  // DF → zero rate
        case AADCInputQuote:
        case AADCInputFixing:
            return kernelValue;  // raw value, no conversion
    }
}

// Convert kernel sensitivity to user sensitivity based on type
double kernelSensitivityToUserSensitivity(double dNPV_dInput, double kernelValue,
                                           AADCMarketInputType type, double time) {
    switch (type) {
        case AADCInputDiscountFactor:
            // dNPV/dr = dNPV/dDF * dDF/dr = dNPV/dDF * (-t*DF)
            return dNPV_dInput * (-time * kernelValue);
        case AADCInputQuote:
        case AADCInputFixing:
            return dNPV_dInput;  // direct sensitivity
    }
}
```

### Bucket Aggregation

```cpp
// Map fine-grained sensitivities to buckets from sensitivity.xml
// E.g., ZeroRate/EUR-ESTR/45678 (date serial) → ZeroRate/EUR-ESTR/1Y (bucket)

// 1. Parse input string to get curveId and dateSerial
// 2. Calculate time-to-maturity
double timeToMaturity = (dateSerial - asofSerial) / 365.0;

// 3. Find surrounding bucket tenors from ShiftTenors in sensitivity.xml
// 4. Linearly interpolate weights to adjacent buckets
// 5. Accumulate weighted sensitivities into bucket totals
```

### Sparse CSR Format

```cpp
// For N trades with varying number of non-zero sensitivities:
// entityIds[N]     - trade IDs
// offsets[N+1]     - CSR offsets, trade i has risks at [offsets[i], offsets[i+1])
// riskIds[nnz]     - risk IDs for each non-zero
// values[nnz]      - sensitivity values

// Example: 3 trades with 2, 3, 1 sensitivities
// entityIds = [101, 102, 103]
// offsets   = [0, 2, 5, 6]
// riskIds   = [1, 2, 1, 3, 4, 2]
// values    = [0.1, 0.2, 0.15, 0.3, 0.05, 0.25]
```

---

## File Organization

```
OREAnalytics/orea/aadc/
├── AADCT0Kernel.hpp          # Existing kernel struct (keep)
├── OREConfig.hpp             # ✅ OREConfig class declaration
├── OREConfig.cpp             # ✅ OREConfig implementation
├── AADCPricingWorker.hpp     # ✅ Worker class declaration
├── AADCPricingWorker.cpp     # ✅ Worker implementation
└── oreaadc.cpp               # Keep existing functions for compatibility

OREAnalytics/test/
├── oreconfig.cpp             # ✅ Test driver for OREConfig
└── aadcpricingworker.cpp     # ✅ Test driver for AADCPricingWorker

AADC-Python-Bindings/src/aadc_core/
└── pyaadc_ore.cpp            # ✅ pybind11 bindings for OREConfig and AADCPricingWorker
```

`OREAnalytics/orea/CMakeLists.txt` updated with:
- `aadc/AADCPricingWorker.cpp`, `aadc/OREConfig.cpp` in sources
- `aadc/AADCPricingWorker.hpp`, `aadc/AADCT0Kernel.hpp`, `aadc/OREConfig.hpp` in headers

`OREAnalytics/test/CMakeLists.txt` updated with:
- `aadcpricingworker.cpp`, `oreconfig.cpp` in test sources

## Python Bindings ✅ COMPLETE

Python bindings implemented in `AADC-Python-Bindings/src/aadc_core/pyaadc_ore.cpp`:

**OREConfig class:**
- `OREConfig()` - constructor
- `set_asof_date(date)` - set valuation date (YYYY-MM-DD string)
- `set_base_currency(ccy)` - set base currency
- `load_conventions(path)` - load from XML file
- `load_curve_config(path)` - load from XML file
- `load_market_config(path)` - load from XML file
- `load_pricing_engine(path)` - load from XML file
- `load_sensitivity_config(path)` - load from XML file
- `load_market_data(path, fixings_path)` - load from CSV files
- `build()` - build TodaysMarket and EngineFactory
- `is_built()` - check if built
- `asof_date` (property) - valuation date
- `base_currency` (property) - base currency

**AADCPricingWorker class:**
- Scope management: `register_aggregation_scope()`, `register_aggregation_scopes()`, `get_scope_id()`, etc.
- Trade management: `add_trades()`, `add_trades_from_file()`, `cancel_trades()`, `restore_trades()`, etc.
- Trade-scope assignment: `assign_trade_to_scope()`, `remove_trade_from_scope()`, etc.
- Market data: `get_market_input_ids()`, `set_market_data()`, `update_market_data()`, `get_market_data()`
- Calculation: `calculate()`
- Price results: `get_prices()`, `get_price()`, `get_price_by_scope()`, `get_prices_by_scope()`
- Kernel access: `num_kernels()`, `get_kernel()`, `get_kernels()`
- Statistics: `total_trade_count()`, `active_trade_count()`, `scope_count()`

All methods return numpy arrays for int64/float64 vector data.

---

## Dependencies

### Existing ORE Classes Used

- `TodaysMarketParameters` - market configuration
- `CurveConfigurations` - curve setup
- `Conventions` - day count, calendars
- `EngineData` - pricing engine config
- `SensitivityScenarioData` - bucket definitions
- `CSVLoader` / `Loader` - market data loading
- `TodaysMarket` - built market
- `EngineFactory` - trade pricing engines
- `Portfolio` - trade container

### AADC Classes Used

- `aadc::AADCFunctions<__m256d>` - recording
- `aadc::KernelRunner` - evaluation
- `aadc::AADCWorkSpace<__m256d>` - workspace
- `aadc::AADCArgument` / `aadc::AADCResult` - input/output refs

---

## Open Questions

1. **Bucket interpolation**: Linear interpolation between tenors, or assign to nearest bucket?

2. **Multiple kernels**: When `add_trades()` called multiple times, should sensitivities be merged across kernels or kept separate per kernel?

3. **Thread safety**: Single-threaded assumption, or need mutex protection for concurrent access?

4. **Memory management**: Keep all kernels in memory, or option to release old kernels?

5. **FX handling**: FX spots are already rates (not DFs). Need to distinguish in conversion logic.
