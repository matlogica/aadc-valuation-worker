## AADC Live Risk Module - ORE Integration Specification

> **See also:** [AADCLiveRiskGraphPlan.md](AADCLiveRiskGraphPlan.md) for the template architecture, mock testing infrastructure, and implementation status.

### Architecture Overview

The module is built on `AADCPricingWorkerT`, a template class that decouples pricing logic from ORE-specific types. The ORE integration provides concrete implementations for the template parameters.

```
┌─────────────────────────────────────────────────────────────────────┐
│                         Python Interface                           │
├─────────────────────────────────────────────────────────────────────┤
│                                                                    │
│  OREConfig                  AADCPricingWorkerT<OREConfig, ...>     │
│  ┌─────────────────────┐   ┌─────────────────────────────────┐    │
│  │ - market (pre-built)│   │ - tradeRegistry_                │    │
│  │ - engine_factory    │──>│ - scopeRegistry_                │    │
│  │ - sensitivity_config│   │ - marketInputRegistry_           │    │
│  │ - base_currency     │   │ - sensitivityRegistry_           │    │
│  └─────────────────────┘   │ - kernels_: vector<KernelPtr>   │    │
│                             └─────────────────────────────────┘    │
│                                                                    │
│  Template Parameters:                                              │
│  - ConfigT = OREConfig                                             │
│  - PortfolioParserT = OREPortfolioParser                           │
│  - KernelRecorderT = OREKernelRecorder                             │
│  - KernelT = AADCKernel                                            │
│                                                                    │
└─────────────────────────────────────────────────────────────────────┘
```

### Terminology

| Term | Definition |
|------|-----------|
| **AADC** | Automatic Adjoint Differentiation Compiler. Compiles a recorded computation graph into an optimized kernel that supports forward evaluation and reverse-mode automatic differentiation. |
| **Kernel** | A recorded AADC computation graph. Created once per `addTrades()` call. Contains market inputs, trade output expressions, and differentiation tape. Supports `runForward()` (pricing) and `runReverse()` (sensitivities). |
| **Kernel Pack** | A kernel and its associated trades, identified by a sequential **Pack ID** (= kernel index: 0, 1, 2, ...). Trade-level data in `ResultStorage` is grouped by pack, not by scope. |
| **Trade** | A financial instrument (swap, FX forward, bond, etc.) recorded into a kernel. Identified by a `TradeId`. Has a weight (1.0 = active, 0.0 = cancelled) and frozen scope assignments. |
| **Scope** | An aggregation group for trades, identified by a `ScopeId`. Trades are assigned to scopes at `addTrades()` time (frozen). A trade can belong to multiple scopes. Used for aggregated pricing and risk reporting. A DEFAULT scope (ID=0) always exists. |
| **Market Input** | A single numeric input to the pricing model (e.g., a discount factor at a specific date, an FX spot rate). Identified by a `MarketInputId` and a string name (e.g., `"USD-SOFR/45671"`, `"FX/EURUSD"`). Consolidated across kernels by name. |
| **Market Input Type** | Classification of a market input: **DiscountFactor** (user provides zero rate, converted via `exp(-r*t)`), **Quote** (raw value, e.g., FX rate), or **Fixing** (raw index fixing value). |
| **Sensitivity** | The derivative of a trade/scope NPV with respect to a single market input (`dNPV/dInput`). Fine-grained: one per market input. Identified by a `SensitivityId`. Auto-created during `addTrades()` or pre-registered by user. |
| **Bucket** | An aggregated risk factor that groups one or more fine-grained sensitivities (e.g., `"DiscountCurve/USD/5Y"` aggregates all USD discount sensitivities around the 5Y tenor). Identified by a `BucketId`. Many-to-many mapping from sensitivities. |
| **Forward Pass** | Kernel evaluation that computes trade NPVs from current market inputs. One pass per kernel during `calculate()`. |
| **Reverse Pass** | AADC adjoint evaluation that computes sensitivities of outputs with respect to all inputs in one sweep. For scope-level risk: one pass per (scope, kernel) pair. For trade-level risk: one pass per trade. |
| **Seeds** | Output weights passed to the reverse pass. Determine which output combination's sensitivities are computed. For scope-level: `seeds[i] = trade.weight` if trade belongs to scope, else 0. For trade-level: `seeds[i] = weight` for the single trade, else 0. |
| **ResultStorage** | Pluggable backend that receives calculation results after `calculate()`. Abstract interface with two implementations: `InMemoryResultStorage` (for testing/read-back) and `HazelcastResultStorage` (for GUI consumption via Hazelcast IMap). |
| **Parallel Vectors** | API pattern where result values are returned as vectors parallel to their corresponding ID vectors (e.g., `getPrices()` is parallel to `getAllTradeIds()`). IDs are stable between recalculations; only values change. |
| **Trade Weight** | Multiplier applied to a trade's output in aggregation and reverse passes. Default 1.0. Setting to 0.0 cancels the trade without re-recording the kernel. |
| **Zero Rate** | Continuously compounded interest rate. User-facing representation of discount factors: `DF = exp(-r * t)` where `r` is the zero rate and `t` is time to maturity. |

