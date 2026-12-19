import csv
from pathlib import Path
import tempfile
import sys
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "ota"))

from diagnostic_session import DiagnosticSession, HistoryCollector
from energy_analysis import PpkMeasurements, Synchronization


class TrialTests(unittest.TestCase):
    def test_dedup_and_boot(self):
        with tempfile.TemporaryDirectory() as directory:
            store=DiagnosticSession(Path(directory),'AA')
            records=[{'boot_id':1,'seq':1},{'boot_id':1,'seq':1},{'boot_id':2,'seq':1}]
            self.assertEqual(store.append_records(records),2)
            store.close()
            resumed=DiagnosticSession(Path(directory),'AA')
            self.assertEqual(resumed.append_records(records),0)
            self.assertEqual(resumed.high_water[('AA',1)],1)

    def test_auth_and_reconnection(self):
        with tempfile.TemporaryDirectory() as directory:
            store=DiagnosticSession(Path(directory),'AA')
            ota=Mock(); ota.status_fields.side_effect=[{'CONNECTED':0,'AUTH':0},
                                                       {'CONNECTED':1,'AUTH':1},
                                                       {'CONNECTED':1,'AUTH':1}]
            history=Mock(); history.info.return_value={'boot_id':1,'first':1,'next':2,'report_available':False}
            history._receive.return_value=([{'boot_id':1,'seq':1}],1,1,2,1)
            history.saved=None
            from threading import RLock
            collector=HistoryCollector(ota,history,store,RLock())
            self.assertEqual(collector.tick(True),0)
            self.assertEqual(collector.tick(True),1)
            history.confirm.assert_called_once_with(1)
            self.assertEqual(collector.tick(True),0)

    def test_sync_per_boot(self):
        s=Synchronization(); s.set_pair(1,0,1000,10)
        self.assertEqual(s.map(1,2000),11)
        s.set_pair(1,1,3000,12.2)
        self.assertAlmostEqual(s.map(1,2000),11.1)
        s.set_pair(2,0,1000,50)
        self.assertEqual(s.map(2,2000),51)

    def test_no_confirmation_after_storage_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            store=DiagnosticSession(Path(directory),'AA')
            store.append_records=Mock(side_effect=OSError('disk full'))
            ota=Mock(); ota.status_fields.return_value={'CONNECTED':1,'AUTH':1}
            history=Mock(); history.info.return_value={'boot_id':1,'first':1,'next':2,'report_available':False}
            history._receive.return_value=([{'boot_id':1,'seq':1}],1,1,2,1)
            from threading import RLock
            collector=HistoryCollector(ota,history,store,RLock())
            with self.assertRaises(OSError): collector.tick(True)
            history.confirm.assert_not_called()

    def test_import_integrate_irregular_and_exclusion(self):
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'ppk.csv'
            with path.open('w',newline='') as f:
                w=csv.writer(f); w.writerow(('time','current'))
                w.writerows(((0,1),(1,3),(3,3)))
            m=PpkMeasurements(Path(directory)/'samples.db')
            self.assertEqual(m.import_csv(path,'time','current','s','mA'),3)
            result=m.integrate(0,3,[(.5,1.5)])
            self.assertAlmostEqual(result['raw_uah'],8/3.6)
            self.assertAlmostEqual(result['excluded_duration_s'],1)
            self.assertAlmostEqual(result['corrected_uah'],5.25/3.6)
            self.assertEqual(result['peak_ma'],3)


if __name__=='__main__': unittest.main()
