"""Generate v0->v1->v2->v3 progression, breakdown, strong-scaling, and fair-output charts."""
import csv
import json
from pathlib import Path
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np

OUT = Path('results/v3/charts')
OUT.mkdir(parents=True, exist_ok=True)


def load_v0():
    by_wc = {}
    with Path('results/performance/summary.csv').open() as f:
        for row in csv.DictReader(f):
            by_wc[(row['workload'], row['configuration'])] = float(row['speedup_vs_native'])
    workloads = ['zlib_deflate', 'zlib_inflate', 'persistent', 'recent_rewrite']
    best = {}
    for w in workloads:
        best[w] = max(
            by_wc[(w, c)] for c in ('sequential', 'full-8', 'windowed-8')
            if (w, c) in by_wc
        )
    return best


def load_uninst(path):
    data = json.loads(Path(path).read_text())
    return {(r['workload'], r['configuration']): r for r in data}


def best_custom(by_wc, workload):
    cands = [r for (w, c), r in by_wc.items() if w == workload and c != 'native']
    return max(cands, key=lambda r: r['native_over_custom'])


def plot_progression():
    v0 = load_v0()
    v1 = load_uninst('results/v3/v1_same_machine.json')
    v2 = load_uninst('results/v2/uninstrumented.json')
    v3 = load_uninst('results/v3/uninstrumented.json')

    workloads = ['zlib_deflate', 'zlib_inflate', 'persistent', 'recent_rewrite']
    labels = ['zlib\ndeflate.c\n(128 rev)', 'zlib\ninflate.c\n(128 rev)',
              'persistent\n(48 rev, 12k)', 'recent_rewrite\n(48 rev, 12k)']
    x = np.arange(len(workloads))
    width = 0.19

    s_v0 = [v0[w] for w in workloads]
    s_v1 = [best_custom(v1, w)['native_over_custom'] for w in workloads]
    s_v2 = [best_custom(v2, w)['native_over_custom'] for w in workloads]
    s_v3 = [best_custom(v3, w)['native_over_custom'] for w in workloads]

    fig, ax = plt.subplots(figsize=(10.5, 5.2), constrained_layout=True)
    bars0 = ax.bar(x - 1.5 * width, s_v0, width, label='v0: Python + git-diff subprocesses (hist.)', color='#9aa0a6')
    bars1 = ax.bar(x - 0.5 * width, s_v1, width, label='v1: Python + ctypes xdiff', color='#f2994a')
    bars2 = ax.bar(x + 0.5 * width, s_v2, width, label='v2: C11 + pthreads + intervals (subproc I/O)', color='#2f80ed')
    bars3 = ax.bar(x + 1.5 * width, s_v3, width, label='v3: C11 + pthreads + in-process .git I/O', color='#27ae60')

    for bars in (bars0, bars1, bars2, bars3):
        for bar in bars:
            val = bar.get_height()
            txt = f'{val:.2f}x' if val < 1 else f'{val:.1f}x'
            ax.text(bar.get_x() + bar.get_width() / 2, val * 1.12, txt,
                    ha='center', va='bottom', fontsize=7.5, fontweight='bold')

    ax.axhline(1.0, color='#222222', linestyle='--', linewidth=1.2, label='Native git blame parity (1.0x)')
    ax.set_yscale('log')
    ax.set_ylim(0.008, 25)
    ax.set_xticks(x)
    ax.set_xticklabels(labels)
    ax.set_ylabel('End-to-end speedup vs native git blame --line-porcelain (log scale)')
    ax.set_title('Architecture progression: end-to-end speedup (best custom config per workload)')
    ax.grid(axis='y', alpha=0.25, which='both')
    ax.legend(loc='upper left', fontsize=8, framealpha=0.92)
    fig.savefig(OUT / 'progression.png', dpi=180)
    fig.savefig(OUT / 'progression.svg')
    plt.close(fig)


