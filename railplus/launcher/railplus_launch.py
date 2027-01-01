#!/usr/bin/env python3
"""Executable entry point for the RailPlus user-space launcher."""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

from railplus_launcher.cli import main  # noqa: E402

if __name__ == "__main__":
    raise SystemExit(main())
