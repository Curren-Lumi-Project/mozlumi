"""Check the optional dictionary inputs and emit only installed pack labels."""

import argparse
import json
from pathlib import Path
import re


def read_catalog(path):
  catalog = {}
  ids = set()
  for i, line in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
    fields = line.split('\t')
    if len(fields) != 6 or not all(s.strip() for s in fields):
      raise ValueError(f'{path}:{i}: expected six fields')
    number, pack_id, *labels = fields
    if (not re.fullmatch('[1-9][0-9]?', number) or int(number) > 63
        or not re.fullmatch('[a-z][a-z0-9_]*', pack_id)
        or number in catalog or pack_id in ids):
      raise ValueError(f'{path}:{i}: invalid or duplicate pack number or id')
    ids.add(pack_id)
    catalog[number] = (pack_id, labels)
  return catalog


def check_words(path, pos_ids):
  seen = set()
  for i, line in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
    fields = line.split('\t')
    if len(fields) != 5:
      raise ValueError(f'{path}:{i}: expected five fields')
    key, left, right, cost, value = fields
    if (not re.fullmatch('[ぁ-ゖー]+', key) or not value.strip()
        or '\x00' in value or left not in pos_ids or right not in pos_ids
        or not re.fullmatch('-?[0-9]+', cost) or not -32768 <= int(cost) <= 32767
        or line in seen):
      raise ValueError(f'{path}:{i}: invalid or duplicate dictionary row')
    seen.add(line)
  if not seen:
    raise ValueError(f'{path}: empty word list')


def generate(catalog, active, files, pos_ids):
  if {f.stem for f in files} != set(active.values()):
    raise ValueError('Word lists must match the active dictionary packs')
  for path in files:
    check_words(path, pos_ids)
  rows = []
  for number in sorted(active, key=int):
    if number not in catalog or catalog[number][0] != active[number]:
      raise ValueError(f'Pack {number} does not match packs.tsv')
    labels = ', '.join(json.dumps(t, ensure_ascii=False) for t in catalog[number][1])
    rows.append('    {' + number + ', ' + labels + '},')
  return '\n'.join([
      '// Generated from packs.tsv. Do not edit.',
      '#ifndef MOZC_DATA_MANAGER_OSS_DICTIONARY_PACK_INFO_H_',
      '#define MOZC_DATA_MANAGER_OSS_DICTIONARY_PACK_INFO_H_',
      '#include <array>',
      'namespace mozc::dictionary {',
      'struct PackInfo {',
      '  int number;',
      '  const char *name_ja, *description_ja, *name_en, *description_en;',
      '};',
      'inline constexpr std::array<PackInfo, %d> kPacks = {{' % len(rows),
      *rows, '}};', '}  // namespace mozc::dictionary', '#endif', ''
  ])


def main():
  parser = argparse.ArgumentParser()
  parser.add_argument('--catalog', type=Path, required=True)
  parser.add_argument('--pos', type=Path, required=True)
  parser.add_argument('--output', type=Path, required=True)
  parser.add_argument('--active', nargs='*', default=[])
  parser.add_argument('--files', type=Path, nargs='*', default=[])
  args = parser.parse_args()
  pos_ids = {line.split()[0] for line in args.pos.read_text(encoding='utf-8').splitlines()
             if line.strip() and not line.startswith('#')} - {'0'}
  content = generate(read_catalog(args.catalog),
                     dict(item.split('=', 1) for item in args.active),
                     args.files, pos_ids)
  args.output.write_text(content, encoding='utf-8')


if __name__ == '__main__':
  main()
