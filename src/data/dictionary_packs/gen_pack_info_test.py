import tempfile
from pathlib import Path
import unittest

from data.dictionary_packs import gen_pack_info as gen


class PackTest(unittest.TestCase):

  def test_validation(self):
    with tempfile.TemporaryDirectory() as tmp:
      words = Path(tmp) / 'one.txt'
      catalog = Path(tmp) / 'packs.tsv'
      row = '4\tone\t名前\t説明\tName\tDescription\n'
      catalog.write_text(row + '63\ttwo\t別\t文\tOther\tText\n', encoding='utf-8')
      info = gen.read_catalog(catalog)
      good = 'てすと\t1\t1\t100\tテスト\n'
      words.write_text(good, encoding='utf-8')
      header = gen.generate(info, {'4': 'one'}, [words], {'1'})
      self.assertIn('名前', header)
      self.assertNotIn('Other', header)
      for cost in ('0', '32767'):
        words.write_text(good.replace('100', cost), encoding='utf-8')
        gen.check_words(words, {'1'})
      words.write_text(good, encoding='utf-8')
      for active in [{}, {'63': 'one'}, {'4': 'two'}]:
        with self.assertRaises(ValueError):
          gen.generate(info, active, [words], {'1'})
      for bad in ['', good * 2, good.replace('て', 'a'), good.replace('1', '2', 1),
                  good.replace('1\t100', '0\t100'), good.replace('100', '99999'),
                  good.replace('100', '-1')]:
        words.write_text(bad, encoding='utf-8')
        with self.assertRaises(ValueError):
          gen.check_words(words, {'1'})
      for bad in [row * 2, row.replace('4', '0'), row.replace('4', '64'),
                  row + row.replace('4', '2'), row + row.replace('one', 'two')]:
        catalog.write_text(bad, encoding='utf-8')
        with self.assertRaises(ValueError):
          gen.read_catalog(catalog)


if __name__ == '__main__':
  unittest.main()
