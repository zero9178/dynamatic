#!/usr/bin/env python3
"""Plot how exactly the II system hits its target on innermost loops.

Reads the JSON report written by 'hls-fuzzer --statistics --json-output' for the
*resource-sharing* target (the only one that draws a prescribed II per program
and generates its loops for it) and draws the "Exact II" statistic:

  * wanted vs achieved II   for each wanted II, the distribution of the II its
                            innermost loops actually achieved, against the ideal
                            'achieved == wanted' line. A point on the line is a
                            perfect hit; a point above it is latency buffer
                            placement or control added on top of the recurrence.
  * II distance             histogram of 'achieved - wanted' pooled over all
                            innermost loops, regardless of which II they were
                            built for. A spike at 0 is the fraction of loops the
                            II system realizes exactly. Distances can go
                            negative: the achieved II is the median over the
                            loop's measured iteration-to-iteration intervals, so
                            a loop that runs only a few iterations need not
                            reach the steady-state II its recurrence bounds it
                            to from below.

Only innermost loops are covered: an outer loop's II is dominated by its inner
loop's execution rather than by any recurrence, so it is not expected to meet
the prescribed II (see ExactIITypeSystem). The statistic is absent from a report
gathered for any other target, which draws as "no data" rather than failing.

Usage:
  plot_exact_ii.py RESOURCE_SHARING_JSON [-o out.png] [--distance-max N] [--show]
"""

import argparse
import json
import math
from collections import Counter

import matplotlib.pyplot as plt
import numpy as np

# resource-sharing = orange, matching plot_statistics.py (validated categorical
# color, >= 3:1 on a light surface). The ideal-hit reference is drawn in ink.
SERIES = "#eb6834"
INK = "#0b0b0b"
INK_MUTED = "#52514e"
GRID = "#e6e5e2"
SURFACE = "#fcfcfb"

EXACT_II_CATEGORY = "Exact II"


def histogram(entries):
    """Counter(value -> count) from a serialized '[{value, count}]' histogram."""
    counts = Counter()
    for entry in entries:
        counts[entry["value"]] += entry["count"]
    return counts


def rounded_histogram(entries):
    """Counter(int bin -> count) from a histogram of fractional values.

    Achieved IIs and distances are medians over measured intervals and so can be
    fractional; they are bucketed into width-1 bins centered on integers
    (2.13 -> 2) to be plottable, the same way plot_statistics.py buckets IIs.
    """
    counts = Counter()
    for entry in entries:
        counts[math.floor(entry["value"] + 0.5)] += entry["count"]
    return counts


def load_report(path):
    """Load the "Exact II" statistic into (achieved_by_wanted, distance).

    'achieved_by_wanted' maps wanted II -> Counter(achieved II bin -> count);
    'distance' is Counter(distance bin -> count) over all innermost loops. Both
    are empty if the run did not gather the statistic.
    """
    with open(path) as f:
        report = json.load(f)

    stat = report.get("statistics", {}).get(EXACT_II_CATEGORY)
    if not stat:
        return {}, Counter()

    achieved_by_wanted = {entry["wanted"]: rounded_histogram(entry["achieved"])
                          for entry in stat["achievedByWanted"]}
    distance = rounded_histogram(stat["distance"])
    return achieved_by_wanted, distance


def clip(counter, cutoff):
    """Pool all keys > 'cutoff' into a single overflow bucket at 'cutoff + 1'."""
    if cutoff is None:
        return counter
    out = Counter()
    for value, count in counter.items():
        out[value if value <= cutoff else cutoff + 1] += count
    return out


def quantile(counter, q):
    """The 'q' quantile (0..1) of a value -> count histogram, or None if empty."""
    total = sum(counter.values())
    if total == 0:
        return None
    seen, target = 0, q * total
    for value in sorted(counter):
        seen += counter[value]
        if seen >= target:
            return value
    return None


