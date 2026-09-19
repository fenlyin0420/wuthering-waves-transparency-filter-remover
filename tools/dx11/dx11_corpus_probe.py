# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 WuwaTFR contributors

import argparse
import collections
import hashlib
import json
import pathlib
import re
import subprocess


def instructions(path):
    return [m.group(1).strip() for m in re.finditer(
        r'^\s*\d+\s+0x[0-9A-Fa-f]+:\s*(.*?)\s*$',
        path.read_text(), re.M)]


def run(inventory_path, probe, output):
    inventory = json.loads(inventory_path.read_text())
    if inventory['errors']:
        raise ValueError('Inventory contains capture errors')
    output.mkdir(parents=True, exist_ok=False)
    source = pathlib.Path(inventory['source'])
    results = []
    groups = collections.Counter()
    failures = []
    combined = []
    for entry in inventory['entries']:
        digest = entry['sha256']
        binary = source / (digest + '.original.bin')
        if hashlib.sha256(binary.read_bytes()).hexdigest() != digest:
            raise ValueError('Capture changed: ' + digest)
        candidates = entry['cb_min_instructions']
        if not entry['has_nine_threshold_table_hint']:
            groups['no_table_hint_unclassified'] += 1
            continue
        if any(c['reverse_order_encoding_experiment'] for c in candidates):
            groups['table_with_reverse_order_encoding_shape'] += 1
        elif candidates:
            groups['table_with_other_cb_min_shapes'] += 1
        else:
            groups['table_without_scalar_cb_min'] += 1
        for candidate in candidates:
            offset = candidate['offset']
            target = output / (digest + '-' + str(offset))
            completed = subprocess.run(
                [str(probe), str(binary), digest, str(offset), str(target)],
                capture_output=True, text=True, timeout=30)
            result = {'sha256': digest, 'offset': offset,
                      'instruction': candidate['text'],
                      'operand_two_minus_one_bytes': candidate['operand_two_minus_one_bytes'],
                      'expected_encoding_accept': candidate['reverse_order_encoding_experiment'],
                      'returncode': completed.returncode,
                      'diagnostic': completed.stderr.strip()}
            if candidate['reverse_order_encoding_experiment'] and completed.returncode == 0:
                before = instructions(target / 'original.asm.txt')
                after = instructions(target / 'patched.asm.txt')
                original_instruction = re.sub(r'^.*?:\s*', '', candidate['text'])
                expected_instruction = re.sub(
                    r'^(min r\d+\.[xyzw]), cb\d+\[\d+\]\.[xyzw],',
                    r'\1, l(1.000000),', original_instruction)
                possible = [i for i, value in enumerate(before)
                            if value == original_instruction and
                            after == before[:i] + [expected_instruction, 'nop'] + before[i + 1:]]
                result['disassembly_single_operand_and_nop_only'] = len(possible) == 1
                result['passed'] = len(possible) == 1
                result['outcome'] = 'encoding_validated_semantics_pending'
            elif not candidate['reverse_order_encoding_experiment']:
                result['passed'] = (completed.returncode == 1 and
                    completed.stderr.strip() == 'Outside reverse-order encoding experiment'
                    and not target.exists())
                result['outcome'] = 'outside_reverse_order_experiment'
            else:
                result['passed'] = False
                result['outcome'] = 'unexpected_failure'
            results.append(result)
            if not result['passed']:
                failures.append(result)
        accepted = [c for c in candidates if c['reverse_order_encoding_experiment']]
        if len(accepted) > 1:
            current = binary
            current_digest = digest
            combined_passed = True
            for candidate in accepted:
                target = output / (digest + '-combined-' + str(candidate['offset']))
                completed = subprocess.run(
                    [str(probe), str(current), current_digest,
                     str(candidate['offset']), str(target)],
                    capture_output=True, text=True, timeout=30)
                if completed.returncode != 0:
                    combined_passed = False
                    failures.append({'sha256': digest, 'combined': True,
                                     'diagnostic': completed.stderr.strip()})
                    break
                current = target / 'patched.bin'
                current_digest = hashlib.sha256(current.read_bytes()).hexdigest()
            combined.append({'sha256': digest, 'patch_count': len(accepted),
                             'passed': combined_passed})
    summary = {'inventory_count': inventory['count'], 'shader_groups': dict(groups),
               'instruction_probes': len(results),
               'accepted_instructions': sum(r['returncode'] == 0 for r in results),
               'rejected_instructions': sum(r['returncode'] != 0 for r in results),
               'failures': len(failures),
               'combined_multi_site_shaders': len(combined),
               'combined_multi_site_passed': sum(r['passed'] for r in combined),
               'semantic_validation': 'pending_not_a_runtime_matcher',
               'experiment_orientation': 'reverse_of_dx12_gate_not_semantically_authorized',
               'in_game_validation': 'pending'}
    (output / 'report.json').write_text(json.dumps(
        {'summary': summary, 'results': results, 'combined': combined}, indent=2) + '\n')
    print(json.dumps(summary, indent=2))
    for failure in failures:
        print(json.dumps(failure))
    return bool(failures)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('inventory', type=pathlib.Path)
    parser.add_argument('probe', type=pathlib.Path)
    parser.add_argument('output', type=pathlib.Path)
    args = parser.parse_args()
    raise SystemExit(run(args.inventory, args.probe.resolve(), args.output))
