#!/usr/bin/env python3
"""Generates the generated test data of Docs/design/13-Testing.md section 13.3.1.

The outputs are committed; this script exists so a change to a fixture is a
command and not a mystery. It needs `ffmpeg` on PATH (or `--ffmpeg /path/to/ffmpeg`)
for the audio fixtures, and nothing else: the fixtures it can write without a
third-party tool are pure Python.

    Tools/generate_test_data.py                # write what is missing
    Tools/generate_test_data.py --force        # overwrite everything it can
    Tools/generate_test_data.py --only Audio   # one group

NOTE (M6.2): the HDRI fixtures of 13.3.1 (`HDRI/Constant_Grey_64.hdr` and the
two 1K HDRIs) and the two generated textures (`Normal_Flat_64.png`,
`Gradient_16bit.png`) are listed here by their milestone, not by this script:
`HDRI/Constant_Grey_64.hdr` arrives with the environment-map importer and the
rest with the IBL golden images. Their generators join this file then;
`Checker_256.png` is already committed and is not rewritten here.

Encoding is pinned (codec, bitrate or quality, sample rate, channel count) so
regenerating with the same ffmpeg produces the same bytes. A different ffmpeg
version may differ; the committed files are the ones the tests were written
against, so a regenerated fixture is reviewed, not committed blind.
"""

import argparse
import os
import struct
import subprocess
import sys
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(os.path.dirname(HERE), "Tests", "Data")

SAMPLE_RATE = 48000


def run_ffmpeg(ffmpeg, args, target):
	"""Runs one ffmpeg invocation, quietly, and reports what it wrote."""
	command = [ffmpeg, "-hide_banner", "-loglevel", "error", "-y"] + args + [target]
	subprocess.run(command, check=True)
	print(f"  {os.path.relpath(target, os.path.dirname(HERE))}  ({os.path.getsize(target)} bytes)")


def write_if_missing(target, force):
	return force or not os.path.exists(target)


def generate_audio(ffmpeg, force):
	"""The Audio fixtures: one signal in four containers and one noise clip."""
	audio = os.path.join(DATA, "Audio")
	os.makedirs(audio, exist_ok=True)

	# Sine440_1s.wav: 48 kHz, mono, 16-bit, amplitude 0.5. Written with the
	# stdlib so the reference file does not depend on ffmpeg's WAV muxer.
	wav = os.path.join(audio, "Sine440_1s.wav")
	if write_if_missing(wav, force):
		import math

		samples = bytearray()
		for index in range(SAMPLE_RATE):
			value = int(round(0.5 * 32767.0 * math.sin(2.0 * math.pi * 440.0 * index / SAMPLE_RATE)))
			samples += struct.pack("<h", value)
		with wave.open(wav, "wb") as output:
			output.setnchannels(1)
			output.setsampwidth(2)
			output.setframerate(SAMPLE_RATE)
			output.writeframes(bytes(samples))
		print(f"  Audio/Sine440_1s.wav  ({os.path.getsize(wav)} bytes)")

	# The same signal in the other containers. The WAV is the source, so the
	# encoders see exactly the samples above.
	encoded = [
		("Sine440_1s.ogg", ["-c:a", "libvorbis", "-q:a", "5"]),
		("Sine440_1s.mp3", ["-c:a", "libmp3lame", "-b:a", "192k"]),
		("Sine440_1s.flac", ["-c:a", "flac", "-compression_level", "8"]),
	]
	for name, codec in encoded:
		target = os.path.join(audio, name)
		if write_if_missing(target, force):
			run_ffmpeg(ffmpeg, ["-i", wav] + codec, target)

	# Noise_10s.ogg: 10 s of white noise, the long clip that LoadMode Auto turns
	# into a stream (13-Testing's audio row and 04 section 4.4.6).
	noise = os.path.join(audio, "Noise_10s.ogg")
	if write_if_missing(noise, force):
		run_ffmpeg(
			ffmpeg,
			[
				"-f",
				"lavfi",
				"-i",
				f"anoisesrc=d=10:c=white:a=0.5:r={SAMPLE_RATE}:seed=1234",
				"-c:a",
				"libvorbis",
				"-q:a",
				"5",
			],
			noise,
		)


def find_ffmpeg(option):
	if option:
		return option
	from shutil import which

	found = which("ffmpeg")
	if found is None:
		sys.exit("ffmpeg is not on PATH; pass --ffmpeg /path/to/ffmpeg for the audio fixtures")
	return found


def main():
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	parser.add_argument("--force", action="store_true", help="rewrite fixtures that already exist")
	parser.add_argument("--only", action="append", default=[], help="generate one group (Audio); repeatable")
	parser.add_argument("--ffmpeg", default=None, help="the ffmpeg binary to use")
	arguments = parser.parse_args()

	groups = arguments.only or ["Audio"]
	if "Audio" in groups:
		print("Audio:")
		generate_audio(find_ffmpeg(arguments.ffmpeg), arguments.force)
	missing = [group for group in groups if group != "Audio"]
	if missing:
		sys.exit(f"unknown group: {', '.join(missing)} (see the NOTE in this file's docstring)")


if __name__ == "__main__":
	main()