### Strong ID Types

All public APIs use strong ID types (defined in `core/CommonTypes.hpp`):

```cpp
struct TradeId { int64_t value; };
struct ScopeId { int64_t value; };
struct MarketInputId { int64_t value; };
struct SensitivityId { int64_t value; };
struct BucketId { int64_t value; };
```

All IDs are **automatically allocated** if not explicitly registered. Users can optionally register IDs for meaningful names and custom integer mappings.

In Python, scalar IDs (`TradeId`, `ScopeId`, etc.) are used for single-value APIs (`get_price(TradeId)`, `register_aggregation_scope() -> ScopeId`). Bulk/vector APIs use typed numpy arrays (see below).

### Parallel Vectors Pattern

All result accessors return numpy arrays parallel to their corresponding ID arrays:
- Double values → `np.ndarray[np.float64]`
- ID vectors → typed numpy subclasses (`TradeIdArray`, `ScopeIdArray`, `SensitivityIdArray`, `BucketIdArray`, `MarketInputIdArray`) — subclass `np.ndarray` with `int64` dtype, carrying type info through slicing and operations

**Scalar indexing** returns `numpy.int64`, not the scalar ID type. Wrap with the scalar type when passing to single-ID APIs:
```python
trade_ids = worker.add_trades(...)        # TradeIdArray([0, 1])
trade_ids[:1]                             # TradeIdArray([0]) — slice preserves type
trade_ids[0]                              # numpy.int64 — scalar indexing
worker.get_price(TradeId(int(trade_ids[0])))  # wrap for scalar API
```

| Values | Parallel to |
|--------|-------------|
| `get_prices()` | `get_all_trade_ids()` |
| `get_prices_for(trade_ids)` | input `trade_ids` |
| `get_prices_by_scope()` | `get_all_scope_ids()` |
| `get_scope_sensitivity_values(scope_id)` | `get_sensitivity_ids_for_scope(scope_id)` |
| `get_scope_bucket_values(scope_id)` | `get_scope_bucket_ids(scope_id)` |
| `get_trade_sensitivity_values(trade_id)` | `get_sensitivity_ids_for_trade(trade_id)` |
| `get_trade_bucket_values(trade_id)` | `get_trade_bucket_ids(trade_id)` |
| `get_market_data()` | `get_market_input_ids()` |

---

## Class OREConfig

Configuration holder that can load from file or XML strings.
Manages market, engine factory, sensitivity config, and ID registrations.

### Python Interface

```python
class OREConfig:
    """Configuration holder - loads from files or XML strings, or accepts pre-built objects."""

    def __init__(self):
        """Create empty config. Use load methods or setters to configure."""
        pass

    # ─────────────────────────────────────────────────────────────────
    # Load from files
    # ─────────────────────────────────────────────────────────────────

    @classmethod
    def from_ore_xml(cls, ore_xml_path: str) -> 'OREConfig':
        """Create config from ore.xml file (loads all referenced config files)."""
        pass

    @classmethod
    def from_ore_app(cls, ore_app: 'OREApp') -> 'OREConfig':
        """Create config from a run OREApp (extracts market and engine factory)."""
        pass

    def load_market_config(self, todays_market_xml_path: str) -> None:
        """Load TodaysMarket parameters from XML file."""
        pass

    def load_curve_config(self, curve_config_xml_path: str) -> None:
        """Load curve configurations from XML file."""
        pass

    def load_conventions(self, conventions_xml_path: str) -> None:
        """Load conventions from XML file."""
        pass

    def load_pricing_engine(self, pricing_engine_xml_path: str) -> None:
        """Load pricing engine configuration from XML file."""
        pass

    def load_sensitivity_config(self, sensitivity_xml_path: str) -> None:
        """Load sensitivity configuration from XML file."""
        pass

    def load_market_data(self, market_data_csv_path: str) -> None:
        """Load market data from CSV file."""
        pass

    def load_fixings(self, fixings_csv_path: str) -> None:
        """Load fixings from CSV file."""
        pass

    # ─────────────────────────────────────────────────────────────────
    # Load from XML strings
    # ─────────────────────────────────────────────────────────────────

    def load_market_config_xml(self, xml: str) -> None:
        pass

    def load_curve_config_xml(self, xml: str) -> None:
        pass

    def load_conventions_xml(self, xml: str) -> None:
        pass

    def load_pricing_engine_xml(self, xml: str) -> None:
        pass

    def load_sensitivity_config_xml(self, xml: str) -> None:
        pass

    # ─────────────────────────────────────────────────────────────────
    # Set pre-built objects (alternative to loading)
    # ─────────────────────────────────────────────────────────────────

    def set_market(self, market: 'TodaysMarket') -> None:
        pass

    def set_engine_factory(self, engine_factory: 'EngineFactory') -> None:
        pass

    def set_asof_date(self, asof_date: 'Date') -> None:
        pass

    def set_base_currency(self, base_currency: str) -> None:
        pass

    # ─────────────────────────────────────────────────────────────────
    # Build
    # ─────────────────────────────────────────────────────────────────

    def build(self) -> None:
        """Build all ORE objects from loaded configurations. Must call before creating worker."""
        pass

    def is_built(self) -> bool:
        """Check if config has been built."""
        pass

    @property
    def market(self) -> 'TodaysMarket':
        pass

    @property
    def engine_factory(self) -> 'EngineFactory':
        pass

    @property
    def asof_date(self) -> 'Date':
        pass

    @property
    def base_currency(self) -> str:
        pass
```

