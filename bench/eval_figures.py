"""Turn bench.run_eval results into CSV tables and paper figures.

    .venv/bin/python -m bench.eval_figures [--out results/eval]

Reads OUT/{depth,threads,grid}/<repo>_<state>.json and OUT/repos.json and
writes OUT/figures/:

  runs.csv          every (workload, condition, configuration) row
  repos.csv         repository shape (Table: evaluation repositories)
  depth.csv         geometric-mean speedup by depth, 4 threads, per condition
  conditions.csv    speedup at the default depth and at the best depth, per
                    condition, for all / hot / random files
  mechanism.csv     prefetch counters summed over workloads, by depth
  threads.csv       geometric-mean speedup by thread count, default depth
  grid.csv          geometric-mean speedup by depth x threads (hot files)
  fig_depth.pdf     speedup against depth (main result)
  fig_mechanism.pdf diffs ready when needed, and queued diffs never used (a lower
                    bound: one job can serve several steps), against depth
  fig_threads.pdf   speedup against thread count
  fig_heatmap.pdf   depth x threads
(and a .png of each figure for quick viewing).

Speedups are stock median / configuration median per workload, then the
geometric mean over workloads. Figures are sized for an ACM two-column page
(7 in wide), with text at 8 pt or larger and fonts embedded as TrueType.
"""
import argparse
import csv
import glob
import json
import math
import os
from collections import defaultdict

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.colors import LinearSegmentedColormap, TwoSlopeNorm

REPOS = ['linux', 'llvm-project', 'sqlite']
REPO_LABEL = {'linux': 'Linux', 'llvm-project': 'llvm-project', 'sqlite': 'SQLite'}
STATES = ['none', 'plain', 'bloom']
STATE_LABEL = {'none': 'no commit-graph', 'plain': 'commit-graph', 'bloom': 'commit-graph + Bloom'}
# Categorical slots 1-3 of the reference palette, validated all-pairs on white.
# Two are below 3:1 contrast, so each series also has its own marker, a legend,
# and the CSV tables as the table view.
STATE_COLOR = {'none': '#257de0', 'plain': '#f47230', 'bloom': '#00b894'}
STATE_MARKER = {'none': 'o', 'plain': 's', 'bloom': '^'}
DEFAULT_DEPTH = {'none': 16, 'plain': 16, 'bloom': 256}
INK, INK2, GRID, AXIS = '#191919', '#666666', '#e7e7e7', '#c2c2c2'
FULL_WIDTH = 7.0

plt.rcParams.update({
    'font.family': 'sans-serif', 'font.size': 8, 'axes.titlesize': 8, 'axes.labelsize': 8,
    'xtick.labelsize': 8, 'ytick.labelsize': 8, 'legend.fontsize': 8,
    'pdf.fonttype': 42, 'ps.fonttype': 42,
    'axes.edgecolor': AXIS, 'axes.labelcolor': INK2, 'xtick.color': INK2, 'ytick.color': INK2,
    'text.color': INK, 'axes.spines.top': False, 'axes.spines.right': False,
    'axes.grid': True, 'grid.color': GRID, 'grid.linewidth': 0.5, 'axes.axisbelow': True,
    'lines.linewidth': 1.5, 'lines.markersize': 4.5, 'figure.dpi': 200,
})

def geomean(values):
    values = [v for v in values if v and v > 0]
    return math.exp(sum(map(math.log, values)) / len(values)) if values else None

def load(out, phase):
    rows = []
    for path in sorted(glob.glob(os.path.join(out, phase, '*.json'))):
        repo, state = os.path.basename(path)[:-5].rsplit('_', 1)
        for row in json.load(open(path)):
            row.update(phase=phase, repo=repo, state=state)
            rows.append(row)
    return rows

def resolved_depth(row):
    """The depth a patched row ran at: requested, or the patch's default."""
    if row['depth'] is not None:
        return row['depth']
    if row.get('counters') and 'depth' in row['counters']:
        return row['counters']['depth']
    return DEFAULT_DEPTH[row['state']]

