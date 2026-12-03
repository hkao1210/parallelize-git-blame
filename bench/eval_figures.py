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
  bounds.csv        per hot file: xdiff share p of stock blame (OUT/profile/,
                    bench.profile_eval), the ceiling for overlapping xdiff with
                    the serial walk, min(1/(1-p), n+1) with n = 4 workers, the
                    fork-join Amdahl bound 1/((1-p)+p/(n+1)) for comparison, and
                    the measured speedup
  spread.csv        run-to-run spread (max - min) / median per configuration
                    (runs that recorded walls_ms)
  fig_depth.pdf     speedup against depth (main result)
  fig_mechanism.pdf diffs ready when needed, and queued diffs never used (a lower
                    bound: one job can serve several steps), against depth
  fig_threads.pdf   speedup against thread count
  workers.csv, fig_workers.pdf
                    worker sweep: stock code path, 1, 2, 4, 8 workers, with CPU time
  fig_heatmap.pdf   depth x workers, hot files, Bloom-filter state of each repository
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
STATE_LABEL = {'none': 'none (no commit-graph)', 'plain': 'plain (commit-graph)', 'bloom': 'Bloom (+ Bloom filters)'}
# Categorical slots 1-3 of the reference palette, validated all-pairs on white.
# Two are below 3:1 contrast, so each series also has its own marker, a legend,
# and the CSV tables as the table view.
STATE_COLOR = {'none': '#257de0', 'plain': '#f47230', 'bloom': '#00b894'}
STATE_MARKER = {'none': 'o', 'plain': 's', 'bloom': '^'}
DEFAULT_DEPTH = {'none': 16, 'plain': 16, 'bloom': 256}
INK, INK2, GRID, AXIS = '#191919', '#666666', '#e7e7e7', '#c2c2c2'
FULL_WIDTH = 6.9  # a little under the 7 in text width, so placed text stays >= 8 pt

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

def state_legend(fig, states, ring=False):
    handles = [plt.Line2D([], [], color=STATE_COLOR[s], marker=STATE_MARKER[s], label=STATE_LABEL[s])
               for s in states]
    if ring:
        # The ring drawn around each state's default depth (fig_depth).
        handles.append(plt.Line2D([], [], marker='o', markersize=10, markerfacecolor='none',
                                  markeredgecolor=INK, markeredgewidth=1.2, linestyle='none',
                                  label='default depth'))
    fig.legend(handles=handles, loc='lower center', ncol=len(handles), frameon=False,
               bbox_to_anchor=(0.5, 1.0))

def log2_depth_axis(ax, depths):
    ax.set_xscale('log', base=2)
    ax.set_xticks(depths)
    ax.set_xticklabels([str(d) for d in depths])
    ax.minorticks_off()

FILE_ROWS = (('hot', 'hot files'), ('random', 'random files'))

def speedup_panels(table, repos, states, x, file_rows=FILE_ROWS):
    """Rows: hot files, random files (or file_rows). Columns: repositories. One line per state."""
    fig, axes = plt.subplots(len(file_rows), len(repos), figsize=(FULL_WIDTH, 1.8 * len(file_rows) + 0.2),
                             sharex='col', sharey=True, squeeze=False)
    for (files, label), row in zip(file_rows, axes):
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

