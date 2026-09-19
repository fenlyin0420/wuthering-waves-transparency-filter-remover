# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 WuwaTFR contributors

import argparse
import collections
import csv
import hashlib
import json
import pathlib
import re


def inspect(directory, audit_directory):
    with (audit_directory / 'shaders.tsv').open() as stream:
        shaders = {row['sha256']: row for row in csv.DictReader(stream, delimiter='\t')}
    candidates_by_shader = collections.defaultdict(list)
    with (audit_directory / 'sites.tsv').open() as stream:
        for row in csv.DictReader(stream, delimiter='\t'):
            candidates_by_shader[row['sha256']].append(row)
    entries = []
    errors = []
    for path in sorted(directory.glob('*.capture.meta.txt')):
        try:
            meta = dict(line.split('=', 1) for line in path.read_text().splitlines())
            digest = meta['sha256']
            if not re.fullmatch('[0-9a-f]{64}', digest):
                raise ValueError('invalid digest')
            if meta['bytecode_file'] != digest + '.original.bin':
                raise ValueError('unexpected bytecode name')
            binary = directory / meta['bytecode_file']
            data = binary.read_bytes()
            if len(data) != int(meta['bytecode_size']) or hashlib.sha256(data).hexdigest() != digest:
                raise ValueError('capture integrity mismatch')
            if shaders[digest]['parse_error']:
                raise ValueError(shaders[digest]['parse_error'])
            text = ''
            if meta['disassembly'] == 'success':
                if meta['disassembly_file'] != digest + '.original.asm.txt':
                    raise ValueError('unexpected disassembly name')
                text = (directory / meta['disassembly_file']).read_text()
            candidates = []
            lines = {int(match[2], 16): (int(match[1]), match[0].strip()) for match in re.finditer(
                r'^[ \t]*(\d+)[ \t]+0x([0-9A-Fa-f]+):[^\r\n]*', text, re.M)}
            for candidate in candidates_by_shader[digest]:
                offset = int(candidate['offset'])
                delta = int(candidate['delta_bytes'])
                n, line = lines[offset]
                candidates.append({'instruction': n, 'offset': offset,
                                   'text': line,
                                   'operand_two_minus_one_bytes': delta,
                                   'matches_dx12_orientation_only': delta == 4,
                                   'reverse_order_encoding_experiment': delta == -4})
            entries.append({'sha256': digest, 'bytes': len(data),
                            'structural_decoder': 'shared_cpp_dxbc_analysis',
                            'profile': re.findall(r': (ps_\d_\d)\s*$', text, re.M),
                            'has_nine_threshold_table_hint': all(s in text for s in ('0.777778', '0.555556', '0.888889')),
                            'discard_count': len(re.findall(r':\s*discard_', text)),
                            'cb_min_instructions': candidates})
        except (OSError, ValueError, KeyError) as error:
            errors.append({'file': path.name, 'error': str(error)})
    return {'source': str(directory), 'selection': 'completed_metadata_snapshot',
            'semantic_verification': 'none_candidates_only',
            'count': len(entries), 'errors': errors,
            'table_hint_shaders': sum(e['has_nine_threshold_table_hint'] for e in entries),
            'profiles': dict(collections.Counter(p for e in entries for p in e['profile'])),
            'entries': entries}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('directory', type=pathlib.Path)
    parser.add_argument('output', type=pathlib.Path)
    parser.add_argument('--audit-directory', type=pathlib.Path, required=True)
    args = parser.parse_args()
    result = inspect(args.directory, args.audit_directory)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'entries'}, indent=2))
    raise SystemExit(bool(result['errors']))