def write_csv(path, rows, fields):
    with open(path, 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=fields, extrasaction='ignore')
        writer.writeheader()
        for row in rows:
            writer.writerow({k: (round(v, 4) if isinstance(v, float) else v) for k, v in row.items()})

def subset(kind):
    return {'all': lambda w: True, 'hot': lambda w: w.get('kind') == 'hot',
            'random': lambda w: w.get('kind', '').startswith('random')}[kind]

def present(rows, key):
    order = REPOS if key == 'repo' else STATES
    found = {r[key] for r in rows}
    return [x for x in order if x in found]

def save(fig, figdir, name):
    fig.savefig(os.path.join(figdir, name + '.pdf'), bbox_inches='tight')
    fig.savefig(os.path.join(figdir, name + '.png'), bbox_inches='tight')
    plt.close(fig)

def state_legend(fig, states):
    handles = [plt.Line2D([], [], color=STATE_COLOR[s], marker=STATE_MARKER[s], label=STATE_LABEL[s])
               for s in states]
    fig.legend(handles=handles, loc='lower center', ncol=len(states), frameon=False,
               bbox_to_anchor=(0.5, 1.0))

def log2_depth_axis(ax, depths):
    ax.set_xscale('log', base=2)
    ax.set_xticks(depths)
    ax.set_xticklabels([str(d) for d in depths])
    ax.minorticks_off()

FILE_ROWS = (('hot', 'hot files'), ('random', 'random files'))

def speedup_panels(table, repos, states, x):
    """Rows: hot files, random files. Columns: repositories. One line per state."""
    fig, axes = plt.subplots(2, len(repos), figsize=(FULL_WIDTH, 3.6), sharex='col', sharey=True,
                             squeeze=False)
    for (files, label), row in zip(FILE_ROWS, axes):
        for ax, repo in zip(row, repos):
            ax.files = files
            for state in states:
                pts = sorted((t[x], t['speedup_geomean']) for t in table
                             if t['repo'] == repo and t['state'] == state and t['files'] == files)
                if pts:
                    xs, ys = zip(*pts)
                    ax.plot(xs, ys, color=STATE_COLOR[state], marker=STATE_MARKER[state], clip_on=False)
            ax.axhline(1.0, color=INK2, linewidth=0.8, linestyle='--')
            if files == 'hot':
                ax.set_title(REPO_LABEL[repo], color=INK)
        row[0].set_ylabel(f'{label}: speedup\nover stock Git')
    return fig, axes