def plot_stage_breakdown():
    bd2 = {(r['workload'], r['configuration']): r['stats']
           for r in json.loads(Path('results/v2/breakdown.json').read_text())}
    bd3 = {(r['workload'], r['configuration']): r['stats']
           for r in json.loads(Path('results/v3/breakdown.json').read_text())}

    workloads = ['zlib_deflate', 'zlib_inflate', 'persistent', 'recent_rewrite']
    configs = [('v2 (8w)', bd2, 'full-8', 'windowed-8'),
               ('v3 (1w)', bd3, 'full-1', 'windowed-1'),
               ('v3 (8w)', bd3, 'full-8', 'windowed-8')]

    fig, axes = plt.subplots(1, 4, figsize=(13.5, 4.4), constrained_layout=True, sharey=False)
    stages = [
        ('history_seconds', 'History & scope', '#5c6bc0'),
        ('object_seconds', 'Blob I/O + zlib', '#26a69a'),
        ('edge_stage_seconds', 'Parallel xdiff + segs', '#ffa726'),
        ('compose_seconds', 'Interval compose', '#ef5350'),
        ('orig_out', 'Origin + output', '#8d6e63'),
    ]

    for ax, w in zip(axes, workloads):
        x = np.arange(len(configs))
        bottoms = np.zeros(len(configs))
        for key, label, color in stages:
            vals = []
            for _, bd, fcfg, wcfg in configs:
                cfg = wcfg if w == 'recent_rewrite' else fcfg
                s = bd[(w, cfg)]
                if key == 'orig_out':
                    vals.append((s['origin_seconds'] + s['output_seconds']) * 1000.0)
                else:
                    vals.append(s[key] * 1000.0)
            vals = np.array(vals)
            ax.bar(x, vals, bottom=bottoms, width=0.58, label=label, color=color)
            bottoms += vals
        for idx, tot in enumerate(bottoms):
            ax.text(idx, tot + max(bottoms) * 0.02, f'{tot:.1f}', ha='center', va='bottom', fontsize=8)
        ax.set_xticks(x)
        ax.set_xticklabels([c[0] for c in configs], fontsize=8.5)
        mode_note = 'windowed' if w == 'recent_rewrite' else 'full'
        ax.set_title(f'{w}\n({mode_note})')
        ax.set_ylim(0, max(bottoms) * 1.18)
        ax.grid(axis='y', alpha=0.25)
    axes[0].set_ylabel('Internal compute time (ms)')
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc='upper center', ncol=5, fontsize=8.5, bbox_to_anchor=(0.5, 1.07))
    fig.savefig(OUT / 'stage_breakdown.png', dpi=180, bbox_inches='tight')
    fig.savefig(OUT / 'stage_breakdown.svg', bbox_inches='tight')
    plt.close(fig)


def plot_strong_scaling():
    ext = load_uninst('results/v3/uninstrumented_extended.json')
    fair = {(r['workload'], r['configuration']): r
            for r in json.loads(Path('results/v3/fair_output.json').read_text())}

    fig, axes = plt.subplots(1, 2, figsize=(13.2, 4.8), constrained_layout=True)

    # Panel A: strong scaling T(1)/T(W)
    scale_workloads = [
        ('deep_persistent', 'deep_persistent (256 rev, 16k lines)', 'o', '#1b9e77'),
        ('persistent', 'persistent (48 rev, 12k lines)', 's', '#d95f02'),
        ('zlib_deflate_512', 'zlib deflate.c (512 rev)', '^', '#7570b3'),
        ('zlib_deflate_1244', 'zlib deflate.c (1244 rev)', 'D', '#e7298a'),
        ('zlib_deflate', 'zlib deflate.c (128 rev)', 'v', '#66a61e'),
        ('zlib_inflate_1244', 'zlib inflate.c (1244 rev)', 'P', '#e6ab02'),
    ]
    ws = [1, 2, 4, 8]
    for w, label, marker, color in scale_workloads:
        t1 = ext[(w, 'full-1')]['median_seconds']
        ys = [t1 / ext[(w, f'full-{n}')]['median_seconds'] for n in ws]
        axes[0].plot(ws, ys, marker=marker, color=color, linewidth=1.8, label=label)
    axes[0].plot(ws, ws, ':', color='#555555', linewidth=1.1, label='Ideal linear (up to 4 P-cores)')
    axes[0].set_xticks(ws)
    axes[0].set_xlabel('Worker threads (Apple M4: 4 P-cores + 6 E-cores)')
    axes[0].set_ylabel('Self-speedup T(1) / T(W) (end-to-end)')
    axes[0].set_title('Strong scaling across deeper & larger workloads')
    axes[0].grid(alpha=0.25)
    axes[0].legend(fontsize=7.5, loc='upper left')

    # Panel B: all 9 workloads speedup vs native --line-porcelain and --porcelain
    all_w = ['zlib_deflate', 'zlib_inflate', 'zlib_deflate_512', 'zlib_deflate_1244',
             'zlib_inflate_1244', 'persistent', 'recent_rewrite', 'deep_persistent', 'deep_rewrite']
    short_labels = ['zlib_def\n(128)', 'zlib_inf\n(128)', 'zlib_def\n(512)', 'zlib_def\n(1244)',
                    'zlib_inf\n(1244)', 'persist\n(48)', 'rewrite\n(48)', 'deep_pers\n(256)', 'deep_rew\n(256)']
    x = np.arange(len(all_w))
    width = 0.27

    best_vs_lp = [best_custom(ext, w)['native_over_custom'] for w in all_w]
    fair_lp = []
    fair_p = []
    for w in all_w:
        mode = 'win' if 'rewrite' in w else 'full'
        fair_lp.append(fair[(w, f'v3_{mode}_8_line_porcelain')]['vs_git_line_porcelain'])
        fair_p.append(fair[(w, f'v3_{mode}_8_porcelain')]['vs_git_porcelain'])

    axes[1].bar(x - width, best_vs_lp, width, label='v3 JSON (best W) vs git --line-porcelain', color='#27ae60')
    axes[1].bar(x, fair_lp, width, label='v3 --format line-porcelain (8w) vs git --line-porcelain', color='#2f80ed')
    axes[1].bar(x + width, fair_p, width, label='v3 --format porcelain (8w) vs git --porcelain', color='#9b51e0')
    axes[1].axhline(1.0, color='#222222', linestyle='--', linewidth=1.1)
    axes[1].set_xticks(x)
    axes[1].set_xticklabels(short_labels, fontsize=7.5)
    axes[1].set_ylabel('End-to-end speedup vs native Git (higher is better)')
    axes[1].set_title('Speedup across all 9 workloads (default & equal-output)')
    axes[1].grid(axis='y', alpha=0.25)
    axes[1].legend(fontsize=7.5, loc='upper left')

    fig.savefig(OUT / 'strong_scaling.png', dpi=180)
    fig.savefig(OUT / 'strong_scaling.svg')
    plt.close(fig)


