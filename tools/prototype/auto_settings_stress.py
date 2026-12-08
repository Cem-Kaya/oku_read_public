"""Replay Auto/Settings cancellation drain on an already isolated desktop.

Run through oku_read_desktop_host methods mode and the shared GPU lease.
Uses synthetic protocol fixtures; no capture, physical input or owner data.
"""
import argparse
import os
from pathlib import Path
from native_runtime_test import run

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', type=Path, required=True)
    parser.add_argument('--iterations', type=int, default=300)
    args = parser.parse_args()
    if not 1 <= args.iterations <= 1000:
        parser.error('iterations must be between 1 and 1000')
    os.environ['OKUREAD_SETTINGS_STRESS_ITERATIONS'] = str(args.iterations)
    raise SystemExit(run(args.directory, 'auto_settings_drain'))
