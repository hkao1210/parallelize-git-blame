"""Generate palette-matched Xeon vs. M4 worker scaling plot for the poster."""
import csv
import os

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
import matplotlib.ticker as ticker

STATES = ('none', 'plain', 'bloom')
STATE_LABEL = {'none': 'none', 'plain': 'plain', 'bloom': 'Bloom'}
STATE_COLOR = {'none': '#257de0', 'plain': '#f47230', 'bloom': '#00b894'}
INK, INK2, GRID, AXIS = '#1a1d21', '#525a65', '#e7e7e7', '#c2c2c2'

def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(here)
    csv_path = os.path.join(root, 'results', 'server', 'compare.csv')
    fig_dir = os.path.join(here, 'figures')
    os.makedirs(fig_dir, exist_ok=True)

    m4, server = {}, {}
    with open(csv_path, newline='') as f:
        for row in csv.DictReader(f):
            if row['files'] != 'hot':
                continue
            w = int(row['workers'])
            s = row['state']
            if row['m4_speedup']:
                m4[s, w] = float(row['m4_speedup'])
            if row['server_speedup']:
                server[s, w] = float(row['server_speedup'])

    counts = [0, 1, 2, 4, 8]  # match paper Figure 4 categorical x-axis
    x_pos = {w: i for i, w in enumerate(counts)}

    plt.rcParams.update({
        'font.family': 'sans-serif',
        'font.size': 9,
        'axes.titlesize': 9.5,
        'axes.labelsize': 9,
        'xtick.labelsize': 8.5,
        'ytick.labelsize': 8.5,
        'legend.fontsize': 8.5,
        'pdf.fonttype': 42,
        'ps.fonttype': 42,
        'axes.edgecolor': AXIS,
        'axes.labelcolor': INK2,
        'xtick.color': INK2,
        'ytick.color': INK2,
        'text.color': INK,
        'axes.spines.top': False,
        'axes.spines.right': False,
    })

    fig, ax = plt.subplots(figsize=(4.4, 2.45), dpi=200)
    ax.grid(True, color=GRID, linewidth=0.6)
    ax.set_axisbelow(True)
    ax.axhline(1.0, color=INK2, linewidth=0.8, linestyle=':')
    ax.axvline(x_pos[4], color='#8a94a6', linewidth=0.8, linestyle=':')

    for s in STATES:
        xs_m = [x_pos[w] for w in counts if (s, w) in m4]
        ys_m = [m4[s, w] for w in counts if (s, w) in m4]
        ax.plot(xs_m, ys_m, 'o-', color=STATE_COLOR[s], linewidth=1.7, markersize=4.5)

        xs_s = [x_pos[w] for w in counts if (s, w) in server]
        ys_s = [server[s, w] for w in counts if (s, w) in server]
        ax.plot(xs_s, ys_s, 's--', color=STATE_COLOR[s], linewidth=1.7, markersize=4.2)

    ax.set_xticks(range(len(counts)))
    ax.set_xticklabels(['stock' if c == 0 else str(c) for c in counts])
    ax.set_xlabel('workers (default depth, SQLite hot files)')
    ax.set_ylabel('speedup over stock Git')
    ax.set_ylim(0.95, 2.05)
    ax.yaxis.set_major_locator(ticker.MultipleLocator(0.2))
    ax.yaxis.set_major_formatter(ticker.FormatStrFormatter('%.1f'))

    handles = [
        Line2D([], [], color=INK, marker='o', markersize=4.5, linewidth=1.5, linestyle='-', label='Apple M4'),
        Line2D([], [], color=INK, marker='s', markersize=4.2, linewidth=1.5, linestyle='--', label='Xeon 8352V'),
    ] + [
        Line2D([], [], color=STATE_COLOR[s], linewidth=2.2, label=STATE_LABEL[s])
        for s in STATES
    ]
    fig.legend(
        handles=handles,
        frameon=False,
        loc='upper center',
        ncol=5,
        handlelength=1.4,
        handletextpad=0.35,
        columnspacing=0.85,
        bbox_to_anchor=(0.52, 1.01),
    )
    fig.tight_layout(pad=0.45, rect=(0, 0, 1, 0.90))
    out_pdf = os.path.join(fig_dir, 'hardware_poster.pdf')
    fig.savefig(out_pdf, bbox_inches='tight')
    plt.close(fig)
    print('Wrote', out_pdf)

if __name__ == '__main__':
    main()
