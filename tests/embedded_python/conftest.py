"""Import the plugin scripts directly without an installed editor."""
import sys

from script_paths import SCRIPTS

sys.path.insert(0, str(SCRIPTS))
