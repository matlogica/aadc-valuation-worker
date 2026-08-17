# AADC Valuation Worker

Pricing engine for trade management, MTM calculation, risk computation **and
cashflow reporting**, using AADC (Automatic Adjoint Differentiation in C++).

This repository is the **backend-neutral core** plus a self-contained **mock
backend**. A pricing library plugs in by satisfying one small C++20 concept; the
grouping, sign conventions, aggregation and result sink live here once and are
not reimplemented per backend. The ORE backend lives in
[`aadc-valuation-worker-ore`](https://github.com/matlogica/aadc-valuation-worker-ore).

## Prerequisites

**The aadc-ng SDK is a separate download.** It is not vendored in this
repository — see <https://matlogica.com>. Unpack it and note the path; it must
contain `include/aadcNG/aadcNG.h` and `lib/libaadc-ng.so`.

> The PyPI package `aadc` is **not** this. That wheel ships the Python module,
> the runtime `.so` and one capsule header. It has no C++ headers and no CMake
> config, so a C++ client cannot build against it.

Also needed: C++20 compiler, CMake ≥ 3.20, Ninja, Python 3.

## Quick Start

```bash
# 1. Clone and init submodules (pybind11, googletest — public repos)
git clone --recursive https://github.com/matlogica/aadc-valuation-worker.git
cd aadc-valuation-worker
./get_dependencies.sh

# 2. Point at the aadc-ng SDK. If you have a registry URL:
#      AADCNG_SDK_BASE=<base-url> ./GET-SDK.sh 2.3.0
#    otherwise just use your unpacked copy directly.
SDK=/path/to/aadc-ng-sdk

# 3. Build
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$SDK"
ninja -C build

# 4. Test
export LD_LIBRARY_PATH="$SDK/lib"
./build/mock/aadc-valuation-aadc-mock-test-suite        # 44 tests
./build/mock/aadc-valuation-result-storage-test-suite   # 18 tests
PYTHONPATH=build/python python3 -m pytest python/ -q    # 63 tests
```

`CMAKE_PREFIX_PATH` lets `find_package(aadcNG CONFIG)` resolve
`aadcNG::aadc-ng`; no include or lib path is set by hand.

## Python usage — price, risk and cashflows off one recording

```python
from aadc_valuation_worker import (AADCMockValuationWorker, MockConfig,
                                   CalculateOptions, CashflowDetail, FlowAmountField)
import numpy as np

cfg = MockConfig(); cfg.build()
w = AADCMockValuationWorker(cfg)

# RECORD-TIME switch: flow amounts are marked as AADC outputs while the tape is
# being recorded, so it cannot be turned on after add_trades().
w.set_record_cashflows(True)

scope = w.register_aggregation_scope("DESK_A")
ids = w.add_trades("F1:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", [scope])

opts = CalculateOptions()
opts.compute_risk = True
opts.cashflow_detail = CashflowDetail.PER_FLOW
w.calculate(opts)

npv   = w.get_price_by_scope(scope)
flows = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE))
assert abs(flows.sum() - npv) < 1e-9        # the report reconciles to the price
```

A market tick re-reads flow amounts **from the tape replay** rather than
re-pricing:

```python
w.set_market_data(np.array(w.get_market_data()) * 1.10)
w.calculate(opts)                            # flows refresh, still reconcile
```

Flows are marked as outputs but deliberately **not differentiated** — the
reverse pass never seeds them, so reverse cost is unchanged and there are no
per-flow sensitivities.

### Cashflow tutorial

```bash
./notebooks/run_tutorial.sh          # headless, 12 sections
./notebooks/run_tutorial.sh --lab    # JupyterLab on :8700
```

## Checking the tape is honest

The report rests on one invariant: an amount must be a live function of the
market, and a branch on an active value must not be frozen at record time. Both
failures are **silent** — a frozen amount reconciles at t0 and drifts on later
ticks; a frozen branch replays the recorded path under a bumped market, so the
sensitivity is wrong while every value still looks plausible.

```python
w.passive_conversion_count()      # 0 == nothing live was pinned
w.passive_conversion_locations()  # file:line:col, kind, count — where, if not
```

Two readings that are easy to invert: warnings aggregate **per site** (a count of
1 over a 200-trade book is one location hit 200 times), and a count of 0 means
nothing *live* was stripped — not that `AAD_PASSIVE` is absent from the pricer.

`PartialCoverage` on an aggregate marks a report whose flow set is not guaranteed
to match what the NPV contains (a past-flow filter, a per-trade cap, or a failed
extraction), so an expected mismatch is distinguishable from a bug.

## For client backends (ORE, etc.)

```bash
git submodule add https://github.com/matlogica/aadc-valuation-worker.git \
                  3rdparty/aadc-valuation-worker
```

```cmake
add_subdirectory(3rdparty/aadc-valuation-worker)
# targets can now link aadc_valuation_core
```

A backend satisfies `CashflowBackend` in `core/CashflowBackend.hpp`: per-row
metadata, one `readFlowValue(row, field)`, its capabilities, and two honesty
accessors. Everything above that — grouping, the gross/net split, aggregation,
the sink — is shared. Flow types are **backend-bound**: the worker groups a
backend's vocabulary without interpreting it.