---

## Class AADCPricingWorker

Main worker class for pricing and risk calculation. Template instantiation for ORE:

```cpp
using AADCPricingWorker = AADCPricingWorkerT<OREConfig, OREPortfolioParser, OREKernelRecorder, AADCKernel>;
```

### Python Interface

```python
class AADCPricingWorker:
    """Worker for AADC-based pricing and risk calculations."""

    DEFAULT_SCOPE_ID: ScopeId = ScopeId(0)

    def __init__(self, config: OREConfig):
        """Create worker with configuration. A DEFAULT scope (ID=0) is auto-created."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Scope Management
    # Scopes must be registered BEFORE adding trades to them
    # ═════════════════════════════════════════════════════════════════

    def register_aggregation_scope(self, scope_string_id: str) -> ScopeId:
        """Register a scope with auto-allocated ID."""
        pass

    def register_aggregation_scope_with_id(self, scope_id: ScopeId, scope_string_id: str) -> None:
        """Register a scope with user-provided ID."""
        pass

    def get_scope_id(self, scope_string_id: str) -> ScopeId:
        """Get scope ID by string ID."""
        pass

    def get_all_scope_ids(self) -> ScopeIdArray:
        """Get all registered scope IDs (includes DEFAULT)."""
        pass

    def get_default_scope_id(self) -> ScopeId:
        """Returns DEFAULT_SCOPE_ID."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Trade Management
    # Scope assignment is FROZEN at add time for performance
    # ═════════════════════════════════════════════════════════════════

    def add_trades(self,
                   trades_data: str,
                   scope_ids: list[ScopeId] | ScopeIdArray = None) -> TradeIdArray:
        """
        Add trades and record AADC kernel.
        Scope assignment is frozen at add time.
        If scope_ids is empty/None, trades go to DEFAULT scope.

        Args:
            trades_data: ORE portfolio XML string
            scope_ids: Scopes to assign ALL trades to (list or numpy array)
        Returns:
            numpy array of auto-allocated trade IDs (int64)
        """
        pass

    def add_trades_with_ids(self,
                            trades_data: str,
                            trade_ids: TradeIdArray,
                            scope_ids: list[ScopeId] | ScopeIdArray = None) -> TradeIdArray:
        """Add trades with user-provided trade IDs."""
        pass

    def cancel_trades(self, trade_ids: TradeIdArray) -> None:
        """Cancel trades by setting weight to 0 (no re-recording needed)."""
        pass

    def restore_trades(self, trade_ids: TradeIdArray) -> None:
        """Restore cancelled trades (weight back to 1)."""
        pass

    def set_trade_weight(self, trade_id: TradeId, weight: float) -> None:
        """Set custom weight for a trade output."""
        pass

    def get_all_trade_ids(self) -> TradeIdArray:
        """Get all trade IDs (including cancelled)."""
        pass

    def get_active_trade_ids(self) -> TradeIdArray:
        """Get active (non-cancelled) trade IDs."""
        pass

    def get_trade_string_id(self, trade_id: TradeId) -> str:
        """Get string ID for a trade."""
        pass

    def get_trade_id(self, string_id: str) -> TradeId:
        """Get trade ID by string ID."""
        pass

    def is_trade_cancelled(self, trade_id: TradeId) -> bool:
        """Check if trade is cancelled."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Trade-Scope Queries
    # ═════════════════════════════════════════════════════════════════

    def get_trades_in_scope(self, scope_id: ScopeId) -> TradeIdArray:
        """Get trades in a scope."""
        pass

    def get_scopes_for_trade(self, trade_id: TradeId) -> ScopeIdArray:
        """Get scopes containing a trade."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Market Data
    # ═════════════════════════════════════════════════════════════════

    def get_market_input_ids(self) -> MarketInputIdArray:
        """Get all market input IDs."""
        pass

    def get_market_input_count(self) -> int:
        """Get number of market inputs."""
        pass

    def get_market_input_name(self, input_id: MarketInputId) -> str:
        """Get string name for a market input."""
        pass

    def get_market_input_id(self, name: str) -> MarketInputId:
        """Get numeric ID for a market input by name."""
        pass

    def set_market_data(self, values: np.ndarray[np.float64]) -> None:
        """
        Set all market data values (same order as get_market_input_ids()).
        Invalidates cached results - must call calculate() after.

        Values are interpreted based on input type:
        - DiscountFactor: value is zero rate, converted to DF via exp(-r*t)
        - Quote: raw value (FX rate, volatility, etc.)
        - Fixing: raw value
        """
        pass

    def update_market_data(self, input_ids: MarketInputIdArray, values: np.ndarray[np.float64]) -> None:
        """Update specific market data points. Non-specified inputs retain previous values."""
        pass

    def get_market_data(self) -> np.ndarray[np.float64]:
        """Get current market data values (parallel to get_market_input_ids())."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Sensitivity Registration (call before add_trades)
    # ═════════════════════════════════════════════════════════════════

    def register_sensitivity(self, name: str) -> SensitivityId:
        """Register a fine-grained sensitivity with auto-allocated ID."""
        pass

    def register_sensitivity_with_id(self, name: str, sensi_id: SensitivityId) -> None:
        """Register a sensitivity with user-provided ID. Enables strict mode."""
        pass

    def set_allow_unregistered_sensitivities(self, allow: bool) -> None:
        """Control strict mode. Calling register_sensitivity_with_id() sets this to False."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Bucket Registration
    # ═════════════════════════════════════════════════════════════════

    def register_bucket(self, name: str) -> BucketId:
        """Register a bucket with auto-allocated ID."""
        pass

    def register_bucket_with_id(self, name: str, bucket_id: BucketId) -> None:
        """Register a bucket with user-provided ID."""
        pass

    def map_sensitivity_to_bucket(self, sensi_id: SensitivityId, bucket_id: BucketId) -> None:
        """Map a fine-grained sensitivity to a bucket (many-to-many)."""
        pass

    def map_sensitivity_to_bucket_by_name(self, sensi_name: str, bucket_name: str) -> None:
        """Map by names instead of IDs."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Sensitivity/Bucket Queries
    # ═════════════════════════════════════════════════════════════════

    def get_sensitivity_id(self, name: str) -> SensitivityId:
        pass

    def get_sensitivity_name(self, sensi_id: SensitivityId) -> str:
        pass

    def sensitivity_count(self) -> int:
        pass

    def bucket_count(self) -> int:
        pass

    def get_all_sensitivity_ids(self) -> SensitivityIdArray:
        pass

    def get_all_bucket_ids(self) -> BucketIdArray:
        pass

    def get_sensitivity_market_input_id(self, sensi_id: SensitivityId) -> MarketInputId:
        """Get the market input linked to a sensitivity."""
        pass

    def get_buckets_for_sensitivity(self, sensi_id: SensitivityId) -> BucketIdArray:
        """Get all buckets a sensitivity maps to."""
        pass

    def get_sensitivities_in_bucket(self, bucket_id: BucketId) -> SensitivityIdArray:
        """Get all sensitivities in a bucket."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Calculation
    # ═════════════════════════════════════════════════════════════════

    def calculate(self, options: CalculateOptions = CalculateOptions()) -> None:
        """
        Run pricing and optionally risk calculation. Results are cached.

        Args:
            options: CalculateOptions with fields:
                - compute_risk (bool): Run scope-level reverse pass (default: False)
                - trade_level_risk (bool): Run per-trade reverse pass (default: False)
                - trade_level (bool): Cache per-trade prices (default: True)
                - scope_ids (list[ScopeId]): Filter to specific scopes (default: [] = all)
        """
        pass

    # ═════════════════════════════════════════════════════════════════
    # Price Results (cached after calculate)
    # ═════════════════════════════════════════════════════════════════

    def get_price(self, trade_id: TradeId) -> float:
        """Get single trade price."""
        pass

    def get_prices(self) -> np.ndarray[np.float64]:
        """Get all trade prices (parallel to get_all_trade_ids())."""
        pass

    def get_prices_for(self, trade_ids: TradeIdArray) -> np.ndarray[np.float64]:
        """Get specific trade prices (parallel to input trade_ids)."""
        pass

    def get_price_by_scope(self, scope_id: ScopeId) -> float:
        """Get aggregated price for a scope."""
        pass

    def get_prices_by_scope(self) -> np.ndarray[np.float64]:
        """Get prices for all scopes (parallel to get_all_scope_ids())."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Scope-Level Risk (requires calculate(compute_risk=True))
    # ═════════════════════════════════════════════════════════════════

    def get_sensitivity_ids_for_scope(self, scope_id: ScopeId) -> SensitivityIdArray:
        """Get sensitivity IDs relevant to a scope."""
        pass

    def get_scope_sensitivity_values(self, scope_id: ScopeId) -> np.ndarray[np.float64]:
        """Get scope-level sensitivity values (parallel to get_sensitivity_ids_for_scope)."""
        pass

    def get_scope_bucket_ids(self, scope_id: ScopeId) -> BucketIdArray:
        """Get bucket IDs relevant to a scope (derived from sensitivity->bucket mappings)."""
        pass

    def get_scope_bucket_values(self, scope_id: ScopeId) -> np.ndarray[np.float64]:
        """Get scope-level bucket values (parallel to get_scope_bucket_ids)."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Trade-Level Risk (requires calculate(trade_level_risk=True))
    # ═════════════════════════════════════════════════════════════════

    def get_sensitivity_ids_for_trade(self, trade_id: TradeId) -> SensitivityIdArray:
        """Get sensitivity IDs relevant to a trade."""
        pass

    def get_trade_sensitivity_values(self, trade_id: TradeId) -> np.ndarray[np.float64]:
        """Get per-trade sensitivity values (parallel to get_sensitivity_ids_for_trade)."""
        pass

    def get_trade_bucket_ids(self, trade_id: TradeId) -> BucketIdArray:
        """Get bucket IDs relevant to a trade."""
        pass

    def get_trade_bucket_values(self, trade_id: TradeId) -> np.ndarray[np.float64]:
        """Get per-trade bucket values (parallel to get_trade_bucket_ids)."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Statistics
    # ═════════════════════════════════════════════════════════════════

    def total_trade_count(self) -> int:
        """Total trades (including cancelled)."""
        pass

    def active_trade_count(self) -> int:
        """Active (non-cancelled) trades."""
        pass

    def num_kernels(self) -> int:
        """Number of recorded kernels."""
        pass

    def scope_count(self) -> int:
        """Number of registered scopes."""
        pass

    # ═════════════════════════════════════════════════════════════════
    # Result Storage
    # ═════════════════════════════════════════════════════════════════

    def set_result_storage(self, storage: 'ResultStorage | None') -> None:
        """Set result storage backend. None to disable. Auto-called at end of calculate()."""
        pass

    def get_result_storage(self) -> 'ResultStorage | None':
        """Get current result storage backend."""
        pass

    def store_results(self, options: CalculateOptions) -> None:
        """Manually push cached results to storage (auto-called by calculate if storage is set)."""
        pass
```

