"""Native ESP32 profile wrapper: reporting and command construction."""
import sys
import tempfile
import unittest
import wave
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"scripts"))
import profile_esp32


class ProfileEsp32Tests(unittest.TestCase):
    def test_report(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            log = p/"uart.log"
            log.write_text("80 voices I2S DSP 27.57% free=178308\n"
                           "80 voices I2S DSP 27.69% free=178044\n")
            wav = p/"i2s.wav"
            with wave.open(str(wav), "wb") as f:
                f.setparams((2,4,48000,0,"NONE","not compressed"))
                f.writeframes(bytes(384))
            r = profile_esp32.summarize(log,wav)
            self.assertEqual(r["dsp_mean"],27.63)
            self.assertEqual(r["dsp_reports"],2)
            self.assertEqual(r["audio_frames"],48)
            self.assertEqual(r["audio_seconds"],0.001)
            self.assertEqual(r["audio_bits"],32)
            self.assertEqual(r["audio_channels"],2)

    def test_trace_and_audio_command(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            out = p/"out"
            with patch.object(profile_esp32.subprocess,"run") as run:
                run.return_value.returncode = 0
                r = profile_esp32.run("esp-emu","esp32",p/"fw.bin",out,2,p/"app.elf",True,1)
                args = run.call_args.args[0]
                self.assertEqual(args,["esp-emu","--chip","esp32","--firmware",str(p/"fw.bin"),
                                      "--timeout","2s","--i2s-wav",str(out/"i2s.wav"),
                                      "--i2s-instance","1","--elf",str(p/"app.elf"),
                                      "--trace",str(out/"trace.json")])
                self.assertEqual(r["exit_code"],0)
                self.assertFalse(r["trace_present"])
                self.assertTrue((out/"result.json").is_file())
                with self.assertRaises(FileExistsError):
                    profile_esp32.run("esp-emu","esp32",p/"fw.bin",out,2)

    def test_no_audio(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            log = p/"uart.log"
            log.write_text("ordinary firmware log")
            self.assertEqual(profile_esp32.summarize(log,None),{})


if __name__ == "__main__":
    unittest.main()