def depth_outputs(rows, figdir):
    rows = [r for r in rows if r['build'] == 'patched' and r['threads'] == 4]
    table = []
    for (repo, state) in sorted({(r['repo'], r['state']) for r in rows}):
        cond = [r for r in rows if r['repo'] == repo and r['state'] == state]
        for depth in sorted({resolved_depth(r) for r in cond if r['depth'] is not None}):
            for kind in ('all', 'hot', 'random'):
                sel = [r for r in cond if r['depth'] == depth and subset(kind)(r)]
                if sel:
                    table.append(dict(repo=repo, state=state, depth=depth, files=kind,
                                      workloads=len(sel),
                                      speedup_geomean=geomean([r['speedup_vs_stock'] for r in sel]),
                                      rss_vs_stock_geomean=geomean([r['rss_vs_stock'] for r in sel])))
    write_csv(os.path.join(figdir, 'depth.csv'), table,
              ['repo', 'state', 'depth', 'files', 'workloads', 'speedup_geomean', 'rss_vs_stock_geomean'])

    # Default vs best depth per condition.
    cond_rows = []
    for (repo, state) in sorted({(r['repo'], r['state']) for r in rows}):
        cond = [r for r in rows if r['repo'] == repo and r['state'] == state]
        for kind in ('all', 'hot', 'random'):
            sel = [r for r in cond if subset(kind)(r)]
            defaults = [r for r in sel if r['depth'] is None]
            default = geomean([r['speedup_vs_stock'] for r in defaults])
            default_depth = max((resolved_depth(r) for r in defaults),
                                key=[resolved_depth(r) for r in defaults].count, default=None)
            by_depth = {d: geomean([r['speedup_vs_stock'] for r in sel if r['depth'] == d])
                        for d in {r['depth'] for r in sel if r['depth'] is not None}}
            by_depth = {d: v for d, v in by_depth.items() if v}
            # The default configuration is a candidate too, at the depth it ran at.
            if default and (default_depth not in by_depth or default > by_depth[default_depth]):
                by_depth[default_depth] = default
            if not by_depth:
                continue
            best = max(by_depth, key=by_depth.get)
            cond_rows.append(dict(repo=repo, state=state, files=kind,
                                  default_depth=default_depth, default_speedup=default,
                                  best_depth=best, best_speedup=by_depth[best],
                                  workloads=len({r['workload'] for r in sel})))
    write_csv(os.path.join(figdir, 'conditions.csv'), cond_rows,
              ['repo', 'state', 'files', 'workloads', 'default_depth', 'default_speedup',
               'best_depth', 'best_speedup'])

    repos = present(rows, 'repo')
    if not repos:
        return
    states = present(rows, 'state')
    fig, axes = speedup_panels(table, repos, states, 'depth')
    for row in axes:
        for ax, repo in zip(row, repos):
            for state in states:
                # Ring the patch's default depth for this state.
                d = DEFAULT_DEPTH[state]
                pts = dict((t['depth'], t['speedup_geomean']) for t in table
                           if t['repo'] == repo and t['state'] == state and t['files'] == ax.files)
                if d in pts:
                    ax.plot([d], [pts[d]], marker='o', markersize=10, markerfacecolor='none',
                            markeredgecolor=STATE_COLOR[state], markeredgewidth=1.2, linestyle='none')
            log2_depth_axis(ax, sorted({t['depth'] for t in table if t['repo'] == repo}))
    for ax in axes[-1]:
        ax.set_xlabel('lookahead depth (commits)')
    fig.tight_layout()
    state_legend(fig, states)
    save(fig, figdir, 'fig_depth')

def mechanism_outputs(rows, figdir):
    rows = [r for r in rows if r['build'] == 'patched' and r['threads'] == 4 and r.get('counters')]
    table = []
    for key in sorted({(r['repo'], r['state'], resolved_depth(r), r['depth'] is None) for r in rows}):
        repo, state, depth, is_default = key
        if is_default:
            continue  # the same depth also appears explicitly
        sel = [r for r in rows if (r['repo'], r['state'], r['depth']) == (repo, state, depth)]
        total = defaultdict(int)
        for r in sel:
            for k, v in r['counters'].items():
                if k != 'depth':
                    total[k] += v
        needed = total['hit'] + total['waited'] + total['stolen'] + total['missed']
        used = total['hit'] + total['waited'] + total['stolen']
        table.append(dict(repo=repo, state=state, depth=depth, workloads=len(sel), **total,
                          diffs_needed=needed,
                          ready_share=total['hit'] / needed if needed else None,
                          waited_share=total['waited'] / needed if needed else None,
                          stolen_share=total['stolen'] / needed if needed else None,
                          missed_share=total['missed'] / needed if needed else None,
                          # A job is keyed by (parent blob, target blob, path), so one job can serve
                          # several steps and uses can exceed submissions: this is a lower bound on
                          # the share of queued diffs never used.
                          wasted_share=max(0, total['submitted'] - used) / total['submitted'] if total['submitted'] else None,
                          uses_per_job=used / total['submitted'] if total['submitted'] else None,
                          lookahead_steps_per_needed_diff=total['lookahead_steps'] / needed if needed else None))
    write_csv(os.path.join(figdir, 'mechanism.csv'), table,
              ['repo', 'state', 'depth', 'workloads', 'diffs_needed', 'submitted', 'hit', 'waited', 'stolen',
               'missed', 'lookahead_steps', 'new_origins', 'dead', 'ready_share', 'waited_share',
               'stolen_share', 'missed_share', 'wasted_share', 'uses_per_job', 'lookahead_steps_per_needed_diff'])

    repos = present(table, 'repo')
    if not repos:
        return
    states = present(table, 'state')
    metrics = [('ready_share', 'diffs ready\nwhen needed (%)'), ('wasted_share', 'queued diffs never\nused (%, lower bound)')]
    fig, axes = plt.subplots(2, len(repos), figsize=(FULL_WIDTH, 3.6), sharex='col', sharey='row',
                             squeeze=False)
    for col, repo in enumerate(repos):
        depths = sorted({t['depth'] for t in table if t['repo'] == repo})
        for row, (metric, label) in enumerate(metrics):
            ax = axes[row][col]
            for state in states:
                pts = sorted((t['depth'], t[metric]) for t in table
                             if t['repo'] == repo and t['state'] == state and t[metric] is not None)
                if pts:
                    xs, ys = zip(*pts)
                    ax.plot(xs, [100 * y for y in ys], color=STATE_COLOR[state], marker=STATE_MARKER[state], clip_on=False)
            ax.set_ylim(0, 100)
            log2_depth_axis(ax, depths)
            if col == 0:
                ax.set_ylabel(label)
            if row == 0:
                ax.set_title(REPO_LABEL[repo], color=INK)
            else:
                ax.set_xlabel('lookahead depth (commits)')
    fig.tight_layout()
    state_legend(fig, states)
    save(fig, figdir, 'fig_mechanism')