### CalculateOptions

```python
class CalculateOptions:
    compute_risk: bool = False        # Scope-level reverse pass
    trade_level_risk: bool = False    # Per-trade reverse pass (one per trade)
    trade_level: bool = True          # Cache per-trade prices
    store_sensitivities: bool = False # Store per-input sensitivities to ResultStorage (not just bucketed)
    calculation_id: int = 0          # User-provided calculation update ID, passed to ResultStorage
    scope_ids: ScopeIdArray | list[ScopeId] = []  # Filter to specific scopes (empty = all)
```

---

## Usage Example

```python
from aadc_ore import OREConfig, AADCPricingWorker, CalculateOptions

# ─────────────────────────────────────────────────────────────────
# 1. Configure
# ─────────────────────────────────────────────────────────────────

# Option A: From ore.xml
config = OREConfig.from_ore_xml("Input/ore.xml")
config.build()

# Option B: Individual config files
# config = OREConfig()
# config.load_market_config("Input/todaysmarket.xml")
# config.load_curve_config("Input/curveconfig.xml")
# config.load_conventions("Input/conventions.xml")
# config.load_pricing_engine("Input/pricingengine.xml")
# config.load_market_data("Input/market.csv")
# config.set_asof_date(Date(15, 1, 2024))
# config.set_base_currency("USD")
# config.build()

# Option C: From existing OREApp
# ore_app = OREApp("ore.xml")
# ore_app.run()
# config = OREConfig.from_ore_app(ore_app)

# ─────────────────────────────────────────────────────────────────
# 2. Create worker (DEFAULT scope ID=0 is auto-created)
# ─────────────────────────────────────────────────────────────────
worker = AADCPricingWorker(config)

# ─────────────────────────────────────────────────────────────────
# 3. Register aggregation scopes BEFORE adding trades
# ─────────────────────────────────────────────────────────────────
desk_rates = worker.register_aggregation_scope("desk_rates")
desk_fx = worker.register_aggregation_scope("desk_fx")
total = worker.register_aggregation_scope("total")

# ─────────────────────────────────────────────────────────────────
# 4. Add trades with scope assignment (FROZEN at add time)
# ─────────────────────────────────────────────────────────────────

# Simple: add to DEFAULT scope
trade_ids = worker.add_trades(some_xml)

# Add to specific scopes
trade_ids = worker.add_trades(trades_xml, scope_ids=[desk_rates, total])

# ─────────────────────────────────────────────────────────────────
# 5. Calculate prices only
# ─────────────────────────────────────────────────────────────────
worker.calculate()

trade_ids = worker.get_all_trade_ids()
prices = worker.get_prices()           # parallel to trade_ids
for tid, npv in zip(trade_ids, prices):
    print(f"{worker.get_trade_string_id(tid)}: {npv:,.2f}")

scope_ids = worker.get_all_scope_ids()
scope_prices = worker.get_prices_by_scope()  # parallel to scope_ids
for sid, total in zip(scope_ids, scope_prices):
    print(f"Scope {worker.get_scope_string_id(sid)}: {total:,.2f}")

# ─────────────────────────────────────────────────────────────────
# 6. Calculate with scope-level risk
# ─────────────────────────────────────────────────────────────────
opts = CalculateOptions()
opts.compute_risk = True
worker.calculate(opts)

sensi_ids = worker.get_sensitivity_ids_for_scope(desk_rates)
sensi_vals = worker.get_scope_sensitivity_values(desk_rates)  # parallel
for sid, val in zip(sensi_ids, sensi_vals):
    print(f"  {worker.get_sensitivity_name(sid)}: {val:.6f}")

# Bucketed risk (if buckets registered)
bucket_ids = worker.get_scope_bucket_ids(desk_rates)
bucket_vals = worker.get_scope_bucket_values(desk_rates)  # parallel
for bid, val in zip(bucket_ids, bucket_vals):
    print(f"  Bucket {bid.value}: {val:.2f}")

# ─────────────────────────────────────────────────────────────────
# 7. Calculate with per-trade risk
# ─────────────────────────────────────────────────────────────────
opts.trade_level_risk = True
worker.calculate(opts)

for tid in trade_ids:
    sensi_ids = worker.get_sensitivity_ids_for_trade(tid)
    sensi_vals = worker.get_trade_sensitivity_values(tid)  # parallel
    print(f"Trade {tid.value}:")
    for sid, val in zip(sensi_ids, sensi_vals):
        print(f"  {worker.get_sensitivity_name(sid)}: {val:.6f}")

# ─────────────────────────────────────────────────────────────────
# 8. Incremental operations
# ─────────────────────────────────────────────────────────────────

# Add more trades
more_ids = worker.add_trades(more_xml, scope_ids=[desk_fx, total])

# Cancel a trade (weight = 0, no re-recording)
worker.cancel_trades([trade_ids[0]])

# Update market data
worker.set_market_data(new_values)  # parallel to get_market_input_ids()
# Or partial update:
worker.update_market_data([input_id], [new_value])

# Recalculate
worker.calculate(opts)

# Scope filter: only calculate specific scopes
opts.scope_ids = [desk_rates]
worker.calculate(opts)
```

