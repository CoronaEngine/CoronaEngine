"""Allow plugin tests run from the scripts directory to use checkout tools."""
import sys

from config.paths_config import get_engine_root

root = str(get_engine_root())
if root not in sys.path:
    sys.path.append(root)
