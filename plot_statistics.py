#!/usr/bin/env python3
"""Compare the fuzzer statistics of two runs (random-c vs resource-sharing).

Reads the JSON reports written by 'hls-fuzzer --statistics --json-output' (as
produced by experiments/compare-generators.sh) and draws, for every shared
metric, the two runs side by side as a histogram. Two readings of the y axis are
available, selected by '--mode' and, under '--show', by a live radio button:

  share   each run scaled to a percentage of its own samples, so runs of
          different sizes are directly comparable (the default)
  count   the nominal sample count per bin -- how many programs have 3 loops,
          not what fraction of the run they are. Bar heights are then only
          comparable within a run, since the runs rarely see equally many
          programs.

Metrics covered:

  * II measurements         (per run: every timed activation, and the loops
                             with a measurable II. Always nominal)
  * II                      (per measured loop, all depths)
  * II                      (innermost loops only)
  * II by loop nesting depth (median II per depth-from-innermost, per run)
  * loop iteration count    (per timed loop activation)
  * Sharing                 (operations shared per program)
  * channels stalled        (cycles of an average program)
  * channels backpressured  (cycles of an average program)
The last five are static CFG structure, measured by CFGComplexityStatistic on
the optimized LLVM IR the dynamatic frontend emits, and are labelled "LLVM IR"
in the figure to keep them apart from the metrics measured on the running
design:

  * loops                   (natural loops per program)
  * max loop nesting depth  (per program)
  * back edges               (per program)
  * max fan-in (in-degree)  (per program)
  * max phi arity           (per program)

A report holds the run's whole progress rather than a snapshot: the fuzzer
rewrites it as programs are verified, and each write is atomic, so the file
always parses and always describes every program the run got through.

Usage:
  plot_statistics.py RANDOM_C_JSON RESOURCE_SHARING_JSON [-o out.png]
                      [--ii-max N] [--iterations-max N] [--mode share|count]
"""

import argparse
import json
import math
from collections import Counter

import matplotlib.pyplot as plt
import numpy as np
from matplotlib.widgets import RadioButtons

# random-c = blue, resource-sharing = orange: validated categorical pair
# (CVD ΔE 96.7, both >= 3:1 on a light surface). Color follows the run.
COLORS = {"random-c": "#2a78d6", "resource-sharing": "#eb6834"}

# Ink tokens (never the series color) for text and chrome.
INK = "#0b0b0b"
INK_MUTED = "#52514e"
GRID = "#e6e5e2"
SURFACE = "#fcfcfb"

# Statistic categories, named as the C++ side's 'CATEGORY' spells them: these
# are the keys of a report's "statistics" object.
II_CATEGORY = "II"
SHARING_CATEGORY = "Sharing"
STALLS_CATEGORY = "Stalls"
CFG_CATEGORY = "CFG Complexity"

# The CFG sub-metrics, in the order they should be laid out. These double as the
# keys of the category's "metrics" object, which CFGComplexityStatistic writes
# under the same labels it prints them under.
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


def histogram(entries):
    """Counter(value -> count) from a serialized '[{value, count}]' histogram."""
    counts = Counter()
    for entry in entries:
        counts[entry["value"]] += entry["count"]
    return counts


def ii_histogram(entries):
    """Counter(II bin -> count) from a serialized II histogram.

    IIs are measured averages and so are fractional; they are bucketed into
    width-1 bins centered on integers (1.12 -> 1) to be plottable.
    """
    counts = Counter()
    for entry in entries:
        counts[math.floor(entry["value"] + 0.5)] += entry["count"]
    return counts


def normalized_histogram(hist):
    """Counter(percentage -> % of an average program's cycles) from a
    serialized NormalizedHistogram.

    The fuzzer stores a raw weight per percentage, summed over programs that
    each contributed a total weight of one; dividing by the number of programs
    turns that back into the share of an average program's cycles, so the values
    add up to 100.
    """
    programs = hist.get("numPrograms", 0)
    if not programs:
        return Counter()
    return Counter({weight["percentage"]: 100.0 * weight["weight"] / programs
                    for weight in hist.get("weights", [])})