def style_axes(ax):
    """Shared chrome: muted grid, no top/right spines, tickless axes."""
    ax.grid(axis="y", color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for spine in ("top", "right"):
        ax.spines[spine].set_visible(False)
    for spine in ("left", "bottom"):
        ax.spines[spine].set_color(GRID)
    ax.tick_params(colors=INK_MUTED, length=0)


def draw_wanted_vs_achieved(ax, achieved_by_wanted):
    """Median achieved II per wanted II, with an inter-quartile band, against
    the ideal 'achieved == wanted' line."""
    wanted = sorted(w for w, hist in achieved_by_wanted.items()
                    if sum(hist.values()))
    if not wanted:
        ax.set_title("Wanted vs achieved II (innermost loops)", color=INK,
                     fontsize=11, loc="left")
        ax.text(0.5, 0.5, "no data", ha="center", va="center",
                color=INK_MUTED, transform=ax.transAxes)
        ax.set_xticks([])
        ax.set_yticks([])
        return

    medians = [quantile(achieved_by_wanted[w], 0.5) for w in wanted]
    lows = [quantile(achieved_by_wanted[w], 0.25) for w in wanted]
    highs = [quantile(achieved_by_wanted[w], 0.75) for w in wanted]

    # Ideal hit: achieved == wanted, spanning the wanted-II domain. Drawn first,
    # so the data sits on top of it.
    lo, hi = min(wanted), max(wanted)
    ax.plot([lo, hi], [lo, hi], color=INK_MUTED, linewidth=1,
            linestyle="--", zorder=1, label="ideal (achieved = wanted)")

    ax.fill_between(wanted, lows, highs, color=SERIES, alpha=0.18, zorder=2,
                    label="inter-quartile range")
    ax.plot(wanted, medians, color=SERIES, linewidth=2, marker="o",
            markersize=6, markeredgecolor=SURFACE, markeredgewidth=1.5,
            zorder=3, label="median achieved")

    ax.set_title("Wanted vs achieved II (innermost loops)", color=INK,
                 fontsize=11, loc="left", pad=8)
    ax.set_xlabel("wanted II (prescribed target)", color=INK_MUTED, fontsize=9)
    ax.set_ylabel("achieved II", color=INK_MUTED, fontsize=9)
    ax.set_xticks(wanted)
    ax.set_xticklabels([str(w) for w in wanted], fontsize=8, color=INK_MUTED)
    ax.legend(loc="upper left", frameon=False, fontsize=8, labelcolor=INK_MUTED)
    style_axes(ax)
    ax.margins(x=0.05)


def draw_distance(ax, distance, cutoff):
    """Histogram of 'achieved - wanted' over all innermost loops, as a share."""
    counts = clip(distance, cutoff)
    keys = sorted(counts)
    if not keys:
        ax.set_title("II distance (achieved - wanted)", color=INK,
                     fontsize=11, loc="left")
        ax.text(0.5, 0.5, "no data", ha="center", va="center",
                color=INK_MUTED, transform=ax.transAxes)
        ax.set_xticks([])
        ax.set_yticks([])
        return

    total = sum(counts.values()) or 1
    heights = [100.0 * counts[k] / total for k in keys]
    ax.bar(keys, heights, 0.8, color=SERIES, edgecolor=SURFACE, linewidth=0.8,
           zorder=3)

    med = quantile(distance, 0.5)
    exact = 100.0 * distance.get(0, 0) / (sum(distance.values()) or 1)
    ax.text(0.98, 0.94,
            f"median distance {med if med is not None else '–'}\n"
            f"exact hits {exact:.0f}%",
            transform=ax.transAxes, ha="right", va="top", fontsize=8,
            color=INK_MUTED)

    ax.set_title("II distance (achieved - wanted)", color=INK, fontsize=11,
                 loc="left", pad=8)
    ax.set_xlabel("achieved - wanted II (0 = exact hit)", color=INK_MUTED,
                  fontsize=9)
    ax.set_ylabel("share of innermost loops (%)", color=INK_MUTED, fontsize=9)
    labels = [(f"≥{cutoff + 1}" if cutoff is not None and k == cutoff + 1
               else str(k)) for k in keys]
    ax.set_xticks(keys)
    ax.set_xticklabels(labels, fontsize=8, color=INK_MUTED)
    style_axes(ax)
    ax.margins(x=0.05)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("resource_sharing_report",
                    help="JSON statistics report of the resource-sharing run")
    ap.add_argument("-o", "--output", default="exact_ii.png",
                    help="output image (default: exact_ii.png)")
    ap.add_argument("--distance-max", type=int, default=10,
                    help="pool distances above this into one overflow bar "
                         "(default: 10)")
    ap.add_argument("--show", action="store_true", help="display interactively")
    args = ap.parse_args()

    achieved_by_wanted, distance = load_report(args.resource_sharing_report)

    fig, axes = plt.subplots(1, 2, figsize=(14, 6), facecolor=SURFACE)
    fig.subplots_adjust(wspace=0.25, top=0.86, bottom=0.12, left=0.06,
                        right=0.98)
    for ax in axes:
        ax.set_facecolor(SURFACE)
    draw_wanted_vs_achieved(axes[0], achieved_by_wanted)
    draw_distance(axes[1], distance, args.distance_max)

    fig.suptitle("Exact II: prescribed vs achieved initiation interval "
                 "(resource-sharing, innermost loops)",
                 x=0.06, ha="left", fontsize=14, color=INK, fontweight="bold")

    fig.savefig(args.output, dpi=150, facecolor=SURFACE)
    print(f"Wrote {args.output}")
    if args.show:
        plt.show()


if __name__ == "__main__":
    main()
