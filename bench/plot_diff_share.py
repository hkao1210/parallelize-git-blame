"""Plot the paired stock profiles and default four-worker measurements."""
import csv
from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np

ROOT = Path(__file__).resolve().parents[1]


def main():
    with (ROOT / 'results/eval/figures/bounds.csv').open() as source:
        rows = list(csv.DictReader(source))
    share = np.array([float(r['xdiff_share']) for r in rows])
    speed = np.array([float(r['speedup_default']) for r in rows])
    # Average ranks handle ties in the rounded measurements.
    def ranks(values):
        return np.array([sum(values < v) + (sum(values == v) + 1) / 2 for v in values])

    print(f'Spearman rho = {np.corrcoef(ranks(share), ranks(speed))[0, 1]:.4f}')
    for mask in (share < .1, share >= .5):
        print(f'{mask.sum()} cases, range {speed[mask].min()} to {speed[mask].max()}')

    plt.rcParams.update({'font.size': 8.5, 'pdf.fonttype': 42})
    fig, ax = plt.subplots(figsize=(3.25, 1.95))
    fig.subplots_adjust(left=.165, bottom=.23, right=.96, top=.97)
    ax.spines[['right', 'top']].set_visible(False)
    ax.set_axisbelow(True)
    ax.grid(axis='y', color='#dfE4e8', lw=.6)
    ax.axhline(1, color='#485361', lw=.8)
    x = np.linspace(0, .77, 180)
    ax.plot(x, 1 / (1 - x), '--', color='#485361', lw=1, label='Ideal ceiling')
    for state, label, marker, color in [('none', 'No graph', 'o', '#205da6'),
                                        ('bloom', 'Bloom filters', '^', '#b64409')]:
        mask = np.array([r['state'] == state for r in rows])
        ax.scatter(share[mask], speed[mask], marker=marker, s=19, label=label,
                   color=color, edgecolors='white', linewidths=.4, zorder=3)
    ax.set(xlim=(0, .8), ylim=(.65, 4.45), yticks=[1, 2, 3, 4],
           xlabel='Fraction of stock time in xdiff ($p$)', ylabel='Speedup (×)')
    ax.legend(loc='upper left', frameon=False, borderaxespad=.1, handlelength=1.6)
    fig.savefig(ROOT / 'paper/figures/diff_share.pdf', metadata={'CreationDate': None})


if __name__ == '__main__':
    main()
