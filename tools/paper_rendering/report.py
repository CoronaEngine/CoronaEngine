"""Package the rendered PNGs and measured CSV files into one offline web page.

No network access, package installation, EXR decoder or JavaScript framework is
required. Keep the raw frame inputs and binary lookup tables out of the page.
"""
import argparse
import base64
import csv
import json
from pathlib import Path


def table(path):
    if not path.exists():
        return []
    with path.open(newline="", encoding="utf-8-sig") as f:
        return list(csv.DictReader(f))


def report(root, output, official=None, notes=None):
    images = {}
    for name in ("sky", "mob", "engine", "sdk"):
        for image in sorted((root/name).rglob("*.png")):
            key = image.relative_to(root).with_suffix("").as_posix()
            images[key] = "data:image/png;base64," + base64.b64encode(image.read_bytes()).decode("ascii")
    for needed in ("sky/day", "sky/sunset", "mob/arcade/I", "mob/rotor/E", "mob/railings/SR"):
        if needed not in images:
            raise ValueError(f"Missing {needed}.png. Run corona_paper_demo --demo first.")
    videos = {}
    for name in ("motion", "sky"):
        file = root/"video"/(name+".mp4")
        if file.exists():
            videos[name] = "data:video/mp4;base64," + base64.b64encode(file.read_bytes()).decode("ascii")
    data = {
        "videos": videos,
        "long": table(root/"mob/long_metrics.csv"),
        "images": images,
        "stills": table(root/"mob/linear_metrics.csv"),
        "sequence": table(root/"mob/sequence_metrics.csv"),
        "official": table(official/"mob/sequence_metrics.csv") if official else [],
        "sky": table(root/"sky/sky.csv"),
        "reference": table(root/"sky/reference.csv"),
        "times": table(root/"gpu_timings.csv"),
        "stages": table(root/"gpu_stages.csv"),
        "notes": json.loads(notes.read_text(encoding="utf-8-sig")) if notes else {},
    }
    blob = json.dumps(data, ensure_ascii=False, separators=(",", ":")).replace("<", "\\u003c")
    template = Path(__file__).with_name("report.html.in").read_text(encoding="utf-8")
    html = template.replace("__PAPER_DATA__", blob)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(html, encoding="utf-8")
    print(f"Wrote {output} with {len(images)} images")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("results", type=Path)
    p.add_argument("--output", type=Path)
    p.add_argument("--official", type=Path, help="separate --evaluate results with an externally supplied LUT")
    p.add_argument("--notes", type=Path, help="optional local validation facts, as a JSON object")
    args = p.parse_args()
    report(args.results, args.output or args.results/"report.html", args.official, args.notes)