def plot_fair_output():
    fair = {(r['workload'], r['configuration']): r
            for r in json.loads(Path('results/v3/fair_output.json').read_text())}
    workloads = ['zlib_deflate', 'zlib_deflate_1244', 'persistent', 'recent_rewrite', 'deep_persistent', 'deep_rewrite']
    short = ['zlib_def\n(128)', 'zlib_def\n(1244)', 'persist\n(12k)', 'rewrite\n(12k)', 'deep_pers\n(16k)', 'deep_rew\n(16k)']

    fig, ax = plt.subplots(figsize=(11.5, 4.8), constrained_layout=True)
    x = np.arange(len(workloads))
    width = 0.17

    g_lp = [fair[(w, 'git_line_porcelain')]['median_seconds'] * 1000.0 for w in workloads]
    v_lp = [fair[(w, f'v3_{"win" if "rewrite" in w else "full"}_8_line_porcelain')]['median_seconds'] * 1000.0 for w in workloads]
    g_p = [fair[(w, 'git_porcelain')]['median_seconds'] * 1000.0 for w in workloads]
    v_p = [fair[(w, f'v3_{"win" if "rewrite" in w else "full"}_8_porcelain')]['median_seconds'] * 1000.0 for w in workloads]
    v_j = [fair[(w, f'v3_{"win" if "rewrite" in w else "full"}_8_json')]['median_seconds'] * 1000.0 for w in workloads]

    series = [
        (g_lp, 'git blame --line-porcelain', '#e74c3c'),
        (v_lp, 'pb_blame --format line-porcelain (8w)', '#2f80ed'),
        (g_p, 'git blame --porcelain', '#f39c12'),
        (v_p, 'pb_blame --format porcelain (8w)', '#9b51e0'),
        (v_j, 'pb_blame --format json (8w)', '#27ae60'),
    ]
    for idx, (vals, label, color) in enumerate(series):
        offset = (idx - 2) * width
        bars = ax.bar(x + offset, vals, width, label=label, color=color)
        for bar in bars:
            h = bar.get_height()
            ax.text(bar.get_x() + bar.get_width() / 2, h + 1.0, f'{h:.1f}',
                    ha='center', va='bottom', fontsize=6.5, rotation=90)

    ax.set_xticks(x)
    ax.set_xticklabels(short)
    ax.set_ylim(0, max(g_lp) * 1.2)
    ax.set_ylabel('Median uninstrumented wall time (ms)')
    ax.set_title('Fair output-cost comparison (equal output bytes vs compact JSON)')
    ax.grid(axis='y', alpha=0.25)
    ax.legend(fontsize=8, loc='upper left')
    fig.savefig(OUT / 'fair_output.png', dpi=180)
    fig.savefig(OUT / 'fair_output.svg')
    plt.close(fig)


if __name__ == '__main__':
    plot_progression()
    plot_stage_breakdown()
    plot_strong_scaling()
    plot_fair_output()
    print(f'Generated charts in {OUT}')
