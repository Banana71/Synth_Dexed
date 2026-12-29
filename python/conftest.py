"""Make the Synth_Dexed_Demo package importable for the test suite.

The python package lives in python/Synth_Dexed_Demo (with the pybind11
extension built inside it); pytest must find it from any working
directory, so the python/ directory is added to sys.path here.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