def load_report(path):
    """Load one run's JSON report into (metrics, ii_by_depth, stall_totals).

    'metrics' maps metric_name -> Counter(value -> count) for the flat metrics
    (including the overall "II" histogram and the "Iterations" histogram).
    'ii_by_depth' maps depth-from-innermost (0 == innermost) -> Counter(II bin
    -> count), the breakdown IIStatistic keeps per nesting depth. Integer-valued
    metrics keep their integer keys. The stall metrics keep their exact float
    percentage keys and are binned at draw time; their values are the share of
    an average program's cycles (weighted per program by StallStatistic, and so
    summing to 100), not cycle counts. 'stall_totals' carries the run's program
    and cycle counts, which the shares no longer encode.

    A category the run did not gather is simply absent from the report and left
    empty here, which draws as "no data" rather than failing.
    """
    with open(path) as f:
        report = json.load(f)

    statistics = report.get("statistics", {})
    metrics = {name: Counter()
               for name in ["II", "Sharing", "Iterations",
                            *STALL_METRICS, *CFG_METRICS]}
    ii_by_depth = {}
    stall_totals = {"programs": 0, "cycles": 0}

    ii = statistics.get(II_CATEGORY)
    if ii:
        metrics["II"] = ii_histogram(ii["ii"])
        metrics["Iterations"] = histogram(ii["iterations"])
        for entry in ii["iiByDepth"]:
            ii_by_depth[entry["depth"]] = ii_histogram(entry["ii"])

    sharing = statistics.get(SHARING_CATEGORY)
    if sharing:
        metrics["Sharing"] = histogram(sharing["sharedCounts"])

    stalls = statistics.get(STALLS_CATEGORY)
    if stalls:
        metrics["Stalls stalled"] = normalized_histogram(stalls["stalled"])
        metrics["Stalls backpressured"] = normalized_histogram(
            stalls["backpressured"])
        # Both distributions cover the same programs; the stalled one names the
        # count, as the tool's own report does.
        stall_totals = {"programs": stalls["stalled"].get("numPrograms", 0),
                        "cycles": stalls["numCycles"]}

    cfg = statistics.get(CFG_CATEGORY)
    if cfg:
        for name in CFG_METRICS:
            metrics[name] = histogram(cfg["metrics"][name])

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


