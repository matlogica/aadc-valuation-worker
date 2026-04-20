# AADC Valuation Worker - Core

## Project Structure

### core/ - Template headers (no .cpp files)
- `CommonTypes.hpp` - Shared types (MarketInputType, TradeInfo, ScopeInfo)
- `Types.hpp` - AADC-dependent types (KernelMarketInput, AADCKernel)
- `TradeRegistry.hpp` - Trade management (register, cancel, restore)
- `ScopeRegistry.hpp` - Scope/aggregation group management
- `MarketInputRegistry.hpp` - Market input management with DF conversion
- `SensitivityRegistry.hpp` - Fine-grained + bucketed sensitivities
- `KernelManager.hpp` - AADC kernel storage and execution
- `AADCPricingWorkerT.hpp` - Main template class
- `ResultStorage.hpp` - Abstract interface + InMemoryResultStorage
- `HazelcastResultStorage.hpp` - Hazelcast backend (BUILD_HAZELCAST=ON)

### mock/ - Mock implementations and tests
- `MockPricingWorker.hpp` / `AADCMockPricingWorker.hpp` - Type aliases
- `test_aadc_mock_pricing.cpp` - 33 tests with real AADC recording
- `test_result_storage.cpp` - 11 tests for ResultStorage

### python/ - Python bindings (pybind11)
- Module name: `aadc_valuation_worker`
- Classes: `AADCMockValuationWorker`, `MockConfig`

## Build and Test

```
./get_dependencies.sh    # download AADC SDK (first time)
mkdir build && cd build
cmake ..
make

# C++ tests
LD_LIBRARY_PATH=../3rdparty/aadc/lib ./mock/aadc-valuation-aadc-mock-test-suite
LD_LIBRARY_PATH=../3rdparty/aadc/lib ./mock/aadc-valuation-result-storage-test-suite

# Python tests
LD_LIBRARY_PATH=../3rdparty/aadc/lib PYTHONPATH=python python3 -m pytest ../python/ -v
```

## Client repos consume this via git submodule + add_subdirectory