def depth_outputs(rows, figdir, adaptive=None):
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
            # The "default" configuration (no depth requested) only checks that
            # the patch picks D; its speedup is a separate measurement of the
            # same configuration as the explicit depth D. One source per number:
            # the default speedup is the explicit depth-D row, as in depth.csv.
            defaults = [r for r in sel if r['depth'] is None]
            default_depth = max((resolved_depth(r) for r in defaults),
                                key=[resolved_depth(r) for r in defaults].count, default=None)
            by_depth = {d: geomean([r['speedup_vs_stock'] for r in sel if r['depth'] == d])
                        for d in {r['depth'] for r in sel if r['depth'] is not None}}
            by_depth = {d: v for d, v in by_depth.items() if v}
            if not by_depth:
                continue
            default = by_depth.get(default_depth)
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
            depths = sorted({t['depth'] for t in table if t['repo'] == repo})
            ticks, labels = depths, [str(d) for d in depths]
            if adaptive:
                # The adaptive default has no fixed depth: one point per state at
                # the right, apart from the fixed-depth curves.
                x = depths[-1] * 4
                ax.axvline(depths[-1] * 2, color=AXIS, linewidth=0.8, linestyle=':')
                for state in states:
                    v = adaptive.get((repo, state, ax.files))
                    if v:
                        ax.plot([x], [v], color=STATE_COLOR[state], marker=STATE_MARKER[state],
                                markersize=6, markeredgecolor=INK, markeredgewidth=0.6,
                                linestyle='none', clip_on=False)
                ticks, labels = depths + [x], labels + ['adaptive']
            else:
                # Ring the fixed default depth for each state.
                for state in states:
                    d = DEFAULT_DEPTH[state]
                    pts = dict((t['depth'], t['speedup_geomean']) for t in table
                               if t['repo'] == repo and t['state'] == state and t['files'] == ax.files)
                    if d in pts:
                        ax.plot([d], [pts[d]], marker='o', markersize=10, markerfacecolor='none',
                                markeredgecolor=STATE_COLOR[state], markeredgewidth=1.2, linestyle='none')
            log2_depth_axis(ax, ticks)
            ax.set_xticklabels(labels)
    for ax in axes[-1]:
        ax.set_xlabel('lookahead depth (commits)')
    fig.tight_layout()
    state_legend(fig, states, ring=not adaptive)
    save(fig, figdir, 'fig_depth')