---

## Implementation Notes

### Market Input Types and Conversion

Each market input has a type that determines how user values are converted:

**DiscountFactor** (from yield curves):
- Recording: `DF(t)` captured as AADC input with time-to-maturity `t`
- User value: zero rate `r = -ln(DF) / t` (continuously compounded)
- Conversion: `DF = exp(-r * t)`
- Sensitivity: chain rule applied: `dNPV/dr = dNPV/dDF * (-t * DF)`

**Quote** (FX rates, volatilities):
- User value: raw value, no conversion
- Sensitivity: direct `dNPV/dQuote`

**Fixing** (index fixings):
- User value: raw value, no conversion
- Sensitivity: direct `dNPV/dFixing`

### Kernel Recording

When `add_trades()` is called:
1. Parse trades from XML (via PortfolioParserT)
2. Build trade instruments (via PortfolioParserT)
3. Record AADC kernel (via KernelRecorderT) - DFs/FX automatically marked as inputs
4. Store kernel and register trades with scope assignments
5. Consolidate market inputs across kernels

### Trade Cancellation

Trades are cancelled by setting `weight = 0` in the kernel's `trade_weights` vector. The kernel is not re-recorded - cancelled trades contribute zero to forward and reverse passes.

### Scope Aggregation

Scope membership is **frozen at add time**. This enables:
- Efficient pre-computation of scope aggregation structures
- No dynamic re-indexing when computing scope prices
- Predictable behavior

