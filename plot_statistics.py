#!/usr/bin/env python3
"""Compare the fuzzer statistics of two runs (random-c vs resource-sharing).

Parses the statistics dumps emitted by 'hls-fuzzer --statistics' and draws, for
every shared metric, the two runs side by side as a normalized histogram (each
run scaled to a fraction of its own samples, so runs of different sizes are
directly comparable). Metrics covered:

  * II                      (per measured loop, all depths)
  * II                      (innermost loops only)
  * II by loop nesting depth (median II per depth-from-innermost, per run)
  * loop iteration count    (per measured loop activation window)
  * Sharing                 (operations shared per program)
  * channels stalled        (cycles of an average program)
  * channels backpressured  (cycles of an average program)
  * loops                   (natural loops per program)
  * max loop nesting depth  (per program)
  * back edges               (per program)
  * max fan-in (in-degree)  (per program)
  * max phi arity           (per program)

The statistics file is an additive log: the tool appends a full dump on every
heartbeat plus a final one tagged "===== Final statistics =====". Only that last
dump is read (or, if the run was hard-killed before printing it, the last
heartbeat dump).

Usage:
  plot_statistics.py RANDOM_C_LOG RESOURCE_SHARING_LOG [-o out.png] [--ii-max N]
                      [--iterations-max N]
"""

import argparse
import math
import re
from collections import Counter

import matplotlib.pyplot as plt
import numpy as np

# random-c = blue, resource-sharing = orange: validated categorical pair
# (CVD ΔE 96.7, both >= 3:1 on a light surface). Color follows the run.
COLORS = {"random-c": "#2a78d6", "resource-sharing": "#eb6834"}

# Ink tokens (never the series color) for text and chrome.
INK = "#0b0b0b"
INK_MUTED = "#52514e"
GRID = "#e6e5e2"
SURFACE = "#fcfcfb"

FINAL_MARKER = re.compile(r"=====\s*Final statistics\s*=====")
CAT_HEADER = re.compile(
    r"^(II|Sharing|Stalls|CFG Complexity|AST Statistics) \(gathered")
II_LINE = re.compile(r"^\s*II=([0-9]+(?:\.[0-9]+)?):\s*(\d+)\s*occurrence")
BY_DEPTH_HEADER = re.compile(r"^\s*by depth from innermost:\s*$")
DEPTH_SUBHEADER = re.compile(
    r"^\s*depth (\d+)(?: \(innermost\))? \(gathered over \d+ loops\):\s*$")
ITER_HEADER = re.compile(r"^\s*iteration count \(gathered over \d+ loops\):\s*$")
ITER_LINE = re.compile(r"^\s*iterations=(\d+):\s*(\d+)\s*occurrence")
SHARING_LINE = re.compile(r"^\s*(\d+) operation\(s\) shared:\s*(\d+)\s*program")
STALL_HEADER = re.compile(
    r"^Stalls \(gathered over (\d+) programs, (\d+) cycles\):")
STALL_SUBHEADER = re.compile(r"^\s*(stalled|backpressured) channels:\s*$")
STALL_LINE = re.compile(
    r"^\s*([0-9]+(?:\.[0-9]+)?)%:\s*([0-9]+(?:\.[0-9]+)?)%\s*of cycles")
CFG_SUBHEADER = re.compile(r"^  ([a-z].*):\s*$")
CFG_BIN = re.compile(r"^    (\d+):\s*(\d+)\s*program")

# The CFG sub-metrics, in the order they should be laid out.
CFG_METRICS = [
    "loops",
    "max loop nesting depth",
    "back edges",
    "max fan-in (in-degree)",
    "max phi arity",
]

# The two sub-metrics of the Stalls category, keyed as they are stored.
STALL_METRICS = ["Stalls stalled", "Stalls backpressured"]

# Width, in percentage points, of one stall histogram bar. StallStatistic
# reports an exact percentage per cycle, so the raw histogram has as many
# distinct keys as the design has channels; binning makes it plottable.
STALL_BIN_WIDTH = 10


