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

Ported from the AADC 1.x SDK to **aadc-ng** (source tree, C++20). aadc-ng is
not downloaded — point CMake at a checkout.

```
./get_dependencies.sh          # init pybind11 + googletest submodules
./GET-SDK.sh                   # fetch the aadc-ng C++ SDK (default 2.3.0)
mkdir build && cd build
cmake .. -G Ninja -DCMAKE_PREFIX_PATH=../../aadc-ng-sdk    # released SDK
# or, against a source checkout:
#   cmake .. -G Ninja -DAADCNG_ROOT=/path/to/aadc-ng
ninja

export LD_LIBRARY_PATH=../../aadc-ng-sdk/lib   # or <aadc-ng>/build-shared-cxx20

# C++ tests
./mock/aadc-valuation-aadc-mock-test-suite       # 33 tests
./mock/aadc-valuation-result-storage-test-suite  # 11 tests

# Python tests
PYTHONPATH=build/python python3 -m pytest ../python/ -v   # 26 tests
```

## Which aadc-ng artefact to build against

Two different packages share the name and only one works for a C++ client:

| package | contains | usable for C++? |
|---|---|---|
| generic `aadc-ng-sdk` | `include/aadcNG/*.h` (31), `lib/libaadc-ng.so`, `share/aadcNG/cmake/aadcNGConfig.cmake` | **yes** |
| PyPI `aadc` wheel | Python module, runtime `.so`, one capsule header (`ng_capsule.h`) | **no** -- no C++ headers, no CMake config |

The wheel's `ng_capsule.h` is the C API other *Python* extensions use (QuantLib-SWIG
maps `Real` onto it); it is not the C++ surface. `GET-SDK.sh` fetches the right one.

With the SDK, `find_package(aadcNG CONFIG)` finds `aadcNG::aadc-ng` and no paths
need setting by hand. Note a dev BUILD TREE exports `aadcNGConfig.cmake` but NOT
that imported target, which is why the CMake guard tests both.

## aadc-ng port notes

- `KernelRunner` is gone (aadc-ng #332). `AADCFunctions` is itself the replay
  drive: `aadcFunc->forward(*workspace)` / `->reverse(*workspace)`. The
  per-block state the runner held now lives on the workspace.
- `AADCFunctions` is no longer templated on an mm element type; the workspace
  takes a backend DESCRIPTOR (`aadcNG::AADCScalarF64`), not an element type.
- Writes go through `ws->setVal(handle, v)`, not `valp(h)[0] = v` — `valp` is a
  dirty-ledger-untracked write returning a view at the natural width.
- Adjoint seeding goes through `ws->setDiff(h, v)`, not `diffp(h)[0] = v`: the
  reverse walk is FLAG-GATED, and a raw plane write leaves the live bit clear
  so the walker propagates nothing.
- Storage is PER-BANK. A fully-passive output interns as a constants-pool c-ref
  whose bank has no plane; `diffp()` returns nullptr there. Guard every handle
  with `aadcNG::detail::bankHasDiff(h.varIdx() & 0xF)` before reading or seeding.
- `markAsInput()` / `markAsOutput()` take no name argument.
- The active double is `idoubleNG` (`mock/AADCMockPricing.hpp` aliases it to
  `idouble` so the pricing math reads unchanged).
- The Python bindings pre-define `AADCNG_ICOMPLEX_NG_H` to suppress
  `icomplexNG.h`: its inline `operator==` composes two `iboolNG` with `&&`,
  which needs the deliberately-deleted `iboolNG::operator bool`.

## Client repos consume this via git submodule + add_subdirectory