Default scope (ID=0) always exists. If no scope_ids provided to add_trades(), trades go to DEFAULT.

### Sensitivity vs Bucket

**Sensitivities** (fine-grained, 1:1 with market inputs):
- Auto-created during `add_trades()` as market inputs are discovered
- Or pre-registered with user-provided IDs for custom ordering

**Buckets** (aggregated risk factors):
- User-registered with `register_bucket()` / `register_bucket_with_id()`
- Many-to-many mapping from sensitivities via `map_sensitivity_to_bucket()`
- Bucket values are post-processed from sensitivity values

### ResultStorage

Pluggable storage backend for calculation results. Set via `set_result_storage()` on the worker. When set, `calculate()` automatically calls `storeResults()` at the end, pushing results to the storage backend.

**Data layout:**
- **Scope-level data** is keyed by `ScopeId` (aggregation scope)
- **Trade-level data** is grouped by **kernel pack** (not by scope). Pack ID = kernel index (sequential: 0, 1, 2, ...). Each `addTrades()` call creates one kernel/pack.
- **Trade mapping** (`registerTradePack`): persists TradeId → (packId, indexInPack) at `addTrades()` time, allowing GUI to locate a trade's row in the pack matrix

**Abstract interface** (`ResultStorage`):
- `beginStore(calculationId)` / `endStore()` — lifecycle hooks (called at start/end of store cycle; `calculationId` from `CalculateOptions`)
- `storeTimings(calcStartMs, pricingEndMs)` — called before `endStore()` with epoch-ms timestamps from `calculate()`
- `registerTradePack(packId, tradeIds)` — called during `addTrades()` to persist trade→pack mapping (default no-op)
- `storeScopeNpv(scopeId, npv)` — per-scope NPV
- `storeScopeBucketedSensitivities(scopeId, bucketIds, values)` — per-scope bucketed risk
- `storeScopeSensitivities(scopeId, sensitivityIds, values)` — per-scope per-input sensitivities (only when `store_sensitivities=True`)
- `storeTradeNpvs(packId, tradeIds, npvs)` — per-trade NPVs grouped by kernel pack
- `storeTradeBucketedSensitivities(packId, tradeIds, bucketIds, riskMatrix)` — per-trade bucketed risk matrix (row-major), grouped by kernel pack
- `storeTradeSensitivities(packId, tradeIds, sensitivityIds, riskMatrix)` — per-trade sensitivity matrix (only when `store_sensitivities=True`), grouped by kernel pack