def last_dump_lines(path):
    """Return the lines of the final (or last) statistics dump in 'path'."""
    with open(path) as f:
        lines = f.readlines()

    # Prefer the block after the last "Final statistics" marker; otherwise the
    # tail after the last heartbeat ("Current test rate:") line.
    start = None
    for i, line in enumerate(lines):
        if FINAL_MARKER.search(line):
            start = i + 1
    if start is None:
        for i, line in enumerate(lines):
            if "Current test rate:" in line:
                start = i + 1
    return lines[start:] if start is not None else lines


def parse_dump(path):
    """Parse one run's dump into (metrics, ii_by_depth, stall_totals).

    'metrics' maps metric_name -> Counter(value -> count) for the flat metrics
    (including the overall "II" histogram and the "Iterations" histogram).
    'ii_by_depth' maps depth-from-innermost (0 == innermost) -> Counter(II bin
    -> count), the nested breakdown IIStatistic prints under "by depth from
    innermost:". Integer-valued metrics keep their integer keys; II values are
    bucketed into width-1 bins centered on integers (1.12 -> 1). The stall
    metrics keep their exact float percentage keys and are binned at draw time;
    their values are the share of an average program's cycles (already weighted
    per program by StallStatistic, and so summing to 100), not cycle counts.
    'stall_totals' carries the run's program and cycle counts, which the shares
    no longer encode.
    """
    metrics = {name: Counter()
               for name in ["II", "Sharing", "Iterations",
                            *STALL_METRICS, *CFG_METRICS]}
    ii_by_depth = {}
    stall_totals = {"programs": 0, "cycles": 0}

    section = None  # "II" | "Sharing" | "Stalls" | "CFG" | "AST" | None
    cfg_metric = None
    stall_metric = None
    ii_mode = "total"  # "total" | "bydepth" | "iters" (only while section == "II")
    cur_depth = None
    for line in last_dump_lines(path):
        header = CAT_HEADER.match(line)
        if header:
            kind = header.group(1)
            totals = STALL_HEADER.match(line)
            if totals:
                stall_totals = {"programs": int(totals.group(1)),
                                "cycles": int(totals.group(2))}
            section = {"II": "II", "Sharing": "Sharing", "Stalls": "Stalls",
                       "CFG Complexity": "CFG"}.get(kind)
            cfg_metric = None
            stall_metric = None
            ii_mode, cur_depth = "total", None
            continue

        if section == "II":
            if BY_DEPTH_HEADER.match(line):
                ii_mode, cur_depth = "bydepth", None
                continue
            if ITER_HEADER.match(line):
                ii_mode, cur_depth = "iters", None
                continue
            d = DEPTH_SUBHEADER.match(line)
            if d:
                cur_depth = int(d.group(1))
                continue
            if ii_mode == "iters":
                m = ITER_LINE.match(line)
                if m:
                    metrics["Iterations"][int(m.group(1))] += int(m.group(2))
                continue
            m = II_LINE.match(line)
            if m:
                ii = math.floor(float(m.group(1)) + 0.5)
                count = int(m.group(2))
                if ii_mode == "bydepth" and cur_depth is not None:
                    ii_by_depth.setdefault(cur_depth, Counter())[ii] += count
                elif ii_mode == "total":
                    metrics["II"][ii] += count
        elif section == "Sharing":
            m = SHARING_LINE.match(line)
            if m:
                metrics["Sharing"][int(m.group(1))] += int(m.group(2))
        elif section == "Stalls":
            sub = STALL_SUBHEADER.match(line)
            if sub:
                stall_metric = f"Stalls {sub.group(1)}"
                continue
            m = STALL_LINE.match(line)
            if m and stall_metric is not None:
                metrics[stall_metric][float(m.group(1))] += float(m.group(2))
        elif section == "CFG":
            sub = CFG_SUBHEADER.match(line)
            if sub and sub.group(1) in CFG_METRICS:
                cfg_metric = sub.group(1)
                continue
            b = CFG_BIN.match(line)
            if b and cfg_metric is not None:
                metrics[cfg_metric][int(b.group(1))] += int(b.group(2))

    return metrics, ii_by_depth, stall_totals


