#!/usr/bin/env python3
"""QNN/HTP probe for yolov8n.

Runs an ONNX model through ONNX Runtime's QNN Execution Provider on the
Hexagon HTP and times warm runs.

Facts established on the board:
  * The PyPI `onnxruntime-qnn` wheel carries its OWN QNN runtime
    (libQnnHtp.so + libQnnHtpV68Skel.so, QNN 2.52 build). The QAIRT 2.47
    SDK libs are a different, incompatible drop-in — pointing the EP at
    them fails with "Unable to find a valid interface".
  * HTP rejects float32 element-wise ops (Sigmoid/Mul/... error 3110,
    "Validation FAILED"), so the model must be fp16 or quantized:
        from onnxruntime.transformers import float16
        float16.convert_float_to_float16(m, keep_io_types=False,
                                         disable_shape_infer=True,
                                         op_block_list=[])
  * The EP resolves backend_path by name through LD_LIBRARY_PATH; the
    skel must sit in ADSP_LIBRARY_PATH (the wheel dir), NOT in the SDK.
"""
import os
import statistics
import sys
import time

import numpy as np
import onnxruntime as ort

model_path = sys.argv[1] if len(sys.argv) > 1 else "models/yolov8n_fp16.onnx"
runs = int(sys.argv[2]) if len(sys.argv) > 2 else 20

# ORT 1.32 plugin EP: the QNN provider ships as a separate library and
# must be registered before it can be named in `providers` (otherwise the
# session silently falls back to CPU).
_qnn_dir = os.path.abspath(os.path.join(os.path.dirname(ort.__file__), "..",
                                        "onnxruntime_qnn"))
ort.register_execution_provider_library(
    "QNNExecutionProvider", os.path.join(_qnn_dir, "libonnxruntime_providers_qnn.so"))

# The wheel's own HTP runtime + its V68 skel: matching pair by construction.
os.environ.setdefault("ADSP_LIBRARY_PATH", _qnn_dir)

so = ort.SessionOptions()
so.log_severity_level = 3
# Device-based plugin EP selection (ORT 1.32): after registering the
# library, get_ep_devices() lists the QNN NPU; hand it to the session.
devices = [d for d in ort.get_ep_devices()
           if d.ep_name == "QNNExecutionProvider"]
print("ep devices:", [(d.ep_name, d.ep_vendor) for d in devices])
so.add_provider_for_devices(devices, {
    "backend_path": os.path.join(_qnn_dir, "libQnnHtp.so"),
    "htp_performance_mode": "burst",
})
sess = ort.InferenceSession(model_path, sess_options=so)
print("providers:", sess.get_providers())

inp = sess.get_inputs()[0]
out = sess.get_outputs()[0]
print("input:", inp.name, inp.shape, inp.type)
print("output:", out.name, out.shape, out.type)

# Feed the model's own dtype: the fp16 conversion fixes the graph to f16.
dtype = np.float16 if "float16" in inp.type else np.float32
x = np.random.rand(1, 3, 640, 640).astype(dtype)
names = [o.name for o in sess.get_outputs()]

y = sess.run(None, {inp.name: x})
print("first run ok, out shape:", y[0].shape, y[0].dtype)

ts = []
for _ in range(runs):
    t0 = time.perf_counter()
    sess.run(names, {inp.name: x})
    ts.append((time.perf_counter() - t0) * 1000.0)
ts.sort()
print(f"runs={runs} p50={statistics.median(ts):.1f} ms "
      f"min={ts[0]:.1f} p95={ts[int(len(ts)*0.95)-1]:.1f} max={ts[-1]:.1f}")