**InMemoryResultStorage** — stores results in internal maps with read-back accessors:

```python
class InMemoryResultStorage(ResultStorage):
    # Per-scope read-back
    def get_scope_npv(self, scope_id: ScopeId) -> float: ...
    def get_scope_bucket_ids(self, scope_id: ScopeId) -> BucketIdArray: ...
    def get_scope_bucket_values(self, scope_id: ScopeId) -> np.ndarray[np.float64]: ...
    def has_scope_sensitivities(self, scope_id: ScopeId) -> bool: ...
    def get_scope_sensitivity_ids(self, scope_id: ScopeId) -> SensitivityIdArray: ...
    def get_scope_sensitivity_values(self, scope_id: ScopeId) -> np.ndarray[np.float64]: ...

    # Per-pack trade group read-back (packId = kernel index)
    def get_trade_pack_ids(self) -> list[int]: ...
    def get_trade_ids(self, pack_id: int) -> TradeIdArray: ...
    def get_trade_npvs(self, pack_id: int) -> np.ndarray[np.float64]: ...
    def get_trade_bucket_ids(self, pack_id: int) -> BucketIdArray: ...
    def get_trade_bucketed_sensitivities(self, pack_id: int) -> np.ndarray[np.float64]: ...
    def get_trade_bucketed_sensitivity_cols(self, pack_id: int) -> int: ...
    def has_trade_sensitivities(self, pack_id: int) -> bool: ...
    def get_trade_sensitivity_ids(self, pack_id: int) -> SensitivityIdArray: ...
    def get_trade_sensitivities(self, pack_id: int) -> np.ndarray[np.float64]: ...

    # Trade pack registration mapping read-back
    def get_registered_pack_ids(self) -> list[int]: ...
    def get_registered_pack_trade_ids(self, pack_id: int) -> TradeIdArray: ...
    def get_trade_pack_id(self, trade_id: TradeId) -> int: ...
    def get_trade_index_in_pack(self, trade_id: TradeId) -> int: ...

    # Query
    def get_stored_scope_ids(self) -> ScopeIdArray: ...
```

