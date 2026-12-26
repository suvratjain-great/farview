#!/usr/bin/env python3
"""Compares two builds in the result files run.mjs wrote.

    analyze.py [--base tailremote] [--new farview] [--all] results.jsonl...

For every profile and metric: each build's median and range, the change in the median, and a
verdict from an exact two-sided Mann-Whitney (rank sum) test. "~" means the runs do not tell
the builds apart (p >= 0.05). With some hundreds of comparisons a few will pass by chance, so
read a lone verdict with that in mind. Standard library only.
"""
import argparse
import itertools
import json
import math
import statistics

HIGHER_IS_BETTER = ('fps', 'upload_mbit', 'download_mbit', 'psnr_db', 'stream_width')
# Descriptions of the run rather than qualities of a build.
NO_VERDICT = ('.mbit', '.qp', 'jitter_target_ms', 'source_fps', 'audio_packets_per_s', 'link.')


def rank_sum_p(a, b):
    """Exact two-sided p-value of the rank sum, ties sharing their mean rank."""
    values = sorted(a + b)
    rank = {v: values.index(v) + (values.count(v) + 1) / 2 for v in set(values)}
    ranks = [rank[v] for v in a + b]
    mean = len(a) * sum(ranks) / len(ranks)
    seen = abs(sum(ranks[:len(a)]) - mean)
    if math.comb(len(ranks), len(a)) > 200000:
        raise SystemExit('too many runs for the exact test')
    extreme = total = 0
    for group in itertools.combinations(ranks, len(a)):
        total += 1
        extreme += abs(sum(group) - mean) >= seen - 1e-9
    return extreme / total


def load(files):
    data, failures = {}, []
    for name in files:
        with open(name) as handle:
            for line in handle:
                run = json.loads(line)
                where = run['profile'] + (' +audio' if run.get('audio') else '')
                if run.get('error'):
                    failures.append(f"{where} {run['build']} rep {run['rep']}: {run['error'][:150]}")
                    continue
                for metric, value in run['m'].items():
                    if isinstance(value, (int, float)):
                        builds = data.setdefault((where, metric), {})
                        builds.setdefault(run['build'], []).append(value)
    return data, failures


def verdict(metric, base, new):
    if any(part in metric for part in NO_VERDICT):
        return ''
    if min(len(base), len(new)) < 4:
        return 'too few runs'
    p = rank_sum_p(base, new)
    if p >= 0.05:
        return '~'
    diff = statistics.median(new) - statistics.median(base)
    if diff == 0:
        diff = statistics.mean(new) - statistics.mean(base)
    higher = any(metric.endswith(h) for h in HIGHER_IS_BETTER)
    return f"{'better' if (diff > 0) == higher else 'WORSE'} (p={p:.3f})"


def show(values):
    def fmt(x):
        return f'{x:.0f}' if abs(x) >= 100 else f'{x:.1f}'
    return f'{fmt(statistics.median(values))} [{fmt(min(values))}–{fmt(max(values))}] n={len(values)}'


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--base', default='tailremote')
    parser.add_argument('--new', default='farview')
    parser.add_argument('--all', action='store_true', help='also list metrics that are zero in both')
    parser.add_argument('files', nargs='+')
    args = parser.parse_args()
    data, failures = load(args.files)
    last = None
    for (where, metric), builds in sorted(data.items()):
        base, new = builds.get(args.base), builds.get(args.new)
        if not base or not new or (not args.all and not any(base + new)):
            continue
        if where != last:
            print(f'\n### {where}\n\n| metric | {args.base} | {args.new} | change | verdict |')
            print('|---|---|---|---|---|')
            last = where
        was, now = statistics.median(base), statistics.median(new)
        change = f'{(now - was) / was * 100:+.0f}%' if was else f'{now - was:+.1f}'
        print(f'| {metric} | {show(base)} | {show(new)} | {change} | {verdict(metric, base, new)} |')
    if failures:
        print('\nRuns that failed and are not counted:')
        for failure in failures:
            print('- ' + failure)


if __name__ == '__main__':
    main()
