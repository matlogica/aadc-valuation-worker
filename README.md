# AADC Valuation Worker

Pricing engine for trade management, MTM calculation, and risk computation using AADC (Automatic Adjoint Differentiation in C++).

## Quick Start

```bash
# 1. Clone with submodules
git clone --recursive <repo-url>
cd aadc-valuation-worker

# 2. Download AADC SDK
export AADC_DOWNLOAD_URL="<your-aadc-url>"
./get_dependencies.sh

# 3. Build
mkdir build && cd build
cmake ..
make

# 4. Run tests
LD_LIBRARY_PATH=../3rdparty/aadc/lib ./mock/aadc-valuation-aadc-mock-test-suite
```

## Python Usage

```python
from aadc_valuation_worker import AADCMockValuationWorker, MockConfig, CalculateOptions
import numpy as np

config = MockConfig()
config.build()
worker = AADCMockValuationWorker(config)

# Add trades
scope = worker.register_aggregation_scope("DESK_A")
trade_ids = worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [scope])

# Set market data and calculate
market_ids = worker.get_market_input_ids()
worker.set_market_data(market_ids, np.full(len(market_ids), 0.03))

opts = CalculateOptions()
opts.compute_risk = True
worker.calculate(opts)

prices = worker.get_prices()
```

## For Client Backends (ORE, etc.)

Add this repo as a git submodule:
```bash
git submodule add <core-repo-url> 3rdparty/aadc-valuation-worker
```

In your CMakeLists.txt:
```cmake
add_subdirectory(3rdparty/aadc-valuation-worker)
# Your targets can now link against aadc_valuation_core
```
