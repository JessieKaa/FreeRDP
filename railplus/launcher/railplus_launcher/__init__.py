"""User-space launcher for FreeRDP RailPlus sessions.

The launcher only ever builds an xfreerdp3 command line from a strictly
validated JSON profile. No arbitrary argument passing, no stored credentials.
"""

__all__ = ["__version__"]
__version__ = "1.0.0"
