# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 WuwaTFR contributors

import argparse
import csv
import hashlib
import pathlib


def verify(report, baseline, evidence_baseline):
    lines = baseline.read_text().splitlines()
    identity = dict(line[2:].split('=', 1) for line in lines if line.startswith('# '))
    expected = list(csv.DictReader([line for line in lines if not line.startswith('#')], delimiter='\t'))
    with (report / 'shaders.tsv').open() as stream:
        shaders = list(csv.DictReader(stream, delimiter='\t'))
    with (report / 'sites.tsv').open() as stream:
        actual = list(csv.DictReader(stream, delimiter='\t'))
    fingerprint = hashlib.sha256(('\n'.join(sorted(s['sha256'] for s in shaders)) + '\n').encode()).hexdigest()
    if len(shaders) != int(identity['shader_count']) or fingerprint != identity['corpus_identity_sha256']:
        raise ValueError('Wrong or incomplete capture corpus')
    if any(s['parse_error'] for s in shaders):
        raise ValueError('Real corpus decode regression')
    if sum(not s['flow_error'] for s in shaders) != int(identity['supported_flow_graphs']):
        raise ValueError('Flow support baseline changed; review required')
    def normalize(row):
        return (row['sha256'], int(row['offset']), int(row['delta_bytes']), int(row['may_reach_table']))
    actual_sites, expected_sites = {normalize(r) for r in actual}, {normalize(r) for r in expected}
    if len(actual_sites) != len(actual) or actual_sites != expected_sites:
        raise ValueError(f'Per-site regression: missing={expected_sites - actual_sites}, extra={actual_sites - expected_sites}')
    expected_uncertain = {(r['sha256'], r['offset']) for r in expected if r['uncertain'] == '1'}
    actual_uncertain = {(r['sha256'], r['offset']) for r in actual if r['uncertainties']}
    if actual_uncertain != expected_uncertain:
        raise ValueError('Uncertainty baseline changed; review required')
    with evidence_baseline.open() as stream:
        expected_evidence = list(csv.DictReader(stream, delimiter='\t'))
    with (report / 'evidence.tsv').open() as stream:
        actual_evidence = list(csv.DictReader(stream, delimiter='\t'))
    def evidence_key(row):
        return tuple(row[field] for field in expected_evidence[0])
    if sorted(map(evidence_key, actual_evidence)) != sorted(map(evidence_key, expected_evidence)):
        raise ValueError('Per-instance structural evidence baseline changed; review required')
    print(f'Passed: {len(shaders)} exact corpus identities, {len(actual)} exact site/delta/dependency records, {len(actual_uncertain)} explicit uncertain sites')
    print(f'Passed: {len(actual_evidence)} exact structural evidence and rejection records')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('report', type=pathlib.Path)
    parser.add_argument('--baseline', type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parents[2] / 'tests/dx11/fixtures/dxbc_capture_baseline.tsv')
    parser.add_argument('--evidence-baseline', type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parents[2] / 'tests/dx11/fixtures/dxbc_fade_evidence_baseline.tsv')
    args = parser.parse_args()
    verify(args.report, args.baseline, args.evidence_baseline)