**`storeResults()` flow:**
1. `beginStore(calculationId)` — InMemoryResultStorage stores the ID and clears previous results
2. For each target scope: store NPV, bucketed sensitivities (if `computeRisk`), per-input sensitivities (if `storeSensitivities`)
3. For each kernel pack with active trades in target scopes: store trade NPVs (if `tradeLevel`), trade bucketed risk matrix (if `tradeLevelRisk`), trade sensitivity matrix (if `storeSensitivities`)
4. `endStore()`

**`CalculateOptions.store_sensitivities`:** Controls whether per-input (fine-grained) sensitivities are stored. Default is `False` — only bucketed sensitivities are stored. Set to `True` to also store the raw per-input sensitivities.

### HazelcastResultStorage

Header-only backend (`core/HazelcastResultStorage.hpp`) that pushes results to a Hazelcast cluster for GUI consumption. Built only when `cmake -DBUILD_HAZELCAST=ON`.

**Configuration:**
```cpp
HazelcastResultStorage::Config config;
config.clusterName = "liverisk-cluster";  // Hazelcast cluster name
config.address = "127.0.0.1";            // Server address
config.port = 5701;                       // Server port
config.mapName = "risk_results";          // IMap name
```

**Key layout in Hazelcast IMap:**

| Key | Value (binary) | When written |
|-----|----------------|--------------|
| `CalculationId` | `[int64 calculationId]` | Every `endStore()` |
| `Scope:{scopeId}:pricing` | `[double npv]` | Every store cycle |
| `Scope:{scopeId}:risk` | `[int32 numBuckets][int64 bucketId_0]...[double val_0]...` | When `computeRisk=True` |
| `Scope:{scopeId}:sensitivities` | `[int32 numSensi][int64 sensiId_0]...[double val_0]...` | When `storeSensitivities=True` |
| `Trade:{packId}:pricing` | `[int32 numTrades][int64 tradeId_0]...[double npv_0]...` | When `tradeLevel=True` |
| `Trade:{packId}:risk` | `[int32 numTrades][int32 numBuckets][int64 tradeId_0]...[int64 bucketId_0]...[double matrix...]` | When `tradeLevelRisk=True` |
| `Trade:{packId}:sensitivities` | `[int32 numTrades][int32 numSensi][int64 tradeId_0]...[int64 sensiId_0]...[double matrix...]` | When `storeSensitivities=True` |
| `TradeMapping` | `[int32 numEntries][int64 tradeId][int64 packId][int32 indexInPack]...` | On `addTrades()` (immediate) |
| `Meta:Timings` | JSON: `{"calcStartMs":…,"pricingEndMs":…,"pushEndMs":…}` | After `endStore()` batch flush |

**End-to-End Latency Instrumentation:**

`calculate()` records `calcStartMs` (method entry) and `pricingEndMs` (after forward+reverse+result assembly). These are passed to `ResultStorage::storeTimings()` before `endStore()`. `HazelcastResultStorage::endStore()` measures the `put_all()` duration and writes a `Meta:Timings` JSON entry with all three C++ timestamps. The dashboard reads this entry, appends `pullEndMs`/`wsSendMs`, and the browser computes per-stage deltas (Pricing, HC Push, HC Pull, WS Transport, Total).

**Batching:** All store calls during a calculation cycle accumulate into an internal batch. `endStore()` flushes everything via `put_all()` in one network round-trip. `registerTradePack()` writes immediately (outside calculation cycle).

**Build:**
```bash
cmake .. -DBUILD_HAZELCAST=ON && ninja
# Integration test (requires running Hazelcast server):
LD_LIBRARY_PATH=../3rdparty/AADC-Demo/aadc/lib ./mock/aadc-liverisk-hazelcast-test
```