def threads_outputs(rows, figdir):
    rows = [r for r in rows if r['build'] == 'patched' and r['depth'] is None]
    table = []
    for (repo, state, threads) in sorted({(r['repo'], r['state'], r['threads']) for r in rows}):
        for kind in ('all', 'hot', 'random'):
            sel = [r for r in rows if (r['repo'], r['state'], r['threads']) == (repo, state, threads)
                   and subset(kind)(r)]
            if sel:
                table.append(dict(repo=repo, state=state, threads=threads, files=kind, workloads=len(sel),
                                  speedup_geomean=geomean([r['speedup_vs_stock'] for r in sel]),
                                  rss_vs_stock_geomean=geomean([r['rss_vs_stock'] for r in sel])))
    write_csv(os.path.join(figdir, 'threads.csv'), table,
              ['repo', 'state', 'threads', 'files', 'workloads', 'speedup_geomean', 'rss_vs_stock_geomean'])
    repos = present(table, 'repo')
    if not repos:
        return
    states = present(table, 'state')
    fig, axes = speedup_panels(table, repos, states, 'threads')
    for row in axes:
        for ax, repo in zip(row, repos):
            threads = sorted({t['threads'] for t in table if t['repo'] == repo})
            ax.set_xscale('log', base=2)
            ax.set_xticks(threads)
            ax.set_xticklabels([str(t) for t in threads])
            ax.minorticks_off()
    for ax in axes[-1]:
        ax.set_xlabel('threads (default depth)')
    fig.tight_layout()
    state_legend(fig, states)
    save(fig, figdir, 'fig_threads')