def bin_percentages(counter, width=STALL_BIN_WIDTH):
    """Bin exact percentage keys into fixed-width bins keyed by their low edge.

    Every bin of the 0-100 range is materialized, including empty ones, so that
    a gap in the distribution is drawn as a gap rather than silently closed up.
    The 100% samples join the topmost bin, which therefore spans [90, 100]. A
    run with no stall data at all stays empty, so that a dump predating the
    Stalls category draws as "no data" rather than as ten empty bins.
    """
    if not counter:
        return Counter()
    binned = Counter({edge: 0 for edge in range(0, 100, width)})
    for percentage, count in counter.items():
        binned[min(int(percentage // width) * width, 100 - width)] += count
    return binned


def clip(counter, cutoff):
    """Pool all keys > 'cutoff' into a single overflow bucket at 'cutoff + 1'."""
    if cutoff is None:
        return counter
    out = Counter()
    for value, count in counter.items():
        out[value if value <= cutoff else cutoff + 1] += count
    return out


def median(counter):
    total = sum(counter.values())
    if total == 0:
        return None
    seen, target = 0, total / 2
    for value in sorted(counter):
        seen += counter[value]
        if seen >= target:
            return value
    return None


def draw_metric(ax, title, xlabel, data, cutoff=None, ylabel=False,
                show_median=True):
    """Grouped, self-normalized bars for one metric across both runs.

    'show_median' drops the median annotation, for metrics whose median would
    not be worth reading (see the stall panels).
    """
    series = {run: clip(counts, cutoff) for run, counts in data.items()}
    keys = sorted(set().union(*(c.keys() for c in series.values())))
    if not keys:
        ax.set_title(title, color=INK, fontsize=11, loc="left")
        ax.text(0.5, 0.5, "no data", ha="center", va="center",
                color=INK_MUTED, transform=ax.transAxes)
        ax.set_xticks([])
        ax.set_yticks([])
        return

    idx = np.arange(len(keys))
    width = 0.40
    offsets = {"random-c": -width / 2, "resource-sharing": +width / 2}
    for run in ("random-c", "resource-sharing"):
        counts = series[run]
        total = sum(counts.values()) or 1
        fracs = [100.0 * counts.get(k, 0) / total for k in keys]
        ax.bar(idx + offsets[run], fracs, width, color=COLORS[run],
               label=run, edgecolor=SURFACE, linewidth=0.8, zorder=3)

    labels = [(f"≥{cutoff + 1}" if cutoff is not None and k == cutoff + 1
               else str(k)) for k in keys]
    ax.set_xticks(idx)
    ax.set_xticklabels(labels, fontsize=8, color=INK_MUTED)
    ax.set_title(title, color=INK, fontsize=11, loc="left", pad=8)
    ax.set_xlabel(xlabel, color=INK_MUTED, fontsize=9)

    # Direct median annotation (ink text, not a series color).
    if show_median:
        meds = []
        for run in ("random-c", "resource-sharing"):
            m = median(data[run])
            meds.append(f"{'rc' if run == 'random-c' else 'rs'} med "
                        f"{m if m is not None else '–'}")
        ax.text(0.98, 0.94, "   ".join(meds), transform=ax.transAxes,
                ha="right", va="top", fontsize=8, color=INK_MUTED)

    if ylabel:
        ax.set_ylabel("share of run (%)", color=INK_MUTED, fontsize=9)
    ax.grid(axis="y", color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for spine in ("top", "right"):
        ax.spines[spine].set_visible(False)
    for spine in ("left", "bottom"):
        ax.spines[spine].set_color(GRID)
    ax.tick_params(colors=INK_MUTED, length=0)
    ax.margins(x=0.02)


def draw_ii_by_depth(ax, data, ylabel=False):
    """Median loop II per nesting depth (0 = innermost), one line per run.

    'data' maps run -> {depth: Counter(II bin -> count)}, as returned by
    parse_dump. A run's line only spans the depths it actually measured.
    """
    depths = sorted(set().union(*(d.keys() for d in data.values())))
    if not depths:
        ax.set_title("II by loop nesting depth", color=INK, fontsize=11, loc="left")
        ax.text(0.5, 0.5, "no data", ha="center", va="center",
                color=INK_MUTED, transform=ax.transAxes)
        ax.set_xticks([])
        ax.set_yticks([])
        return

    for run in ("random-c", "resource-sharing"):
        by_depth = data[run]
        xs = [d for d in depths if sum(by_depth.get(d, Counter()).values())]
        ys = [median(by_depth[d]) for d in xs]
        ax.plot(xs, ys, color=COLORS[run], linewidth=2, marker="o",
                markersize=6, markeredgecolor=SURFACE, markeredgewidth=1.5,
                label=run, zorder=3)

    ax.set_title("II by loop nesting depth", color=INK, fontsize=11, loc="left", pad=8)
    ax.set_xlabel("depth from innermost (0 = innermost)", color=INK_MUTED, fontsize=9)
    ax.set_xticks(depths)
    ax.set_xticklabels([str(d) for d in depths], fontsize=8, color=INK_MUTED)
    if ylabel:
        ax.set_ylabel("median II", color=INK_MUTED, fontsize=9)
    ax.grid(axis="y", color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for spine in ("top", "right"):
        ax.spines[spine].set_visible(False)
    for spine in ("left", "bottom"):
        ax.spines[spine].set_color(GRID)
    ax.tick_params(colors=INK_MUTED, length=0)
    ax.margins(x=0.08)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("random_c_log", help="statistics log/dump of the random-c run")
    ap.add_argument("resource_sharing_log",
                    help="statistics log/dump of the resource-sharing run")
    ap.add_argument("-o", "--output", default="statistics_comparison.png",
                    help="output image (default: statistics_comparison.png)")
    ap.add_argument("--ii-max", type=int, default=20,
                    help="pool IIs above this into one overflow bar (default: 20)")
    ap.add_argument("--sharing-max", type=int, default=12,
                    help="pool 'operations shared' above this (default: 12)")
    ap.add_argument("--iterations-max", type=int, default=20,
                    help="pool loop iteration counts above this (default: 20)")
    ap.add_argument("--show", action="store_true", help="display interactively")
    args = ap.parse_args()

    parsed = {
        "random-c": parse_dump(args.random_c_log),
        "resource-sharing": parse_dump(args.resource_sharing_log),
    }
    runs = {run: metrics for run, (metrics, _, _) in parsed.items()}
    ii_by_depth = {run: by_depth for run, (_, by_depth, _) in parsed.items()}
    stall_totals = {run: totals for run, (_, _, totals) in parsed.items()}

    # A metric's sample total (loops for II, programs otherwise) is the same
    # across all its bins; grab it for the caption.
    def total(run, metric):
        return sum(runs[run][metric].values())

    n_rc = max((total("random-c", m) for m in CFG_METRICS), default=0)
    n_rs = max((total("resource-sharing", m) for m in CFG_METRICS), default=0)

    # (metric key, title, x-axis label, overflow cutoff). "II_INNERMOST" is a
    # sentinel handled specially below: it reads from ii_by_depth (depth 0)
    # rather than from 'runs'. The first row groups the metrics measured while
    # the design runs (the two stall panels adjacent, so they read as a pair);
    # the rest cover sharing and static CFG structure.
    ncols = 5
    panels = [
        ("II", "Initiation interval (all loops)", "II (per loop)", args.ii_max),
        ("II_INNERMOST", "Initiation interval (innermost loops)",
         "II (innermost loop)", args.ii_max),
        ("Iterations", "Loop iteration count", "iterations / measured loop",
         args.iterations_max),
        ("Stalls stalled", "Channels stalled",
         f"% of channels stalled / cycle ({STALL_BIN_WIDTH}-pt bins)", None),
        ("Stalls backpressured", "Channels backpressured",
         f"% of channels backpressured / cycle ({STALL_BIN_WIDTH}-pt bins)", None),
        ("Sharing", "Operations shared", "number of shared ops / program", args.sharing_max),
        ("loops", "Loops", "number of natural loops / program", None),
        ("max loop nesting depth", "Loop nesting depth", "deepest nest / program", None),
        ("back edges", "Back edges (cycles)", "number of back edges / program", None),
        ("max fan-in (in-degree)", "Max fan-in", "max in-degree / program", None),
        ("max phi arity", "Max phi arity", "widest phi / program", None),
    ]

    fig, axes = plt.subplots(3, ncols, figsize=(21, 12), facecolor=SURFACE)
    fig.subplots_adjust(hspace=0.5, wspace=0.3, top=0.91, bottom=0.05,
                        left=0.04, right=0.99)
    axes = axes.ravel()
    for ax in axes:
        ax.set_facecolor(SURFACE)

    for i, (ax, (key, title, xlabel, cutoff)) in enumerate(zip(axes, panels)):
        kwargs = {}
        if key == "II_INNERMOST":
            data = {run: ii_by_depth[run].get(0, Counter()) for run in runs}
        elif key in STALL_METRICS:
            # Bars are binned to stay readable. No median: these mix every
            # program's cycles together, so the median can land at a stall
            # level no program actually spends time at.
            data = {run: bin_percentages(runs[run][key]) for run in runs}
            kwargs = {"show_median": False}
        else:
            data = {run: runs[run][key] for run in runs}
        draw_metric(ax, title, xlabel, data, cutoff, ylabel=(i % ncols == 0),
                    **kwargs)

    # Slot 10 (0-indexed 9): II by loop nesting depth - a line chart, not a
    # normalized histogram, since the story here is the trend across depth.
    draw_ii_by_depth(axes[len(panels)], ii_by_depth, ylabel=False)

    # Slot 11: sample-size / legend note instead of an empty axes.
    note = axes[len(panels) + 1]
    note.axis("off")
    note.text(0.0, 0.95,
              "Each bar = share of that run's own samples\n"
              "in the bin, so the runs compare despite\n"
              "different totals. The stall bars are the\n"
              "cycles of an average program: every\n"
              "program weighs the same there, however\n"
              "long it ran.\n\n"
              f"random-c:\n    {n_rc} programs, "
              f"{total('random-c', 'II')} loops,\n"
              f"    {stall_totals['random-c']['cycles']} cycles over "
              f"{stall_totals['random-c']['programs']} sims\n"
              f"resource-sharing:\n    {n_rs} programs, "
              f"{total('resource-sharing', 'II')} loops,\n"
              f"    {stall_totals['resource-sharing']['cycles']} cycles over "
              f"{stall_totals['resource-sharing']['programs']} sims\n\n"
              "Both compiled with FPGA'20 buffering +\n"
              "credit-based sharing; they differ only in\n"
              "how the C programs were generated.",
              transform=note.transAxes, va="top", ha="left",
              fontsize=8.5, color=INK_MUTED)

    # Remaining slot(s) in the grid stay blank.
    for ax in axes[len(panels) + 2:]:
        ax.axis("off")

    fig.suptitle("Generated-CFG structure & HLS metrics: random-c vs resource-sharing",
                 x=0.05, ha="left", fontsize=15, color=INK, fontweight="bold")

    # Single figure-level legend (identity is never color-alone otherwise).
    handles = [plt.Rectangle((0, 0), 1, 1, color=COLORS[r])
               for r in ("random-c", "resource-sharing")]
    fig.legend(handles, ["random-c", "resource-sharing"],
               loc="upper right", bbox_to_anchor=(0.985, 0.965),
               frameon=False, fontsize=10, ncol=2, labelcolor=INK)

    fig.savefig(args.output, dpi=150, facecolor=SURFACE)
    print(f"Wrote {args.output}")
    if args.show:
        plt.show()


if __name__ == "__main__":
    main()