def draw_metric(ax, title, xlabel, data, cutoff=None,
                show_median=True, mode="share", unit=None):
    """Grouped bars for one metric across both runs.

    'mode' picks what a bar's height means: "share" scales each run to a
    percentage of its own samples (runs of different sizes stay comparable),
    "count" plots the nominal number of samples in the bin, measured in 'unit'
    ("programs", "loops"). A metric without a 'unit' has no nominal reading and
    stays a percentage in either mode: the stall bars are already a share of an
    average program's cycles rather than a count of anything.

    'show_median' drops the median annotation, for metrics whose median would
    not be worth reading (see the stall panels).
    """
    counting = mode == "count" and unit is not None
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
        if counting:
            heights = [counts.get(k, 0) for k in keys]
        else:
            total = sum(counts.values()) or 1
            heights = [100.0 * counts.get(k, 0) / total for k in keys]
        ax.bar(idx + offsets[run], heights, width, color=COLORS[run],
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

    # Every panel labels its own y axis: the unit differs from panel to panel
    # in count mode, and the stall panels stay percentages in both modes, so a
    # shared label would be wrong as often as it was right.
    if counting:
        ax.set_ylabel(f"number of {unit}", color=INK_MUTED, fontsize=9)
    elif unit is None:
        ax.set_ylabel("% of avg program's cycles", color=INK_MUTED, fontsize=9)
    else:
        ax.set_ylabel("share of run (%)", color=INK_MUTED, fontsize=9)
    ax.grid(axis="y", color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for spine in ("top", "right"):
        ax.spines[spine].set_visible(False)
    for spine in ("left", "bottom"):
        ax.spines[spine].set_color(GRID)
    ax.tick_params(colors=INK_MUTED, length=0)
    ax.margins(x=0.02)


def draw_ii_by_depth(ax, data):
    """Median loop II per nesting depth (0 = innermost), one line per run.

    'data' maps run -> {depth: Counter(II bin -> count)}, as returned by
    load_report. A run's line only spans the depths it actually measured.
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
    ax.set_ylabel("median II", color=INK_MUTED, fontsize=9)
    ax.grid(axis="y", color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for spine in ("top", "right"):
        ax.spines[spine].set_visible(False)
    for spine in ("left", "bottom"):
        ax.spines[spine].set_color(GRID)
    ax.tick_params(colors=INK_MUTED, length=0)
    ax.margins(x=0.08)


def draw_activations(ax, runs):
    """Absolute sample counts behind the II panels per run, never a share.

    Two categories, because the II panels and the iteration panel count
    different things: the II instrumentation reports every iteration of every
    activation, from which the iteration panel takes one sample per activation
    and the II panels take one per *loop* -- and only for a loop that ran an
    activation of more than one iteration, the shortest that has an interval to
    measure at all.

    This panel is always nominal: it exists to give the other panels' bars a
    denominator, which a percentage would hide.
    """
    cats = [("activations timed", "Iterations"),
            ("loops with a\nmeasurable II", "II")]
    idx = np.arange(len(cats))
    width = 0.40
    offsets = {"random-c": -width / 2, "resource-sharing": +width / 2}
    for run in ("random-c", "resource-sharing"):
        counts = [sum(runs[run][metric].values()) for _, metric in cats]
        bars = ax.bar(idx + offsets[run], counts, width, color=COLORS[run],
                      label=run, edgecolor=SURFACE, linewidth=0.8, zorder=3)
        ax.bar_label(bars, fontsize=8, color=INK_MUTED, padding=2)

    ax.set_title("II measurements gathered", color=INK, fontsize=11,
                 loc="left", pad=8)
    ax.set_xticks(idx)
    ax.set_xticklabels([label for label, _ in cats], fontsize=8,
                       color=INK_MUTED)
    ax.set_xlabel("samples / run", color=INK_MUTED, fontsize=9)
    ax.set_ylabel("number of samples", color=INK_MUTED, fontsize=9)
    ax.grid(axis="y", color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for spine in ("top", "right"):
        ax.spines[spine].set_visible(False)
    for spine in ("left", "bottom"):
        ax.spines[spine].set_color(GRID)
    ax.tick_params(colors=INK_MUTED, length=0)
    ax.margins(x=0.15, y=0.15)  # Headroom for the bar labels.


def draw_note(ax, runs, stall_totals, mode):
    """Sample-size caption, explaining what a bar height means in 'mode'."""
    ax.axis("off")

    def total(run, metric):
        return sum(runs[run][metric].values())

    # A metric's sample total (loops for II, programs otherwise) is the same
    # across all its bins; grab it for the caption.
    programs = {run: max((total(run, m) for m in CFG_METRICS), default=0)
                for run in runs}

    if mode == "share":
        lead = ("Each bar = share of that run's own samples\n"
                "in the bin, so the runs compare despite\n"
                "different totals. The stall bars are the\n"
                "cycles of an average program: every\n"
                "program weighs the same there, however\n"
                "long it ran.\n")
    else:
        lead = ("Each bar = how many samples of that run\n"
                "landed in the bin. The runs cover very\n"
                "different totals (below), so heights only\n"
                "compare within a run — use the share view\n"
                "to compare the two. The stall bars have no\n"
                "nominal reading and stay percentages.\n")

    # 'Iterations' counts every activation the instrumentation timed, which is
    # the larger of the two sample sizes ('II' counts loops, once each). Naming
    # it "loops" would overcount random-c's by 7x, as its loops are re-entered
    # that much more often.
    sizes = "".join(
        f"{run}:\n    {programs[run]} programs, "
        f"{total(run, 'Iterations')} loop activations,\n"
        f"    {stall_totals[run]['cycles']} cycles over "
        f"{stall_totals[run]['programs']} sims\n"
        for run in ("random-c", "resource-sharing"))

    # Anchored at the top of the cell: the caption is a few lines taller than
    # the panels beside it and would otherwise run off the bottom of the
    # figure, which no longer leaves room to spare.
    ax.text(0.0, 1.0,
            f"{lead}\n{sizes}\n"
            "The LLVM IR panels are static structure,\n"
            "read off the optimized IR the dynamatic\n"
            "frontend emits, not the generated C.\n\n"
            "Both compiled with FPGA'20 buffering +\n"
            "credit-based sharing; they differ only in\n"
            "how the C programs were generated.",
            transform=ax.transAxes, va="top", ha="left",
            fontsize=8, color=INK_MUTED)


def render(axes, panels, runs, ii_by_depth, stall_totals, mode):
    """(Re)draw every panel of the figure with the y axis reading 'mode'.

    Called once up front and again on every toggle of the interactive switch,
    so it must fully repaint each axes rather than add to it.
    """
    for ax, (key, title, xlabel, cutoff, unit) in zip(axes, panels):
        ax.clear()
        ax.set_facecolor(SURFACE)
        kwargs = {}
        if key == "ACTIVATIONS":
            # Sample sizes, not a distribution: always nominal, 'mode' and the
            # histogram machinery below do not apply.
            draw_activations(ax, runs)
            continue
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
        draw_metric(ax, title, xlabel, data, cutoff, mode=mode, unit=unit,
                    **kwargs)

    # II by loop nesting depth: a line chart, not a histogram, since the story
    # here is the trend across depth. Its y axis is a median II either way, so
    # 'mode' does not reach it.
    depth_ax = axes[len(panels)]
    depth_ax.clear()
    depth_ax.set_facecolor(SURFACE)
    draw_ii_by_depth(depth_ax, ii_by_depth)

    # Sample-size / legend note instead of an empty axes.
    note = axes[len(panels) + 1]
    note.clear()
    draw_note(note, runs, stall_totals, mode)

    # Remaining slot(s) in the grid stay blank.
    for ax in axes[len(panels) + 2:]:
        ax.clear()
        ax.axis("off")


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("random_c_report",
                    help="JSON statistics report of the random-c run")
    ap.add_argument("resource_sharing_report",
                    help="JSON statistics report of the resource-sharing run")
    ap.add_argument("-o", "--output", default="statistics_comparison.png",
                    help="output image (default: statistics_comparison.png)")
    ap.add_argument("--ii-max", type=int, default=20,
                    help="pool IIs above this into one overflow bar (default: 20)")
    ap.add_argument("--sharing-max", type=int, default=12,
                    help="pool 'operations shared' above this (default: 12)")
    ap.add_argument("--iterations-max", type=int, default=20,
                    help="pool loop iteration counts above this (default: 20)")
    ap.add_argument("--mode", choices=("share", "count"), default="share",
                    help="bar height: 'share' of each run's own samples, or "
                         "the nominal 'count' of samples per bin "
                         "(default: share). Under --show this is a live "
                         "switch; the flag picks its initial position.")
    ap.add_argument("--show", action="store_true", help="display interactively")
    args = ap.parse_args()

    parsed = {
        "random-c": load_report(args.random_c_report),
        "resource-sharing": load_report(args.resource_sharing_report),
    }
    runs = {run: metrics for run, (metrics, _, _) in parsed.items()}
    ii_by_depth = {run: by_depth for run, (_, by_depth, _) in parsed.items()}
    stall_totals = {run: totals for run, (_, _, totals) in parsed.items()}

    # (metric key, title, x-axis label, overflow cutoff, count-mode unit).
    # Two keys are sentinels that render() draws itself, ignoring the rest of
    # the tuple: "ACTIVATIONS" (sample sizes, always nominal) leads, so the
    # panels after it can be read against the number of loops behind them, and
    # "II_INNERMOST" reads from ii_by_depth (depth 0) rather than from 'runs'.
    # A 'None' unit marks a metric with no nominal reading, which stays a
    # percentage in count mode. The first row groups the metrics measured while
    # the design runs (the two stall panels adjacent, so they read as a pair);
    # the rest cover sharing and static CFG structure.
    ncols = 5
    panels = [
        ("ACTIVATIONS", None, None, None, None),
        ("II", "Initiation interval (all loops)", "II (per loop)", args.ii_max,
         "loops"),
        ("II_INNERMOST", "Initiation interval (innermost loops)",
         "II (innermost loop)", args.ii_max, "loops"),
        ("Iterations", "Loop iteration count", "iterations / activation",
         args.iterations_max, "activations"),
        ("Stalls stalled", "Channels stalled",
         f"% of channels stalled / cycle ({STALL_BIN_WIDTH}-pt bins)",
         None, None),
        ("Stalls backpressured", "Channels backpressured",
         f"% of channels backpressured / cycle ({STALL_BIN_WIDTH}-pt bins)",
         None, None),
        ("Sharing", "Operations shared", "number of shared ops / program",
         args.sharing_max, "programs"),
        ("loops", "Loops (LLVM IR)", "number of natural loops / program", None,
         "programs"),
        ("max loop nesting depth", "Loop nesting depth (LLVM IR)",
         "deepest nest / program", None, "programs"),
        ("back edges", "Back edges / cycles (LLVM IR)",
         "number of back edges / program", None, "programs"),
        ("max fan-in (in-degree)", "Max fan-in (LLVM IR)",
         "max in-degree / program", None, "programs"),
        ("max phi arity", "Max phi arity (LLVM IR)", "widest phi / program",
         None, "programs"),
    ]

    fig, axes = plt.subplots(3, ncols, figsize=(21, 12), facecolor=SURFACE)
    fig.subplots_adjust(hspace=0.5, wspace=0.3, top=0.91, bottom=0.05,
                        left=0.04, right=0.99)
    axes = axes.ravel()
    render(axes, panels, runs, ii_by_depth, stall_totals, args.mode)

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
    if not args.show:
        return

    # Live switch between the two readings, parked in the first grid slot the
    # panels left blank (found from the layout rather than hard-coded, so that
    # adding a panel cannot drop it on top of one). It is added only after the
    # figure is saved, so the widget never lands in the PNG; a saved image has
    # to commit to one mode, which is what '--mode' is for.
    blank = axes[len(panels) + 2].get_position()
    switch_ax = fig.add_axes([blank.x0, blank.y0 + 0.02, 0.14, 0.09],
                             facecolor=SURFACE)
    for spine in switch_ax.spines.values():
        spine.set_visible(False)
    switch_ax.set_title("bar height", color=INK, fontsize=11, loc="left", pad=8)
    labels = ("share of run (%)", "nominal count")
    switch = RadioButtons(switch_ax, labels,
                          active=("share", "count").index(args.mode),
                          activecolor=INK,
                          label_props={"color": [INK_MUTED] * 2,
                                       "fontsize": [9] * 2})

    def on_select(label):
        render(axes, panels, runs, ii_by_depth, stall_totals,
               "share" if label == labels[0] else "count")
        fig.canvas.draw_idle()

    switch.on_clicked(on_select)
    plt.show()


if __name__ == "__main__":
    main()
