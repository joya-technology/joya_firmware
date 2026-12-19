"""Linux offscreen smoke tests for the energy GUI without BLE hardware."""
import os
os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
import csv
from pathlib import Path
import pty
import select
import sys
import threading
import time
import unittest
from unittest import mock
from types import SimpleNamespace

TOOLS = Path(__file__).resolve().parents[1] / 'tools' / 'ota'
sys.path.insert(0, str(TOOLS))
from PySide6 import QtCore, QtWidgets
from joya_energy_gui import Window, port_choices
from joya_console import simulated_validation
from energy_analysis import PpkMeasurements

FIXTURE = TOOLS / 'examples' / 'synthetic_trial'


class GuiSmoke(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])

    def pump_until(self, predicate, timeout=5):
        deadline = time.monotonic() + timeout
        while not predicate() and time.monotonic() < deadline:
            self.app.processEvents()
            time.sleep(.005)
        self.assertTrue(predicate())

    def test_offline_fixture_and_metrics(self):
        window = Window()
        with (FIXTURE / 'diagnostics.csv').open(newline='') as file:
            window.show_records(list(csv.DictReader(file)))
        with (FIXTURE / 'tool_events.csv').open(newline='') as file:
            window.plot_events = list(csv.DictReader(file))
        samples = PpkMeasurements()
        self.assertEqual(samples.import_csv(FIXTURE / 'synthetic_current.csv',
            'time_unix_s', 'current_mA', 's', 'mA'), 12001)
        window.measurements = samples
        window.region.setRegion(samples.bounds())
        window.draw()
        window.exclude_downloads()
        self.assertEqual(len(window.exclusions), 2)
        window.usable.setValue(80)
        window.calculate()
        self.pump_until(lambda: 'corrected_autonomy_40mah_h' in window.results.toPlainText())
        self.assertIn('excluded_duration_s: 5.0', window.results.toPlainText())
        window.close()

    def test_ble_response_wait_does_not_block_qt(self):
        master, slave = pty.openpty()
        received = threading.Event()
        def bridge():
            buffer = b''
            while True:
                ready, _, _ = select.select([master], [], [], 4)
                if not ready:
                    return
                buffer += os.read(master, 4096)
                if b'STATUS\n' in buffer:
                    received.set()
                    time.sleep(1.2)
                    os.write(master, b'STATUS CONNECTED=0 AUTH=0 SMP=0 MTU=23\n')
                    return
        threading.Thread(target=bridge, daemon=True).start()
        window = Window()
        window.port.setText(os.ttyname(slave))
        window.open_port()
        ticks = [0]
        timer = QtCore.QTimer()
        timer.timeout.connect(lambda: ticks.__setitem__(0, ticks[0] + 1))
        timer.start(25)
        window.send('status')
        self.pump_until(lambda: 'CONNECTED' in window.status.text())
        self.assertTrue(received.is_set())
        self.assertGreater(ticks[0], 25)
        timer.stop()
        window.close()
        os.close(master)
        os.close(slave)

    def test_port_priority_and_internal_filter(self):
        ports = [SimpleNamespace(device=name, description='USB bridge') for name in
                 ('/dev/ttyS0', '/dev/ttyACM1', '/dev/ttyUSB2', '/dev/ttyAMA0')]
        self.assertEqual([p.device for p in port_choices(ports)],
                         ['/dev/ttyACM1', '/dev/ttyUSB2', '/dev/ttyAMA0'])
        self.assertEqual(len(port_choices(ports, show_all=True)), 4)

    def test_port_dialog_refresh_and_manual_entry(self):
        window = Window(kind='bridge')
        samples = [[SimpleNamespace(device='/dev/ttyS0', description='Internal')],
                   [SimpleNamespace(device='/dev/ttyACM3', description='USB modem')]]
        observations = []
        with mock.patch('joya_energy_gui.list_ports.comports', side_effect=lambda: samples.pop(0) if len(samples) > 1 else samples[0]):
            def interact():
                dialog = self.app.activeModalWidget()
                combo = dialog.findChild(QtWidgets.QComboBox)
                checkbox = dialog.findChild(QtWidgets.QCheckBox)
                refresh = dialog.findChild(QtWidgets.QPushButton)
                observations.append(combo.count())
                refresh.click()
                observations.append(combo.itemText(0))
                checkbox.setChecked(True)
                combo.setEditText('/dev/custom-bridge')
                dialog.accept()
            QtCore.QTimer.singleShot(0, interact)
            window.choose_port()
        self.assertEqual(observations, [0, '/dev/ttyACM3 — USB modem'])
        self.assertEqual(window.port.text(), '/dev/custom-bridge')
        window.close()

    def test_ota_progress_and_controls(self):
        window = Window(kind='corebluetooth')
        window.ota_started = time.monotonic() - 2
        window.update_ota_progress(500, 1000, 500)
        self.assertEqual(window.ota_bar.value(), 50)
        self.assertIn('500/1000 bytes', window.ota_stats.text())
        self.assertIn('B/s', window.ota_stats.text())
        window.ota_operation = 'ota_upload'
        window.set_ota_busy(True)
        self.assertFalse(window.ota_buttons['ota_test'].isEnabled())
        self.assertFalse(window.diagnostic_widget.isEnabled())
        window.set_ota_busy(False)
        self.assertTrue(window.ota_buttons['ota_test'].isEnabled())
        window.show_ota_images([{'slot': 1, 'version': '1.2.3', 'hash': b'\xab',
                                 'active': False, 'pending': True, 'confirmed': False}])
        self.assertEqual(window.images.item(0, 2).text(), 'ab')
        window.close()

    def test_ota_client_recovery_and_cancel(self):
        simulated_validation()


if __name__ == '__main__':
    unittest.main()
