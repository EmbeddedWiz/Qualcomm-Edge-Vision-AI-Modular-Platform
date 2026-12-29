#!/usr/bin/env python3
"""Static int8 QDQ quantization of yolov8n for the Hexagon HTP.

Why QDQ: the HTP backend rejects float32 (and, on this wheel/V68 pair,
float16 element-wise ops too — `backendValidateOpConfig` error 3110 for
Sigmoid/Mul).  Quantized uint8/int8 QDQ graphs are the
canonical HTP path; ORT's CPU EP also runs QDQ, so the same file is both
the NPU model and the CPU reserve.

Calibration input: raw RGB24 640x640 letterboxed frames, produced with
ffmpeg so this script needs no image library:

    ffmpeg -v error -i clip.mp4 -vf \
      "fps=1,scale=640:640:force_original_aspect_ratio=decrease,\
pad=640:640:(ow-iw)/2:(oh-ih)/2" -pix_fmt rgb24 calib_raw/%03d.rgb

Usage: quantize_yolo.py <model.onnx> <calib_raw_dir> <out.onnx>
"""
import glob
import os
import sys

import numpy as np
import onnxruntime as ort
from onnxruntime.quantization import (CalibrationDataReader,
                                      CalibrationMethod, QuantFormat,
                                      QuantType, quantize_static)

model_path = sys.argv[1] if len(sys.argv) > 1 else "models/yolov8n.onnx"
calib_dir = sys.argv[2] if len(sys.argv) > 2 else "models/calib_raw"
out_path = sys.argv[3] if len(sys.argv) > 3 else "models/yolov8n_int8_qdq.onnx"


class RawRgbReader(CalibrationDataReader):
    """Feeds NCHW float32 [0,1] batches from raw 640x640 RGB files."""

    def __init__(self, files, input_name):
        self._it = iter(files)
        self._name = input_name

    def get_next(self):
        path = next(self._it, None)
        if path is None:
            return None
        buf = np.fromfile(path, dtype=np.uint8).reshape(640, 640, 3)
        x = buf.astype(np.float32).transpose(2, 0, 1)[None] / 255.0
        return {self._name: x}


files = sorted(glob.glob(os.path.join(calib_dir, "*.rgb")))
if not files:
    sys.exit(f"no calibration frames in {calib_dir}")

sess = ort.InferenceSession(model_path, providers=["CPUExecutionProvider"])
input_name = sess.get_inputs()[0].name
print(f"calibrating on {len(files)} frames, input={input_name}")

quantize_static(
    model_path,
    out_path,
    RawRgbReader(files, input_name),
    quant_format=QuantFormat.QDQ,
    activation_type=QuantType.QUInt8,
    weight_type=QuantType.QInt8,
    per_channel=True,
    calibrate_method=CalibrationMethod.MinMax,
    # The output Concat merges box coords (0..~640) with class scores (0..1).
    # One per-tensor scale kills every score (0.9 -> quant 0 of 255), so the
    # node producing `predictions` stays float32 (diagnosed on the board:
    # clsMax 0.93 fp32 vs 0.000 int8).
    nodes_to_exclude=["/model.22/Concat_5"],
    extra_options={"ActivationSymmetric": False, "WeightSymmetric": True},
)

# Sanity: the quantized graph must still load on the CPU EP, and the class
# curve must survive quantization on a real calibration frame.
q = ort.InferenceSession(out_path, providers=["CPUExecutionProvider"])
x = np.random.rand(1, 3, 640, 640).astype(np.float32)
y = q.run(None, {input_name: x})
buf = np.fromfile(files[0], dtype=np.uint8).reshape(640, 640, 3)
real = buf.astype(np.float32).transpose(2, 0, 1)[None] / 255.0
cls = q.run(None, {input_name: real})[0][0][4:, :]
print("quantized ok, cpu out shape:", y[0].shape,
      "size:", os.path.getsize(out_path),
      "clsMax:", float(cls.max()),
      "n>0.25:", int((cls.max(axis=0) > 0.25).sum()))
