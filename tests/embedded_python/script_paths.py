"""Source paths shared by pytest and the standalone catalog generator."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "plugins/python/scripts"
