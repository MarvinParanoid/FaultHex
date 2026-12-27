import sys
from pathlib import Path

# In your project, copy faulthex.py and pytest_faulthex.py instead.
sys.path.insert(0, str(Path(__file__).parents[3] / "helpers" / "python"))
pytest_plugins = ["pytest_faulthex"]
