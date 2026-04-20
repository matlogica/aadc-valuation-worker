"""
Demo worker — pumps live risk data to Hazelcast via C++ HazelcastResultStorage.

Usage:
    LD_LIBRARY_PATH=../3rdparty/AADC-Demo/aadc/lib PYTHONPATH=../build/python \
        python3 demo_worker.py [--interval 2] [--map liverisk_test]
"""

import argparse
import math
import random
import time
import sys

import numpy as np

from aadc_mock_pricing import (
    AADCMockPricingWorker,
    MockConfig,
    CalculateOptions,
    BucketId,
    MarketInputId,
    ScopeId,
)

# Try importing HazelcastConfig/HazelcastResultStorage (only available with BUILD_HAZELCAST)
try:
    from aadc_mock_pricing import HazelcastConfig, HazelcastResultStorage
except ImportError:
    print("ERROR: aadc_mock_pricing was not built with BUILD_HAZELCAST=ON")
    sys.exit(1)


def main():
    parser = argparse.ArgumentParser(description="AADC LiveRisk demo worker")
    parser.add_argument("--interval", type=float, default=2.0, help="Seconds between recalculations")
    parser.add_argument("--map", type=str, default="liverisk_test", help="Hazelcast map name")
    parser.add_argument("--cluster", type=str, default="liverisk-cluster", help="Hazelcast cluster name")
    parser.add_argument("--address", type=str, default="127.0.0.1", help="Hazelcast address")
    parser.add_argument("--port", type=int, default=5701, help="Hazelcast port")
    args = parser.parse_args()

    # --- Setup worker ---
    config = MockConfig()
    config.build()
    worker = AADCMockPricingWorker(config)

    # --- Connect Hazelcast storage ---
    hz_config = HazelcastConfig()
    hz_config.cluster_name = args.cluster
    hz_config.address = args.address
    hz_config.port = args.port
    hz_config.map_name = args.map
    storage = HazelcastResultStorage(hz_config)
    worker.set_result_storage(storage)

    # --- Register scopes ---
    scope_all = worker.get_default_scope_id()       # ScopeId(0) = DEFAULT
    scope_a = worker.register_aggregation_scope("DESK_A")
    scope_b = worker.register_aggregation_scope("DESK_B")

    # --- Register buckets ---
    worker.register_bucket_with_id("DiscountCurve/USD/1Y", BucketId(100))
    worker.register_bucket_with_id("DiscountCurve/USD/2Y", BucketId(101))
    worker.register_bucket_with_id("DiscountCurve/USD/3Y", BucketId(102))
    worker.register_bucket_with_id("DiscountCurve/USD/4Y", BucketId(103))
    worker.register_bucket_with_id("DiscountCurve/USD/5Y", BucketId(104))
    worker.register_bucket_with_id("FX/EURUSD", BucketId(200))

    # --- Add trades ---
    # DESK_A: 3 USD swaps
    desk_a_trades = worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:Swap:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T3:Swap:500000:0.03:USD-SOFR::15-Jan-2024:13-Jan-2029",
        [scope_all, scope_a],
    )
    print(f"DESK_A trades: {desk_a_trades}")

    # DESK_B: 2 trades (swap + FxFwd)
    desk_b_trades = worker.add_trades(
        "T4:Swap:1500000:0.045:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T5:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025",
        [scope_all, scope_b],
    )
    print(f"DESK_B trades: {desk_b_trades}")

    # --- Map sensitivities to buckets ---
    market_ids = worker.get_market_input_ids()
    sensi_names = [worker.get_market_input_name(MarketInputId(int(mid))) for mid in market_ids]
    print(f"Market inputs ({len(sensi_names)}): {sensi_names}")

    for sname in sensi_names:
        if sname.startswith("FX/"):
            worker.map_sensitivity_to_bucket_by_name(sname, "FX/EURUSD")
        elif "45671" in sname:
            worker.map_sensitivity_to_bucket_by_name(sname, "DiscountCurve/USD/1Y")
        elif "46036" in sname:
            worker.map_sensitivity_to_bucket_by_name(sname, "DiscountCurve/USD/2Y")
        elif "46401" in sname:
            worker.map_sensitivity_to_bucket_by_name(sname, "DiscountCurve/USD/3Y")
        elif "46766" in sname:
            worker.map_sensitivity_to_bucket_by_name(sname, "DiscountCurve/USD/4Y")
        elif "47131" in sname:
            worker.map_sensitivity_to_bucket_by_name(sname, "DiscountCurve/USD/5Y")

    print(f"Sensitivities: {worker.sensitivity_count()}, Buckets: {worker.bucket_count()}")

    # --- Calculate options ---
    opts = CalculateOptions()
    opts.compute_risk = True
    opts.trade_level_risk = True
    opts.trade_level = True

    # --- Main loop ---
    calc_id = 0
    base_rate = 0.03
    base_fx = 1.10
    print(f"\nStarting live risk loop (interval={args.interval}s, map={args.map})")
    print("Press Ctrl+C to stop.\n")

    try:
        while True:
            # Bump market data
            rate_bump = random.gauss(0, 0.001)  # ~10bp vol
            fx_bump = random.gauss(0, 0.005)    # ~50pip vol
            current_rate = base_rate + rate_bump
            current_fx = base_fx + fx_bump

            # Update market data via updateMarketData (by MarketInputId)
            ids_arr = market_ids.astype(np.int64)
            vals = np.empty(len(ids_arr), dtype=np.float64)
            for i, raw_mid in enumerate(ids_arr):
                name = worker.get_market_input_name(MarketInputId(int(raw_mid)))
                if name.startswith("FX/"):
                    vals[i] = current_fx
                else:
                    vals[i] = current_rate
            worker.update_market_data(ids_arr, vals)

            calc_id += 1
            opts.calculation_id = calc_id
            worker.calculate(opts)

            # Print summary
            npv_all = worker.get_price_by_scope(scope_all)
            npv_a = worker.get_price_by_scope(scope_a)
            npv_b = worker.get_price_by_scope(scope_b)
            print(f"[{calc_id:4d}] rate={current_rate:.4f} fx={current_fx:.4f} "
                  f"| ALL={npv_all:>12,.0f} DESK_A={npv_a:>12,.0f} DESK_B={npv_b:>12,.0f}")

            time.sleep(args.interval)

    except KeyboardInterrupt:
        print("\nStopped.")


if __name__ == "__main__":
    main()
