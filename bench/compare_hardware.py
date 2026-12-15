"""Compare the SQLite worker sweep on two machines (rebuttal: does thread
scaling depend on the M4's mix of performance and efficiency cores?).

    python3 -m bench.compare_hardware [--m4 results/eval/workers] [--server results/server/workers]

Reads <dir>/sqlite_<state>.json from both runs (bench.git_blame_threads rows)
and prints, per commit-graph state and file kind, the geometric-mean speedup
over stock Git at each worker count, side by side. Writes
results/server/compare.csv and, if matplotlib is available,
results/server/fig_hardware.{pdf,png}.
"""
import argparse
import csv
import json
import math
import os

STATES = ('none', 'plain', 'bloom')
KINDS = ('hot', 'random', 'all')

def geomean(values):
    return math.exp(sum(math.log(v) for v in values) / len(values))

def table(directory):
    out = {}
    for state in STATES:
        path = os.path.join(directory, f'sqlite_{state}.json')
        if not os.path.exists(path):
            continue
        rows = [r for r in json.load(open(path)) if r['build'] == 'patched' and r.get('workers') is not None]
        for workers in sorted({r['workers'] for r in rows}):
            for kind in KINDS:
                sel = [r for r in rows if r['workers'] == workers and (kind == 'all' or r['kind'].startswith(kind))]
                if sel:
                    out[state, kind, workers] = (geomean([r['speedup_vs_stock'] for r in sel]),
                                                 geomean([r['cpu_vs_stock'] for r in sel]), len(sel))
    return out

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--m4', default='results/eval/workers')
    parser.add_argument('--server', default='results/server/workers')
    parser.add_argument('--out', default='results/server')
    args = parser.parse_args()
    m4, server = table(args.m4), table(args.server)
    lines = []
    for state in STATES:
        for kind in KINDS:
            counts = sorted({w for (s, k, w) in list(m4) + list(server) if (s, k) == (state, kind)})
            if not any((state, kind, w) in server for w in counts):
                continue
            print(f'\nsqlite {state}, {kind} files: speedup over stock (geometric mean)')
            print(f'{"workers":>8} {"M4":>8} {"server":>8} {"diff":>7}')
            for w in counts:
                a, b = m4.get((state, kind, w)), server.get((state, kind, w))
                diff = f'{(b[0] / a[0] - 1) * 100:+6.1f}%' if a and b else ''
                print(f'{w:>8} {a[0] if a else float("nan"):>8.3f} {b[0] if b else float("nan"):>8.3f} {diff:>7}')
                lines.append(dict(state=state, files=kind, workers=w,
                                  m4_speedup=round(a[0], 4) if a else '', server_speedup=round(b[0], 4) if b else '',
                                  m4_cpu_vs_stock=round(a[1], 4) if a else '', server_cpu_vs_stock=round(b[1], 4) if b else ''))
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, 'compare.csv'), 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=list(lines[0]))
        writer.writeheader()
        writer.writerows(lines)
    try:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        import matplotlib.ticker
    except ImportError:
        return
    # One column of the two-column acmart layout (3.33 in), 8 pt text, so the
    # figure is included at its natural size.
    plt.rcParams.update({'font.size': 8, 'pdf.fonttype': 42, 'ps.fonttype': 42})
    fig, ax = plt.subplots(figsize=(3.33, 1.75))
    colors = {'none': '#4C72B0', 'plain': '#DD8452', 'bloom': '#55A868'}
    names = {'none': 'no graph', 'plain': 'graph', 'bloom': 'Bloom'}
    for state in STATES:
        for data, style in ((m4, 'o-'), (server, 's--')):
            pts = sorted((w, v[0]) for (s, k, w), v in data.items() if (s, k) == (state, 'hot'))
            if pts and any((state, 'hot', w) in server for w, _ in pts):
                ax.plot([p[0] for p in pts], [p[1] for p in pts], style, color=colors[state],
                        markersize=3, linewidth=1)
    ax.axvline(4, color='0.5', linewidth=0.6, linestyle=':')
    ax.set_xticks([0, 1, 2, 4, 7, 8])
    ax.set_xlabel('workers (0 = stock code path)')
    ax.set_ylabel('speedup over stock' if fig.get_figheight() > 2 else 'speedup')
    ax.yaxis.set_major_locator(matplotlib.ticker.MultipleLocator(0.2))
    ax.yaxis.set_major_formatter(matplotlib.ticker.FormatStrFormatter('%.1f'))
    ax.grid(alpha=0.3, linewidth=0.5)
    from matplotlib.lines import Line2D
    handles = [Line2D([], [], color='0.2', marker='o', markersize=3, linewidth=1, label='M4'),
               Line2D([], [], color='0.2', marker='s', markersize=3, linewidth=1, linestyle='--',
                      label='Xeon')]
    handles += [Line2D([], [], color=colors[s], linewidth=2, label=names[s])
                for s in STATES if any((s, 'hot', w) in server for (_, _, w) in server)]
    # One legend row: line style = machine, colour = commit-graph state.
    fig.legend(handles=handles, frameon=False, fontsize=8, loc='upper center', ncol=len(handles),
               handlelength=1.6, handletextpad=0.4, columnspacing=0.9, borderaxespad=0.1)
    fig.tight_layout(pad=0.3, rect=(0, 0, 1, 0.9))
    for ext in ('pdf', 'png'):
        fig.savefig(os.path.join(args.out, f'fig_hardware.{ext}'), dpi=200)

if __name__ == '__main__':
    main()