def grid_outputs(rows, figdir):
    rows = [r for r in rows if r['build'] == 'patched' and r['threads'] and r['threads'] > 1
            and r['depth'] is not None]
    table = []
    for (repo, state, threads, depth) in sorted({(r['repo'], r['state'], r['threads'], r['depth']) for r in rows}):
        sel = [r for r in rows if (r['repo'], r['state'], r['threads'], r['depth']) == (repo, state, threads, depth)]
        table.append(dict(repo=repo, state=state, threads=threads, depth=depth, workloads=len(sel),
                          speedup_geomean=geomean([r['speedup_vs_stock'] for r in sel])))
    write_csv(os.path.join(figdir, 'grid.csv'), table,
              ['repo', 'state', 'threads', 'depth', 'workloads', 'speedup_geomean'])
    conditions = sorted({(t['repo'], t['state']) for t in table})
    if not conditions:
        return
    values = [t['speedup_geomean'] for t in table]
    lo, hi = min(min(values), 0.95), max(max(values), 1.05)
    # Diverging: red below stock, gray at 1.0x, blue above.
    cmap = LinearSegmentedColormap.from_list('div', ['#b42c2d', '#ec4647', '#efefef', '#519ced', '#0f4a96'])
    norm = TwoSlopeNorm(vmin=lo, vcenter=1.0, vmax=hi)
    fig, axes = plt.subplots(1, len(conditions), figsize=(FULL_WIDTH, 1.9), squeeze=False)
    for ax, (repo, state) in zip(axes[0], conditions):
        cells = [t for t in table if (t['repo'], t['state']) == (repo, state)]
        threads = sorted({t['threads'] for t in cells})
        depths = sorted({t['depth'] for t in cells})
        grid = [[next((t['speedup_geomean'] for t in cells if t['threads'] == th and t['depth'] == d), float('nan'))
                 for d in depths] for th in threads]
        image = ax.imshow(grid, cmap=cmap, norm=norm, aspect='auto', origin='lower')
        for i, th in enumerate(threads):
            for j, d in enumerate(depths):
                v = grid[i][j]
                if not math.isnan(v):
                    dark = abs(norm(v) - 0.5) > 0.32
                    ax.text(j, i, f'{v:.2f}', ha='center', va='center', fontsize=8,
                            color='#ffffff' if dark else INK)
        ax.set_xticks(range(len(depths)))
        ax.set_xticklabels([str(d) for d in depths])
        ax.set_yticks(range(len(threads)))
        ax.set_yticklabels([str(t) for t in threads])
        ax.grid(False)
        for spine in ax.spines.values():
            spine.set_visible(False)
        ax.set_xlabel('lookahead depth (commits)')
        ax.set_ylabel('threads')
        ax.set_title(f'{REPO_LABEL[repo]}, {STATE_LABEL[state]} (hot files)', color=INK)
    bar = fig.colorbar(image, ax=axes[0].tolist(), fraction=0.03, pad=0.02)
    bar.set_label('speedup over stock Git')
    bar.outline.set_visible(False)
    save(fig, figdir, 'fig_heatmap')

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--out', default='results/eval')
    args = parser.parse_args()
    figdir = os.path.join(args.out, 'figures')
    os.makedirs(figdir, exist_ok=True)

    manifest_path = os.path.join(args.out, 'repos.json')
    if os.path.exists(manifest_path):
        manifest = json.load(open(manifest_path))
        write_csv(os.path.join(figdir, 'repos.csv'),
                  [dict(repo=k, **{f: v[f] for f in v if f != 'repo'}) for k, v in manifest.items()],
                  ['repo', 'revision', 'commit_date', 'commits', 'merges', 'merge_fraction',
                   'first_parent_commits', 'tree_files', 'pack_mib', 'url', 'condition'])

    all_rows = []
    for phase in ('depth', 'threads', 'grid'):
        rows = load(args.out, phase)
        all_rows += rows
        if rows:
            {'depth': lambda r: (depth_outputs(r, figdir), mechanism_outputs(r, figdir)),
             'threads': lambda r: threads_outputs(r, figdir),
             'grid': lambda r: grid_outputs(r, figdir)}[phase](rows)
    for r in all_rows:
        r.update({f'counter_{k}': v for k, v in (r.get('counters') or {}).items()})
    counter_fields = sorted({k for r in all_rows for k in r if k.startswith('counter_')})
    write_csv(os.path.join(figdir, 'runs.csv'), all_rows,
              ['phase', 'repo', 'state', 'workload', 'kind', 'bytes', 'lines', 'commits_touching', 'build',
               'threads', 'depth', 'runs', 'median_ms', 'min_ms', 'speedup_vs_stock', 'rss_mb',
               'rss_vs_stock', *counter_fields])
    print(f'{len(all_rows)} rows -> {figdir}')

if __name__ == '__main__':
    main()
