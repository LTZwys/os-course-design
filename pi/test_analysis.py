import unittest
from run import HERE, analyze


class TraceTest(unittest.TestCase):
    def setUp(self):
        self.raw = (HERE/'fixtures/pi-100-1.trace').read_text()
        self.plain = (HERE/'fixtures/plain-100-1.trace').read_text()

    def test_order(self):
        a = analyze(self.plain, 'plain', 100, 1)
        b = analyze(self.raw, 'pi', 100, 1)
        self.assertGreater(a['row']['medium_ms'], 99)
        self.assertEqual(b['row']['medium_ms'], 0)
        self.assertEqual(b['row']['changes'], 2)
        for record in [a,b]:
            row = record['row']
            self.assertAlmostEqual(row['wait_ms'], sum(row[k+'_ms'] for k in
                ('high','medium','low','other')))

    def test_lost_boost(self):
        bad = self.raw.replace(' 2 78824 0 89 69 ', ' 1 78824 0 89 69 ')
        with self.assertRaisesRegex(ValueError, 'missing boost'):
            analyze(bad, 'pi', 100, 1)

    def test_lost_switch(self):
        bad = '\n'.join(line for line in self.plain.splitlines()
                        if ' 0 78817 78816 ' not in line)
        with self.assertRaisesRegex(ValueError, 'switch trace'):
            analyze(bad, 'plain', 100, 1)


if __name__ == '__main__':
    unittest.main()