def adaptive_outputs(rows, depth_rows, figdir):
    """Adaptive default vs fixed 16 and 256 (same binary and session), and vs the
    best fixed depth of the depth sweep. Returns {(repo, state, files): speedup}."""
    rows = [r for r in rows if r['build'] == 'patched' and r['threads'] == 4]
    sweep = [r for r in depth_rows if r['build'] == 'patched' and r['threads'] == 4
             and r['depth'] is not None]
    table, points = [], {}
    for (repo, state) in sorted({(r['repo'], r['state']) for r in rows}):
        for kind in ('all', 'hot', 'random'):
            sel = [r for r in rows if (r['repo'], r['state']) == (repo, state) and subset(kind)(r)]
            if not sel:
                continue
            at = lambda d: geomean([r['speedup_vs_stock'] for r in sel if r['depth'] == d])
            swept = [r for r in sweep if (r['repo'], r['state']) == (repo, state) and subset(kind)(r)]
            by_depth = {d: geomean([r['speedup_vs_stock'] for r in swept if r['depth'] == d])
                        for d in {r['depth'] for r in swept}}
            best = max(by_depth, key=by_depth.get) if by_depth else None
            points[(repo, state, kind)] = at(None)
            table.append(dict(repo=repo, state=state, files=kind, workloads=len({r['workload'] for r in sel}),
                              fixed16=at(16), fixed256=at(256), adaptive=at(None),
                              old_default=at(DEFAULT_DEPTH[state]),
                              best_fixed_depth=best, best_fixed=by_depth.get(best),
                              adaptive_rss=geomean([r['rss_vs_stock'] for r in sel if r['depth'] is None])))
    write_csv(os.path.join(figdir, 'adaptive.csv'), table,
              ['repo', 'state', 'files', 'workloads', 'fixed16', 'fixed256', 'old_default', 'adaptive',
               'best_fixed_depth', 'best_fixed', 'adaptive_rss'])
    per_file = []
    for r in rows:
        if r['depth'] is None and r.get('counters'):
            c = r['counters']
            per_file.append(dict(repo=r['repo'], state=r['state'], workload=r['workload'], kind=r['kind'],
                                 speedup=r['speedup_vs_stock'],
                                 fixed16=next((x['speedup_vs_stock'] for x in rows if x['workload'] == r['workload']
                                               and x['state'] == r['state'] and x['depth'] == 16), None),
                                 fixed256=next((x['speedup_vs_stock'] for x in rows if x['workload'] == r['workload']
                                                and x['state'] == r['state'] and x['depth'] == 256), None),
                                 final_depth=c.get('depth'), depth_lo=c.get('depth_lo'), depth_hi=c.get('depth_hi'),
                                 grows=c.get('grows'), shrinks=c.get('shrinks'),
                                 gain_ms=c.get('gain_ms'), waste_ms=c.get('waste_ms')))
    write_csv(os.path.join(figdir, 'adaptive_files.csv'), per_file,
              ['repo', 'state', 'workload', 'kind', 'speedup', 'fixed16', 'fixed256', 'final_depth',
               'depth_lo', 'depth_hi', 'grows', 'shrinks', 'gain_ms', 'waste_ms'])
    return points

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
    # One row to save space in the paper; the never-used share (a lower bound)
    # stays in mechanism.csv and is quoted in the text.
    metrics = [('ready_share', 'diffs ready\nwhen needed (%)')]
    fig, axes = plt.subplots(1, len(repos), figsize=(FULL_WIDTH, 2.0), sharex='col', sharey='row',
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
            if row == len(metrics) - 1:
                ax.set_xlabel('lookahead depth (commits)')
    fig.tight_layout()
    state_legend(fig, states)
    save(fig, figdir, 'fig_mechanism')

def workers_outputs(rows, figdir):
    """Worker sweep (phase 'workers'): stock code path (0 workers), then 1, 2,
    4 and 8 workers at the default depth, with CPU time. Writes workers.csv
    and fig_workers (speedup against workers, hot and random files)."""
    rows = [r for r in rows if r['build'] == 'patched' and r.get('workers') is not None]
    table = []
    for (repo, state, workers) in sorted({(r['repo'], r['state'], r['workers']) for r in rows}):
        for kind in ('all', 'hot', 'random'):
            sel = [r for r in rows if (r['repo'], r['state'], r['workers']) == (repo, state, workers)
                   and subset(kind)(r)]
            if sel:
                table.append(dict(repo=repo, state=state, workers=workers, files=kind, workloads=len(sel),
                                  speedup_geomean=geomean([r['speedup_vs_stock'] for r in sel]),
                                  cpu_vs_stock_geomean=geomean([r['cpu_vs_stock'] for r in sel]),
                                  rss_vs_stock_geomean=geomean([r['rss_vs_stock'] for r in sel])))
    write_csv(os.path.join(figdir, 'workers.csv'), table,
              ['repo', 'state', 'workers', 'files', 'workloads', 'speedup_geomean', 'cpu_vs_stock_geomean',
               'rss_vs_stock_geomean'])
    repos = present(table, 'repo')
    if not repos:
        return
    states = present(table, 'state')
    counts = sorted({t['workers'] for t in table})
    # Evenly spaced categories: 0 (stock code path), 1, 2, 4, 8 workers.
    plot = [dict(t, threads=counts.index(t['workers'])) for t in table]
    # Hot files only: random files stay within a few percent of 1.0 (workers.csv).
    fig, axes = speedup_panels(plot, repos, states, 'threads', file_rows=FILE_ROWS[:1])
    for row in axes:
        for ax in row:
            ax.set_xticks(range(len(counts)))
            ax.set_xticklabels(['stock' if c == 0 else str(c) for c in counts])
            ax.minorticks_off()
    for ax in axes[-1]:
        ax.set_xlabel('workers (default depth)')
    fig.tight_layout()
    state_legend(fig, states)
    save(fig, figdir, 'fig_workers')

def threads_outputs(rows, figdir, xlabel='threads (default depth)', name='threads'):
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
    write_csv(os.path.join(figdir, f'{name}.csv'), table,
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
        ax.set_xlabel(xlabel)
    fig.tight_layout()
    state_legend(fig, states)
    save(fig, figdir, 'fig_' + name)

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
    # The figure tests whether more workers help once a deep lookahead exposes
    # more diffs, so it shows the state where workers have the most to do in
    # every repository: Bloom filters, which give diffs their largest share of
    # blame time. grid.csv keeps every condition that was run.
    conditions = sorted({(t['repo'], t['state']) for t in table if t['state'] == 'bloom'})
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
        if ax is axes[0][0]:
            ax.set_ylabel('workers')
        # The state is the same in every panel (Bloom filters): the caption says so.
        ax.set_title(REPO_LABEL[repo], color=INK)
    bar = fig.colorbar(image, ax=axes[0].tolist(), fraction=0.03, pad=0.02)
    bar.set_label('speedup over stock Git')
    bar.outline.set_visible(False)
    save(fig, figdir, 'fig_heatmap')

def bounds_outputs(depth_rows, out, figdir):
    """Per hot file: stock time, xdiff share p (bench.profile_eval), and the
    measured speedup at the default depth and at depth 1024 with 4 workers.
    Workers diff while the main thread walks, so the two overlap: the run takes
    at least the serial (1-p) part and at least all work over n+1 threads, and
    the ceiling is min(1/(1-p), n+1). The fork-join bound 1/((1-p)+p/(n+1)),
    which assumes the main thread waits for every diff, is kept for comparison."""
    measured = {}
    for r in depth_rows:
        if r['build'] == 'patched' and r['threads'] == 4:
            measured[(r['repo'], r['state'], r['workload'], 'default' if r['depth'] is None else r['depth'])] = r
    rows = []
    for path in sorted(glob.glob(os.path.join(out, 'profile', '*.json'))):
        repo, state = os.path.basename(path)[:-5].rsplit('_', 1)
        for p in json.load(open(path)):
            wall = p['wall_stock']
            xdiff = p['diff_hunks_total'] - p['blame_chunk_cb']
            share = xdiff / wall
            ceiling = min(1 / (1 - share), 5)
            forkjoin = 1 / ((1 - share) + share / 5)
            d = measured.get((repo, state, p['workload'], DEFAULT_DEPTH[state]))
            deep = measured.get((repo, state, p['workload'], 1024))
            rows.append(dict(repo=repo, state=state, workload=p['workload'], stock_ms=wall,
                             xdiff_share=share, ceiling=ceiling, forkjoin=forkjoin,
                             speedup_default=d and d['speedup_vs_stock'],
                             depth_default=d and resolved_depth(d),
                             speedup_1024=deep and deep['speedup_vs_stock'],
                             share_of_ceiling=d and d['speedup_vs_stock'] / ceiling,
                             # Fraction of the achievable gain: no credit for 1.0x.
                             gain_fraction=d and (d['speedup_vs_stock'] - 1) / (ceiling - 1)))
    if rows:
        write_csv(os.path.join(figdir, 'bounds.csv'), rows,
                  ['repo', 'state', 'workload', 'stock_ms', 'xdiff_share', 'ceiling', 'forkjoin',
                   'depth_default', 'speedup_default', 'speedup_1024', 'share_of_ceiling',
                   'gain_fraction'])

def spread_outputs(all_rows, figdir):
    """Run-to-run variation: for every configuration with per-run times, the
    spread (max - min) / median, summarized per repository and file kind."""
    groups = defaultdict(list)
    for r in all_rows:
        walls = r.get('walls_ms')
        if walls and len(walls) >= 3:
            med = sorted(walls)[len(walls) // 2]
            kind = 'hot' if r.get('kind') == 'hot' else 'random'
            groups[(r['repo'], kind)].append((max(walls) - min(walls)) / med)
    rows = []
    for (repo, kind), v in sorted(groups.items()):
        v.sort()
        rows.append(dict(repo=repo, kind=kind, configurations=len(v), median_spread=v[len(v) // 2],
                         p90_spread=v[int(0.9 * (len(v) - 1))], max_spread=v[-1]))
    if rows:
        write_csv(os.path.join(figdir, 'spread.csv'), rows,
                  ['repo', 'kind', 'configurations', 'median_spread', 'p90_spread', 'max_spread'])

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

    phases = {p: load(args.out, p) for p in ('depth', 'threads', 'grid', 'adaptive', 'threads_adaptive',
                                              'workers')}
    all_rows = [r for rows in phases.values() for r in rows]
    adaptive = adaptive_outputs(phases['adaptive'], phases['depth'], figdir) if phases['adaptive'] else None
    if phases['depth']:
        depth_outputs(phases['depth'], figdir, adaptive)
        mechanism_outputs(phases['depth'], figdir)
    if phases['threads_adaptive']:  # adaptive depth (parked; see docs/adaptive-depth.md)
        threads_outputs(phases['threads_adaptive'], figdir, 'threads (adaptive depth)', 'threads_adaptive')
    if phases['threads']:
        threads_outputs(phases['threads'], figdir)
    if phases['workers']:
        workers_outputs(phases['workers'], figdir)
    if phases['grid']:
        grid_outputs(phases['grid'], figdir)
    if phases['depth']:
        bounds_outputs(phases['depth'], args.out, figdir)
    spread_outputs(all_rows, figdir)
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
