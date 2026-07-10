# hi3516_face_om_test

This is a minimal Hi3516CV610 SVP ACL smoke-test project for the converted
InsightFace `buffalo_sc` OM models.

It is intentionally not a full camera face-recognition app. It only verifies:

- SVP ACL runtime initialization
- OM model loading
- input/output tensor metadata query
- one inference with zero-filled input

Default model:

```text
./data/model/w600k_mbf.om
```

You can also test the detector model:

```sh
./hi3516_face_om_test ./data/model/det_500m_640x640.om
```

The models in `data/model/` are:

- `w600k_mbf.om`: face embedding model, input `1x3x112x112`, output `1x512`
- `det_500m_640x640.om`: face detector model, fixed input `1x3x640x640`

Build on Ubuntu-20.04:

```sh
cd /home/huangfengbin/hi3516cv610/new_hi3516/hi_aiot_solution/hi3516_face_om_test
python3 project.py build
```

Run on the Hi3516CV610 board after copying the build output and `data/model`
directory:

```sh
./hi3516_face_om_test
./hi3516_face_om_test ./data/model/det_500m_640x640.om
```

If `svp_acl_init` or `set device` fails, load the NPU/MPP runtime modules on the
board first. Running the binary inside WSL will not execute the model because
the target NPU device is not available there.
